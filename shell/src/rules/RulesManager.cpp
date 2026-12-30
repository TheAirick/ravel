#include "config/LocalTrustStore.h"
#include "rules/RulesManager.h"

#include "config/HostEnvironment.h"
#include "config/PrivateFolders.h"
#include "config/RavelConfig.h"
#include "model/TabManager.h"
#include "rules/RuleApprovals.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFuture>
#include <QLoggingCategory>
#include <QPromise>
#include <QThreadPool>
#include <QUrl>

#include <algorithm>
#include <memory>

#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Ravel {

namespace {

Q_LOGGING_CATEGORY(lcRules, "ravel.rules")

QString sleepWord(QString const& level)
{
    if (level == QLatin1String("always-awake"))
        return QStringLiteral("Always awake");
    if (level == QLatin1String("doze"))
        return QStringLiteral("Doze");
    if (level == QLatin1String("freeze"))
        return QStringLiteral("Freeze");
    return QStringLiteral("Unload");
}

QString rewriteHost(QString const& tpl)
{
    qsizetype const sep = tpl.indexOf(QStringLiteral("://"));
    if (sep < 0)
        return {};
    QString host = tpl.mid(sep + 3);
    qsizetype end = host.size();
    for (qsizetype i = 0; i < host.size(); ++i) {
        if (host.at(i) == QLatin1Char('/') || host.at(i) == QLatin1Char('{') || host.at(i) == QLatin1Char('?')) {
            end = i;
            break;
        }
    }
    host = host.left(end);
    return host.isEmpty() ? QString() : host;
}

QStringList chipsFor(Rules::Rule const& r)
{
    QStringList chips;
    if (r.host) {
        for (QString const& h : *r.host)
            chips.append(h == QLatin1String("*") ? QStringLiteral("host: *") : h);
    }
    auto add = [&](char const* label, std::optional<QStringList> const& values) {
        if (!values)
            return;
        for (QString const& v : *values)
            chips.append(QLatin1String(label) + QStringLiteral(": ") + v);
    };
    add("url", r.url);
    add("folder", r.folder);
    add("space", r.space);
    add("kind", r.kind);
    add("download", r.download);
    if (r.hasRun())
        chips.append(QStringLiteral("on: ") + r.on);
    return chips;
}

}

RulesManager::RulesManager(bool standaloneForTesting, QObject* parent)
    : QObject(parent)
{
    Q_UNUSED(standaloneForTesting);
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(kDebounceMs);
    connect(&m_debounce, &QTimer::timeout, this, [this]() {
        bool const force = m_forceNext;
        m_forceNext = false;
        reload(force);
    });
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, [this](QString const&) {
        m_forceNext = true;
        scheduleReload();
    });
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this](QString const&) {
        scheduleReload();
    });
}

RulesManager::~RulesManager()
{
    for (auto const& c : m_conns)
        disconnect(c);
}

RulesManager* RulesManager::instance()
{
    static RulesManager* s_instance = new RulesManager(false);
    return s_instance;
}

RulesManager* RulesManager::create(QQmlEngine*, QJSEngine*)
{
    auto* inst = instance();
    QJSEngine::setObjectOwnership(inst, QJSEngine::CppOwnership);
    return inst;
}

void RulesManager::configure(Options const& options)
{
    m_options = options;
    m_lastGood.clear();
    m_fileStates.clear();
    m_lastFingerprint.clear();
    m_loadedOnce = false;
    reload(/*force=*/true); // drops any parse still running for the old options
}

void RulesManager::bind(TabManager* tabManager, RavelConfig* config)
{
    for (auto const& c : m_conns)
        disconnect(c);
    m_conns.clear();
    m_tabManager = tabManager;
    if (m_tabManager)
        m_conns.append(connect(m_tabManager, &TabManager::privateSessionReset, this, [this] {
            m_cache.clear();
            refreshTabCounts();
        }));
    m_config = config;
    if (m_config) {
        m_lastEnabled = m_config->rulesEnabled();
        m_lastRunSettings = runSettingsKey();
        m_conns.append(connect(m_config, &RavelConfig::configChanged, this, [this]() {
            // Most config changes have nothing to do with rules. [rules] enabled reloads every
            // file; allow_run, editor and [automation] enabled only change what the page shows.
            if (m_config->rulesEnabled() != m_lastEnabled) {
                m_forceNext = true;
                scheduleReload();
                return;
            }
            QString const runKey = runSettingsKey();
            if (runKey != m_lastRunSettings) {
                m_lastRunSettings = runKey;
                rebuildRows();
                ++m_revision;
                emit viewChanged();
            }
        }));
    }
    reload(/*force=*/true);
}

QString RulesManager::runSettingsKey() const
{
    if (!m_config)
        return {};
    return QStringLiteral("%1|%2|%3").arg(m_config->automationEnabled() ? 1 : 0).arg(m_config->rulesAllowRun() ? 1 : 0).arg(m_config->rulesEditor().join(QChar(0x1f)));
}

bool RulesManager::enabled() const
{
    return m_config ? m_config->rulesEnabled() : true;
}

QString RulesManager::configDir() const
{
    if (!m_options.configDir.isEmpty())
        return m_options.configDir;
    QString base = qEnvironmentVariable("XDG_CONFIG_HOME");
    if (base.isEmpty() || !QDir::isAbsolutePath(base))
        base = QDir::homePath() + QStringLiteral("/.config");
    return QDir(base).filePath(QStringLiteral("ravel"));
}

QString RulesManager::mainFilePath() const
{
    if (!m_options.explicitFile.isEmpty())
        return QFileInfo(m_options.explicitFile).absoluteFilePath();
    return QDir(configDir()).filePath(QStringLiteral("rules.toml"));
}

QString RulesManager::mainFileDisplay() const
{
    return displayPath(mainFilePath());
}

bool RulesManager::mainFileExists() const
{
    return readsUserFiles() && QFileInfo(mainFilePath()).isFile();
}

QString RulesManager::displayPath(QString const& path) const
{
    QString const home = QDir::homePath();
    if (!home.isEmpty() && home != QLatin1String("/") && path.startsWith(home + QLatin1Char('/')))
        return QStringLiteral("~") + path.mid(home.size());
    return path;
}

QString RulesManager::reloadedAt() const
{
    return m_reloadedAt.isValid() ? m_reloadedAt.toLocalTime().toString(QStringLiteral("HH:mm")) : QString();
}

QVector<RulesManager::Source> RulesManager::collectSources() const
{
    QVector<Source> out;
    if (!m_options.explicitFile.isEmpty()) {
        QFileInfo const fi(m_options.explicitFile);
        out.append(Source { fi.absoluteFilePath(), fi.fileName(), false });
        return out;
    }
    if (!m_options.readUserFiles)
        return out;
    QDir const dir(configDir());
    QString const main = dir.filePath(QStringLiteral("rules.toml"));
    if (QFileInfo(main).exists())
        out.append(Source { main, QStringLiteral("rules.toml"), false });
    QDir const dropIn(dir.filePath(QStringLiteral("rules.d")));
    if (dropIn.exists()) {
        QStringList names;
        // Case-sensitive, like the CLI: rules.d/pack.TOML is not a rules file.
        for (QFileInfo const& fi : dropIn.entryInfoList({ QStringLiteral("*.toml") }, QDir::Files | QDir::NoDotAndDotDot | QDir::CaseSensitive)) {
            if (!fi.fileName().startsWith(QLatin1Char('.')))
                names.append(fi.fileName());
        }
        // Byte order of the file names, the same as the Rust CLI.
        std::sort(names.begin(), names.end(), [](QString const& a, QString const& b) {
            return QFile::encodeName(a) < QFile::encodeName(b);
        });
        for (QString const& n : names)
            out.append(Source { dropIn.filePath(n), QStringLiteral("rules.d/") + n, true });
    }
    return out;
}

QByteArray RulesManager::fingerprint() const
{
    QByteArray fp;
    fp.append(enabled() ? '1' : '0');
    for (Source const& s : collectSources()) {
        struct stat st {};
        fp.append(QFile::encodeName(s.path));
        if (::stat(QFile::encodeName(s.path).constData(), &st) == 0) {
            fp.append(QByteArray::number(static_cast<qulonglong>(st.st_ino)));
            fp.append(':');
            fp.append(QByteArray::number(static_cast<qlonglong>(st.st_size)));
            fp.append(':');
            fp.append(QByteArray::number(static_cast<qlonglong>(st.st_mtim.tv_sec)));
            fp.append('.');
            fp.append(QByteArray::number(static_cast<qlonglong>(st.st_mtim.tv_nsec)));
            fp.append(':');
            fp.append(QByteArray::number(static_cast<uint>(st.st_mode)));
        }
        fp.append('\n');
    }
    return fp;
}

void RulesManager::scheduleReload()
{
    // Each event restarts the 200 ms wait, but a file rewritten non-stop still reloads at least
    // once a second.
    if (!m_debounce.isActive()) {
        m_pendingSince.start();
        m_debounce.start(kDebounceMs);
        return;
    }
    qint64 const left = kMaxDebounceWaitMs - m_pendingSince.elapsed();
    m_debounce.start(static_cast<int>(std::clamp<qint64>(left, 0, kDebounceMs)));
}

void RulesManager::reloadNow()
{
    m_debounce.stop();
    m_forceNext = false;
    reload(/*force=*/true);
}

namespace {

// Reads one rules file for the parser. The open doesn't block (a FIFO would block a plain open)
// and what was opened must be a regular file; the path may have changed since collectSources().
bool readRulesFile(QString const& path, QByteArray& bytes, QString& error)
{
    auto const file = LocalTrustStore::read(path, Rules::kMaxFileBytes, QFileInfo(path).absolutePath());
    if (file.status != ReadFileStatus::Ok) {
        error = file.error;
        return false;
    }
    bytes = file.rawBytes;
    return true;
}

}

RulesManager::ParseOutput RulesManager::parseFiles(ParseInput const& in)
{
    ParseOutput out;
    QVector<Rules::FileResult> effective;
    for (ParseInput::File const& file : in.files) {
        Rules::FileResult result;
        if (!file.readError.isEmpty()) {
            result.file = file.display;
            result.ok = false;
            result.error = Rules::SyntaxError { 0, 0, file.readError };
        } else {
            out.digests.insert(file.path, QCryptographicHash::hash(file.bytes, QCryptographicHash::Sha256));
            result = Rules::parseFile(file.bytes, file.display);
        }
        out.fileResults.append(result);
        if (result.ok) {
            effective.append(result);
        } else if (auto const it = in.lastGood.constFind(file.path); it != in.lastGood.constEnd()) {
            Rules::FileResult kept = *it;
            kept.problems.clear(); // the problems of the old copy were shown when it was current
            effective.append(kept);
        }
    }
    out.set = Rules::combine(effective);
    out.set.files = out.fileResults;
    return out;
}

void RulesManager::reload(bool force)
{
    QByteArray const fp = fingerprint();
    bool const on = enabled();
    if (!force && m_loadedOnce && fp == m_lastFingerprint && on == m_lastEnabled) {
        updateWatches();
        return; // a directory event for some other file (config.toml, theme.toml, ...)
    }
    m_lastFingerprint = fp;
    m_lastEnabled = on;
    ++m_reloadCount;
    quint64 const generation = ++m_parseGeneration; // a parse still running is now stale
    QDateTime const now = QDateTime::currentDateTime();

    // Reading stays here (small, bounded reads); parsing and combining move to a worker thread
    // when the files are big, so a pathological rules.d drop-in can't stall the window.
    QVector<Source> const sources = (on && readsUserFiles()) ? collectSources() : QVector<Source> {};
    ParseInput input;
    qsizetype totalBytes = 0;
    for (Source const& src : sources) {
        ParseInput::File file { src.path, src.display, {}, {} };
        readRulesFile(src.path, file.bytes, file.readError);
        totalBytes += file.bytes.size();
        if (auto const it = m_lastGood.constFind(src.path); it != m_lastGood.constEnd())
            input.lastGood.insert(src.path, it->result);
        input.files.append(std::move(file));
    }

    if (totalBytes <= kSyncParseBytes) {
        m_parsePending = false;
        applyParse(sources, parseFiles(input), now);
        return;
    }
    m_parsePending = true;
    auto promise = std::make_shared<QPromise<ParseOutput>>();
    QFuture<ParseOutput> future = promise->future();
    promise->start();
    QThreadPool::globalInstance()->start([promise, input]() {
        promise->addResult(parseFiles(input));
        promise->finish();
    });
    // The context object cancels the continuation if this manager is gone by then.
    future.then(this, [this, generation, sources, now](ParseOutput out) {
        if (generation != m_parseGeneration)
            return; // a newer reload started meanwhile
        m_parsePending = false;
        applyParse(sources, std::move(out), now);
    });
}

void RulesManager::applyParse(QVector<Source> const& sources, ParseOutput out, QDateTime const& now)
{
    QElapsedTimer applyTimer;
    applyTimer.start();
    m_sources = sources;
    m_fileResults = std::move(out.fileResults);
    QSet<QString> seenPaths;
    for (qsizetype i = 0; i < m_sources.size() && i < m_fileResults.size(); ++i) {
        Source const& src = m_sources.at(i);
        seenPaths.insert(src.path);
        if (auto const d = out.digests.constFind(src.path); d != out.digests.constEnd()) {
            FileState& state = m_fileStates[src.path];
            if (state.digest != *d || !state.loadedAt.isValid()) {
                state.digest = *d;
                state.loadedAt = now;
            }
        }
        auto const& parsed = m_fileResults.at(i);
        if (parsed.ok) {
            m_lastGood[src.path] = LastGood { parsed, now };
            bool rewrite = false;
            bool download = false;
            for (auto const& rule : parsed.rules) {
                rewrite |= !rule.rewrite.isEmpty();
                download |= !rule.downloadTo.isEmpty();
            }
            auto const hash = out.digests.value(src.path).toHex();
            if (rewrite)
                LocalTrustStore::check("rules_nav", "rewrite", src.path, hash, tr("Review link rewrites in %1").arg(src.path));
            if (download)
                LocalTrustStore::check("rules_nav", "download_to", src.path, hash, tr("Review download locations in %1").arg(src.path));
        }
    }
    // A deleted file has no rules (and no last good copy).
    for (auto it = m_lastGood.begin(); it != m_lastGood.end();) {
        if (!seenPaths.contains(it.key()))
            it = m_lastGood.erase(it);
        else
            ++it;
    }

    Rules::RuleSet set = std::move(out.set);

    // `run` rules from a file someone else can change are ignored (design §4.10).
    m_unsafeRunFiles.clear();
    for (Source const& src : m_sources) {
        bool hasRun = false;
        for (Rules::Rule const& r : set.rules) {
            if (r.file == src.display && r.hasRun())
                hasRun = true;
        }
        if (hasRun && !Rules::RuleApprovals::fileIsSafeForRun(src.path)) {
            m_unsafeRunFiles.insert(src.display);
            set.problems.append(Rules::Problem { src.display, 0, Rules::Severity::Warning,
                QStringLiteral("run hooks in this file will be ignored: other users can change it.") });
        }
    }

    m_set = std::move(set);
    m_usesUrl = false;
    for (Rules::Rule const& r : m_set.rules) {
        if (r.url)
            m_usesUrl = true;
    }
    m_cache.clear();
    m_reloadedAt = now;

    bool const firstLoad = !m_loadedOnce;
    m_loadedOnce = true;
    updateTabCounts();
    // Reuse matches within the count pass, but leave the cache empty after a reload.
    m_cache.clear();
    rebuildRows();
    updateWatches();
    journal();

    // One toast per new problem (design §4.12), and one when the files are clean again.
    bool const broken = problemCount() > 0;
    QString const summary = broken ? problemSummaryForToast() : QString();
    if (!firstLoad) {
        if (broken && summary != m_lastToastSummary)
            emit toastRequested(summary, true);
        else if (!broken && m_wasBroken)
            emit toastRequested(QStringLiteral("Rules fixed · %1").arg(ruleCount() == 1 ? QStringLiteral("1 rule") : QStringLiteral("%1 rules").arg(ruleCount())), false);
    }
    m_lastToastSummary = summary;
    m_wasBroken = broken;

    ++m_revision;
    m_lastApplyMs = applyTimer.elapsed();
    emit rulesChanged();
    emit viewChanged();
}

QString RulesManager::problemSummaryForToast() const
{
    for (Rules::FileResult const& f : m_fileResults) {
        if (!f.ok)
            return f.error.line > 0 ? QStringLiteral("%1 can't be read (line %2)").arg(f.file).arg(f.error.line)
                                    : QStringLiteral("%1 can't be read").arg(f.file);
    }
    if (!m_set.problems.isEmpty()) {
        Rules::Problem const& p = m_set.problems.first();
        return p.line > 0 ? QStringLiteral("%1 has a problem on line %2").arg(p.file).arg(p.line)
                          : QStringLiteral("%1 has a problem").arg(p.file);
    }
    return {};
}

void RulesManager::journal() const
{
    if (m_sources.isEmpty())
        return;
    qCInfo(lcRules).noquote() << QStringLiteral("rules reloaded: %1 rules, %2 problems").arg(ruleCount()).arg(problemCount());
    for (Rules::FileResult const& f : m_fileResults) {
        if (!f.ok)
            qCWarning(lcRules).noquote() << QStringLiteral("%1:%2:%3: %4").arg(f.file).arg(f.error.line).arg(f.error.column).arg(f.error.message);
    }
    for (Rules::Problem const& p : m_set.problems)
        qCWarning(lcRules).noquote() << QStringLiteral("%1:%2: %3").arg(p.file).arg(p.line).arg(p.message);
}

void RulesManager::updateWatches()
{
    QStringList want;
    if (readsUserFiles()) {
        if (!m_options.explicitFile.isEmpty()) {
            QFileInfo const fi(m_options.explicitFile);
            want << fi.absoluteFilePath() << fi.absolutePath();
        } else {
            QDir const dir(configDir());
            if (dir.exists()) {
                want << dir.absolutePath();
            } else {
                QString const parent = QFileInfo(dir.absolutePath()).absolutePath();
                if (QDir(parent).exists())
                    want << parent; // notice when ravel/ appears
            }
            QString const main = dir.filePath(QStringLiteral("rules.toml"));
            if (QFileInfo::exists(main))
                want << main;
            QString const dropIn = dir.filePath(QStringLiteral("rules.d"));
            if (QFileInfo(dropIn).isDir()) {
                want << dropIn;
                for (Source const& s : m_sources) {
                    if (s.dropIn)
                        want << s.path;
                }
            }
        }
    }
    QStringList const have = m_watcher.files() + m_watcher.directories();
    QStringList toRemove;
    for (QString const& p : have) {
        if (!want.contains(p))
            toRemove << p;
    }
    if (!toRemove.isEmpty())
        m_watcher.removePaths(toRemove);
    QStringList toAdd;
    for (QString const& p : want) {
        if (!have.contains(p) && QFileInfo::exists(p))
            toAdd << p;
    }
    if (!toAdd.isEmpty())
        m_watcher.addPaths(toAdd);
}

QString RulesManager::formatDuration(qint64 ms)
{
    qint64 const minutes = ms / 60000;
    if (minutes <= 0)
        return {};
    if (minutes % 1440 == 0) {
        qint64 const d = minutes / 1440;
        return d == 1 ? QStringLiteral("1 day") : QStringLiteral("%1 days").arg(d);
    }
    if (minutes % 60 == 0)
        return QStringLiteral("%1 h").arg(minutes / 60);
    return QStringLiteral("%1 min").arg(minutes);
}

QString RulesManager::actionSummary(Rules::Rule const& r)
{
    QStringList parts;
    if (!r.sleep.isEmpty()) {
        if (r.sleep == QLatin1String("unload") && r.unloadAfterMs > 0)
            parts << QStringLiteral("Sleep: Unload after %1").arg(formatDuration(r.unloadAfterMs));
        else
            parts << QStringLiteral("Sleep: ") + sleepWord(r.sleep);
    }
    if (!r.openInSpace.isEmpty())
        parts << QStringLiteral("Open in Space: ") + r.openInSpace;
    if (!r.rewrite.isEmpty()) {
        QString const host = rewriteHost(r.rewrite);
        parts << (host.isEmpty() ? QStringLiteral("Rewrite address") : QStringLiteral("Rewrite to ") + host);
    }
    if (!r.downloadTo.isEmpty())
        parts << QStringLiteral("Download to ") + r.downloadTo;
    if (r.hasRun())
        parts << QStringLiteral("Run: ") + r.run.first();
    if (parts.isEmpty())
        return QStringLiteral("Does nothing");
    return parts.join(QStringLiteral(" · "));
}

void RulesManager::rebuildRows()
{
    m_fileRows.clear();
    for (qsizetype i = 0; i < m_sources.size() && i < m_fileResults.size(); ++i) {
        Source const& src = m_sources.at(i);
        Rules::FileResult const& f = m_fileResults.at(i);
        int problems = 0;
        for (Rules::Problem const& p : m_set.problems) {
            if (p.file == f.file)
                ++problems;
        }
        bool const usingLastGood = !f.ok && m_lastGood.contains(src.path);
        int rules = 0;
        for (Rules::Rule const& r : m_set.rules) {
            if (r.file == f.file)
                ++rules;
        }
        QString const loaded = m_fileStates.value(src.path).loadedAt.isValid()
            ? m_fileStates.value(src.path).loadedAt.toString(QStringLiteral("HH:mm"))
            : reloadedAt();
        QStringList detail;
        detail << (rules == 1 ? QStringLiteral("1 rule") : QStringLiteral("%1 rules").arg(rules));
        if (!f.ok)
            detail << (usingLastGood ? QStringLiteral("can't be read · using the last good copy") : QStringLiteral("can't be read"));
        else if (problems > 0)
            detail << (problems == 1 ? QStringLiteral("1 problem") : QStringLiteral("%1 problems").arg(problems));
        if (src.dropIn)
            detail << QStringLiteral("drop-in file");
        detail << QStringLiteral("reloaded at %1").arg(loaded);
        QVariantMap row;
        row.insert(QStringLiteral("path"), src.path);
        row.insert(QStringLiteral("display"), displayPath(src.path));
        row.insert(QStringLiteral("file"), f.file);
        row.insert(QStringLiteral("dropIn"), src.dropIn);
        row.insert(QStringLiteral("ok"), f.ok);
        row.insert(QStringLiteral("status"), !f.ok ? QStringLiteral("unreadable") : problems > 0 ? QStringLiteral("problems") : QStringLiteral("clean"));
        row.insert(QStringLiteral("ruleCount"), rules);
        row.insert(QStringLiteral("problemCount"), problems);
        row.insert(QStringLiteral("detail"), detail.join(QStringLiteral(" · ")));
        m_fileRows.append(row);
    }

    m_syntaxRows.clear();
    for (qsizetype i = 0; i < m_sources.size() && i < m_fileResults.size(); ++i) {
        Rules::FileResult const& f = m_fileResults.at(i);
        if (f.ok)
            continue;
        Source const& src = m_sources.at(i);
        QString const where = f.error.line > 0 ? QStringLiteral("line %1, column %2: %3").arg(f.error.line).arg(f.error.column).arg(f.error.message)
                                               : f.error.message;
        QString text = QStringLiteral("%1 can't be read (%2).").arg(QFileInfo(f.file).fileName(), where);
        if (m_lastGood.contains(src.path))
            text += QStringLiteral(" Ravel is still using your last good rules from %1.").arg(m_lastGood.value(src.path).at.toString(QStringLiteral("HH:mm")));
        else
            text += QStringLiteral(" Ravel isn't using any rules from it until it's fixed.");
        QVariantMap row;
        row.insert(QStringLiteral("path"), src.path);
        row.insert(QStringLiteral("file"), f.file);
        row.insert(QStringLiteral("line"), f.error.line);
        row.insert(QStringLiteral("column"), f.error.column);
        row.insert(QStringLiteral("message"), f.error.message);
        row.insert(QStringLiteral("text"), text);
        m_syntaxRows.append(row);
    }

    auto pathFor = [&](QString const& file) {
        for (Source const& s : m_sources) {
            if (s.display == file)
                return s.path;
        }
        return mainFilePath();
    };

    m_problemRows.clear();
    for (Rules::Problem const& p : m_set.problems) {
        QVariantMap row;
        row.insert(QStringLiteral("file"), p.file);
        row.insert(QStringLiteral("path"), pathFor(p.file));
        row.insert(QStringLiteral("line"), p.line);
        row.insert(QStringLiteral("severity"), Rules::severityToString(p.severity));
        row.insert(QStringLiteral("message"), p.message);
        m_problemRows.append(row);
    }

    bool const automationOn = m_config && m_config->automationEnabled();
    bool const allowRun = m_config && m_config->rulesAllowRun();
    Rules::RuleApprovals approvals;
    approvals.load();
    m_ruleRows.clear();
    for (qsizetype i = 0; i < m_set.rules.size(); ++i) {
        Rules::Rule const& r = m_set.rules.at(i);
        QVariantMap row;
        row.insert(QStringLiteral("index"), static_cast<int>(i));
        row.insert(QStringLiteral("file"), r.file);
        row.insert(QStringLiteral("path"), pathFor(r.file));
        row.insert(QStringLiteral("line"), r.line);
        row.insert(QStringLiteral("label"), r.label());
        row.insert(QStringLiteral("chips"), chipsFor(r));
        row.insert(QStringLiteral("action"), actionSummary(r));
        QStringList const later = r.laterActions();
        row.insert(QStringLiteral("later"), !later.isEmpty());
        row.insert(QStringLiteral("onlyLater"), !later.isEmpty() && r.sleep.isEmpty());
        QString runHint;
        if (r.hasRun()) {
            Rules::RunGateInput in;
            in.automationEnabled = automationOn;
            in.allowRun = allowRun;
            in.fileSafe = !m_unsafeRunFiles.contains(r.file) && Rules::RuleApprovals::fileIsSafeForRun(pathFor(r.file));
            in.spaceTrustOff = m_config && m_tabManager && m_config->spaceAutomationTrust(m_tabManager->activeWorkspaceId()) == "off";
            auto bound = r;
            bound.file = pathFor(r.file);
            in.approved = approvals.isApproved(Rules::RuleApprovals::commandId(bound));
            row.insert(QStringLiteral("runGate"), Rules::RuleApprovals::gateToString(Rules::RuleApprovals::gate(in)));
            runHint = Rules::RuleApprovals::gateHint(Rules::RuleApprovals::gate(in));
        }
        row.insert(QStringLiteral("runHint"), runHint);
        QString never;
        for (Rules::NeverApplies const& n : r.neverApplies) {
            if (n.key == QLatin1String("sleep") || never.isEmpty())
                never = QStringLiteral("Never applies: rule “%1” wins").arg(n.winnerLabel);
        }
        row.insert(QStringLiteral("neverApplies"), never);
        int const tabs = m_tabCounts.value(static_cast<int>(i), 0);
        row.insert(QStringLiteral("tabs"), tabs);
        QString detail;
        if (!never.isEmpty())
            detail = never;
        else if (!r.sleep.isEmpty())
            detail = tabs == 0 ? QStringLiteral("no open tabs") : tabs == 1 ? QStringLiteral("1 tab") : QStringLiteral("%1 tabs").arg(tabs);
        else if (r.hasRun() && r.laterActions().size() == 1)
            detail = runHint;
        else
            detail = QStringLiteral("checked, not applied yet");
        row.insert(QStringLiteral("detail"), detail);
        m_ruleRows.append(row);
    }
}

Rules::Target RulesManager::targetForTab(TabEntry const& tab) const
{
    Rules::Target t;
    t.url = tab.url.isEmpty() ? tab.initialUrl : tab.url;
    if (tab.isEssential)
        t.kind = QStringLiteral("essential");
    else if (tab.isPinned || !tab.groupId.isEmpty())
        t.kind = QStringLiteral("pinned");
    else
        t.kind = QStringLiteral("today");
    t.spaceId = tab.workspaceId;
    if (m_tabManager) {
        t.spaceName = m_tabManager->workspaceNameForId(tab.workspaceId);
        QString groupId = tab.groupId;
        QSet<QString> seen;
        while (!groupId.isEmpty() && !seen.contains(groupId) && seen.size() < 32) {
            seen.insert(groupId);
            auto const* grp = m_tabManager->groupById(groupId);
            if (!grp)
                break;
            t.folders.append(grp->name);
            groupId = grp->parentGroupId;
        }
    }
    return t;
}

// The index of the first rule with a sleep level that matches the tab, or -1. Cached per
// (host or URL, folders, Space, kind); a reload clears the cache.
int RulesManager::sleepRuleIndexForTab(int tabId)
{
    if (!m_tabManager || m_set.rules.isEmpty())
        return -1;
    auto const* tab = m_tabManager->tabById(tabId);
    return tab ? sleepRuleIndexForEntry(*tab) : -1;
}

int RulesManager::sleepRuleIndexForEntry(TabEntry const& tab)
{
    if (!tab.internalPage.isEmpty() || TabManager::isInternalUrl(tab.url))
        return -1;
    Rules::Target const t = targetForTab(tab);
    QString host;
    QString const nurl = Rules::normalizeUrl(t.url, &host);
    QString const key = (m_usesUrl ? nurl : host) + QChar(0x1f) + t.folders.join(QChar(0x1e)) + QChar(0x1f) + t.spaceId
        + QChar(0x1f) + t.spaceName + QChar(0x1f) + t.kind;
    bool const shared = m_tabManager && !m_tabManager->isTabSandboxedSession(tab);
    auto it = shared ? m_cache.constFind(key) : m_cache.constEnd();
    if (it != m_cache.constEnd())
        return it.value();
    int index = -1;
    for (qsizetype i = 0; i < m_set.rules.size(); ++i) {
        Rules::Rule const& r = m_set.rules.at(i);
        if (!r.sleep.isEmpty() && Rules::ruleMatches(r, t)) {
            index = static_cast<int>(i);
            break;
        }
    }
    if (m_cache.size() >= kMaxCacheEntries)
        m_cache.clear();
    if (shared)
        m_cache.insert(key, index);
    return index;
}

SleepSetting RulesManager::sleepRuleForTab(int tabId)
{
    int const index = sleepRuleIndexForTab(tabId);
    if (index < 0)
        return {};
    Rules::Rule const& r = m_set.rules.at(index);
    std::optional<SleepLevel> const level = SleepPolicy::levelFromString(r.sleep);
    if (!level)
        return {};
    return SleepSetting::of(*level, *level == SleepLevel::Unload ? r.unloadAfterMs : 0);
}

// Same cached lookup as sleepRuleForTab, so the level and the rule named next to it always agree.
QVariantMap RulesManager::sleepRuleInfoForTab(int tabId)
{
    QVariantMap out;
    int const index = sleepRuleIndexForTab(tabId);
    if (index < 0)
        return out;
    Rules::Rule const& r = m_set.rules.at(index);
    out.insert(QStringLiteral("label"), r.label());
    out.insert(QStringLiteral("name"), r.name.value_or(QString()));
    out.insert(QStringLiteral("index"), r.index);
    out.insert(QStringLiteral("file"), r.file);
    out.insert(QStringLiteral("line"), r.line);
    return out;
}

QString RulesManager::sleepRuleLabelForTab(int tabId)
{
    QVariantMap const info = sleepRuleInfoForTab(tabId);
    if (info.isEmpty())
        return {};
    QString const where = QStringLiteral("%1:%2").arg(info.value(QStringLiteral("file")).toString()).arg(info.value(QStringLiteral("line")).toInt());
    QString const name = info.value(QStringLiteral("name")).toString();
    return name.isEmpty() ? QStringLiteral("rule %1 (%2)").arg(info.value(QStringLiteral("index")).toInt()).arg(where)
                          : QStringLiteral("rule \"%1\" (%2)").arg(name, where);
}

bool RulesManager::updateTabCounts()
{
    QHash<int, int> counts;
    if (m_tabManager && !m_set.rules.isEmpty()) {
        for (TabEntry const& tab : m_tabManager->tabs()) {
            if (m_tabManager->isTabSandboxedSession(tab))
                continue;
            int const index = sleepRuleIndexForEntry(tab);
            if (index >= 0)
                ++counts[index];
        }
    }
    if (counts == m_tabCounts)
        return false;
    m_tabCounts = std::move(counts);
    return true;
}

void RulesManager::refreshTabCounts()
{
    if (!updateTabCounts())
        return;
    rebuildRows();
    ++m_revision;
    emit viewChanged();
}

QVariantList RulesManager::testUrl(QString const& rawUrl) const
{
    QVariantList out;
    QString url = rawUrl.trimmed();
    if (url.isEmpty())
        return out;
    if (!url.contains(QStringLiteral("://")) && !url.contains(QLatin1Char(':')))
        url.prepend(QStringLiteral("https://"));
    Rules::Target t;
    t.url = url;
    for (Rules::Decision const& d : Rules::evaluate(m_set.rules, t)) {
        QVariantMap row;
        row.insert(QStringLiteral("key"), d.key);
        row.insert(QStringLiteral("matched"), d.matched);
        row.insert(QStringLiteral("later"), d.later && d.matched);
        if (d.matched) {
            QString value = d.value;
            if (d.key == QLatin1String("sleep"))
                value = d.unloadAfterMs > 0 ? QStringLiteral("Unload after %1").arg(formatDuration(d.unloadAfterMs)) : sleepWord(d.value);
            else if (d.key == QLatin1String("run"))
                value = d.value + QStringLiteral(" (") + d.event + QLatin1Char(')');
            row.insert(QStringLiteral("value"), value);
            row.insert(QStringLiteral("rule"), d.ruleLabel);
            row.insert(QStringLiteral("file"), d.ruleFile);
            row.insert(QStringLiteral("line"), d.ruleLine);
            row.insert(QStringLiteral("detail"),
                QStringLiteral("rule “%1” · %2:%3").arg(d.ruleLabel, QFileInfo(d.ruleFile).fileName(), QString::number(d.ruleLine)));
        } else {
            row.insert(QStringLiteral("value"), QString());
            row.insert(QStringLiteral("detail"), QStringLiteral("no rule matches"));
        }
        out.append(row);
    }
    return out;
}

QVariantList RulesManager::approvals() const
{
    Rules::RuleApprovals store;
    QVariantList rows;
    if (store.load()) {
        for (auto const& entry : store.approvals())
            rows.append(QVariantMap { { "id", entry.id }, { "program", entry.program }, { "file", entry.file }, { "event", entry.event } });
    }
    return rows;
}

bool RulesManager::revokeApproval(QString const& id)
{
    Rules::RuleApprovals store;
    if (!store.load() || !store.isApproved(id))
        return false;
    store.revoke(id);
    if (!store.save() || !store.load() || store.isApproved(id))
        return false;
    rebuildRows();
    emit viewChanged();
    return true;
}

bool RulesManager::openInEditor(QString const& rawPath, int line)
{
    QFileInfo const file(rawPath.isEmpty() ? mainFilePath() : rawPath);
    if (!file.isAbsolute() || file.isSymLink() || !file.isFile())
        return false;

    // Even an explicit --rules file does not grant the editor access outside
    // the profile. Check both the spelling and the resolved destination.
    QDir const root(configDir());
    QString const base = root.canonicalPath();
    QString const path = file.canonicalFilePath();
    if (base.isEmpty() || path.isEmpty() || QFileInfo(root.absolutePath()).isSymLink())
        return false;
    QString const relative = root.relativeFilePath(file.absoluteFilePath());
    bool const dropIn = relative == QStringLiteral("rules.d/") + file.fileName()
        && file.fileName().endsWith(QStringLiteral(".toml"))
        && !QFileInfo(root.filePath(QStringLiteral("rules.d"))).isSymLink();
    if ((!dropIn && relative != QStringLiteral("rules.toml"))
        || path != QDir(base).filePath(relative))
        return false;
    int const ln = std::max(1, line);
    QStringList argv;
    if (m_config) {
        for (QString arg : m_config->rulesEditor()) {
            arg.replace(QStringLiteral("{file}"), path);
            arg.replace(QStringLiteral("{line}"), QString::number(ln));
            argv << arg;
        }
    }
    m_lastOpenTarget = path;
    m_lastOpenArgv = argv;
    if (m_desktopOpenSuppressed) {
        ++m_desktopOpenRequests;
        return true;
    }
    if (!argv.isEmpty()) {
        QString const program = argv.takeFirst();
        return HostEnvironment::startDetachedExternalApp(program, argv);
    }
    return HostEnvironment::openUrl(QUrl::fromLocalFile(path));
}

QString RulesManager::starterTemplate()
{
    QFile f(QStringLiteral(":/ravel/rules/rules-starter.toml"));
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QString::fromUtf8(f.readAll());
}

bool RulesManager::createStarterFile()
{
    if (!m_options.readUserFiles || !m_options.explicitFile.isEmpty())
        return false;
    QString const path = mainFilePath();
    if (QFileInfo::exists(path))
        return openInEditor(path, 1);
    QByteArray const bytes = starterTemplate().toUtf8();
    if (bytes.isEmpty() || !SafeStateFile::write(path, bytes, true))
        return false;
    reloadNow();
    openInEditor(path, 1);
    return true;
}

}

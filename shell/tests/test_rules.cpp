// RAV-48 step 5: the rules file.
//
// - The C++ parser gives the same JSON as the Rust one (`cargo test -p ravel-ipc rules`) on every
//   shared fixture in tests/fixtures/rules, and the same winners on evaluate.json.
// - 10,000 mutated files never crash the parser: each result is rules + warnings, or one syntax
//   error.
// - RulesManager: a save is live within 300 ms, a syntax error keeps the last good rules,
//   rules.d order, [rules] enabled = false, the starter file, the editor command, and rule
//   levels for real tabs.
// - RuleApprovals: the `run` gate and the approval store (nothing is ever executed).

#include "config/RavelConfig.h"
#include "model/TabManager.h"
#include "rules/RuleApprovals.h"
#include "rules/RulesFile.h"
#include "rules/RulesManager.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTemporaryDir>

#include <functional>
#include <iostream>
#include <random>

#include <sys/stat.h>
#include <unistd.h>

using namespace Ravel;

namespace {

int g_failures = 0;
int g_passes = 0;

void expect(bool cond, QString const& label)
{
    if (cond) {
        ++g_passes;
        std::cout << "PASS: " << label.toStdString() << "\n";
    } else {
        ++g_failures;
        std::cerr << "FAIL: " << label.toStdString() << "\n";
    }
}

bool waitUntil(std::function<bool()> const& predicate, int timeoutMs = 2000)
{
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        ::usleep(2000);
    }
    return predicate();
}

void pump(int ms)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        ::usleep(2000);
    }
}

QString fixtureDir()
{
    return QStringLiteral(RAVEL_REPO_ROOT_DIR "/tests/fixtures/rules");
}

QByteArray readBytes(QString const& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return f.readAll();
}

// Editors save by writing a new file and renaming it over the old one.
void saveAtomically(QString const& path, QByteArray const& bytes)
{
    QString const tmp = path + QStringLiteral(".tmp~");
    QFile f(tmp);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(bytes);
        f.close();
    }
    ::rename(QFile::encodeName(tmp).constData(), QFile::encodeName(path).constData());
}

void saveInPlace(QString const& path, QByteArray const& bytes)
{
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(bytes);
        f.close();
    }
}

QString compactJson(QJsonObject const& o)
{
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

// ---------------------------------------------------------------------------------------------

void testFixturesMatchRust()
{
    QDir const dir(fixtureDir());
    QStringList const names = dir.entryList({ QStringLiteral("*.toml") }, QDir::Files, QDir::Name);
    expect(names.size() >= 20, QStringLiteral("found the shared rules fixtures (%1)").arg(names.size()));
    for (QString const& name : names) {
        QByteArray const bytes = readBytes(dir.filePath(name));
        Rules::RuleSet const set = Rules::combine({ Rules::parseFile(bytes, name) });
        QJsonObject const got = Rules::toJson(set);
        QString const expectedPath = dir.filePath(QString(name).replace(QStringLiteral(".toml"), QStringLiteral(".expected.json")));
        QJsonParseError err {};
        QJsonDocument const doc = QJsonDocument::fromJson(readBytes(expectedPath), &err);
        bool const same = err.error == QJsonParseError::NoError && doc.object() == got;
        if (!same) {
            std::cerr << "  C++ : " << compactJson(got).toStdString() << "\n";
            std::cerr << "  Rust: " << compactJson(doc.object()).toStdString() << "\n";
        }
        expect(same, QStringLiteral("fixture %1: C++ JSON equals the Rust .expected.json").arg(name));
    }
}

void testEvaluationCasesMatchRust()
{
    QJsonObject const root = QJsonDocument::fromJson(readBytes(QDir(fixtureDir()).filePath(QStringLiteral("evaluate.json")))).object();
    auto load = [](QString const& file) {
        return Rules::combine({ Rules::parseFile(readBytes(QDir(fixtureDir()).filePath(file)), file) });
    };
    Rules::RuleSet const defaultSet = load(root.value(QStringLiteral("rules_file")).toString());
    QJsonArray const cases = root.value(QStringLiteral("cases")).toArray();
    expect(cases.size() >= 8, QStringLiteral("evaluate.json has the shared cases"));
    for (QJsonValue const& v : cases) {
        QJsonObject const c = v.toObject();
        // A case may name its own rules file.
        QString const ownFile = c.value(QStringLiteral("rules_file")).toString();
        Rules::RuleSet const set = ownFile.isEmpty() ? defaultSet : load(ownFile);
        QJsonObject const t = c.value(QStringLiteral("target")).toObject();
        Rules::Target target;
        target.url = t.value(QStringLiteral("url")).toString();
        target.spaceName = t.value(QStringLiteral("space_name")).toString();
        target.spaceId = t.value(QStringLiteral("space_id")).toString();
        for (QJsonValue const& f : t.value(QStringLiteral("folders")).toArray())
            target.folders.append(f.toString());
        target.kind = t.value(QStringLiteral("kind")).toString();
        target.downloadExt = t.value(QStringLiteral("download_ext")).toString();
        target.downloadMime = t.value(QStringLiteral("download_mime")).toString();
        QJsonObject const got = Rules::evaluationToJson(Rules::evaluate(set.rules, target));
        QJsonObject const want = c.value(QStringLiteral("expect")).toObject();
        if (got != want) {
            std::cerr << "  C++ : " << compactJson(got).toStdString() << "\n";
            std::cerr << "  Rust: " << compactJson(want).toStdString() << "\n";
        }
        expect(got == want, QStringLiteral("evaluate case \"%1\" matches Rust").arg(c.value(QStringLiteral("name")).toString()));
    }
}

void testHelpers()
{
    QString host;
    expect(Rules::normalizeUrl(QStringLiteral("HTTPS://User@WWW.YouTube.com:443/watch?v=1#t=3"), &host) == QStringLiteral("https://www.youtube.com/watch?v=1")
            && host == QStringLiteral("www.youtube.com"),
        QStringLiteral("normalizeUrl lowercases, drops user info, the default port and the fragment"));
    expect(Rules::normalizeUrl(QStringLiteral("https://reddit.com")) == QStringLiteral("https://reddit.com/"), QStringLiteral("normalizeUrl adds the root path"));
    expect(Rules::normalizeUrl(QStringLiteral("http://x.org:8080?q")) == QStringLiteral("http://x.org:8080/?q"), QStringLiteral("normalizeUrl keeps other ports"));
    expect(Rules::globMatch(QStringLiteral("https://*.reddit.com/*"), QStringLiteral("https://old.reddit.com/r/x")), QStringLiteral("glob * matches across dots"));
    expect(!Rules::globMatch(QStringLiteral("https://reddit.com/*"), QStringLiteral("https://old.reddit.com/")), QStringLiteral("glob is anchored"));
    // RAV-497 (DIFF-01 / PREFIX-03 / PREFIX-06): WHATWG backslash normalization, host-glob boundary, download_to confinement.
    expect(Rules::normalizeUrl(QStringLiteral("https://evil.com\\@bank.com/"), &host) == QStringLiteral("https://evil.com/@bank.com/")
            && host == QStringLiteral("evil.com"),
        QStringLiteral("DIFF-01: normalizeUrl converts special-scheme backslashes before ?/#"));
    expect(Rules::normalizeUrl(QStringLiteral("ht\ttps://bank.com...:0443/app"), &host) == QStringLiteral("https://bank.com/app")
            && host == QStringLiteral("bank.com"),
        QStringLiteral("DIFF-01: normalizeUrl strips tabs, multiple trailing dots, and leading-zero default ports"));
    expect(Rules::globMatch(QStringLiteral("https://*.bank.test/*"), QStringLiteral("https://sub.bank.test/app")),
        QStringLiteral("PREFIX-03: subdomain glob matches real subdomain"));
    expect(!Rules::globMatch(QStringLiteral("https://*.bank.test/*"), QStringLiteral("https://evil.test/.bank.test/")),
        QStringLiteral("PREFIX-03: host glob * never crosses / into path"));
    expect(!Rules::globMatch(QStringLiteral("https://*.bank.test/*"), QStringLiteral("https://evil.test/?bank.test/")),
        QStringLiteral("PREFIX-03: host glob * never crosses ? into query"));
    expect(!Rules::globMatch(QStringLiteral("https://*.bank.test/*"), QStringLiteral("https://bank.test.evil.test/")),
        QStringLiteral("PREFIX-03: host glob rejects attacker suffix TLD"));
    expect(!Rules::globMatch(QStringLiteral("https://*.bank.test/*"), QStringLiteral("https://bank.test@evil.test/")),
        QStringLiteral("PREFIX-03: host glob * never crosses @ userinfo"));
    expect(!Rules::globMatch(QStringLiteral("https://bank.test*"), QStringLiteral("https://bank.test.evil.test/")),
        QStringLiteral("PREFIX-03: trailing host * rejects suffix-extended domain"));
    expect(Rules::globMatch(QStringLiteral("https://bank.test*"), QStringLiteral("https://bank.test/login")),
        QStringLiteral("PREFIX-03: trailing host * matches exact host with path"));
    // Structured host+port wildcard positive & negative fixtures (mirroring Rust `rules.rs`):
    expect(Rules::globMatch(QStringLiteral("https://*.bank.test:8443/*"), QStringLiteral("https://sub.bank.test:8443/app")),
        QStringLiteral("PREFIX-03: structured host+port glob matches exact port"));
    expect(!Rules::globMatch(QStringLiteral("https://*.bank.test:8443/*"), QStringLiteral("https://sub.bank.test:9443/app")),
        QStringLiteral("PREFIX-03: structured host+port glob rejects wrong port"));
    expect(!Rules::globMatch(QStringLiteral("https://*.bank.test:8443/*"), QStringLiteral("https://sub.bank.test/app")),
        QStringLiteral("PREFIX-03: structured host+port glob rejects omitted port"));
    expect(!Rules::globMatch(QStringLiteral("https://*.bank.test:8443/*"), QStringLiteral("https://bank.test.evil.test:8443/app")),
        QStringLiteral("PREFIX-03: structured host+port glob rejects attacker suffix domain"));
    expect(Rules::globMatch(QStringLiteral("https://*.bank.test:*/*"), QStringLiteral("https://sub.bank.test:8443/app"))
            && Rules::globMatch(QStringLiteral("https://*.bank.test:*/*"), QStringLiteral("https://sub.bank.test/app"))
            && !Rules::globMatch(QStringLiteral("https://*.bank.test:*/*"), QStringLiteral("https://evil.test/.bank.test:8443/app")),
        QStringLiteral("PREFIX-03: wildcard port :* matches any port on matched host only"));
    expect(Rules::globMatch(QStringLiteral("https://bank.test:80*/*"), QStringLiteral("https://bank.test:8080/app"))
            && !Rules::globMatch(QStringLiteral("https://bank.test:80*/*"), QStringLiteral("https://bank.test:9080/app"))
            && !Rules::globMatch(QStringLiteral("https://bank.test:80*/*"), QStringLiteral("https://bank.test/app")),
        QStringLiteral("PREFIX-03: port prefix wildcard 80* matches 8080 only"));
    expect(Rules::globMatch(QStringLiteral("https://[::1]:8443/*"), QStringLiteral("https://[::1]:8443/api"))
            && !Rules::globMatch(QStringLiteral("https://[::1]:8443/*"), QStringLiteral("https://[::1]:9443/api")),
        QStringLiteral("PREFIX-03: bracketed IPv6 host+port structured match"));
    expect(Rules::globMatch(QStringLiteral("https://www.youtube.com/watch*"), QStringLiteral("https://www.youtube.com/watch?v=123"))
            && !Rules::globMatch(QStringLiteral("https://www.youtube.com/watch*"), QStringLiteral("https://www.youtube.com:8443/watch?v=123")),
        QStringLiteral("PREFIX-03: established path wildcard preserved and enforces default port"));
    {
        QByteArray const badDl = "[[rule]]\nhost = \"a.example\"\ndownload_to = \"/etc/cron.d\"\n"
                                 "[[rule]]\nhost = \"b.example\"\ndownload_to = \"/tmp\"\n"
                                 "[[rule]]\nhost = \"c.example\"\ndownload_to = \"~/bin\"\n"
                                 "[[rule]]\nhost = \"d.example\"\ndownload_to = \"~\"\n"
                                 "[[rule]]\nhost = \"e.example\"\ndownload_to = \"~/Downloads/../.ssh\"\n"
                                 "[[rule]]\nhost = \"f.example\"\ndownload_to = \"~/Downloads/Invoices\"\n"
                                 "[[rule]]\nhost = \"g.example\"\ndownload_to = \"~/Documents/Papers\"\n";
        Rules::FileResult const dlRes = Rules::parseFile(badDl, QStringLiteral("dl.toml"));
        expect(dlRes.ok && dlRes.rules.size() == 7
                && dlRes.rules.at(0).downloadTo.isEmpty()
                && dlRes.rules.at(1).downloadTo.isEmpty()
                && dlRes.rules.at(2).downloadTo.isEmpty()
                && dlRes.rules.at(3).downloadTo.isEmpty()
                && dlRes.rules.at(4).downloadTo.isEmpty()
                && dlRes.rules.at(5).downloadTo == QStringLiteral("~/Downloads/Invoices")
                && dlRes.rules.at(6).downloadTo == QStringLiteral("~/Documents/Papers"),
            QStringLiteral("PREFIX-06: download_to confined strictly to ~/Downloads and ~/Documents"));

        // PREFIX-06 O_NOFOLLOW existing-directory component checks (root & nested symlinks + non-dir)
        QTemporaryDir symTmp;
        QString const fakeHome = symTmp.filePath(QStringLiteral("home"));
        QString const outsideDir = symTmp.filePath(QStringLiteral("outside"));
        QDir().mkpath(fakeHome + QStringLiteral("/Downloads/Invoices"));
        QDir().mkpath(outsideDir);
        expect(Rules::downloadToDirectorySafe(QStringLiteral("~/Downloads/Invoices"), fakeHome),
            QStringLiteral("PREFIX-06 O_NOFOLLOW: real ~/Downloads/Invoices directory passes"));
        expect(Rules::downloadToDirectorySafe(QStringLiteral("~/Downloads/FutureSub"), fakeHome),
            QStringLiteral("PREFIX-06 O_NOFOLLOW: missing trailing subdirectory passes"));
        expect(QFile::link(outsideDir, fakeHome + QStringLiteral("/Downloads/Escape")),
            QStringLiteral("PREFIX-06 O_NOFOLLOW: created nested symlink fixture"));
        expect(!Rules::downloadToDirectorySafe(QStringLiteral("~/Downloads/Escape"), fakeHome)
                && !Rules::downloadToDirectorySafe(QStringLiteral("~/Downloads/Escape/Sub"), fakeHome),
            QStringLiteral("PREFIX-06 O_NOFOLLOW: nested symlink rejected"));
        expect(QFile::link(outsideDir, fakeHome + QStringLiteral("/Documents")),
            QStringLiteral("PREFIX-06 O_NOFOLLOW: created root symlink fixture"));
        expect(!Rules::downloadToDirectorySafe(QStringLiteral("~/Documents"), fakeHome)
                && !Rules::downloadToDirectorySafe(QStringLiteral("~/Documents/Papers"), fakeHome),
            QStringLiteral("PREFIX-06 O_NOFOLLOW: root ~/Documents symlink rejected"));
        // Non-directory regular file along prefix rejected too
        saveInPlace(fakeHome + QStringLiteral("/Downloads/NotADir"), "x");
        expect(!Rules::downloadToDirectorySafe(QStringLiteral("~/Downloads/NotADir/Sub"), fakeHome),
            QStringLiteral("PREFIX-06 O_NOFOLLOW: non-directory component rejected"));

        // LOC-07 end-to-end production reader checks (both Rules::parseFile and RulesManager):
        // symlinked & non-directory download_to targets are dropped with a Warning while legitimate ones survive.
        QByteArray const prodToml = "[[rule]]\nhost = \"ok.example\"\ndownload_to = \"~/Downloads/Invoices\"\n"
                                    "[[rule]]\nhost = \"root-sym.example\"\ndownload_to = \"~/Documents/Papers\"\n"
                                    "[[rule]]\nhost = \"nested-sym.example\"\ndownload_to = \"~/Downloads/Escape/Sub\"\n"
                                    "[[rule]]\nhost = \"nondir.example\"\ndownload_to = \"~/Downloads/NotADir/Sub\"\n";
        Rules::FileResult const parsed = Rules::parseFile(prodToml, QStringLiteral("rules.toml"), fakeHome);
        int symWarnings = 0;
        for (Rules::Problem const& p : parsed.problems) {
            if (p.severity == Rules::Severity::Warning && p.message.contains(QStringLiteral("symbolic link")))
                ++symWarnings;
        }
        expect(parsed.ok && parsed.rules.size() == 4
                && parsed.rules.at(0).downloadTo == QStringLiteral("~/Downloads/Invoices")
                && parsed.rules.at(1).downloadTo.isEmpty()
                && parsed.rules.at(2).downloadTo.isEmpty()
                && parsed.rules.at(3).downloadTo.isEmpty()
                && symWarnings == 3,
            QStringLiteral("LOC-07: production parseFile drops symlinked/non-dir download_to with warnings and keeps valid destination"));

        QByteArray const savedHome = qgetenv("HOME");
        qputenv("HOME", QFile::encodeName(fakeHome));
        QString const cfgDir = symTmp.filePath(QStringLiteral("cfg/ravel"));
        QDir().mkpath(cfgDir);
        saveInPlace(QDir(cfgDir).filePath(QStringLiteral("rules.toml")), prodToml);
        RulesManager rm(true);
        rm.configure({ true, QString(), cfgDir });
        int rmSymWarnings = 0;
        for (Rules::Problem const& p : rm.ruleSet().problems) {
            if (p.severity == Rules::Severity::Warning && p.message.contains(QStringLiteral("symbolic link")))
                ++rmSymWarnings;
        }
        expect(rm.ruleCount() == 4
                && rm.ruleSet().rules.at(0).downloadTo == QStringLiteral("~/Downloads/Invoices")
                && rm.ruleSet().rules.at(1).downloadTo.isEmpty()
                && rm.ruleSet().rules.at(2).downloadTo.isEmpty()
                && rm.ruleSet().rules.at(3).downloadTo.isEmpty()
                && rmSymWarnings == 3,
            QStringLiteral("LOC-07: production RulesManager enforces O_NOFOLLOW on download_to with warnings"));
        if (savedHome.isEmpty())
            qunsetenv("HOME");
        else
            qputenv("HOME", savedHome);
    }
    expect(Rules::hostMatches(QStringLiteral("slack.com"), QStringLiteral("app.slack.com")), QStringLiteral("a bare host covers its subdomains"));
    expect(Rules::hostMatches(QStringLiteral("*.slack.com"), QStringLiteral("slack.com")), QStringLiteral("*.host covers the host itself"));
    expect(!Rules::hostMatches(QStringLiteral("slack.com"), QStringLiteral("notslack.com")), QStringLiteral("host match respects the dot boundary"));
    QStringList const keys { QStringLiteral("name"), QStringLiteral("host"), QStringLiteral("url"), QStringLiteral("sleep") };
    expect(Rules::suggest(QStringLiteral("sleeep"), keys) == QStringLiteral("sleep"), QStringLiteral("suggests sleep for sleeep"));
    expect(Rules::suggest(QStringLiteral("x"), keys).isEmpty(), QStringLiteral("no suggestion for a far word"));
    expect(RulesManager::formatDuration(15 * 60000) == QStringLiteral("15 min") && RulesManager::formatDuration(2 * 3600000) == QStringLiteral("2 h")
            && RulesManager::formatDuration(24 * 3600000LL) == QStringLiteral("1 day"),
        QStringLiteral("durations read as 15 min / 2 h / 1 day"));
}

void testLimits()
{
    QByteArray big = "[[rule]]\nhost = [";
    for (int i = 0; i < 70; ++i)
        big += "\"h" + QByteArray::number(i) + ".example\", ";
    big += "]\nsleep = \"doze\"\n";
    Rules::FileResult r = Rules::parseFile(big, QStringLiteral("big.toml"));
    expect(r.ok && r.rules.size() == 1 && r.rules.first().host && r.rules.first().host->size() == Rules::kMaxPatternsPerKey,
        QStringLiteral("a key keeps its first 64 patterns"));

    QByteArray many;
    for (int i = 0; i < 1005; ++i)
        many += "[[rule]]\nhost = \"h" + QByteArray::number(i) + ".example\"\nsleep = \"doze\"\n";
    r = Rules::parseFile(many, QStringLiteral("many.toml"));
    expect(r.rules.size() == Rules::kMaxRules && r.problems.size() == 1, QStringLiteral("only the first 1000 rules are read"));

    QByteArray huge(Rules::kMaxFileBytes + 10, '#');
    huge[100] = '\n';
    r = Rules::parseFile(huge, QStringLiteral("huge.toml"));
    expect(r.ok && !r.problems.isEmpty() && r.problems.first().line == 0, QStringLiteral("a file over 256 KiB is cut at a line and warned about"));
}

// A deterministic fuzz over the fixtures: 10,000 mutated files. Every result must be either a
// syntax error (no rules) or rules plus warnings, with line numbers inside the file.
void testFuzz()
{
    QDir const dir(fixtureDir());
    QVector<QByteArray> seeds;
    for (QString const& name : dir.entryList({ QStringLiteral("*.toml") }, QDir::Files, QDir::Name))
        seeds.append(readBytes(dir.filePath(name)));
    seeds.append(RulesManager::starterTemplate().toUtf8());
    QVector<QByteArray> const snippets {
        "[[rule]]\n", "[rule]\n", "[rules]\n", "\"", "'", "[", "]", "=", "#", "\\", "\\u00e9", "\\U0001F600", "\n", "\r\n", "\t",
        "\"\"\"", "'''", "{", "}", ",", ".", "*", "host = ", "sleep = \"unload\"\n", "unload_after = \"1h\"\n", "run = []\n",
        "on = \"tab-opened\"\n", "version = 2\n", "\xef\xbb\xbf", "\xc3", "\xff\xfe", "\x00", "é", "😀", "1e3", "-0", "true",
        "url = \"https://*/*\"\n", "folder = \"\"\n", "name = 'x'\n", "[[ rule ]]\n", "a.b = 1\n", "x = [[1]]\n",
    };
    std::mt19937 rng(48005u);
    auto pick = [&](int n) { return static_cast<int>(std::uniform_int_distribution<int>(0, std::max(0, n - 1))(rng)); };
    int errors = 0;
    int okFiles = 0;
    bool allSane = true;
    QString firstBad;
    for (int i = 0; i < 10000; ++i) {
        QByteArray b = seeds.at(pick(static_cast<int>(seeds.size())));
        int const steps = 1 + pick(4);
        for (int s = 0; s < steps; ++s) {
            int const at = b.isEmpty() ? 0 : pick(static_cast<int>(b.size()) + 1);
            switch (pick(7)) {
            case 0: // insert a snippet
                b.insert(at, snippets.at(pick(static_cast<int>(snippets.size()))));
                break;
            case 1: // delete a range
                if (!b.isEmpty())
                    b.remove(at, 1 + pick(12));
                break;
            case 2: // random byte
                b.insert(at, static_cast<char>(pick(256)));
                break;
            case 3: // flip a byte
                if (!b.isEmpty() && at < b.size())
                    b[at] = static_cast<char>(b.at(at) ^ static_cast<char>(1 << pick(8)));
                break;
            case 4: { // duplicate a line
                QList<QByteArray> lines = b.split('\n');
                if (!lines.isEmpty()) {
                    int const li = pick(static_cast<int>(lines.size()));
                    lines.insert(li, lines.at(li));
                    b = lines.join('\n');
                }
                break;
            }
            case 5: { // swap two lines
                QList<QByteArray> lines = b.split('\n');
                if (lines.size() > 1)
                    lines.swapItemsAt(pick(static_cast<int>(lines.size())), pick(static_cast<int>(lines.size())));
                b = lines.join('\n');
                break;
            }
            default: // truncate
                b.truncate(at);
                break;
            }
        }
        Rules::FileResult const r = Rules::parseFile(b, QStringLiteral("fuzz.toml"));
        int const lineCount = static_cast<int>(b.count('\n')) + 1;
        bool sane = true;
        if (!r.ok) {
            ++errors;
            sane = r.rules.isEmpty() && r.error.line >= 0 && r.error.line <= lineCount && r.error.column >= 0 && !r.error.message.isEmpty();
        } else {
            ++okFiles;
            sane = r.rules.size() <= Rules::kMaxRules;
            for (Rules::Rule const& rule : r.rules)
                sane = sane && rule.line >= 1 && rule.line <= lineCount;
            for (Rules::Problem const& p : r.problems)
                sane = sane && p.line >= 0 && p.line <= lineCount && !p.message.isEmpty();
        }
        // Every result serializes and evaluates without trouble.
        Rules::RuleSet const set = Rules::combine({ r });
        (void)Rules::toJson(set);
        Rules::Target t;
        t.url = QStringLiteral("https://app.slack.com/client");
        t.kind = QStringLiteral("today");
        (void)Rules::evaluate(set.rules, t);
        if (!sane && allSane) {
            allSane = false;
            firstBad = QString::fromLatin1(b.toBase64());
        }
    }
    if (!allSane)
        std::cerr << "  first bad input (base64): " << firstBad.toStdString() << "\n";
    expect(allSane, QStringLiteral("fuzz: 10,000 mutated files, each is rules+warnings or one syntax error (%1 ok, %2 errors)").arg(okFiles).arg(errors));
    expect(errors > 100 && okFiles > 100, QStringLiteral("fuzz: the mutations reach both outcomes"));
}

void testStarterTemplate()
{
    QString const starter = RulesManager::starterTemplate();
    expect(starter.contains(QStringLiteral("version = 1")), QStringLiteral("starter: the template is built in"));
    Rules::FileResult const r = Rules::parseFile(starter.toUtf8(), QStringLiteral("rules.toml"));
    expect(r.ok && r.rules.isEmpty() && r.problems.isEmpty(), QStringLiteral("starter: as created it has no rules and no problems"));
    QString uncommented = starter;
    uncommented.replace(QRegularExpression(QStringLiteral("^# (?=\\[\\[rule\\]\\]|[a-z_]+ = )"), QRegularExpression::MultilineOption), QString());
    Rules::FileResult const all = Rules::parseFile(uncommented.toUtf8(), QStringLiteral("rules.toml"));
    for (Rules::Problem const& p : all.problems)
        std::cerr << "  starter problem line " << p.line << ": " << p.message.toStdString() << "\n";
    expect(all.ok && all.rules.size() == 8 && all.problems.isEmpty(), QStringLiteral("starter: uncommenting every example gives 8 clean rules (got %1)").arg(all.rules.size()));
}

// ---------------------------------------------------------------------------------------------

QByteArray const kSlackRule = "version = 1\n\n[[rule]]\nname = \"Chat\"\nhost = \"slack.com\"\nsleep = \"doze\"\n";

void testHotReloadAndLastGood()
{
    QTemporaryDir tmp;
    QString const dir = tmp.filePath(QStringLiteral("ravel"));
    QDir().mkpath(dir);
    QString const main = QDir(dir).filePath(QStringLiteral("rules.toml"));

    RulesManager rm(true);
    rm.setDesktopOpenSuppressedForTesting(true);
    int changes = 0;
    QStringList toasts;
    QObject::connect(&rm, &RulesManager::rulesChanged, [&]() { ++changes; });
    QObject::connect(&rm, &RulesManager::toastRequested, [&](QString const& m, bool problem) { toasts << (problem ? QStringLiteral("!") : QStringLiteral("ok:")) + m; });
    rm.configure({ true, QString(), dir });
    expect(rm.ruleCount() == 0 && !rm.mainFileExists(), QStringLiteral("reload: no rules.toml, no rules"));
    expect(rm.watchedPaths().contains(QDir(dir).absolutePath()), QStringLiteral("reload: the config folder is watched"));

    // A new file (written the way editors do) is live within 300 ms.
    qint64 worst = 0;
    auto timedSave = [&](std::function<void()> const& save, std::function<bool()> const& done) {
        int const before = changes;
        QElapsedTimer timer;
        timer.start();
        save();
        bool const ok = waitUntil([&]() { return changes > before && done(); }, 2000);
        qint64 const ms = timer.elapsed();
        worst = std::max(worst, ms);
        return ok ? ms : qint64(99999);
    };
    qint64 ms = timedSave([&]() { saveAtomically(main, kSlackRule); }, [&]() { return rm.ruleCount() == 1; });
    expect(ms < 300, QStringLiteral("reload: a new rules.toml is live in %1 ms (< 300)").arg(ms));

    // A change written in place.
    ms = timedSave([&]() { saveInPlace(main, kSlackRule + "\n[[rule]]\nhost = \"reddit.com\"\nsleep = \"unload\"\nunload_after = \"15m\"\n"); },
        [&]() { return rm.ruleCount() == 2; });
    expect(ms < 300, QStringLiteral("reload: an in-place save is live in %1 ms (< 300)").arg(ms));

    // A renamed-over save.
    ms = timedSave([&]() { saveAtomically(main, kSlackRule); }, [&]() { return rm.ruleCount() == 1; });
    expect(ms < 300, QStringLiteral("reload: a renamed-over save is live in %1 ms (< 300)").arg(ms));
    std::cout << "  slowest reload: " << worst << " ms\n";

    // A syntax error keeps the last good rules, with one toast.
    toasts.clear();
    saveAtomically(main, "version = 1\n[[rule]]\nhost \"slack.com\"\n");
    expect(waitUntil([&]() { return !rm.syntaxErrors().isEmpty(); }), QStringLiteral("reload: a syntax error is noticed"));
    expect(rm.ruleCount() == 1 && rm.ruleSet().rules.first().host->first() == QStringLiteral("slack.com"),
        QStringLiteral("reload: a syntax error keeps the last good rules"));
    QString const errText = rm.syntaxErrors().first().toMap().value(QStringLiteral("text")).toString();
    expect(errText.contains(QStringLiteral("line 3")) && errText.contains(QStringLiteral("last good rules")),
        QStringLiteral("reload: the banner names the line and the last good rules (%1)").arg(errText));
    expect(toasts.size() == 1 && toasts.first().startsWith(QStringLiteral("!rules.toml can't be read (line 3)")),
        QStringLiteral("reload: one toast for the problem (%1)").arg(toasts.join(QStringLiteral(" | "))));
    QVariantList const files = rm.files();
    expect(files.size() == 1 && files.first().toMap().value(QStringLiteral("status")).toString() == QStringLiteral("unreadable"),
        QStringLiteral("reload: the file row shows the file can't be read"));

    // Fixing it says so.
    toasts.clear();
    saveAtomically(main, kSlackRule);
    expect(waitUntil([&]() { return rm.syntaxErrors().isEmpty(); }), QStringLiteral("reload: fixing the file clears the error"));
    expect(toasts.size() == 1 && toasts.first() == QStringLiteral("ok:Rules fixed · 1 rule"), QStringLiteral("reload: one \"fixed\" toast (%1)").arg(toasts.join(QStringLiteral(" | "))));

    // A file that is broken from the start has no rules.
    QString const dropDir = QDir(dir).filePath(QStringLiteral("rules.d"));
    QDir().mkpath(dropDir);
    saveAtomically(QDir(dropDir).filePath(QStringLiteral("20-b.toml")), "[[rule]]\nhost = \"b.example\"\nsleep = \"freeze\"\n");
    saveAtomically(QDir(dropDir).filePath(QStringLiteral("10-a.toml")), "[[rule]]\nhost = \"a.example\"\nsleep = \"freeze\"\n");
    saveAtomically(QDir(dropDir).filePath(QStringLiteral("notes.txt")), "not rules");
    expect(waitUntil([&]() { return rm.ruleCount() == 3; }), QStringLiteral("reload: rules.d files are picked up"));
    QStringList order;
    for (Rules::Rule const& r : rm.ruleSet().rules)
        order << r.file;
    expect(order == QStringList({ QStringLiteral("rules.toml"), QStringLiteral("rules.d/10-a.toml"), QStringLiteral("rules.d/20-b.toml") }),
        QStringLiteral("reload: rules.toml first, then rules.d in name order (%1)").arg(order.join(QStringLiteral(", "))));

    saveAtomically(QDir(dropDir).filePath(QStringLiteral("30-bad.toml")), "[[rule]\n");
    expect(waitUntil([&]() { return rm.syntaxErrors().size() == 1; }), QStringLiteral("reload: a broken drop-in is reported"));
    expect(rm.ruleCount() == 3, QStringLiteral("reload: a drop-in broken from the start adds no rules"));
    QFile::remove(QDir(dropDir).filePath(QStringLiteral("30-bad.toml")));
    expect(waitUntil([&]() { return rm.syntaxErrors().isEmpty(); }), QStringLiteral("reload: removing the broken drop-in clears its error"));

    // Deleting rules.toml drops its rules (there's no last good copy of a deleted file).
    QFile::remove(main);
    expect(waitUntil([&]() { return rm.ruleCount() == 2; }), QStringLiteral("reload: deleting rules.toml drops its rules"));

    // Unrelated files in the folder don't reload anything.
    pump(400);
    int const reloads = rm.reloadCount();
    saveAtomically(QDir(dir).filePath(QStringLiteral("config.toml")), "[general]\n");
    saveInPlace(QDir(dir).filePath(QStringLiteral("theme.toml")), "x = 1\n");
    pump(500);
    expect(rm.reloadCount() == reloads, QStringLiteral("reload: saving config.toml doesn't reload the rules"));
}

void testEnabledSwitchAndEditor()
{
    QTemporaryDir tmp;
    QString const dir = tmp.filePath(QStringLiteral("ravel"));
    QDir().mkpath(QDir(dir).filePath(QStringLiteral("rules.d")));
    saveInPlace(QDir(dir).filePath(QStringLiteral("rules.toml")), kSlackRule);
    saveInPlace(QDir(dir).filePath(QStringLiteral("rules.d/10-a.toml")), "[[rule]]\nhost = \"a.example\"\nsleep = \"freeze\"\n");

    RavelConfig cfg(false);
    cfg.loadFromTomlStrings(QStringLiteral("[rules]\nenabled = false\neditor = [\"code\", \"--goto\", \"{file}:{line}\"]\n"));
    expect(!cfg.rulesEnabled() && cfg.rulesEditor().size() == 3, QStringLiteral("config: [rules] enabled and editor are read"));

    RulesManager rm(true);
    rm.setDesktopOpenSuppressedForTesting(true);
    rm.configure({ true, QString(), dir });
    rm.bind(nullptr, &cfg);
    expect(!rm.enabled() && rm.ruleCount() == 0 && rm.files().isEmpty(), QStringLiteral("enabled = false ignores every rules file"));
    expect(rm.testUrl(QStringLiteral("https://app.slack.com/")).first().toMap().value(QStringLiteral("matched")).toBool() == false,
        QStringLiteral("enabled = false: testing a link finds no rule"));

    cfg.loadFromTomlStrings(QStringLiteral("[rules]\nenabled = true\neditor = [\"code\", \"--goto\", \"{file}:{line}\"]\n"));
    if (rm.ruleCount() == 0)
        waitUntil([&]() { return rm.ruleCount() == 2; });
    expect(rm.enabled() && rm.ruleCount() == 2, QStringLiteral("turning rules back on reads the files again"));

    QString const main = QDir(dir).filePath(QStringLiteral("rules.toml"));
    expect(rm.openInEditor(main, 3), QStringLiteral("editor: opening the file succeeds"));
    expect(rm.lastOpenArgv() == QStringList({ QStringLiteral("code"), QStringLiteral("--goto"), main + QStringLiteral(":3") }),
        QStringLiteral("editor: {file} and {line} are filled in (%1)").arg(rm.lastOpenArgv().join(QLatin1Char(' '))));
    expect(!rm.openInEditor(QDir(dir).filePath(QStringLiteral("missing.toml")), 1), QStringLiteral("editor: a missing file isn't opened"));

    QVariantList const rows = rm.testUrl(QStringLiteral("app.slack.com/client"));
    QVariantMap const sleepRow = rows.first().toMap();
    expect(sleepRow.value(QStringLiteral("key")).toString() == QStringLiteral("sleep") && sleepRow.value(QStringLiteral("matched")).toBool()
            && sleepRow.value(QStringLiteral("value")).toString() == QStringLiteral("Doze") && sleepRow.value(QStringLiteral("line")).toInt() == 3
            && sleepRow.value(QStringLiteral("detail")).toString() == QStringLiteral("rule “Chat” · rules.toml:3"),
        QStringLiteral("test a link: names the winning rule and its line (%1)").arg(sleepRow.value(QStringLiteral("detail")).toString()));
    expect(rows.size() == 5 && rows.at(1).toMap().value(QStringLiteral("detail")).toString() == QStringLiteral("no rule matches"),
        QStringLiteral("test a link: one row per action, unmatched ones say so"));
}

void testStarterFileCreation()
{
    QTemporaryDir tmp;
    QString const dir = tmp.filePath(QStringLiteral("fresh/ravel"));
    RulesManager rm(true);
    rm.setDesktopOpenSuppressedForTesting(true);
    rm.configure({ true, QString(), dir });
    expect(rm.createStarterFile(), QStringLiteral("starter: Create rules.toml works in a missing folder"));
    QString const main = QDir(dir).filePath(QStringLiteral("rules.toml"));
    expect(readBytes(main) == RulesManager::starterTemplate().toUtf8(), QStringLiteral("starter: the file holds the template"));
    expect((QFileInfo(dir).permissions() & (QFileDevice::ReadOther | QFileDevice::WriteOther)) == 0, QStringLiteral("starter: a new config folder is private"));
    expect(rm.mainFileExists() && rm.ruleCount() == 0 && rm.problemCount() == 0 && rm.desktopOpenRequests() == 1,
        QStringLiteral("starter: loaded with no rules and opened in the editor"));
    saveInPlace(main, kSlackRule);
    rm.createStarterFile();
    expect(readBytes(main) == kSlackRule, QStringLiteral("starter: never overwrites an existing rules.toml"));

    RulesManager noProfile(true);
    noProfile.configure({ false, QString(), tmp.filePath(QStringLiteral("other")) });
    expect(!noProfile.createStarterFile() && !QFileInfo::exists(tmp.filePath(QStringLiteral("other"))),
        QStringLiteral("starter: a run without a profile writes nothing"));
}

void testExplicitFileAndNoProfile()
{
    QTemporaryDir tmp;
    QString const dir = tmp.filePath(QStringLiteral("ravel"));
    QDir().mkpath(dir);
    saveInPlace(QDir(dir).filePath(QStringLiteral("rules.toml")), kSlackRule);
    QString const other = tmp.filePath(QStringLiteral("mine.toml"));
    saveInPlace(other, "[[rule]]\nhost = \"x.example\"\nsleep = \"freeze\"\n[[rule]]\nhost = \"y.example\"\nsleep = \"freeze\"\n");

    RulesManager noProfile(true);
    noProfile.configure({ false, QString(), dir });
    expect(noProfile.ruleCount() == 0 && !noProfile.readsUserFiles() && noProfile.watchedPaths().isEmpty(),
        QStringLiteral("no profile: no user rules are read or watched"));

    RulesManager explicitFile(true);
    explicitFile.configure({ false, other, dir });
    expect(explicitFile.ruleCount() == 2 && explicitFile.ruleSet().rules.first().file == QStringLiteral("mine.toml"),
        QStringLiteral("--rules reads only the named file"));
}

void testTabLevels()
{
    QTemporaryDir tmp;
    QString const dir = tmp.filePath(QStringLiteral("ravel"));
    QDir().mkpath(dir);
    saveInPlace(QDir(dir).filePath(QStringLiteral("rules.toml")),
        "version = 1\n"
        "[[rule]]\nname = \"Chat\"\nhost = \"slack.com\"\nsleep = \"doze\"\n"
        "[[rule]]\nname = \"Shopping\"\nfolder = \"Shopping\"\nsleep = \"unload\"\nunload_after = \"15m\"\n"
        "[[rule]]\nname = \"Pinned\"\nkind = \"pinned\"\nsleep = \"freeze\"\n"
        "[[rule]]\nname = \"Later only\"\nhost = \"*\"\nopen_in_space = \"Work\"\n");
    RavelConfig cfg(false);
    cfg.loadFromTomlStrings(QString());
    TabManager tabs;
    tabs.setConfigForTesting(&cfg);
    RulesManager rm(true);
    rm.configure({ true, QString(), dir });
    rm.bind(&tabs, &cfg);

    int const slack = tabs.createTab(QStringLiteral("https://app.slack.com/client/T1"), false);
    int const plain = tabs.createTab(QStringLiteral("https://example.org/"), false);
    QString const shopping = tabs.createGroup(QStringLiteral("Shopping"), false);
    int const shoe = tabs.createTabInGroup(shopping, QStringLiteral("https://shoes.example/"), false);
    QString const other = tabs.createGroup(QStringLiteral("Reading"), false);
    int const article = tabs.createTabInGroup(other, QStringLiteral("https://news.example/"), false);

    SleepSetting const s1 = rm.sleepRuleForTab(slack);
    expect(s1.isSet() && s1.level == SleepLevel::Doze, QStringLiteral("tabs: a host rule gives Slack Doze"));
    expect(!rm.sleepRuleForTab(plain).isSet(), QStringLiteral("tabs: no sleep rule for a plain Today tab (the Later rule is ignored)"));
    SleepSetting const s2 = rm.sleepRuleForTab(shoe);
    expect(s2.level == SleepLevel::Unload && s2.unloadAfterMs == 15 * 60000, QStringLiteral("tabs: a folder rule unloads after 15 min"));
    SleepSetting const s3 = rm.sleepRuleForTab(article);
    expect(s3.level == SleepLevel::Freeze, QStringLiteral("tabs: a tab in a folder counts as pinned"));
    int const cached = rm.cacheSize();
    rm.sleepRuleForTab(slack);
    expect(cached >= 3 && rm.cacheSize() == cached, QStringLiteral("tabs: results are cached"));
    QVariantMap const info = rm.sleepRuleInfoForTab(slack);
    expect(info.value(QStringLiteral("label")).toString() == QStringLiteral("Chat") && info.value(QStringLiteral("line")).toInt() == 2,
        QStringLiteral("tabs: the deciding rule's name and line are known"));
    expect(rm.sleepRuleLabelForTab(slack) == QStringLiteral("rule \"Chat\" (rules.toml:2)") && rm.sleepRuleLabelForTab(plain).isEmpty(),
        QStringLiteral("tabs: the deciding rule in words (%1)").arg(rm.sleepRuleLabelForTab(slack)));

    rm.refreshTabCounts();
    QVariantList const rows = rm.ruleRows();
    expect(rows.size() == 4 && rows.at(0).toMap().value(QStringLiteral("tabs")).toInt() == 1 && rows.at(2).toMap().value(QStringLiteral("tabs")).toInt() == 1,
        QStringLiteral("tabs: rule rows count the tabs they decide"));
    QVariantMap const later = rows.at(3).toMap();
    expect(later.value(QStringLiteral("later")).toBool() && later.value(QStringLiteral("onlyLater")).toBool()
            && later.value(QStringLiteral("action")).toString() == QStringLiteral("Open in Space: Work"),
        QStringLiteral("tabs: a Later-only rule is shown as Later"));
    rm.reloadNow();
    expect(rm.cacheSize() == 0, QStringLiteral("tabs: a reload clears the cache"));
}

// A rule without a name is named by its number in its file and where it is.
void testUnnamedRuleLabel()
{
    QTemporaryDir tmp;
    QString const dir = tmp.filePath(QStringLiteral("ravel"));
    QDir().mkpath(dir + QStringLiteral("/rules.d"));
    saveInPlace(QDir(dir).filePath(QStringLiteral("rules.d/20-pack.toml")),
        "# A drop-in pack\n"
        "[[rule]]\nname = \"Docs\"\nhost = \"docs.example\"\nopen_in_space = \"Work\"\n"
        "\n[[rule]]\nhost = \"news.example\"\nsleep = \"freeze\"\n");
    RavelConfig cfg(false);
    cfg.loadFromTomlStrings(QString());
    TabManager tabs;
    tabs.setConfigForTesting(&cfg);
    RulesManager rm(true);
    rm.configure({ true, QString(), dir });
    rm.bind(&tabs, &cfg);
    int const news = tabs.createTab(QStringLiteral("https://news.example/today"), false);
    QString const label = rm.sleepRuleLabelForTab(news);
    expect(label == QStringLiteral("rule 2 (rules.d/20-pack.toml:7)"),
        QStringLiteral("tabs: an unnamed rule reads as its number, file and line (%1)").arg(label));
    int const cachedAfterLabel = rm.cacheSize();
    expect(cachedAfterLabel >= 1 && rm.sleepRuleForTab(news).level == SleepLevel::Freeze && rm.cacheSize() == cachedAfterLabel,
        QStringLiteral("tabs: the label and the level share one cached lookup (%1 entries)").arg(rm.cacheSize()));
}

void testRunApprovals()
{
    QTemporaryDir tmp;
    QByteArray const text = "[[rule]]\nname = \"Paper\"\nhost = \"*\"\ndownload = [\"pdf\"]\non = \"download-finished\"\nrun = [\"notify-send\", \"Saved\", \"{file}\"]\n";
    Rules::FileResult const r = Rules::parseFile(text, QStringLiteral("rules.toml"));
    expect(r.ok && r.rules.size() == 1 && r.rules.first().hasRun(), QStringLiteral("run: a run rule parses"));
    Rules::Rule const& rule = r.rules.first();
    Rules::RewriteChain chain("https://example.org/");
    expect(!chain.accept("https://example.org:0443/#alias") && !chain.accept("https://user@other.org/") &&
            chain.accept("https://example.org/1") && chain.accept("https://example.org/2") &&
            !chain.accept("https://example.org/1") && chain.accept("https://example.org/3") && !chain.accept("https://example.org/4"),
        QStringLiteral("rewrites reject credentials and cycles and stop after three hops"));
    auto const path = tmp.filePath("-report");
    saveInPlace(path, "document");
    expect(Rules::canonicalRunFile("-report").isEmpty() && Rules::canonicalRunFile(path) == QFileInfo(path).canonicalFilePath(),
        QStringLiteral("run file placeholder requires an existing absolute path"));
    QString const id = Rules::RuleApprovals::commandId(rule);
    expect(id.size() == 64 && id != Rules::RuleApprovals::commandId(rule.run, rule.on, rule.file), QStringLiteral("run: the approval id binds the complete match scope"));
    expect(id != Rules::RuleApprovals::commandId({ QStringLiteral("notify-send"), QStringLiteral("Saved!"), QStringLiteral("{file}") }, rule.on, rule.file)
            && id != Rules::RuleApprovals::commandId(rule.run, QStringLiteral("tab-opened"), rule.file),
        QStringLiteral("run: changing the command or its event needs a new approval"));
    expect(id != Rules::RuleApprovals::commandId(rule.run, rule.on, QStringLiteral("rules.d/20-pack.toml")),
        QStringLiteral("run: the same command in another file needs its own approval"));
    expect(Rules::RuleApprovals::commandId({ QStringLiteral("a b") }, QStringLiteral("e"), QStringLiteral("f")) != Rules::RuleApprovals::commandId({ QStringLiteral("a"), QStringLiteral("b") }, QStringLiteral("e"), QStringLiteral("f")),
        QStringLiteral("run: argument boundaries are part of the id"));

    using Rules::RunGate;
    Rules::RunGateInput in;
    expect(Rules::RuleApprovals::gate(in) == RunGate::AutomationOff, QStringLiteral("run: the automation kill switch comes first"));
    in.automationEnabled = true;
    expect(Rules::RuleApprovals::gate(in) == RunGate::AllowRunOff, QStringLiteral("run: then [rules] allow_run"));
    in.allowRun = true;
    in.fileSafe = false;
    expect(Rules::RuleApprovals::gate(in) == RunGate::UnsafeFile, QStringLiteral("run: then a file others can change"));
    in.fileSafe = true;
    in.spaceTrustOff = true;
    expect(Rules::RuleApprovals::gate(in) == RunGate::SpaceTrustOff, QStringLiteral("run: then the Space's trust"));
    in.spaceTrustOff = false;
    expect(Rules::RuleApprovals::gate(in) == RunGate::NeedsApproval, QStringLiteral("run: then a one-time approval"));
    in.approved = true;
    expect(Rules::RuleApprovals::gate(in) == RunGate::Ready, QStringLiteral("run: ready only when everything holds"));
    expect(Rules::RuleApprovals::promptText(rule).contains(QStringLiteral("notify-send")), QStringLiteral("run: the prompt names the program"));

    QString const store = tmp.filePath(QStringLiteral("state/ravel/rule-approvals.json"));
    Rules::RuleApprovals a(store);
    expect(!a.isApproved(id), QStringLiteral("run: nothing is approved at first"));
    a.approve(rule);
    expect(a.save(), QStringLiteral("run: approvals save"));
    struct stat st {};
    expect(::stat(QFile::encodeName(store).constData(), &st) == 0 && (st.st_mode & 0777) == 0600, QStringLiteral("run: the approval file is private (0600)"));
    Rules::RuleApprovals b(store);
    expect(b.load() && b.isApproved(id) && b.approvals().first().program == QStringLiteral("notify-send"), QStringLiteral("run: approvals load back"));
    b.revoke(id);
    expect(!b.isApproved(id), QStringLiteral("run: an approval can be revoked"));

    QString const safe = tmp.filePath(QStringLiteral("safe.toml"));
    saveInPlace(safe, text);
    ::chmod(QFile::encodeName(safe).constData(), 0600);
    expect(Rules::RuleApprovals::fileIsSafeForRun(safe), QStringLiteral("run: a private rules file may hold run rules"));
    ::chmod(QFile::encodeName(safe).constData(), 0666);
    expect(!Rules::RuleApprovals::fileIsSafeForRun(safe), QStringLiteral("run: a world-writable rules file may not"));
    ::chmod(QFile::encodeName(safe).constData(), 0600);
    ::chmod(QFile::encodeName(tmp.path()).constData(), 0777);
    expect(!Rules::RuleApprovals::fileIsSafeForRun(safe), QStringLiteral("run: nor may a private file in a folder others can write to"));
    ::chmod(QFile::encodeName(tmp.path()).constData(), 01777);
    expect(Rules::RuleApprovals::fileIsSafeForRun(safe), QStringLiteral("run: a sticky folder (like /nix/store) is fine"));
    ::chmod(QFile::encodeName(tmp.path()).constData(), 0700);

    // RAV-58: the umask decides the mode of a new rules file. 022 (NixOS, Arch): 0644, fine.
    // 002 (Debian, Ubuntu, Fedora): 0664 in the user's private group, which only the user is in,
    // so also fine; a group-writable file in a group others share is not.
    mode_t const oldMask = ::umask(022);
    QString const masked = tmp.filePath(QStringLiteral("umask-022.toml"));
    saveInPlace(masked, text);
    expect(Rules::RuleApprovals::fileIsSafeForRun(masked), QStringLiteral("run: a rules file made with umask 022 may hold run rules"));
    ::umask(002);
    QString const groupMasked = tmp.filePath(QStringLiteral("umask-002.toml"));
    saveInPlace(groupMasked, text);
    ::umask(oldMask);
    struct stat gst {};
    ::stat(QFile::encodeName(groupMasked).constData(), &gst);
    expect((gst.st_mode & 0777) == 0664, QStringLiteral("run: umask 002 makes a group-writable file (%1)").arg(gst.st_mode & 0777, 0, 8));
    bool const ownGroupIsPrivate = Rules::RuleApprovals::groupIsUsersPrivateGroup(gst.st_gid);
    expect(Rules::RuleApprovals::fileIsSafeForRun(groupMasked) == ownGroupIsPrivate,
        QStringLiteral("run: a umask 002 file is safe exactly when its group (%1) is the user's private group (%2)")
            .arg(gst.st_gid)
            .arg(ownGroupIsPrivate ? QStringLiteral("it is") : QStringLiteral("it isn't")));
    ::chmod(QFile::encodeName(tmp.path()).constData(), 0770);
    expect(Rules::RuleApprovals::fileIsSafeForRun(masked) == ownGroupIsPrivate,
        QStringLiteral("run: so is a file in a group-writable folder of that group"));
    ::chmod(QFile::encodeName(tmp.path()).constData(), 0700);
    ::chmod(QFile::encodeName(groupMasked).constData(), 0666);
    expect(!Rules::RuleApprovals::fileIsSafeForRun(groupMasked), QStringLiteral("run: world-writable stays unsafe, whatever the group"));

    using Group = Rules::RuleApprovals::GroupInfo;
    auto isPrivate = [](unsigned primary, unsigned gid, Group const& g) { return Rules::RuleApprovals::groupIsPrivate("erik", primary, gid, g); };
    expect(isPrivate(1000, 1000, Group { true, "erik", {} }), QStringLiteral("run: the user's private group (no members) counts as the user"));
    expect(isPrivate(1000, 1000, Group { true, "erik", { "erik" } }), QStringLiteral("run: so does a private group listing only the user"));
    expect(!isPrivate(1000, 1000, Group { true, "erik", { "erik", "mallory" } }), QStringLiteral("run: a group with another member is shared"));
    expect(!isPrivate(100, 100, Group { true, "users", {} }), QStringLiteral("run: a shared primary group (NixOS's `users`) is not private"));
    expect(!isPrivate(1000, 1001, Group { true, "erik", {} }), QStringLiteral("run: a group that is not the user's primary group is not private"));
    expect(!isPrivate(1000, 1000, Group { false, {}, {} }), QStringLiteral("run: an unknown group is not private"));
    expect(!Rules::RuleApprovals::groupIsPrivate({}, 1000, 1000, Group { true, {}, {} }), QStringLiteral("run: an unknown user has no private group"));
}

}

// A pathological 256 KiB drop-in (one rule, ~25,000 unknown keys) is parsed on a worker thread:
// the window never waits for it, and the page gets at most 200 problems plus one "more" line.
void testBigFileParsesOffTheGuiThread()
{
    QTemporaryDir tmp;
    QString const dir = tmp.filePath(QStringLiteral("ravel"));
    QDir().mkpath(dir + QStringLiteral("/rules.d"));
    QByteArray text = "[[rule]]\nhost = \"big.example\"\nsleep = \"doze\"\n";
    for (int i = 0; text.size() < Rules::kMaxFileBytes - 16; ++i)
        text += "k" + QByteArray::number(i) + " = 1\n";
    saveInPlace(QDir(dir).filePath(QStringLiteral("rules.d/50-big.toml")), text);

    QElapsedTimer parseTimer;
    parseTimer.start();
    Rules::FileResult const direct = Rules::parseFile(text, QStringLiteral("rules.d/50-big.toml"));
    qint64 const parseMs = parseTimer.elapsed();
    expect(direct.ok && direct.problems.size() == Rules::kMaxProblemsPerFile + 1
            && direct.problems.last().message.startsWith(QStringLiteral("...and ")),
        QStringLiteral("big file: 200 problems, then one \"...and N more\" line (%1)").arg(direct.problems.size()));

    RulesManager rm(true);
    QElapsedTimer kickoffTimer;
    kickoffTimer.start();
    rm.configure({ true, QString(), dir });
    qint64 const kickoffMs = kickoffTimer.elapsed();
    expect(rm.parsePending(), QStringLiteral("big file: parsed on a worker thread"));
    expect(waitUntil([&]() { return !rm.parsePending(); }, 10000), QStringLiteral("big file: the parse finishes"));
    expect(rm.ruleCount() == 1 && rm.problemCount() == Rules::kMaxProblemsPerFile + 1,
        QStringLiteral("big file: 1 rule, capped problems (%1)").arg(rm.problemCount()));
    std::cout << "  big file: parse " << parseMs << " ms on the worker; GUI thread " << kickoffMs << " ms to start, "
              << rm.lastApplyMs() << " ms to apply\n";
    expect(kickoffMs < 25 && rm.lastApplyMs() < 25,
        QStringLiteral("big file: the GUI thread is busy only a few ms (%1 + %2 ms)").arg(kickoffMs).arg(rm.lastApplyMs()));
}

void testEditorPathConfinement()
{
    QTemporaryDir tmp;
    QDir profile(tmp.filePath(QStringLiteral("ravel")));
    if (!tmp.isValid() || !profile.mkpath(QStringLiteral("rules.d/nested"))) {
        expect(false, QStringLiteral("editor fixture directory"));
        return;
    }
    QString const outside = tmp.filePath(QStringLiteral("rules.toml"));
    QString const allowed = profile.filePath(QStringLiteral("rules.d/work.toml"));
    QString const unrelated = profile.filePath(QStringLiteral("config.toml"));
    QString const nested = profile.filePath(QStringLiteral("rules.d/nested/work.toml"));
    QString const otherType = profile.filePath(QStringLiteral("rules.d/work.txt"));
    for (auto const& path : { outside, allowed, unrelated, nested, otherType }) {
        saveInPlace(path, "# test\n");
        expect(QFileInfo(path).isFile(), QStringLiteral("created editor fixture %1").arg(path));
    }

    RulesManager rm(true);
    rm.setDesktopOpenSuppressedForTesting(true);
    rm.configure({ false, QString(), profile.path() });
    expect(rm.openInEditor(allowed), QStringLiteral("editor opens a direct rules drop-in"));
    for (auto const& path : { outside, unrelated, nested, otherType })
        expect(!rm.openInEditor(path), QStringLiteral("editor refuses %1").arg(path));
    QString const main = profile.filePath(QStringLiteral("rules.toml"));
    QString const link = profile.filePath(QStringLiteral("rules.d/link.toml"));
    expect(QFile::link(outside, main) && !rm.openInEditor(main), QStringLiteral("editor refuses a linked main file"));
    expect(QFile::link(allowed, link) && !rm.openInEditor(link), QStringLiteral("editor refuses a link even within rules.d"));
    QString const drops = profile.filePath(QStringLiteral("rules.d"));
    expect(profile.rename(QStringLiteral("rules.d"), QStringLiteral("old"))
            && QFile::link(tmp.path(), drops) && !rm.openInEditor(profile.filePath(QStringLiteral("rules.d/rules.toml"))),
        QStringLiteral("editor refuses a linked rules.d directory"));
    expect(rm.desktopOpenRequests() == 1, QStringLiteral("only the allowed file reached the desktop"));
}

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QTemporaryDir stateHome;
    qputenv("XDG_STATE_HOME", QFile::encodeName(stateHome.path()));
    qputenv("XDG_CONFIG_HOME", QFile::encodeName(stateHome.filePath(QStringLiteral("config"))));
    qputenv("RAVEL_NO_SESSION", "1");
    QGuiApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("ravel-rules-tests"));

    testFixturesMatchRust();
    testEvaluationCasesMatchRust();
    testHelpers();
    testLimits();
    testFuzz();
    testStarterTemplate();
    testHotReloadAndLastGood();
    testEnabledSwitchAndEditor();
    testStarterFileCreation();
    testExplicitFileAndNoProfile();
    testTabLevels();
    testUnnamedRuleLabel();
    testRunApprovals();
    testBigFileParsesOffTheGuiThread();
    testEditorPathConfinement();

    if (g_failures > 0) {
        std::cerr << g_failures << " rules test(s) failed, " << g_passes << " passed\n";
        return 1;
    }
    std::cout << "All ravel-rules-tests passed (" << g_passes << " checks)!\n";
    return 0;
}

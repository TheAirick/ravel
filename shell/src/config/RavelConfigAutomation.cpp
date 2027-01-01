#include "config/LocalTrustStore.h"
#include "config/PublicWebUrl.h"
#include "config/RavelConfig.h"

#include "config/PrivateFolders.h"
#include "config/SafeFileRead.h"
#include "config/TomlLite.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrl>

#include <sys/stat.h>

namespace Ravel {

// What agents may do: the Automation page, upload folders, and each Space's trust, sites and logins.

bool RavelConfig::isValidAutomationTrust(QString const& trust)
{
    return trust == QStringLiteral("off")
        || trust == QStringLiteral("read-only")
        || trust == QStringLiteral("full-control");
}

bool RavelConfig::isValidLoginsMode(QString const& mode)
{
    return mode == QStringLiteral("shared")
        || mode == QStringLiteral("sandboxed")
        || mode == QStringLiteral("own");
}

bool RavelConfig::isAutomationSpaceKey(QString const& spaceKey)
{
    return spaceKey.trimmed().compare(QStringLiteral("automation"), Qt::CaseInsensitive) == 0;
}

bool RavelConfig::isValidWebMode(QString const& mode)
{
    return mode == QStringLiteral("allowed-only")
        || mode == QStringLiteral("public");
}

QString RavelConfig::normalizeSpaceAutomationKey(QString const& raw, bool* ok)
{
    auto fail = [&]() -> QString {
        if (ok)
            *ok = false;
        return {};
    };
    QString const trimmed = raw.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 64)
        return fail();
    QString const lowered = trimmed.toLower();
    for (QChar const ch : lowered) {
        ushort const u = ch.unicode();
        bool const valid = (u >= 'a' && u <= 'z')
            || (u >= '0' && u <= '9')
            || u == '-'
            || u == '_';
        if (!valid)
            return fail();
    }
    if (ok)
        *ok = true;
    return lowered;
}

QString RavelConfig::slugifySpaceName(QString const& raw)
{
    QString out;
    bool prevDash = false;
    for (QChar const ch : raw.trimmed()) {
        QChar const lower = ch.toLower();
        ushort const u = lower.unicode();
        if ((u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') || u == '_') {
            out.append(lower);
            prevDash = false;
        } else if ((u == '-' || (u == ' ' || (u >= 9 && u <= 13))) && !out.isEmpty() && !prevDash) {
            out.append(QLatin1Char('-'));
            prevDash = true;
        }
        if (out.size() >= 64)
            break;
    }
    while (out.endsWith(QLatin1Char('-')))
        out.chop(1);
    return out;
}

void RavelConfig::setAutomationEnabled(bool enabled)
{
    if (m_state.automationEnabled == enabled)
        return;
    // RAV-57 M1: while config.toml is broken automation stays off (fail closed); it can't be
    // switched on from Settings until the file reads again.
    if (enabled && !m_lastConfigFileValid)
        return;
    commitSetting(
        QStringLiteral("automation"),
        QStringLiteral("enabled"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.automationEnabled = enabled; });
}

void RavelConfig::setAutomationSpaceEnabled(bool enabled)
{
    if (m_state.automationSpaceEnabled == enabled)
        return;
    commitSetting(
        QStringLiteral("automation"),
        QStringLiteral("automation_space_enabled"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [enabled](ConfigState& s) { s.automationSpaceEnabled = enabled; });
}

void RavelConfig::setAutomationDefaultTrust(QString const& trust)
{
    if (!isValidAutomationTrust(trust))
        return;
    if (m_state.automationDefaultTrust == trust)
        return;
    commitSetting(
        QStringLiteral("automation"),
        QStringLiteral("default_trust"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(trust)),
        [trust](ConfigState& s) { s.automationDefaultTrust = trust; });
}

QStringList RavelConfig::defaultAutomationUploadFolders()
{
    return {
        QStringLiteral("~/Pictures"),
    };
}

QString RavelConfig::normalizeAutomationUploadFolderPattern(QString const& raw, bool* ok)
{
    if (ok)
        *ok = false;
    QString const trimmed = raw.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 1024)
        return {};
    for (QChar const ch : trimmed) {
        ushort const u = ch.unicode();
        if (u < 0x20 || u == 0x7f || u == '\\')
            return {};
    }

    bool homePrefix = false;
    QString rest;
    if (trimmed.startsWith(QStringLiteral("~/"))) {
        homePrefix = true;
        rest = trimmed.mid(2);
    } else if (trimmed.startsWith(QLatin1Char('/'))) {
        homePrefix = false;
        rest = trimmed.mid(1);
    } else {
        return {};
    }

    QStringList const rawSegments = rest.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (rawSegments.isEmpty())
        return {};

    for (QString const& seg : rawSegments) {
        if (seg == QStringLiteral(".") || seg == QStringLiteral("..") || seg.startsWith(QLatin1Char('.')))
            return {};
    }

    if (!homePrefix) {
        static QSet<QString> const kSystemRoots = {
            QStringLiteral("etc"),
            QStringLiteral("proc"),
            QStringLiteral("sys"),
            QStringLiteral("dev"),
            QStringLiteral("boot"),
            QStringLiteral("root"),
            QStringLiteral("usr"),
            QStringLiteral("bin"),
            QStringLiteral("sbin"),
            QStringLiteral("lib"),
            QStringLiteral("lib64"),
            QStringLiteral("var"),
            QStringLiteral("run"),
            QStringLiteral("snap"),
            QStringLiteral("nix"),
        };
        if (kSystemRoots.contains(rawSegments.first()))
            return {};
    }

    if (ok)
        *ok = true;
    QString const joined = rawSegments.join(QLatin1Char('/'));
    return homePrefix ? (QStringLiteral("~/") + joined) : (QStringLiteral("/") + joined);
}

QString RavelConfig::normalizeAutomationUploadFolder(QString const& raw) const
{
    bool ok = false;
    QString const norm = normalizeAutomationUploadFolderPattern(raw, &ok);
    return ok ? norm : QString();
}

bool RavelConfig::addAutomationUploadFolder(QString const& folder)
{
    bool ok = false;
    QString const norm = normalizeAutomationUploadFolderPattern(folder, &ok);
    if (!ok || norm.isEmpty())
        return false;
    if (m_state.automationUploadFolders.contains(norm))
        return false;
    QStringList next = m_state.automationUploadFolders;
    next.append(norm);
    setAutomationUploadFolders(next);
    return true;
}

bool RavelConfig::removeAutomationUploadFolder(QString const& folder)
{
    QString const trimmed = folder.trimmed();
    QStringList next = m_state.automationUploadFolders;
    qsizetype const removed = next.removeAll(trimmed);
    if (removed == 0) {
        bool ok = false;
        QString const norm = normalizeAutomationUploadFolderPattern(trimmed, &ok);
        if (ok && !norm.isEmpty())
            next.removeAll(norm);
    }
    if (next == m_state.automationUploadFolders)
        return false;
    setAutomationUploadFolders(next);
    return true;
}

void RavelConfig::setAutomationUploadFolders(QStringList const& folders)
{
    QStringList normalized;
    normalized.reserve(folders.size());
    for (QString const& raw : folders) {
        bool ok = false;
        QString const norm = normalizeAutomationUploadFolderPattern(raw, &ok);
        if (!ok || norm.isEmpty())
            continue;
        if (!normalized.contains(norm))
            normalized.append(norm);
    }
    if (normalized == m_state.automationUploadFolders)
        return;
    commitSetting(
        QStringLiteral("automation"),
        QStringLiteral("upload_folders"),
        ConfigTomlValue::fromStringArray(normalized),
        [normalized](ConfigState& s) { s.automationUploadFolders = normalized; });
}

std::optional<RavelConfig::SpaceAutomationPolicy> RavelConfig::rawSpaceAutomationPolicy(
    QString const& spaceKey,
    QString const&) const
{
    // Strict lookup by Space ID only (RAV-37 S6/S7): renaming a Space to another name
    // must NEVER inherit another Space's automation policy. Legacy hand-written name-keyed
    // [automation.spaces.<name>] entries are migrated cleanly to Space IDs by TabManager.
    bool ok = false;
    QString const exact = normalizeSpaceAutomationKey(spaceKey, &ok);
    if (ok && m_state.automationSpaces.contains(exact))
        return m_state.automationSpaces.value(exact);

    return std::nullopt;
}

QString RavelConfig::spaceAutomationTrust(QString const& spaceKey, QString const&) const
{
    auto const policy = rawSpaceAutomationPolicy(spaceKey);
    if (policy.has_value() && policy->trust.has_value())
        return *policy->trust;
    if (!isAutomationSpaceKey(spaceKey) && spaceLoginsMode(spaceKey) == QStringLiteral("sandboxed"))
        return QStringLiteral("off");
    return m_state.automationDefaultTrust;
}

bool RavelConfig::spaceAutomationAllowAuth(QString const& spaceKey, QString const&) const
{
    auto const policy = rawSpaceAutomationPolicy(spaceKey);
    return policy.has_value() ? policy->allowAgentAuth : false;
}

QString RavelConfig::spaceLoginsMode(QString const& spaceKey, QString const&) const
{
    // Which logins the Space's pages use: the person's ("shared") or a set apart from them ("sandboxed").
    // RAV-130: "own" is a set apart too, one that is also kept (see spaceKeepsLogins()).
    auto const policy = rawSpaceAutomationPolicy(spaceKey);
    QString const configured = policy.has_value() ? policy->logins.value_or(QStringLiteral("shared")) : QStringLiteral("shared");
    if (configured != QStringLiteral("shared"))
        return QStringLiteral("sandboxed");
    // The Automation Space only ever uses the person's logins when they chose to share them.
    if (isAutomationSpaceKey(spaceKey) && !(policy.has_value() && policy->allowAgentAuth))
        return QStringLiteral("sandboxed");
    return QStringLiteral("shared");
}

bool RavelConfig::spaceKeepsLogins(QString const& spaceKey, QString const&) const
{
    if (!isAutomationSpaceKey(spaceKey) || spaceLoginsMode(spaceKey) != QStringLiteral("sandboxed"))
        return false;
    auto const policy = rawSpaceAutomationPolicy(spaceKey);
    return !policy.has_value() || policy->logins.value_or(QString()) != QStringLiteral("sandboxed");
}

QString RavelConfig::spaceEffectiveLoginsMode(QString const& spaceKey, QString const&) const
{
    if (spaceKeepsLogins(spaceKey))
        return QStringLiteral("own");
    if (spaceLoginsMode(spaceKey) == QStringLiteral("sandboxed"))
        return QStringLiteral("sandboxed");
    return spaceAutomationAllowAuth(spaceKey)
        ? QStringLiteral("shared")
        : QStringLiteral("off");
}

QString RavelConfig::defaultMigrationStatePath()
{
    QString stateBase = QString::fromLocal8Bit(qgetenv("XDG_STATE_HOME")).trimmed();
    if (stateBase.isEmpty())
        stateBase = QDir(QDir::homePath()).filePath(QStringLiteral(".local/state"));
    return QDir(stateBase).filePath(QStringLiteral("ravel/migrations.json"));
}

bool RavelConfig::migrateAutomationSpaceLoginsOffOnce(QString const& migrationStatePath)
{
    static QString const kMigrationKey = QStringLiteral("automation_space_logins_off_v1");
    constexpr qint64 kMaxMigrationStateBytes = 16 * 1024;

    if (migrationStatePath.isEmpty() || !m_persistenceEnabled || !m_lastConfigFileValid)
        return false;
    if (QFileInfo(migrationStatePath).isSymLink())
        return false;

    QJsonObject obj;
    ReadFileResult const read = LocalTrustStore::read(migrationStatePath, kMaxMigrationStateBytes, QFileInfo(migrationStatePath).absolutePath());
    if (read.status == ReadFileStatus::Ok) {
        QJsonParseError err {};
        QJsonDocument const doc = QJsonDocument::fromJson(read.rawBytes, &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject())
            return false;
        obj = doc.object();
        if (obj.value(kMigrationKey).toBool(false))
            return false;
    } else if (read.status != ReadFileStatus::NotFound) {
        return false;
    }

    // RAV-49: Only migrate the dedicated "automation" Space from shared logins to off;
    // leave Personal, Test, and every other Space untouched.
    auto const it = m_state.automationSpaces.constFind(QStringLiteral("automation"));
    bool const needsFlip = (it != m_state.automationSpaces.constEnd()
        && it->allowAgentAuth
        && it->logins.value_or(QStringLiteral("shared")) != QStringLiteral("sandboxed"));
    if (needsFlip) {
        TargetProbeResult const probe = probeWriteTarget();
        if (probe.status != TargetProbeStatus::WritableExisting
            && probe.status != TargetProbeStatus::WritableCreate) {
            return false;
        }
        setSpaceAutomationAllowAuth(QStringLiteral("automation"), false);
        flushPendingWrites();
        if (!m_pendingEdits.isEmpty() || m_saveState != QStringLiteral("saved"))
            return false;
    }

    if (QFileInfo(migrationStatePath).isSymLink())
        return false;
    obj.insert(kMigrationKey, true);
    if (!SafeStateFile::write(migrationStatePath, QJsonDocument(obj).toJson(QJsonDocument::Compact)))
        return false;
    return needsFlip;
}

QString RavelConfig::spaceWebMode(QString const& spaceKey, QString const&) const
{
    auto const policy = rawSpaceAutomationPolicy(spaceKey);
    if (policy.has_value() && policy->web.has_value() && isValidWebMode(*policy->web))
        return *policy->web;
    return QStringLiteral("allowed-only");
}

bool RavelConfig::spacePublicWebEffective(QString const& spaceKey, QString const&) const
{
    if (!m_state.automationEnabled)
        return false;
    if (spaceAutomationTrust(spaceKey) == QStringLiteral("off"))
        return false;
    return !spaceSharedOnly(spaceKey) && spaceWebMode(spaceKey) == QStringLiteral("public");
}

QStringList RavelConfig::spaceAutomationAllowedDomains(QString const& spaceKey, QString const&) const
{
    auto const policy = rawSpaceAutomationPolicy(spaceKey);
    return policy.has_value() ? policy->allowedDomains : QStringList {};
}

QString RavelConfig::spaceAutomationMatchingDomain(QString const& spaceKey, QString const& rawUrl, QString const&) const
{
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return {};
    QUrl const parsed(trimmed, QUrl::StrictMode);
    if (!parsed.isValid() || parsed.isRelative() || parsed.authority().contains('@') || parsed.port() == 0)
        return {};
    QString const scheme = parsed.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return {};
    QString cleanHost = parsed.host().trimmed().toLower();
    while (cleanHost.endsWith(QLatin1Char('.')))
        cleanHost.chop(1);
    if (cleanHost.isEmpty())
        return {};

    QStringList const allowed = spaceAutomationAllowedDomains(spaceKey);
    QString parentMatch;
    for (QString const& pattern : allowed) {
        if (!hostMatchesAutomationPattern(cleanHost, pattern))
            continue;
        bool ok = false;
        QString const cleanPattern = normalizeAutomationDomainPattern(pattern, &ok);
        if (ok && cleanPattern == cleanHost)
            return pattern;
        if (parentMatch.isEmpty())
            parentMatch = pattern;
    }
    return parentMatch;
}

bool RavelConfig::spaceAutomationEffectiveAuthAllowed(QString const& spaceKey, QString const&) const
{
    if (!m_state.automationEnabled)
        return false;
    QString const trust = spaceAutomationTrust(spaceKey);
    if (trust == QStringLiteral("off"))
        return false;
    if (spaceLoginsMode(spaceKey) == QStringLiteral("sandboxed"))
        return isAutomationSpaceKey(spaceKey) && spaceKeepsLogins(spaceKey);
    return spaceAutomationAllowAuth(spaceKey);
}

void RavelConfig::setSpaceAutomationTrust(QString const& spaceKey, QString const& trust)
{
    bool ok = false;
    QString const cleanKey = normalizeSpaceAutomationKey(spaceKey, &ok);
    if (!ok || !isValidAutomationTrust(trust))
        return;

    auto const existing = m_state.automationSpaces.value(cleanKey);
    if (existing.trust.has_value() && *existing.trust == trust)
        return;

    QString const section = QStringLiteral("automation.spaces.") + cleanKey;
    commitSetting(
        section,
        QStringLiteral("trust"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(trust)),
        [cleanKey, trust](ConfigState& s) { s.automationSpaces[cleanKey].trust = trust; });
}

void RavelConfig::setSpaceAutomationAllowAuth(QString const& spaceKey, bool allow)
{
    bool ok = false;
    QString const cleanKey = normalizeSpaceAutomationKey(spaceKey, &ok);
    if (!ok)
        return;

    auto const existing = m_state.automationSpaces.value(cleanKey);
    if (m_state.automationSpaces.contains(cleanKey) && existing.allowAgentAuth == allow)
        return;

    QString const section = QStringLiteral("automation.spaces.") + cleanKey;
    commitSetting(
        section,
        QStringLiteral("allow_agent_auth"),
        ConfigTomlValue::fromLiteral(allow ? QStringLiteral("true") : QStringLiteral("false")),
        [cleanKey, allow](ConfigState& s) { s.automationSpaces[cleanKey].allowAgentAuth = allow; });
}

bool RavelConfig::spaceSharedOnly(QString const& spaceKey) const
{
    auto const policy = rawSpaceAutomationPolicy(spaceKey);
    return policy && policy->sharedOnly;
}

void RavelConfig::setSpaceSharedOnly(QString const& spaceKey, bool enabled)
{
    bool valid = false;
    auto const key = normalizeSpaceAutomationKey(spaceKey, &valid);
    if (!valid || spaceSharedOnly(key) == enabled)
        return;
    commitSetting(QStringLiteral("automation.spaces.") + key, QStringLiteral("shared_only"),
        ConfigTomlValue::fromLiteral(enabled ? QStringLiteral("true") : QStringLiteral("false")),
        [key, enabled](ConfigState& s) { s.automationSpaces[key].sharedOnly = enabled; });
}

void RavelConfig::setSpaceSilentUpload(QString const& spaceKey, bool allow)
{
    bool valid = false;
    auto const key = normalizeSpaceAutomationKey(spaceKey, &valid);
    if (!valid)
        return;
    commitSetting(QStringLiteral("automation.spaces.") + key, QStringLiteral("allow_silent_upload"),
        ConfigTomlValue::fromLiteral(allow ? QStringLiteral("true") : QStringLiteral("false")),
        [key, allow](ConfigState& s) { s.automationSpaces[key].allowSilentUpload = allow; });
}

void RavelConfig::setSpaceLoginsMode(QString const& spaceKey, QString const& mode)
{
    bool ok = false;
    QString const cleanKey = normalizeSpaceAutomationKey(spaceKey, &ok);
    if (!ok || !isValidLoginsMode(mode))
        return;
    // RAV-130: only the Automation Space can keep logins of its own for now (RAV-128 brings the rest).
    if (mode == QStringLiteral("own") && !isAutomationSpaceKey(cleanKey))
        return;

    auto const existing = m_state.automationSpaces.value(cleanKey);
    if (existing.logins.has_value() && *existing.logins == mode)
        return;

    QString const section = QStringLiteral("automation.spaces.") + cleanKey;
    commitSetting(
        section,
        QStringLiteral("logins"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(mode)),
        [cleanKey, mode](ConfigState& s) { s.automationSpaces[cleanKey].logins = mode; });
}

QString RavelConfig::spaceAgentMode(QString const& spaceKey) const
{
    auto const policy = rawSpaceAutomationPolicy(spaceKey);
    if (policy.has_value() && policy->agentMode.has_value())
        return agentModeName(*policy->agentMode);
    return isAutomationSpaceKey(spaceKey) ? QStringLiteral("smart") : QStringLiteral("visual");
}

QString RavelConfig::rawSpaceAgentMode(QString const& spaceKey) const
{
    auto const policy = rawSpaceAutomationPolicy(spaceKey);
    if (policy.has_value() && policy->agentMode.has_value())
        return agentModeName(*policy->agentMode);
    return {};
}

bool RavelConfig::setSpaceAgentModeName(QString const& spaceKey, QString const& mode)
{
    bool valid = false;
    auto const key = normalizeSpaceAutomationKey(spaceKey, &valid);
    if (!valid)
        return false;
    QString const trimmed = mode.trimmed().toLower();
    std::optional<AgentMode> parsed;
    if (!trimmed.isEmpty()) {
        parsed = parseAgentMode(trimmed);
        if (!parsed.has_value())
            return false;
    }
    if (m_persistenceEnabled && !m_lastConfigFileValid)
        return false;

    auto const previous = m_state.automationSpaces.value(key).agentMode;
    bool const hadEntry = m_state.automationSpaces.contains(key);
    if (previous == parsed)
        return true;

    QString const section = QStringLiteral("automation.spaces.") + key;
    ConfigEditKey const editKey { section, QStringLiteral("agent_mode") };
    bool const hadPending = m_pendingEdits.contains(editKey);
    ConfigTomlValue const prevPending = hadPending ? m_pendingEdits.value(editKey) : ConfigTomlValue {};

    setSpaceAgentMode(key, parsed);
    if (!m_persistenceEnabled)
        return true;

    flushPendingWrites();
    if (m_saveState == QStringLiteral("error") || m_saveState == QStringLiteral("blocked") || m_readOnlyConfig) {
        if (hadEntry)
            m_state.automationSpaces[key].agentMode = previous;
        else
            m_state.automationSpaces.remove(key);
        if (hadPending)
            m_pendingEdits.insert(editKey, prevPending);
        else
            m_pendingEdits.remove(editKey);
        m_sessionOverrides.remove(editKey);
        ++m_automationRevision;
        emit configChanged();
        return false;
    }
    return true;
}

void RavelConfig::setSpaceAgentMode(QString const& spaceKey, std::optional<AgentMode> mode)
{
    bool valid = false;
    auto const key = normalizeSpaceAutomationKey(spaceKey, &valid);
    if (!valid || (mode && agentModeName(*mode).isEmpty()) || m_state.automationSpaces.value(key).agentMode == mode)
        return;
    auto const value = mode ? ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(agentModeName(*mode))) : ConfigTomlValue::remove();
    commitSetting(QStringLiteral("automation.spaces.") + key, QStringLiteral("agent_mode"), value,
        [key, mode](ConfigState& state) { state.automationSpaces[key].agentMode = mode; });
}

void RavelConfig::setSpaceWebMode(QString const& spaceKey, QString const& mode)
{
    bool ok = false;
    QString const cleanKey = normalizeSpaceAutomationKey(spaceKey, &ok);
    if (!ok || !isValidWebMode(mode))
        return;

    auto const existing = m_state.automationSpaces.value(cleanKey);
    if (m_state.automationSpaces.contains(cleanKey) && existing.web.value_or(QStringLiteral("allowed-only")) == mode)
        return;

    QString const section = QStringLiteral("automation.spaces.") + cleanKey;
    commitSetting(
        section,
        QStringLiteral("web"),
        ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(mode)),
        [cleanKey, mode](ConfigState& s) { s.automationSpaces[cleanKey].web = mode; });
}

bool RavelConfig::addSpaceAutomationDomain(QString const& spaceKey, QString const& domain)
{
    bool keyOk = false;
    QString const cleanKey = normalizeSpaceAutomationKey(spaceKey, &keyOk);
    if (!keyOk)
        return false;

    bool domOk = false;
    QString const cleanDom = extractAutomationDomainFromUserInput(domain, &domOk);
    if (!domOk)
        return false;

    QStringList updated = m_state.automationSpaces.value(cleanKey).allowedDomains;
    if (updated.contains(cleanDom))
        return false;
    updated.append(cleanDom);

    QString const section = QStringLiteral("automation.spaces.") + cleanKey;
    commitSetting(
        section,
        QStringLiteral("allowed_domains"),
        ConfigTomlValue::fromStringArray(updated),
        [cleanKey, updated](ConfigState& s) { s.automationSpaces[cleanKey].allowedDomains = updated; });
    return true;
}

bool RavelConfig::removeSpaceAutomationDomain(QString const& spaceKey, QString const& domain)
{
    bool keyOk = false;
    QString const cleanKey = normalizeSpaceAutomationKey(spaceKey, &keyOk);
    if (!keyOk)
        return false;

    bool domOk = false;
    QString const cleanDom = normalizeAutomationDomainPattern(domain, &domOk);
    QString const target = domOk ? cleanDom : domain.trimmed().toLower();
    if (target.isEmpty())
        return false;

    QStringList updated = m_state.automationSpaces.value(cleanKey).allowedDomains;
    qsizetype const idx = updated.indexOf(target);
    if (idx < 0)
        return false;
    updated.removeAt(idx);

    QString const section = QStringLiteral("automation.spaces.") + cleanKey;
    commitSetting(
        section,
        QStringLiteral("allowed_domains"),
        ConfigTomlValue::fromStringArray(updated),
        [cleanKey, updated](ConfigState& s) { s.automationSpaces[cleanKey].allowedDomains = updated; });
    return true;
}

void RavelConfig::setSpaceAutomationAllowedDomains(QString const& spaceKey, QStringList const& domains)
{
    bool keyOk = false;
    QString const cleanKey = normalizeSpaceAutomationKey(spaceKey, &keyOk);
    if (!keyOk)
        return;

    QStringList normalized;
    normalized.reserve(domains.size());
    for (QString const& raw : domains) {
        bool domOk = false;
        QString const cleanDom = normalizeAutomationDomainPattern(raw, &domOk);
        if (!domOk)
            return;
        if (!normalized.contains(cleanDom))
            normalized.append(cleanDom);
    }

    if (m_state.automationSpaces.contains(cleanKey)
        && m_state.automationSpaces.value(cleanKey).allowedDomains == normalized) {
        return;
    }

    QString const section = QStringLiteral("automation.spaces.") + cleanKey;
    commitSetting(
        section,
        QStringLiteral("allowed_domains"),
        ConfigTomlValue::fromStringArray(normalized),
        [cleanKey, normalized](ConfigState& s) { s.automationSpaces[cleanKey].allowedDomains = normalized; });
}

void RavelConfig::configureAutomationSpaceDefaults(QString const& spaceKey)
{
    setSpaceAutomationAllowAuth(spaceKey, false);
    setSpaceAutomationTrust(spaceKey, QStringLiteral("read-only"));
}

bool RavelConfig::removeSpaceAutomationPolicy(QString const& spaceKey)
{
    bool keyOk = false;
    QString const cleanKey = normalizeSpaceAutomationKey(spaceKey, &keyOk);
    if (!keyOk || !m_state.automationSpaces.contains(cleanKey))
        return false;

    m_state.automationSpaces.remove(cleanKey);
    ++m_automationRevision;
    emit configChanged();

    QString const section = QStringLiteral("automation.spaces.") + cleanKey;
    QList<ConfigEditKey> const keys = {
        { section, QStringLiteral("trust") },
        { section, QStringLiteral("allow_agent_auth") },
        { section, QStringLiteral("shared_only") },
        { section, QStringLiteral("allow_silent_upload") },
        { section, QStringLiteral("allowed_domains") },
        { section, QStringLiteral("logins") },
        { section, QStringLiteral("web") },
        { section, QStringLiteral("agent_mode") },
    };
    commitRemovals(keys);
    return true;
}

QVariantMap RavelConfig::automationRights(QString const& spaceKey) const
{
    QVariantMap rights {
        { QStringLiteral("on"), m_state.automationEnabled },
        { QStringLiteral("space"), m_state.automationSpaceEnabled },
    };
    if (auto const policy = rawSpaceAutomationPolicy(spaceKey)) {
        rights.insert(QStringLiteral("own"), true);
        if (policy->trust)
            rights.insert(QStringLiteral("trust"), *policy->trust);
        if (policy->web)
            rights.insert(QStringLiteral("web"), *policy->web);
    }
    return rights;
}

void RavelConfig::setAutomationRights(QString const& spaceKey, QVariantMap const& rights)
{
    bool keyOk = false;
    QString const cleanKey = normalizeSpaceAutomationKey(spaceKey, &keyOk);
    if (!keyOk)
        return;
    bool const on = rights.value(QStringLiteral("on")).toBool();
    if (!on)
        setAutomationEnabled(false);
    setAutomationSpaceEnabled(rights.value(QStringLiteral("space"), true).toBool());

    QString const trust = rights.value(QStringLiteral("trust")).toString();
    QString const web = rights.value(QStringLiteral("web")).toString();
    QString const section = QStringLiteral("automation.spaces.") + cleanKey;
    auto const now = rawSpaceAutomationPolicy(cleanKey);
    if (isValidAutomationTrust(trust))
        setSpaceAutomationTrust(cleanKey, trust);
    else if (now && now->trust)
        commitSetting(section, QStringLiteral("trust"), ConfigTomlValue::remove(), [cleanKey](ConfigState& s) { s.automationSpaces[cleanKey].trust.reset(); });
    if (isValidWebMode(web))
        setSpaceWebMode(cleanKey, web);
    else if (now && now->web)
        commitSetting(section, QStringLiteral("web"), ConfigTomlValue::remove(), [cleanKey](ConfigState& s) { s.automationSpaces[cleanKey].web.reset(); });
    // No entry of its own before, and nothing else in it now: Ravel's defaults apply again.
    if (!rights.value(QStringLiteral("own")).toBool() && rawSpaceAutomationPolicy(cleanKey) == SpaceAutomationPolicy {})
        removeSpaceAutomationPolicy(cleanKey);

    // Only now the switch that lets a helper in.
    if (on)
        setAutomationEnabled(true);
}

bool RavelConfig::migrateSpaceAutomationPolicy(QString const& fromSpaceKey, QString const& toSpaceKey)
{
    bool fromOk = false;
    bool toOk = false;
    QString const cleanFrom = normalizeSpaceAutomationKey(fromSpaceKey, &fromOk);
    QString const cleanTo = normalizeSpaceAutomationKey(toSpaceKey, &toOk);
    if (!fromOk || !toOk || cleanFrom == cleanTo)
        return false;
    if (!m_state.automationSpaces.contains(cleanFrom) || m_state.automationSpaces.contains(cleanTo))
        return false;

    SpaceAutomationPolicy policy = m_state.automationSpaces.take(cleanFrom);
    // RAV-130: another Space can't keep logins of its own yet; it stays apart from the person's.
    if (policy.logins == QStringLiteral("own") && !isAutomationSpaceKey(cleanTo))
        policy.logins = QStringLiteral("sandboxed");
    m_state.automationSpaces.insert(cleanTo, policy);
    ++m_automationRevision;
    emit configChanged();

    QString const fromSec = QStringLiteral("automation.spaces.") + cleanFrom;
    QString const toSec = QStringLiteral("automation.spaces.") + cleanTo;
    auto& targetMap = m_persistenceEnabled ? m_pendingEdits : m_sessionOverrides;
    targetMap.insert({ fromSec, QStringLiteral("trust") }, ConfigTomlValue::remove());
    targetMap.insert({ fromSec, QStringLiteral("allow_agent_auth") }, ConfigTomlValue::remove());
    targetMap.insert({ fromSec, QStringLiteral("shared_only") }, ConfigTomlValue::remove());
    targetMap.insert({ fromSec, QStringLiteral("allow_silent_upload") }, ConfigTomlValue::remove());
    targetMap.insert({ fromSec, QStringLiteral("allowed_domains") }, ConfigTomlValue::remove());
    targetMap.insert({ fromSec, QStringLiteral("logins") }, ConfigTomlValue::remove());
    targetMap.insert({ fromSec, QStringLiteral("web") }, ConfigTomlValue::remove());
    targetMap.insert({ fromSec, QStringLiteral("agent_mode") }, ConfigTomlValue::remove());
    if (policy.agentMode)
        targetMap.insert({ toSec, QStringLiteral("agent_mode") }, ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(agentModeName(*policy.agentMode))));
    if (policy.trust.has_value())
        targetMap.insert({ toSec, QStringLiteral("trust") }, ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(*policy.trust)));
    if (policy.sharedOnly)
        targetMap.insert({ toSec, QStringLiteral("shared_only") }, ConfigTomlValue::fromLiteral(QStringLiteral("true")));
    if (policy.allowSilentUpload)
        targetMap.insert({ toSec, QStringLiteral("allow_silent_upload") }, ConfigTomlValue::fromLiteral(QStringLiteral("true")));
    if (policy.allowAgentAuth)
        targetMap.insert({ toSec, QStringLiteral("allow_agent_auth") }, ConfigTomlValue::fromLiteral(QStringLiteral("true")));
    if (!policy.allowedDomains.isEmpty())
        targetMap.insert({ toSec, QStringLiteral("allowed_domains") }, ConfigTomlValue::fromStringArray(policy.allowedDomains));
    if (policy.logins.has_value())
        targetMap.insert({ toSec, QStringLiteral("logins") }, ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(*policy.logins)));
    if (policy.web.has_value())
        targetMap.insert({ toSec, QStringLiteral("web") }, ConfigTomlValue::fromLiteral(TomlLite::formatTomlString(*policy.web)));

    scheduleSettingsSave();
    return true;
}

QStringList RavelConfig::configuredAutomationSpaceKeys() const
{
    return m_state.automationSpaces.keys();
}

}

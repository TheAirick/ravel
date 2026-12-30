#include "config/StrictPath.h"
#include "importer/BrowserProfileDiscovery.h"

#include "config/SafeFileRead.h"
#include "importer/ImportSafety.h"

#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Ravel {

namespace {

struct RootSpec {
    QString browserId;
    QString displayName;
    QString packaging;
    ImportProfileKind kind;
    bool relativeToConfig { true }; // true = env.configHome, false = env.home
    QString relPath;
};

QVector<RootSpec> const& browserRootTable()
{
    static QVector<RootSpec> const kSpecs = {
        // Chromium family (§1.3)
        { QStringLiteral("ardia"), QStringLiteral("Ardia"), QString(), ImportProfileKind::Chromium, true, QStringLiteral("ardia") },
        { QStringLiteral("ardia-nightly"), QStringLiteral("Ardia Nightly"), QStringLiteral("Nightly"), ImportProfileKind::Chromium, true, QStringLiteral("ardia-nightly") },

        { QStringLiteral("helium"), QStringLiteral("Helium"), QString(), ImportProfileKind::Chromium, true, QStringLiteral("net.imput.helium") },
        { QStringLiteral("helium"), QStringLiteral("Helium"), QString(), ImportProfileKind::Chromium, true, QStringLiteral("helium") },
        { QStringLiteral("helium"), QStringLiteral("Helium"), QStringLiteral("Flatpak"), ImportProfileKind::Chromium, false, QStringLiteral(".var/app/net.imput.helium/config/net.imput.helium") },

        { QStringLiteral("chromium"), QStringLiteral("Chromium"), QString(), ImportProfileKind::Chromium, true, QStringLiteral("chromium") },
        { QStringLiteral("chromium"), QStringLiteral("Chromium"), QStringLiteral("Flatpak"), ImportProfileKind::Chromium, false, QStringLiteral(".var/app/org.chromium.Chromium/config/chromium") },
        { QStringLiteral("chromium"), QStringLiteral("Chromium"), QStringLiteral("Snap"), ImportProfileKind::Chromium, false, QStringLiteral("snap/chromium/common/chromium") },

        { QStringLiteral("chrome"), QStringLiteral("Google Chrome"), QString(), ImportProfileKind::Chromium, true, QStringLiteral("google-chrome") },
        { QStringLiteral("chrome"), QStringLiteral("Google Chrome"), QStringLiteral("Beta"), ImportProfileKind::Chromium, true, QStringLiteral("google-chrome-beta") },
        { QStringLiteral("chrome"), QStringLiteral("Google Chrome"), QStringLiteral("Dev"), ImportProfileKind::Chromium, true, QStringLiteral("google-chrome-unstable") },
        { QStringLiteral("chrome"), QStringLiteral("Google Chrome"), QStringLiteral("Flatpak"), ImportProfileKind::Chromium, false, QStringLiteral(".var/app/com.google.Chrome/config/google-chrome") },

        { QStringLiteral("brave"), QStringLiteral("Brave"), QString(), ImportProfileKind::Chromium, true, QStringLiteral("BraveSoftware/Brave-Browser") },
        { QStringLiteral("brave"), QStringLiteral("Brave"), QStringLiteral("Beta"), ImportProfileKind::Chromium, true, QStringLiteral("BraveSoftware/Brave-Browser-Beta") },
        { QStringLiteral("brave"), QStringLiteral("Brave"), QStringLiteral("Nightly"), ImportProfileKind::Chromium, true, QStringLiteral("BraveSoftware/Brave-Browser-Nightly") },
        { QStringLiteral("brave"), QStringLiteral("Brave"), QStringLiteral("Flatpak"), ImportProfileKind::Chromium, false, QStringLiteral(".var/app/com.brave.Browser/config/BraveSoftware/Brave-Browser") },

        { QStringLiteral("vivaldi"), QStringLiteral("Vivaldi"), QString(), ImportProfileKind::Chromium, true, QStringLiteral("vivaldi") },
        { QStringLiteral("vivaldi"), QStringLiteral("Vivaldi"), QStringLiteral("Snapshot"), ImportProfileKind::Chromium, true, QStringLiteral("vivaldi-snapshot") },
        { QStringLiteral("vivaldi"), QStringLiteral("Vivaldi"), QStringLiteral("Flatpak"), ImportProfileKind::Chromium, false, QStringLiteral(".var/app/com.vivaldi.Vivaldi/config/vivaldi") },

        { QStringLiteral("edge"), QStringLiteral("Microsoft Edge"), QString(), ImportProfileKind::Chromium, true, QStringLiteral("microsoft-edge") },
        { QStringLiteral("edge"), QStringLiteral("Microsoft Edge"), QStringLiteral("Beta"), ImportProfileKind::Chromium, true, QStringLiteral("microsoft-edge-beta") },
        { QStringLiteral("edge"), QStringLiteral("Microsoft Edge"), QStringLiteral("Dev"), ImportProfileKind::Chromium, true, QStringLiteral("microsoft-edge-dev") },
        { QStringLiteral("edge"), QStringLiteral("Microsoft Edge"), QStringLiteral("Flatpak"), ImportProfileKind::Chromium, false, QStringLiteral(".var/app/com.microsoft.Edge/config/microsoft-edge") },

        { QStringLiteral("thorium"), QStringLiteral("Thorium"), QString(), ImportProfileKind::Chromium, true, QStringLiteral("thorium") },

        // Firefox family (§1.3)
        { QStringLiteral("firefox"), QStringLiteral("Firefox"), QString(), ImportProfileKind::Firefox, true, QStringLiteral("mozilla/firefox") },
        { QStringLiteral("firefox"), QStringLiteral("Firefox"), QString(), ImportProfileKind::Firefox, false, QStringLiteral(".mozilla/firefox") },
        { QStringLiteral("firefox"), QStringLiteral("Firefox"), QStringLiteral("Flatpak"), ImportProfileKind::Firefox, false, QStringLiteral(".var/app/org.mozilla.firefox/.mozilla/firefox") },
        { QStringLiteral("firefox"), QStringLiteral("Firefox"), QStringLiteral("Snap"), ImportProfileKind::Firefox, false, QStringLiteral("snap/firefox/common/.mozilla/firefox") },

        { QStringLiteral("zen"), QStringLiteral("Zen Browser"), QString(), ImportProfileKind::Firefox, false, QStringLiteral(".zen") },
        { QStringLiteral("zen"), QStringLiteral("Zen Browser"), QString(), ImportProfileKind::Firefox, true, QStringLiteral("zen") },
        { QStringLiteral("zen"), QStringLiteral("Zen Browser"), QStringLiteral("Flatpak"), ImportProfileKind::Firefox, false, QStringLiteral(".var/app/app.zen_browser.zen/.zen") },

        { QStringLiteral("floorp"), QStringLiteral("Floorp"), QString(), ImportProfileKind::Firefox, false, QStringLiteral(".floorp") },
        { QStringLiteral("floorp"), QStringLiteral("Floorp"), QStringLiteral("Flatpak"), ImportProfileKind::Firefox, false, QStringLiteral(".var/app/one.ablaze.floorp/.floorp") },

        { QStringLiteral("librewolf"), QStringLiteral("LibreWolf"), QString(), ImportProfileKind::Firefox, false, QStringLiteral(".librewolf") },
        { QStringLiteral("librewolf"), QStringLiteral("LibreWolf"), QStringLiteral("Flatpak"), ImportProfileKind::Firefox, false, QStringLiteral(".var/app/io.gitlab.librewolf-community/.librewolf") },

        { QStringLiteral("waterfox"), QStringLiteral("Waterfox"), QString(), ImportProfileKind::Firefox, false, QStringLiteral(".waterfox") },
        { QStringLiteral("waterfox"), QStringLiteral("Waterfox"), QStringLiteral("Flatpak"), ImportProfileKind::Firefox, false, QStringLiteral(".var/app/net.waterfox.waterfox/.waterfox") },
    };
    return kSpecs;
}

QString normalizedContainmentRoot(ImportEnv const& env)
{
    if (env.root.isEmpty())
        return {};
    QFileInfo const fi(env.root);
    QString canon = fi.canonicalFilePath();
    if (canon.isEmpty())
        canon = QDir::cleanPath(fi.absoluteFilePath());
    while (canon.size() > 1 && canon.endsWith(QLatin1Char('/')))
        canon.chop(1);
    return canon;
}

bool isWithinRoot(QString const& candidatePath, QString const& canonicalRoot)
{
    if (canonicalRoot.isEmpty())
        return true;
    QFileInfo const fi(candidatePath);
    QString resolved = fi.canonicalFilePath();
    if (resolved.isEmpty()) {
        // Path may not exist yet; check its nearest existing parent.
        QFileInfo const parentFi(fi.absolutePath());
        QString const parentCanon = parentFi.canonicalFilePath();
        if (!parentCanon.isEmpty())
            resolved = QDir::cleanPath(parentCanon + QLatin1Char('/') + fi.fileName());
        else
            resolved = QDir::cleanPath(fi.absoluteFilePath());
    }
    if (resolved == canonicalRoot)
        return true;
    return resolved.startsWith(canonicalRoot + QLatin1Char('/'));
}

bool isRegularFileNoLock(QString const& path, QString const& canonicalRoot, ImportProbeHook const& probeHook)
{
    if (!isWithinRoot(path, canonicalRoot))
        return false;
    if (probeHook)
        probeHook(path);

    QByteArray const encoded = QFile::encodeName(path);
    if (encoded.isEmpty())
        return false;
    int const fd = openStrictRead(path);
    if (fd < 0)
        return false;
    struct stat st {};
    bool const ok = (::fstat(fd, &st) == 0) && S_ISREG(st.st_mode);
    ::close(fd);
    return ok;
}

bool hasChromiumPinnedTabs(QString const& prefsPath, QString const& canonicalRoot, ImportProbeHook const& probeHook)
{
    if (!isWithinRoot(prefsPath, canonicalRoot))
        return false;
    if (probeHook)
        probeHook(prefsPath);

    ReadFileResult const read = readRegularFileUtf8(prefsPath, ImportLimits::kMaxPreferencesBytes, { .noFollow = true });
    if (read.status != ReadFileStatus::Ok)
        return false;
    QJsonParseError err {};
    QJsonDocument const doc = QJsonDocument::fromJson(read.rawBytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return false;
    QJsonArray const arr = doc.object().value(QStringLiteral("pinned_tabs")).toArray();
    for (QJsonValue const& v : arr) {
        if (v.isObject() && !v.toObject().value(QStringLiteral("url")).toString().trimmed().isEmpty())
            return true;
    }
    return false;
}

bool isAllowedChromiumProfileDirName(QString const& name)
{
    if (name == QStringLiteral("Default"))
        return true;
    static QRegularExpression const kProfileRe(QStringLiteral("^Profile [0-9]{1,4}$"));
    return kProfileRe.match(name).hasMatch();
}

QHash<QString, QString> readChromiumProfileNames(
    QString const& rootDir,
    QString const& canonicalRoot,
    ImportProbeHook const& probeHook)
{
    QHash<QString, QString> names;
    QString const localStatePath = QDir(rootDir).filePath(QStringLiteral("Local State"));
    if (!isWithinRoot(localStatePath, canonicalRoot))
        return names;
    if (probeHook)
        probeHook(localStatePath);

    ReadFileResult const read = readRegularFileUtf8(localStatePath, ImportLimits::kMaxLocalStateBytes, { .noFollow = true });
    if (read.status != ReadFileStatus::Ok)
        return names;

    // Parse Local State and extract ONLY profile.info_cache.<dir>.name.
    // Never read or retain account email/identity or encryption keys.
    QJsonParseError err {};
    QJsonDocument const doc = QJsonDocument::fromJson(read.rawBytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return names;

    QJsonObject const profileObj = doc.object().value(QStringLiteral("profile")).toObject();
    QJsonObject const infoCache = profileObj.value(QStringLiteral("info_cache")).toObject();
    for (auto it = infoCache.constBegin(); it != infoCache.constEnd(); ++it) {
        QString const dirName = it.key();
        if (!isAllowedChromiumProfileDirName(dirName))
            continue;
        if (!it.value().isObject())
            continue;
        QString const rawName = it.value().toObject().value(QStringLiteral("name")).toString();
        if (!rawName.trimmed().isEmpty())
            names.insert(dirName, sanitizeFolderName(rawName));
    }
    return names;
}

bool hasChromiumBookmarksContent(QString const& bookmarksPath, QString const& canonicalRoot, ImportProbeHook const& probeHook)
{
    if (!isWithinRoot(bookmarksPath, canonicalRoot))
        return false;
    if (probeHook)
        probeHook(bookmarksPath);

    ReadFileResult const read = readRegularFileUtf8(bookmarksPath, ImportLimits::kMaxJsonBytes, { .noFollow = true });
    if (read.status != ReadFileStatus::Ok)
        return false;
    QJsonParseError err {};
    QJsonDocument const doc = QJsonDocument::fromJson(read.rawBytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return false;
    QJsonObject const roots = doc.object().value(QStringLiteral("roots")).toObject();
    static QStringList const kRootKeys = {
        QStringLiteral("bookmark_bar"),
        QStringLiteral("other"),
        QStringLiteral("synced"),
    };
    for (QString const& key : kRootKeys) {
        QJsonValue const v = roots.value(key);
        if (v.isObject() && !v.toObject().value(QStringLiteral("children")).toArray().isEmpty())
            return true;
    }
    return false;
}

bool discoverArdiaSession(
    ImportEnv const& env,
    QString const& containmentRoot,
    QVector<ImportProfile>& out,
    ImportProbeHook const& probeHook)
{
    QString dataBase = env.dataHome;
    if (dataBase.isEmpty() && !env.home.isEmpty())
        dataBase = QDir(env.home).filePath(QStringLiteral(".local/share"));
    if (dataBase.isEmpty())
        return false;

    QString const sessionPath = QDir(dataBase).filePath(QStringLiteral("ardia-gpui/session.json"));
    if (!isRegularFileNoLock(sessionPath, containmentRoot, probeHook))
        return false;

    QFileInfo const fi(sessionPath);
    QString const canonSessionPath = fi.canonicalFilePath().isEmpty()
        ? QDir::cleanPath(fi.absoluteFilePath())
        : fi.canonicalFilePath();
    if (!isWithinRoot(canonSessionPath, containmentRoot))
        return false;

    QString const sessionDir = QFileInfo(canonSessionPath).absolutePath();
    ReadFileResult const read = readRegularFileUtf8(canonSessionPath, ImportLimits::kMaxJsonBytes, { .noFollow = true });
    if (read.status == ReadFileStatus::TooLarge) {
        ImportProfile prof;
        prof.sourceId = QStringLiteral("ardia-session:%1:Default").arg(canonSessionPath);
        prof.browserId = QStringLiteral("ardia");
        prof.browserName = QStringLiteral("Ardia");
        prof.profileDirName = QStringLiteral("Default");
        prof.profileName = QStringLiteral("Default");
        prof.packaging = QString();
        prof.kind = ImportProfileKind::ArdiaSession;
        prof.rootPath = sessionDir;
        prof.profilePath = sessionDir;
        prof.bookmarksPath = canonSessionPath;
        prof.isDefault = true;
        out.append(std::move(prof));
        return true;
    }
    if (read.status != ReadFileStatus::Ok)
        return false;

    QJsonParseError err {};
    QJsonDocument const doc = QJsonDocument::fromJson(read.rawBytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return false;

    QJsonObject const root = doc.object();
    QJsonObject const profilesObj = root.value(QStringLiteral("profiles")).toObject();
    QJsonArray const profileOrderArr = root.value(QStringLiteral("profileOrder")).toArray();

    QStringList profileIds;
    QSet<QString> seenIds;
    auto addProfileId = [&](QString const& pid) {
        QString const cleaned = pid.trimmed();
        if (cleaned.isEmpty() || seenIds.contains(cleaned))
            return;
        if (profileIds.size() >= ImportLimits::kMaxProfilesPerRoot)
            return;
        seenIds.insert(cleaned);
        profileIds.append(cleaned);
    };

    for (QJsonValue const& v : profileOrderArr) {
        if (v.isString())
            addProfileId(v.toString());
    }

    QStringList extraKeys = profilesObj.keys();
    std::sort(extraKeys.begin(), extraKeys.end(), [](QString const& a, QString const& b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    for (QString const& key : extraKeys)
        addProfileId(key);

    if (profileIds.isEmpty()) {
        QJsonValue const tabsVal = root.value(QStringLiteral("tabs"));
        bool const hasTabs = (tabsVal.isObject() && !tabsVal.toObject().isEmpty())
            || (tabsVal.isArray() && !tabsVal.toArray().isEmpty());
        bool const hasParked = !root.value(QStringLiteral("parkedPins")).toObject().isEmpty();
        bool const hasClosed = !root.value(QStringLiteral("closedWindows")).toArray().isEmpty();
        if (!hasTabs && !hasParked && !hasClosed)
            return false;
        profileIds.append(QStringLiteral("Default"));
    }

    int added = 0;
    for (QString const& pid : profileIds) {
        QJsonObject const pObj = profilesObj.value(pid).toObject();
        QString const rawName = pObj.value(QStringLiteral("name")).toString();
        QString const displayName = !rawName.trimmed().isEmpty()
            ? sanitizeFolderName(rawName)
            : sanitizeFolderName(pid);

        ImportProfile prof;
        prof.sourceId = QStringLiteral("ardia-session:%1:%2").arg(canonSessionPath, pid);
        prof.browserId = QStringLiteral("ardia");
        prof.browserName = QStringLiteral("Ardia");
        prof.profileDirName = pid;
        prof.profileName = displayName;
        prof.packaging = QString();
        prof.kind = ImportProfileKind::ArdiaSession;
        prof.rootPath = sessionDir;
        prof.profilePath = sessionDir;
        prof.bookmarksPath = canonSessionPath;
        prof.isDefault = (added == 0);
        out.append(std::move(prof));
        ++added;
    }

    return added > 0;
}

void discoverChromiumRoot(
    RootSpec const& spec,
    QString const& canonicalRootDir,
    QString const& containmentRoot,
    bool ardiaNativePresent,
    QVector<ImportProfile>& out,
    ImportProbeHook const& probeHook)
{
    QHash<QString, QString> const infoCacheNames = readChromiumProfileNames(canonicalRootDir, containmentRoot, probeHook);

    QStringList candidateDirs;
    QSet<QString> seenDirs;
    auto addCandidate = [&](QString const& dirName) {
        if (!isAllowedChromiumProfileDirName(dirName))
            return;
        if (seenDirs.contains(dirName))
            return;
        seenDirs.insert(dirName);
        candidateDirs.append(dirName);
    };

    addCandidate(QStringLiteral("Default"));
    for (auto it = infoCacheNames.constBegin(); it != infoCacheNames.constEnd(); ++it)
        addCandidate(it.key());

    QDir const dir(canonicalRootDir);
    QStringList const entries = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (QString const& entry : entries)
        addCandidate(entry);

    // Keep "Default" first, then sorted profile dir names.
    std::sort(candidateDirs.begin(), candidateDirs.end(), [](QString const& a, QString const& b) {
        if (a == QStringLiteral("Default"))
            return b != QStringLiteral("Default");
        if (b == QStringLiteral("Default"))
            return false;
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });

    int addedForRoot = 0;
    for (QString const& dirName : candidateDirs) {
        if (addedForRoot >= ImportLimits::kMaxProfilesPerRoot)
            break;

        QString const profPath = dir.filePath(dirName);
        if (!isWithinRoot(profPath, containmentRoot))
            continue;
        QFileInfo const profFi(profPath);
        if (!profFi.exists() || !profFi.isDir())
            continue;

        QString const bookmarksPath = QDir(profPath).filePath(QStringLiteral("Bookmarks"));
        QString const accountBookmarksPath = QDir(profPath).filePath(QStringLiteral("AccountBookmarks"));
        QString const prefsPath = QDir(profPath).filePath(QStringLiteral("Preferences"));

        bool const suppressEmptyArdiaBookmarks = ardiaNativePresent && spec.browserId == QStringLiteral("ardia");
        bool hasBookmarks = isRegularFileNoLock(bookmarksPath, containmentRoot, probeHook);
        bool hasAccountBookmarks = isRegularFileNoLock(accountBookmarksPath, containmentRoot, probeHook);
        if (suppressEmptyArdiaBookmarks) {
            if (hasBookmarks && !hasChromiumBookmarksContent(bookmarksPath, containmentRoot, probeHook))
                hasBookmarks = false;
            if (hasAccountBookmarks && !hasChromiumBookmarksContent(accountBookmarksPath, containmentRoot, probeHook))
                hasAccountBookmarks = false;
        }
        bool const hasPinned = !hasBookmarks && !hasAccountBookmarks
            ? hasChromiumPinnedTabs(prefsPath, containmentRoot, probeHook)
            : false;

        if (!hasBookmarks && !hasAccountBookmarks && !hasPinned)
            continue;

        ImportProfile prof;
        prof.sourceId = QStringLiteral("%1:%2:%3").arg(spec.browserId, canonicalRootDir, dirName);
        prof.browserId = spec.browserId;
        prof.browserName = spec.displayName;
        prof.profileDirName = dirName;
        if (infoCacheNames.contains(dirName)) {
            prof.profileName = infoCacheNames.value(dirName);
        } else if (dirName == QStringLiteral("Default")) {
            prof.profileName = QStringLiteral("Default profile");
        } else {
            prof.profileName = sanitizeFolderName(dirName);
        }
        prof.packaging = suppressEmptyArdiaBookmarks
            ? (spec.packaging.isEmpty() ? QStringLiteral("Bookmarks") : spec.packaging)
            : spec.packaging;
        prof.kind = ImportProfileKind::Chromium;
        prof.rootPath = canonicalRootDir;
        prof.profilePath = profFi.canonicalFilePath().isEmpty() ? profPath : profFi.canonicalFilePath();
        prof.bookmarksPath = hasBookmarks ? bookmarksPath : QString();
        prof.accountBookmarksPath = hasAccountBookmarks ? accountBookmarksPath : QString();
        prof.preferencesPath = isRegularFileNoLock(prefsPath, containmentRoot, probeHook) ? prefsPath : QString();
        prof.isDefault = !suppressEmptyArdiaBookmarks && (dirName == QStringLiteral("Default"));

        out.append(std::move(prof));
        ++addedForRoot;
    }

    // If no profile was named "Default", mark the first profile of this root as default
    // (unless native Ardia session already owns the default Ardia entry).
    if (addedForRoot > 0 && !(ardiaNativePresent && spec.browserId == QStringLiteral("ardia"))) {
        bool anyDefault = false;
        int const startIdx = static_cast<int>(out.size()) - addedForRoot;
        for (int i = startIdx; i < out.size(); ++i) {
            if (out.at(i).isDefault) {
                anyDefault = true;
                break;
            }
        }
        if (!anyDefault)
            out[startIdx].isDefault = true;
    }
}

struct FirefoxIniProfile {
    QString name;
    QString rawPath;
    bool isRelative { true };
    bool isDefaultFlag { false };
};

struct FirefoxIniData {
    QVector<FirefoxIniProfile> profiles;
    QStringList installDefaults;
};

void parseFirefoxIniText(QString const& text, FirefoxIniData& data)
{
    QString currentSection;
    FirefoxIniProfile currentProfile;
    bool inProfileSection = false;
    bool inInstallSection = false;

    auto flushProfile = [&]() {
        if (inProfileSection && !currentProfile.rawPath.isEmpty())
            data.profiles.append(currentProfile);
        currentProfile = {};
        inProfileSection = false;
    };

    QStringList const lines = text.split(QLatin1Char('\n'));
    for (QString line : lines) {
        if (line.endsWith(QLatin1Char('\r')))
            line.chop(1);
        QString const trimmed = line.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#')) || trimmed.startsWith(QLatin1Char(';')))
            continue;

        if (trimmed.startsWith(QLatin1Char('[')) && trimmed.endsWith(QLatin1Char(']'))) {
            flushProfile();
            currentSection = trimmed.mid(1, trimmed.size() - 2).trimmed();
            inProfileSection = currentSection.startsWith(QStringLiteral("Profile"), Qt::CaseInsensitive);
            inInstallSection = currentSection.startsWith(QStringLiteral("Install"), Qt::CaseInsensitive);
            continue;
        }

        qsizetype const eqIdx = trimmed.indexOf(QLatin1Char('='));
        if (eqIdx <= 0)
            continue;
        QString const key = trimmed.left(eqIdx).trimmed();
        QString const val = trimmed.mid(eqIdx + 1).trimmed();

        if (inProfileSection) {
            if (key.compare(QStringLiteral("Name"), Qt::CaseInsensitive) == 0)
                currentProfile.name = val;
            else if (key.compare(QStringLiteral("Path"), Qt::CaseInsensitive) == 0)
                currentProfile.rawPath = val;
            else if (key.compare(QStringLiteral("IsRelative"), Qt::CaseInsensitive) == 0)
                currentProfile.isRelative = (val != QStringLiteral("0"));
            else if (key.compare(QStringLiteral("Default"), Qt::CaseInsensitive) == 0)
                currentProfile.isDefaultFlag = (val == QStringLiteral("1"));
        } else if (inInstallSection) {
            if (key.compare(QStringLiteral("Default"), Qt::CaseInsensitive) == 0 && !val.isEmpty())
                data.installDefaults.append(val);
        }
    }
    flushProfile();
}

bool containsDotDotSegment(QString const& path)
{
    QString normalized = path;
    normalized.replace(QLatin1Char('\\'), QLatin1Char('/'));
    QStringList const parts = normalized.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (QString const& seg : parts) {
        if (seg == QStringLiteral(".."))
            return true;
    }
    return false;
}

QString firefoxDisplayNameFromDir(QString const& dirBaseName)
{
    // Strip Mozilla random salt prefix like "m6u340vr.default-release" -> "default-release".
    qsizetype const dotIdx = dirBaseName.indexOf(QLatin1Char('.'));
    if (dotIdx > 0 && dotIdx + 1 < dirBaseName.size())
        return sanitizeFolderName(dirBaseName.mid(dotIdx + 1));
    return sanitizeFolderName(dirBaseName);
}

void discoverFirefoxRoot(
    RootSpec const& spec,
    QString const& canonicalRootDir,
    QString const& containmentRoot,
    bool sqliteAvailable,
    QVector<ImportProfile>& out,
    ImportProbeHook const& probeHook)
{
    QString const profilesIniPath = QDir(canonicalRootDir).filePath(QStringLiteral("profiles.ini"));
    if (!isWithinRoot(profilesIniPath, containmentRoot))
        return;
    if (probeHook)
        probeHook(profilesIniPath);

    ReadFileResult const profilesIni = readRegularFileUtf8(profilesIniPath, ImportLimits::kMaxIniBytes, { .noFollow = true });
    if (profilesIni.status != ReadFileStatus::Ok)
        return;

    FirefoxIniData iniData;
    parseFirefoxIniText(profilesIni.content, iniData);

    QString const installsIniPath = QDir(canonicalRootDir).filePath(QStringLiteral("installs.ini"));
    if (isWithinRoot(installsIniPath, containmentRoot)) {
        if (probeHook)
            probeHook(installsIniPath);
        ReadFileResult const installsIni = readRegularFileUtf8(installsIniPath, ImportLimits::kMaxIniBytes, { .noFollow = true });
        if (installsIni.status == ReadFileStatus::Ok)
            parseFirefoxIniText(installsIni.content, iniData);
    }

    QSet<QString> installDefaultPaths;
    for (QString const& rawDef : iniData.installDefaults) {
        if (containsDotDotSegment(rawDef))
            continue;
        QString const resolved = QDir::isAbsolutePath(rawDef)
            ? QDir::cleanPath(rawDef)
            : QDir::cleanPath(QDir(canonicalRootDir).filePath(rawDef));
        QFileInfo const fi(resolved);
        installDefaultPaths.insert(fi.canonicalFilePath().isEmpty() ? resolved : fi.canonicalFilePath());
    }

    int addedForRoot = 0;
    QSet<QString> seenProfileDirs;
    for (FirefoxIniProfile const& entry : iniData.profiles) {
        if (addedForRoot >= ImportLimits::kMaxProfilesPerRoot)
            break;
        if (entry.isRelative == QDir::isAbsolutePath(entry.rawPath) || entry.rawPath.isEmpty() || containsDotDotSegment(entry.rawPath))
            continue;

        QString const resolved = entry.isRelative
            ? QDir::cleanPath(QDir(canonicalRootDir).filePath(entry.rawPath))
            : QDir::cleanPath(entry.rawPath);
        if (containsDotDotSegment(resolved))
            continue;
        if (!isWithinRoot(resolved, containmentRoot))
            continue;

        QFileInfo const profFi(resolved);
        if (!profFi.exists() || !profFi.isDir())
            continue;
        QString const canonProfDir = profFi.canonicalFilePath().isEmpty() ? resolved : profFi.canonicalFilePath();
        if (!isWithinRoot(canonProfDir, containmentRoot))
            continue;
        if (seenProfileDirs.contains(canonProfDir))
            continue;
        seenProfileDirs.insert(canonProfDir);

        QString const placesPath = QDir(canonProfDir).filePath(QStringLiteral("places.sqlite"));
        if (!isRegularFileNoLock(placesPath, containmentRoot, probeHook))
            continue;

        QString const dirBaseName = QFileInfo(canonProfDir).fileName();
        ImportProfile prof;
        prof.sourceId = QStringLiteral("%1:%2:%3").arg(spec.browserId, canonicalRootDir, dirBaseName);
        prof.browserId = spec.browserId;
        prof.browserName = spec.displayName;
        prof.profileDirName = dirBaseName;
        prof.profileName = !entry.name.trimmed().isEmpty()
            ? sanitizeFolderName(entry.name)
            : firefoxDisplayNameFromDir(dirBaseName);
        prof.packaging = spec.packaging;
        prof.kind = ImportProfileKind::Firefox;
        prof.rootPath = canonicalRootDir;
        prof.profilePath = canonProfDir;
        prof.bookmarksPath = placesPath;

        if (!installDefaultPaths.isEmpty())
            prof.isDefault = installDefaultPaths.contains(canonProfDir);
        else
            prof.isDefault = entry.isDefaultFlag;

        if (!sqliteAvailable) {
            prof.disabledReason = QStringLiteral(
                "Firefox-style import needs Qt's SQLite driver, which this build is missing.");
        }

        out.append(std::move(prof));
        ++addedForRoot;
    }

    if (addedForRoot > 0) {
        int const startIdx = static_cast<int>(out.size()) - addedForRoot;
        bool anyDefault = false;
        for (int i = startIdx; i < out.size(); ++i) {
            if (out.at(i).isDefault) {
                anyDefault = true;
                break;
            }
        }
        if (!anyDefault)
            out[startIdx].isDefault = true;
    }
}

} // namespace

ImportEnv BrowserProfileDiscovery::systemImportEnv()
{
    ImportEnv env;
    QString home = QString::fromLocal8Bit(qgetenv("HOME")).trimmed();
    if (home.isEmpty())
        home = QDir::homePath();
    env.home = QDir::cleanPath(home);

    QString const xdgConfig = QString::fromLocal8Bit(qgetenv("XDG_CONFIG_HOME")).trimmed();
    if (!xdgConfig.isEmpty() && QDir::isAbsolutePath(xdgConfig))
        env.configHome = QDir::cleanPath(xdgConfig);
    else
        env.configHome = QDir(env.home).filePath(QStringLiteral(".config"));

    QString const xdgCache = QString::fromLocal8Bit(qgetenv("XDG_CACHE_HOME")).trimmed();
    if (!xdgCache.isEmpty() && QDir::isAbsolutePath(xdgCache))
        env.cacheHome = QDir::cleanPath(xdgCache);
    else
        env.cacheHome = QDir(env.home).filePath(QStringLiteral(".cache"));

    QString const xdgData = QString::fromLocal8Bit(qgetenv("XDG_DATA_HOME")).trimmed();
    if (!xdgData.isEmpty() && QDir::isAbsolutePath(xdgData))
        env.dataHome = QDir::cleanPath(xdgData);
    else
        env.dataHome = QDir(env.home).filePath(QStringLiteral(".local/share"));

    return env;
}

QVector<ImportProfile> BrowserProfileDiscovery::discoverProfiles(
    ImportEnv const& env,
    CancelToken const& cancel,
    ImportProbeHook const& probeHook)
{
    QVector<ImportProfile> results;
    QDeadlineTimer const deadline(ImportLimits::kDiscoveryDeadlineMs);
    QString const containmentRoot = normalizedContainmentRoot(env);
    bool const sqliteAvailable = true;

    bool hasNativeArdiaSession = false;
    if (!isCancelled(cancel) && !deadline.hasExpired())
        hasNativeArdiaSession = discoverArdiaSession(env, containmentRoot, results, probeHook);

    QSet<QString> seenRoots;
    for (RootSpec const& spec : browserRootTable()) {
        if (isCancelled(cancel) || deadline.hasExpired())
            break;

        QString const base = spec.relativeToConfig ? env.configHome : env.home;
        if (base.isEmpty())
            continue;

        QString const candidateRoot = QDir(base).filePath(spec.relPath);
        if (!isWithinRoot(candidateRoot, containmentRoot))
            continue;
        if (probeHook)
            probeHook(candidateRoot);

        QFileInfo const rootFi(candidateRoot);
        if (!rootFi.exists() || !rootFi.isDir())
            continue;

        QString const canonRoot = rootFi.canonicalFilePath().isEmpty()
            ? QDir::cleanPath(rootFi.absoluteFilePath())
            : rootFi.canonicalFilePath();
        if (!isWithinRoot(canonRoot, containmentRoot))
            continue;
        if (seenRoots.contains(canonRoot))
            continue;
        seenRoots.insert(canonRoot);

        if (spec.kind == ImportProfileKind::Chromium) {
            discoverChromiumRoot(spec, canonRoot, canonRoot, hasNativeArdiaSession, results, probeHook);
        } else if (spec.kind == ImportProfileKind::Firefox) {
            discoverFirefoxRoot(spec, canonRoot, canonRoot, sqliteAvailable, results, probeHook);
        }
    }

    return results;
}

} // namespace Ravel

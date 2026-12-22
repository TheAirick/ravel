#include "config/OnboardingManager.h"

#include "config/PrivateFolders.h"
#include "config/RavelConfig.h"
#include "config/SafeFileRead.h"
#include "model/SessionStore.h"
#include "palette/LauncherDiscovery.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJSEngine>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QVariantMap>

#include <sys/stat.h>

namespace Ravel {

namespace {

constexpr qint64 kMaxOnboardingStateBytes = 16 * 1024;

struct OnboardingLauncherSpec {
    char const* id;
    char const* name;
    char const* binary;
    bool directProvider;
    char const* commandSnippet;
};

constexpr OnboardingLauncherSpec kDistroAgnosticLaunchers[] = {
    {
        "fuzzel",
        "Fuzzel",
        "fuzzel",
        true,
        "ravel palette list --dmenu | fuzzel --dmenu --prompt 'Ravel > ' | cut -f1 | xargs -r ravel palette exec",
    },
    {
        "rofi",
        "Rofi",
        "rofi",
        true,
        "ravel palette list --dmenu | rofi -dmenu -p 'Ravel' | cut -f1 | xargs -r ravel palette exec",
    },
    {
        "wofi",
        "Wofi",
        "wofi",
        true,
        "ravel palette list --dmenu | wofi --dmenu --prompt 'Ravel' | cut -f1 | xargs -r ravel palette exec",
    },
    {
        "walker",
        "Walker",
        "walker",
        true,
        "ravel palette list --dmenu | walker --dmenu --placeholder 'Ravel > ' | cut -f1 | xargs -r ravel palette exec",
    },
    {
        "vicinae",
        "Vicinae",
        "vicinae",
        true,
        "ravel palette list --dmenu | vicinae dmenu --placeholder 'Ravel > ' | cut -f1 | xargs -r ravel palette exec",
    },
    {
        "anyrun",
        "Anyrun",
        "anyrun",
        true,
        "ravel palette list --dmenu | anyrun --plugins libstdin.so | cut -f1 | xargs -r ravel palette exec",
    },
    {
        "krunner",
        "KRunner",
        "krunner",
        true,
        "ravel palette list --json",
    },
    {
        "tofi",
        "Tofi",
        "tofi",
        true,
        "ravel palette list --dmenu | tofi --prompt-text 'Ravel > ' | cut -f1 | xargs -r ravel palette exec",
    },
    {
        "dmenu",
        "dmenu",
        "dmenu",
        false,
        "ravel palette list --dmenu | dmenu -p 'Ravel > ' | cut -f1 | xargs -r ravel palette exec",
    },
};

QString findExecutableInDirs(QString const& binaryName, QStringList const& pathDirs)
{
    if (binaryName.isEmpty() || binaryName.contains(QLatin1Char('/')))
        return {};

    for (QString const& rawDir : pathDirs) {
        QString const dir = rawDir.trimmed();
        if (dir.isEmpty())
            continue;
        QString const candidate = QDir(dir).filePath(binaryName);
        QFileInfo const info(candidate);
        if (info.exists() && info.isFile() && info.isExecutable())
            return QDir::cleanPath(info.absoluteFilePath());
    }
    return {};
}

}

OnboardingManager::OnboardingManager(QObject* parent)
    : QObject(parent)
{
    reloadStateFromDisk();
}

OnboardingManager* OnboardingManager::instance()
{
    static OnboardingManager* s_instance = new OnboardingManager(nullptr);
    return s_instance;
}

OnboardingManager* OnboardingManager::create(QQmlEngine*, QJSEngine*)
{
    auto* inst = instance();
    QJSEngine::setObjectOwnership(inst, QJSEngine::CppOwnership);
    return inst;
}

QString OnboardingManager::defaultStatePath()
{
    QString stateBase = QString::fromLocal8Bit(qgetenv("XDG_STATE_HOME")).trimmed();
    if (stateBase.isEmpty())
        stateBase = QDir::homePath() + QStringLiteral("/.local/state");
    return QDir(stateBase).filePath(QStringLiteral("ravel/onboarding.json"));
}

QVariantList OnboardingManager::detectLaunchersInPathDirs(QStringList const& pathDirs)
{
    QVariantList found;
    for (OnboardingLauncherSpec const& spec : kDistroAgnosticLaunchers) {
        QString const program = findExecutableInDirs(QString::fromLatin1(spec.binary), pathDirs);
        if (program.isEmpty())
            continue;
        QVariantMap item;
        item.insert(QStringLiteral("id"), QString::fromLatin1(spec.id));
        item.insert(QStringLiteral("name"), QString::fromLatin1(spec.name));
        item.insert(QStringLiteral("program"), program);
        item.insert(QStringLiteral("directProvider"), spec.directProvider);
        item.insert(QStringLiteral("commandSnippet"), QString::fromLatin1(spec.commandSnippet));
        found.append(item);
    }
    return found;
}

QString OnboardingManager::stateFilePath() const
{
    return m_statePathOverride.has_value() ? *m_statePathOverride : defaultStatePath();
}

QString OnboardingManager::effectiveConfigPath() const
{
    return m_configPathOverride.has_value() ? *m_configPathOverride : RavelConfig::defaultConfigPath();
}

QString OnboardingManager::effectiveSessionPath() const
{
    return m_sessionPathOverride.has_value() ? *m_sessionPathOverride : SessionStore::defaultSessionPath();
}

bool OnboardingManager::reloadStateFromDisk()
{
    bool nextCompleted = false;
    ReadFileResult const read = readRegularFileUtf8(stateFilePath(), kMaxOnboardingStateBytes);
    if (read.status == ReadFileStatus::Ok) {
        QJsonParseError err {};
        QJsonDocument const doc = QJsonDocument::fromJson(read.rawBytes, &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            QJsonObject const obj = doc.object();
            bool const completed = obj.value(QStringLiteral("completed")).toBool(false);
            int const version = obj.value(QStringLiteral("version")).toInt(0);
            if (completed && version >= kOnboardingSchemaVersion)
                nextCompleted = true;
        }
    }

    if (m_completed != nextCompleted) {
        m_completed = nextCompleted;
        emit completedChanged();
    }
    return m_completed;
}

bool OnboardingManager::shouldAutoShow() const
{
    if (m_completed)
        return false;
    // Do NOT interrupt existing users who already have config.toml or session.json on disk.
    if (QFileInfo::exists(effectiveConfigPath()))
        return false;
    if (QFileInfo::exists(effectiveSessionPath()))
        return false;
    return true;
}

void OnboardingManager::refreshDetectedLaunchers()
{
    QStringList const dirs = m_pathDirsOverride.has_value()
        ? *m_pathDirsOverride
        : LauncherDiscovery::systemPathDirs();
    QVariantList const next = detectLaunchersInPathDirs(dirs);
    if (m_detectedLaunchers != next) {
        m_detectedLaunchers = next;
        emit detectedLaunchersChanged();
    }
}

void OnboardingManager::openWizard()
{
    refreshDetectedLaunchers();
    if (!m_open) {
        m_open = true;
        emit openChanged();
    }
}

bool OnboardingManager::persistCompletedState()
{
    QString const path = stateFilePath();
    QString const dirPath = QFileInfo(path).absolutePath();
    if (dirPath.isEmpty())
        return false;

    if (!makePrivateFolder(dirPath))
        return false;
    ::chmod(QFile::encodeName(dirPath).constData(), 0700);

    QJsonObject obj;
    obj.insert(QStringLiteral("completed"), true);
    obj.insert(QStringLiteral("version"), kOnboardingSchemaVersion);
    QByteArray const jsonBytes = QJsonDocument(obj).toJson(QJsonDocument::Compact) + '\n';

    QSaveFile sf(path);
    if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    if (sf.write(jsonBytes) != jsonBytes.size()) {
        sf.cancelWriting();
        return false;
    }
    if (!sf.commit())
        return false;

    ::chmod(QFile::encodeName(path).constData(), 0600);
    return true;
}

bool OnboardingManager::completeWizard()
{
    bool const persisted = persistCompletedState();
    if (!m_completed) {
        m_completed = true;
        emit completedChanged();
    }
    if (m_open) {
        m_open = false;
        emit openChanged();
    }
    return persisted;
}

bool OnboardingManager::skipWizard()
{
    return completeWizard();
}

void OnboardingManager::setPathsForTesting(
    QString const& statePath,
    QString const& configPath,
    QString const& sessionPath)
{
    m_statePathOverride = statePath;
    m_configPathOverride = configPath;
    m_sessionPathOverride = sessionPath;
    reloadStateFromDisk();
    emit statePathChanged();
}

void OnboardingManager::setPathDirsForTesting(QStringList const& pathDirs)
{
    m_pathDirsOverride = pathDirs;
    refreshDetectedLaunchers();
}

void OnboardingManager::clearTestingOverrides()
{
    m_statePathOverride.reset();
    m_configPathOverride.reset();
    m_sessionPathOverride.reset();
    m_pathDirsOverride.reset();
    if (m_open) {
        m_open = false;
        emit openChanged();
    }
    reloadStateFromDisk();
    emit statePathChanged();
}

}

#include "config/OnboardingManager.h"

#include "config/PrivateFolders.h"
#include "config/RavelConfig.h"
#include "config/SafeFileRead.h"
#include "model/SessionStore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJSEngine>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

#include <algorithm>
#include <sys/stat.h>
#include <utility>

namespace Ravel {

namespace {

constexpr qint64 kMaxOnboardingStateBytes = 16 * 1024;
constexpr int kMaxNameChars = 80;
constexpr int kMaxNames = 20;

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
    bool completed = false, unfinished = false;
    int step = 0;
    QVariantList seen;
    QStringList from;
    QString connected;
    QVariantMap before;
    ReadFileResult const read = readRegularFileUtf8(stateFilePath(), kMaxOnboardingStateBytes);
    if (read.status == ReadFileStatus::Ok) {
        QJsonObject const obj = QJsonDocument::fromJson(read.rawBytes).object();
        if (obj.value(QStringLiteral("version")).toInt(0) >= kOnboardingSchemaVersion) {
            completed = obj.value(QStringLiteral("completed")).toBool(false);
            unfinished = !completed && obj.contains(QStringLiteral("step"));
            before = obj.value(QStringLiteral("before")).toObject().toVariantMap();
        }
        if (unfinished) {
            step = std::clamp(obj.value(QStringLiteral("step")).toInt(0), 0, kLastStep);
            for (int k = 1; k <= kLastStep; ++k) {
                if (obj.value(QStringLiteral("seen")).toArray().contains(k))
                    seen.append(k);
            }
            for (QJsonValue const name : obj.value(QStringLiteral("brought_from")).toArray()) {
                if (from.size() < kMaxNames && !name.toString().isEmpty())
                    from.append(name.toString().left(kMaxNameChars));
            }
            connected = obj.value(QStringLiteral("connected")).toString().left(kMaxNameChars);
        }
    }
    m_unfinished = unfinished;
    m_step = step;
    m_seen = seen;
    m_broughtFrom = from;
    m_connected = connected;
    m_before = before;
    emit progressChanged();
    if (m_completed != completed) {
        m_completed = completed;
        emit completedChanged();
    }
    return m_completed;
}

bool OnboardingManager::shouldAutoShow() const
{
    if (m_completed)
        return false;
    // Closed halfway: its own choices have made a config.toml by now, so that says nothing.
    if (m_unfinished)
        return true;
    // Never in the way of someone who has used Ravel before.
    return !QFileInfo::exists(effectiveConfigPath()) && !QFileInfo::exists(effectiveSessionPath());
}

void OnboardingManager::waitForMainWindow()
{
    if (m_unfinished || !shouldAutoShow())
        return;
    m_unfinished = true;
    writeState();
}

void OnboardingManager::show()
{
    if (m_open)
        return;
    m_again = m_completed || !shouldAutoShow();
    m_forgetBeforeOnceSaved = false;
    if (m_again) {
        m_step = 0;
        m_seen.clear();
        m_broughtFrom.clear();
        m_connected.clear();
        emit progressChanged();
    }
    setJustFinished(false);
    m_open = true;
    emit openChanged();
}

void OnboardingManager::keepBefore(QVariantMap const& before)
{
    m_before = before;
    emit progressChanged();
}

bool OnboardingManager::saveProgress(int step, QVariantList const& seen, QStringList const& broughtFrom, QString const& connected)
{
    m_step = std::clamp(step, 0, kLastStep);
    m_seen = seen;
    m_broughtFrom = broughtFrom;
    m_connected = connected;
    emit progressChanged();
    if (m_again) // looking at it again: no place to come back to, but maybe something to put back
        return m_before.isEmpty() || writeState();
    m_unfinished = true;
    return writeState();
}

bool OnboardingManager::complete(bool settingsSaved)
{
    if (settingsSaved) {
        m_before.clear(); // from here on, what is set is what they chose
    } else {
        m_forgetBeforeOnceSaved = true;
        connect(RavelConfig::instance(), &RavelConfig::configSaved, this, [this] {
            if (!std::exchange(m_forgetBeforeOnceSaved, false))
                return;
            m_before.clear();
            writeState();
        }, Qt::SingleShotConnection);
    }
    m_unfinished = false;
    if (!m_completed) {
        m_completed = true;
        emit completedChanged();
    }
    return writeState();
}

void OnboardingManager::close()
{
    if (!m_open)
        return;
    m_open = false;
    emit openChanged();
}

void OnboardingManager::setJustFinished(bool justFinished)
{
    if (m_justFinished == justFinished)
        return;
    m_justFinished = justFinished;
    emit justFinishedChanged();
}

bool OnboardingManager::writeState() const
{
    if (!m_persistenceEnabled)
        return true;
    QString const path = stateFilePath();
    QString const dirPath = QFileInfo(path).absolutePath();
    if (dirPath.isEmpty() || !makePrivateFolder(dirPath))
        return false;
    ::chmod(QFile::encodeName(dirPath).constData(), 0700);

    QJsonObject obj {
        { QStringLiteral("completed"), m_completed },
        { QStringLiteral("version"), kOnboardingSchemaVersion },
    };
    if (m_unfinished) {
        obj.insert(QStringLiteral("step"), m_step);
        obj.insert(QStringLiteral("seen"), QJsonArray::fromVariantList(m_seen));
        obj.insert(QStringLiteral("brought_from"), QJsonArray::fromStringList(m_broughtFrom));
        obj.insert(QStringLiteral("connected"), m_connected);
    }
    if (!m_before.isEmpty())
        obj.insert(QStringLiteral("before"), QJsonObject::fromVariantMap(m_before));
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

void OnboardingManager::setPathsForTesting(
    QString const& statePath,
    QString const& configPath,
    QString const& sessionPath)
{
    m_statePathOverride = statePath;
    m_configPathOverride = configPath;
    m_sessionPathOverride = sessionPath;
    reloadStateFromDisk();
}

void OnboardingManager::clearTestingOverrides()
{
    m_statePathOverride.reset();
    m_configPathOverride.reset();
    m_sessionPathOverride.reset();
    close();
    reloadStateFromDisk();
}

}

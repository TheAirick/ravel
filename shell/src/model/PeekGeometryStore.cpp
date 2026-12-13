#include "model/PeekGeometryStore.h"

#include "model/SessionStore.h"

#include <QDir>
#include <QJsonObject>
#include <QStandardPaths>

#include <algorithm>
#include <cmath>

namespace Ravel {

PeekGeometryStore::PeekGeometryStore(QObject* parent)
    : QObject(parent)
{
    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(250);
    connect(&m_saveTimer, &QTimer::timeout, this, [this]() {
        if (m_persistenceEnabled && m_dirty)
            saveNow();
    });
}

PeekGeometryStore::~PeekGeometryStore()
{
    if (m_persistenceEnabled && m_dirty)
        saveNow();
}

QString PeekGeometryStore::defaultGeometryPath()
{
    QString stateHome = qEnvironmentVariable("XDG_STATE_HOME").trimmed();
    if (stateHome.isEmpty())
        stateHome = QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation).trimmed();
    if (stateHome.isEmpty())
        stateHome = QDir::homePath() + QStringLiteral("/.local/state");
    return QDir(stateHome).filePath(QStringLiteral("ravel/peek-geometry.json"));
}

int PeekGeometryStore::maxWidthForScreen(int screenWidth)
{
    if (screenWidth > 0) {
        int const screenCap = static_cast<int>(std::lround(static_cast<double>(screenWidth) * 0.75));
        return std::max(kMinWidth, std::min(kMaxWidth, screenCap));
    }
    return kMaxWidth;
}

int PeekGeometryStore::maxHeightForScreen(int screenHeight)
{
    if (screenHeight > 0) {
        int const screenCap = static_cast<int>(std::lround(static_cast<double>(screenHeight) * 0.75));
        return std::max(kMinHeight, std::min(kMaxHeight, screenCap));
    }
    return kMaxHeight;
}

int PeekGeometryStore::clampWidth(int width, int screenWidth)
{
    return std::clamp(width, kMinWidth, maxWidthForScreen(screenWidth));
}

int PeekGeometryStore::clampHeight(int height, int screenHeight)
{
    return std::clamp(height, kMinHeight, maxHeightForScreen(screenHeight));
}

void PeekGeometryStore::setPersistenceEnabled(bool enabled)
{
    if (m_persistenceEnabled == enabled)
        return;
    m_persistenceEnabled = enabled;
    if (!m_persistenceEnabled) {
        m_saveTimer.stop();
        m_dirty = false;
    }
    emit persistenceEnabledChanged();
}

QString PeekGeometryStore::geometryPath() const
{
    if (!m_pathOverride.isEmpty())
        return m_pathOverride;
    return defaultGeometryPath();
}

void PeekGeometryStore::setGeometryPathForTesting(QString const& path)
{
    m_pathOverride = path;
}

bool PeekGeometryStore::load()
{
    if (!m_persistenceEnabled && m_pathOverride.isEmpty())
        return false;

    QJsonObject root;
    if (!SessionStore::loadJsonFromFile(geometryPath(), root))
        return false;

    int const nextW = clampWidth(root.value(QStringLiteral("width")).toInt(kDefaultWidth));
    int const nextH = clampHeight(root.value(QStringLiteral("height")).toInt(kDefaultHeight));

    bool const changed = (nextW != m_width || nextH != m_height);
    m_width = nextW;
    m_height = nextH;
    m_dirty = false;
    if (changed)
        emit geometryChanged();
    return true;
}

bool PeekGeometryStore::saveNow()
{
    m_saveTimer.stop();
    if (!m_persistenceEnabled && m_pathOverride.isEmpty())
        return false;

    QJsonObject root;
    root.insert(QStringLiteral("version"), kSchemaVersion);
    root.insert(QStringLiteral("width"), m_width);
    root.insert(QStringLiteral("height"), m_height);

    bool const ok = SessionStore::saveJsonToFile(geometryPath(), root);
    if (ok)
        m_dirty = false;
    return ok;
}

void PeekGeometryStore::recordSize(int width, int height, int screenWidth, int screenHeight)
{
    int const nextW = clampWidth(width, screenWidth);
    int const nextH = clampHeight(height, screenHeight);

    bool const changed = (nextW != m_width || nextH != m_height);
    m_width = nextW;
    m_height = nextH;

    if (changed) {
        emit geometryChanged();
        if (m_persistenceEnabled) {
            m_dirty = true;
            m_saveTimer.start();
        }
    }
}

void PeekGeometryStore::resetToDefaults()
{
    bool const changed = (m_width != kDefaultWidth || m_height != kDefaultHeight);
    m_width = kDefaultWidth;
    m_height = kDefaultHeight;
    if (changed) {
        emit geometryChanged();
        if (m_persistenceEnabled) {
            m_dirty = true;
            m_saveTimer.start();
        }
    }
}

}

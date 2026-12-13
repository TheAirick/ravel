#include "media/PipGeometryStore.h"

#include "model/SessionStore.h"

#include <QDir>
#include <QJsonObject>
#include <QStandardPaths>

#include <algorithm>

namespace Ravel {

PipGeometryStore::PipGeometryStore(QObject* parent)
    : QObject(parent)
{
    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(250);
    connect(&m_saveTimer, &QTimer::timeout, this, [this]() {
        if (m_persistenceEnabled && m_dirty)
            saveNow();
    });
}

PipGeometryStore::~PipGeometryStore()
{
    if (m_persistenceEnabled && m_dirty)
        saveNow();
}

QString PipGeometryStore::defaultGeometryPath()
{
    QString stateHome = qEnvironmentVariable("XDG_STATE_HOME").trimmed();
    if (stateHome.isEmpty())
        stateHome = QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation).trimmed();
    if (stateHome.isEmpty())
        stateHome = QDir::homePath() + QStringLiteral("/.local/state");
    return QDir(stateHome).filePath(QStringLiteral("ravel/pip-geometry.json"));
}

int PipGeometryStore::clampWidth(int width)
{
    return std::clamp(width, kMinWidth, kMaxWidth);
}

int PipGeometryStore::clampHeight(int height)
{
    return std::clamp(height, kMinHeight, kMaxHeight);
}

void PipGeometryStore::setPersistenceEnabled(bool enabled)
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

QString PipGeometryStore::geometryPath() const
{
    if (!m_pathOverride.isEmpty())
        return m_pathOverride;
    return defaultGeometryPath();
}

void PipGeometryStore::setGeometryPathForTesting(QString const& path)
{
    m_pathOverride = path;
}

bool PipGeometryStore::load()
{
    if (!m_persistenceEnabled && m_pathOverride.isEmpty())
        return false;

    QJsonObject root;
    if (!SessionStore::loadJsonFromFile(geometryPath(), root))
        return false;

    int const nextW = clampWidth(root.value(QStringLiteral("width")).toInt(kDefaultWidth));
    int const nextH = clampHeight(root.value(QStringLiteral("height")).toInt(kDefaultHeight));
    int const nextX = root.value(QStringLiteral("x")).toInt(0);
    int const nextY = root.value(QStringLiteral("y")).toInt(0);
    bool const nextUserPos = root.value(QStringLiteral("userPositioned")).toBool(false);

    bool const changed = (nextW != m_width || nextH != m_height || nextX != m_x || nextY != m_y || nextUserPos != m_userPositioned);
    m_width = nextW;
    m_height = nextH;
    m_x = nextX;
    m_y = nextY;
    m_userPositioned = nextUserPos;
    m_dirty = false;
    if (changed)
        emit geometryChanged();
    return true;
}

bool PipGeometryStore::saveNow()
{
    m_saveTimer.stop();
    if (!m_persistenceEnabled && m_pathOverride.isEmpty())
        return false;

    QJsonObject root;
    root.insert(QStringLiteral("version"), kSchemaVersion);
    root.insert(QStringLiteral("width"), m_width);
    root.insert(QStringLiteral("height"), m_height);
    root.insert(QStringLiteral("x"), m_x);
    root.insert(QStringLiteral("y"), m_y);
    root.insert(QStringLiteral("userPositioned"), m_userPositioned);

    bool const ok = SessionStore::saveJsonToFile(geometryPath(), root);
    if (ok)
        m_dirty = false;
    return ok;
}

void PipGeometryStore::recordGeometry(int x, int y, int width, int height, bool markUserPositioned)
{
    int const nextW = clampWidth(width);
    int const nextH = clampHeight(height);
    // On Wayland xdg-shell, compositors intentionally hide global top-level window coordinates
    // from clients, so Qt reports (0, 0) even after startSystemMove(). Only persist x/y when
    // the platform actually reports non-zero coordinates (e.g. X11 or coordinate-aware compositors),
    // while ALWAYS persisting width and height faithfully across reopens.
    bool const hasRealCoords = (x != 0 || y != 0);
    bool const nextUserPos = m_userPositioned || (markUserPositioned && hasRealCoords);
    int const nextX = (markUserPositioned && hasRealCoords) ? x : m_x;
    int const nextY = (markUserPositioned && hasRealCoords) ? y : m_y;

    bool const changed = (nextW != m_width || nextH != m_height || nextX != m_x || nextY != m_y || nextUserPos != m_userPositioned);
    m_width = nextW;
    m_height = nextH;
    m_x = nextX;
    m_y = nextY;
    m_userPositioned = nextUserPos;

    if (changed) {
        emit geometryChanged();
        if (m_persistenceEnabled) {
            m_dirty = true;
            m_saveTimer.start();
        }
    }
}

void PipGeometryStore::resetToDefaults()
{
    bool const changed = (m_width != kDefaultWidth || m_height != kDefaultHeight || m_x != 0 || m_y != 0 || m_userPositioned);
    m_width = kDefaultWidth;
    m_height = kDefaultHeight;
    m_x = 0;
    m_y = 0;
    m_userPositioned = false;
    if (changed) {
        emit geometryChanged();
        if (m_persistenceEnabled) {
            m_dirty = true;
            m_saveTimer.start();
        }
    }
}

}

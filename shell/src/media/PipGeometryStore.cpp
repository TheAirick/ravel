#include "media/PipGeometryStore.h"

#include "model/SessionStore.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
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

    QString const path = geometryPath();
    if (path.trimmed().isEmpty())
        return false;

    QFile file(path);
    if (!file.exists() || !file.open(QIODevice::ReadOnly))
        return false;

    QByteArray const bytes = file.readAll();
    if (bytes.trimmed().isEmpty())
        return false;

    QJsonParseError parseError {};
    QJsonDocument const doc = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject())
        return false;

    QJsonObject const root = doc.object();
    int const version = root.value(QStringLiteral("version")).toInt(-1);
    if (version != 1 && version != kSchemaVersion)
        return false;

    int const nextW = clampWidth(root.value(QStringLiteral("width")).toInt(kDefaultWidth));
    int const nextH = clampHeight(root.value(QStringLiteral("height")).toInt(kDefaultHeight));
    int const nextX = root.value(QStringLiteral("x")).toInt(0);
    int const nextY = root.value(QStringLiteral("y")).toInt(0);
    bool const nextUserPos = root.value(QStringLiteral("userPositioned")).toBool(false);
    // Legacy v1 files (and older layer-margins files) have no Hyprland global coordinate tag.
    // Preserve their saved width/height while leaving positionSpace empty so Hyprland IPC
    // opens PiP cleanly at the default bottom-right corner of the active monitor until dragged.
    QString const rawSpace = root.value(QStringLiteral("positionSpace")).toString().trimmed();
    QString const nextSpace = (version >= 2 && nextUserPos
                               && (rawSpace == QLatin1String(kPositionSpaceHyprlandGlobal)
                                   || rawSpace == QLatin1String(kPositionSpaceWindowCoords)))
        ? rawSpace
        : QString();

    bool const changed = (nextW != m_width || nextH != m_height || nextX != m_x || nextY != m_y
        || nextUserPos != m_userPositioned || nextSpace != m_positionSpace);
    m_width = nextW;
    m_height = nextH;
    m_x = nextX;
    m_y = nextY;
    m_userPositioned = nextUserPos;
    m_positionSpace = nextSpace;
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
    if (!m_positionSpace.isEmpty())
        root.insert(QStringLiteral("positionSpace"), m_positionSpace);

    bool const ok = SessionStore::saveJsonToFile(geometryPath(), root);
    if (ok)
        m_dirty = false;
    return ok;
}

void PipGeometryStore::recordGeometry(
    int x,
    int y,
    int width,
    int height,
    bool markUserPositioned,
    QString const& positionSpace)
{
    int const nextW = clampWidth(width);
    int const nextH = clampHeight(height);
    // On Wayland xdg-shell, compositors intentionally hide global top-level window coordinates
    // from clients (and may report output origins like (0, 1080) rather than dragged positions).
    // Only record x/y + positionSpace when the caller explicitly provides real coordinates for a
    // known space ("hyprland-global" or "window-coords"), while ALWAYS persisting width and height.
    // For "hyprland-global", (0, 0) is a valid compositor global origin; for untagged/window-coords,
    // reject fake (0, 0) coordinates.
    QString const normalizedSpace = positionSpace.trimmed();
    bool const isHyprlandGlobal = (normalizedSpace == QLatin1String(kPositionSpaceHyprlandGlobal));
    bool const hasRealCoords = isHyprlandGlobal || (x != 0 || y != 0);
    bool const recordPos = markUserPositioned && hasRealCoords;
    QString const effectiveSpace = recordPos
        ? (normalizedSpace.isEmpty() ? QString::fromLatin1(kPositionSpaceWindowCoords) : normalizedSpace)
        : m_positionSpace;
    bool const nextUserPos = m_userPositioned || recordPos;
    int const nextX = recordPos ? x : m_x;
    int const nextY = recordPos ? y : m_y;

    bool const changed = (nextW != m_width || nextH != m_height || nextX != m_x || nextY != m_y
        || nextUserPos != m_userPositioned || effectiveSpace != m_positionSpace);
    m_width = nextW;
    m_height = nextH;
    m_x = nextX;
    m_y = nextY;
    m_userPositioned = nextUserPos;
    m_positionSpace = effectiveSpace;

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
    bool const changed = (m_width != kDefaultWidth || m_height != kDefaultHeight
        || m_x != 0 || m_y != 0 || m_userPositioned || !m_positionSpace.isEmpty());
    m_width = kDefaultWidth;
    m_height = kDefaultHeight;
    m_x = 0;
    m_y = 0;
    m_userPositioned = false;
    m_positionSpace.clear();
    if (changed) {
        emit geometryChanged();
        if (m_persistenceEnabled) {
            m_dirty = true;
            m_saveTimer.start();
        }
    }
}

}

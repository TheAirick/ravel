#pragma once

#include <QObject>
#include <QQmlEngine>
#include <QString>
#include <QTimer>

namespace Ravel {

// Atomic XDG state persistence for the floating Picture-in-Picture window geometry
// (~/.local/state/ravel/pip-geometry.json). Disabled completely when persistenceEnabled
// is false (e.g. RAVEL_NO_SESSION=1, --temporary-profile, --smoke-test, --render-check)
// so automated runs never touch the user's live state files.
class PipGeometryStore : public QObject {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(bool persistenceEnabled READ persistenceEnabled WRITE setPersistenceEnabled NOTIFY persistenceEnabledChanged)
    Q_PROPERTY(int width READ width NOTIFY geometryChanged)
    Q_PROPERTY(int height READ height NOTIFY geometryChanged)
    Q_PROPERTY(int x READ x NOTIFY geometryChanged)
    Q_PROPERTY(int y READ y NOTIFY geometryChanged)
    Q_PROPERTY(bool userPositioned READ userPositioned NOTIFY geometryChanged)
    Q_PROPERTY(QString positionSpace READ positionSpace NOTIFY geometryChanged)
    Q_PROPERTY(bool hasHyprlandGlobalPosition READ hasHyprlandGlobalPosition NOTIFY geometryChanged)

public:
    static constexpr int kSchemaVersion = 2;
    static constexpr char const* kPositionSpaceHyprlandGlobal = "hyprland-global";
    static constexpr char const* kPositionSpaceWindowCoords = "window-coords";
    static constexpr int kDefaultWidth = 420;
    static constexpr int kDefaultHeight = 236;
    static constexpr int kMinWidth = 280;
    static constexpr int kMaxWidth = 1600;
    static constexpr int kMinHeight = 158;
    static constexpr int kMaxHeight = 900;

    explicit PipGeometryStore(QObject* parent = nullptr);
    ~PipGeometryStore() override;

    static QString defaultGeometryPath();
    static int clampWidth(int width);
    static int clampHeight(int height);

    bool persistenceEnabled() const { return m_persistenceEnabled; }
    void setPersistenceEnabled(bool enabled);

    int width() const { return m_width; }
    int height() const { return m_height; }
    int x() const { return m_x; }
    int y() const { return m_y; }
    bool userPositioned() const { return m_userPositioned; }
    QString positionSpace() const { return m_positionSpace; }
    bool hasHyprlandGlobalPosition() const
    {
        return m_userPositioned && m_positionSpace == QLatin1String(kPositionSpaceHyprlandGlobal);
    }

    Q_INVOKABLE QString geometryPath() const;
    void setGeometryPathForTesting(QString const& path);
    Q_INVOKABLE bool load();
    Q_INVOKABLE bool saveNow();
    Q_INVOKABLE void recordGeometry(
        int x,
        int y,
        int width,
        int height,
        bool markUserPositioned,
        QString const& positionSpace = QString());
    Q_INVOKABLE void resetToDefaults();

signals:
    void persistenceEnabledChanged();
    void geometryChanged();

private:
    QString m_pathOverride;
    bool m_writeProtectedForNewerVersion { false };
    bool m_persistenceEnabled { false };
    int m_width { kDefaultWidth };
    int m_height { kDefaultHeight };
    int m_x { 0 };
    int m_y { 0 };
    bool m_userPositioned { false };
    QString m_positionSpace;
    bool m_dirty { false };
    QTimer m_saveTimer;
};

}

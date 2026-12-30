#pragma once

#include <QObject>
#include <QQmlEngine>
#include <QString>
#include <QTimer>

namespace Ravel {

// Atomic XDG state persistence for the Little Arc floating Peek window size
// (~/.local/state/ravel/peek-geometry.json). Disabled completely when persistenceEnabled
// is false (e.g. RAVEL_NO_SESSION=1, --temporary-profile, --smoke-test, --render-check)
// so automated runs never touch the user's live state files.
class PeekGeometryStore : public QObject {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(bool persistenceEnabled READ persistenceEnabled WRITE setPersistenceEnabled NOTIFY persistenceEnabledChanged)
    Q_PROPERTY(int width READ width NOTIFY geometryChanged)
    Q_PROPERTY(int height READ height NOTIFY geometryChanged)

public:
    static constexpr int kSchemaVersion = 1;
    static constexpr int kDefaultWidth = 960;
    static constexpr int kDefaultHeight = 680;
    static constexpr int kMinWidth = 480;
    static constexpr int kMinHeight = 360;
    static constexpr int kMaxWidth = 1440;
    static constexpr int kMaxHeight = 1000;

    explicit PeekGeometryStore(QObject* parent = nullptr);
    ~PeekGeometryStore() override;

    static QString defaultGeometryPath();
    static int maxWidthForScreen(int screenWidth);
    static int maxHeightForScreen(int screenHeight);
    static int clampWidth(int width, int screenWidth = 0);
    static int clampHeight(int height, int screenHeight = 0);

    bool persistenceEnabled() const { return m_persistenceEnabled; }
    void setPersistenceEnabled(bool enabled);

    int width() const { return m_width; }
    int height() const { return m_height; }

    Q_INVOKABLE QString geometryPath() const;
    void setGeometryPathForTesting(QString const& path);
    Q_INVOKABLE bool load();
    Q_INVOKABLE bool saveNow();
    Q_INVOKABLE void recordSize(int width, int height, int screenWidth = 0, int screenHeight = 0);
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
    bool m_dirty { false };
    QTimer m_saveTimer;
};

}

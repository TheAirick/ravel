#pragma once

#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QWindow>

namespace Ravel {

// Truly passive window-level pointer observer (installEventFilter returning false on every event).
// Unlike a QML HoverHandler placed on a higher-z sibling overlay (which short-circuits Qt Quick
// hover delivery to lower siblings like RavelWebViewItem), this observer never consumes, blocks,
// or interferes with hover or cursor delivery for any item in the scene.
class WindowPointerTracker : public QObject {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(QWindow* targetWindow READ targetWindow WRITE setTargetWindow NOTIFY targetWindowChanged)
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY enabledChanged)
    Q_PROPERTY(bool trackKeyRepeat READ trackKeyRepeat WRITE setTrackKeyRepeat NOTIFY trackKeyRepeatChanged)
    Q_PROPERTY(bool hovered READ hovered NOTIFY hoveredChanged)
    Q_PROPERTY(qreal pointerX READ pointerX NOTIFY pointerChanged)
    Q_PROPERTY(qreal pointerY READ pointerY NOTIFY pointerChanged)

public:
    explicit WindowPointerTracker(QObject* parent = nullptr);
    ~WindowPointerTracker() override;

    QWindow* targetWindow() const { return m_targetWindow.data(); }
    void setTargetWindow(QWindow* window);

    bool enabled() const { return m_enabled; }
    void setEnabled(bool enabled);

    bool trackKeyRepeat() const { return m_trackKeyRepeat; }
    void setTrackKeyRepeat(bool track);
    Q_INVOKABLE bool isLastKeyAutoRepeat() const { return m_lastKeyAutoRepeat; }

    bool hovered() const { return m_hovered; }
    qreal pointerX() const { return m_pointerX; }
    qreal pointerY() const { return m_pointerY; }

signals:
    void targetWindowChanged();
    void enabledChanged();
    void trackKeyRepeatChanged();
    void hoveredChanged();
    void pointerChanged();
    void pointerMoved(qreal x, qreal y);
    void keyPressed(int key, int modifiers);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void updatePosition(qreal x, qreal y);
    void setHoveredInternal(bool hovered);
    void syncAppFilter();

    QPointer<QWindow> m_targetWindow;
    bool m_enabled { true };
    bool m_trackKeyRepeat { false };
    bool m_appFilterInstalled { false };
    bool m_lastKeyAutoRepeat { false };
    bool m_hovered { false };
    qreal m_pointerX { -1.0 };
    qreal m_pointerY { -1.0 };
};

}

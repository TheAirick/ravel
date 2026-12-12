#pragma once

#include <AK/OwnPtr.h>

#include <QColor>
#include <QImage>
#include <QPointF>
#include <QQmlEngine>
#include <QQuickItem>
#include <QString>

namespace Ravel {

class RavelPageView;

class RavelWebViewItem : public QQuickItem {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(QString url READ url NOTIFY urlChanged)
    Q_PROPERTY(QString title READ title NOTIFY titleChanged)
    Q_PROPERTY(QString hoveredUrl READ hoveredUrl NOTIFY hoveredUrlChanged)
    Q_PROPERTY(bool isLoading READ isLoading NOTIFY isLoadingChanged)
    Q_PROPERTY(bool canGoBack READ canGoBack NOTIFY canGoBackChanged)
    Q_PROPERTY(bool canGoForward READ canGoForward NOTIFY canGoForwardChanged)
    Q_PROPERTY(bool hasFrame READ hasFrame NOTIFY hasFrameChanged)
    Q_PROPERTY(QString initialUrl READ initialUrl WRITE setInitialUrl NOTIFY initialUrlChanged)

public:
    explicit RavelWebViewItem(QQuickItem* parent = nullptr);
    ~RavelWebViewItem() override;

    QString url() const { return m_url; }
    QString title() const { return m_title; }
    QString hoveredUrl() const { return m_hoveredUrl; }
    bool isLoading() const { return m_isLoading; }
    bool canGoBack() const { return m_canGoBack; }
    bool canGoForward() const { return m_canGoForward; }
    bool hasFrame() const { return m_hasFrame; }
    QImage const& lastFrameImage() const { return m_frameImage; }

    QString initialUrl() const { return m_initialUrl; }
    void setInitialUrl(QString const& url);

    Q_INVOKABLE void loadUrl(QString const& url);
    Q_INVOKABLE void loadHtml(QString const& html);
    Q_INVOKABLE void loadStartPage();
    Q_INVOKABLE void goBack();
    Q_INVOKABLE void goForward();
    Q_INVOKABLE void reload();
    Q_INVOKABLE void stopLoading();

    void shutdown();

    static QString startPageHtml();

signals:
    void urlChanged();
    void titleChanged();
    void hoveredUrlChanged();
    void isLoadingChanged();
    void canGoBackChanged();
    void canGoForwardChanged();
    void hasFrameChanged();
    void initialUrlChanged();
    void loadFinished(QString const& url);
    void framePainted(int width, int height);

protected:
    void componentComplete() override;
    QSGNode* updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData* data) override;
    void geometryChange(QRectF const& newGeometry, QRectF const& oldGeometry) override;
    void itemChange(ItemChange change, ItemChangeData const& value) override;

    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void hoverMoveEvent(QHoverEvent* event) override;
    void hoverLeaveEvent(QHoverEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void inputMethodEvent(QInputMethodEvent* event) override;

private:
    friend class RavelPageView;

    void ensurePageView();
    void syncViewportGeometry();
    void syncWindowConnections(QQuickWindow* window);
    void handleFrameReady();
    void setCanGoBack(bool value);
    void setCanGoForward(bool value);
    void updateCursorFromLadybird(int standardCursor);

    OwnPtr<RavelPageView> m_pageView;

    QString m_url;
    QString m_title;
    QString m_hoveredUrl;
    QString m_initialUrl;
    QString m_pendingUrl;
    QString m_pendingHtml;
    bool m_isLoading { false };
    bool m_canGoBack { false };
    bool m_canGoForward { false };
    bool m_hasFrame { false };
    bool m_showingStartPage { false };

    QColor m_backgroundColor { QColor(0x11, 0x13, 0x18) };
    QImage m_frameImage;
    double m_frameDevicePixelRatio { 1.0 };
    bool m_frameDirty { false };

    quint64 m_lastClickTimestamp { 0 };
    QPointF m_lastClickPosition;
    int m_clickCount { 0 };
    QMetaObject::Connection m_screenChangedConnection;
};

}

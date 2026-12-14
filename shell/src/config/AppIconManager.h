#pragma once

#include <QIcon>
#include <QObject>
#include <QQmlEngine>
#include <QString>
#include <QTimer>
#include <QUrl>

namespace Ravel {

class RavelConfig;

class AppIconManager : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(QString variant READ variant NOTIFY changed)
    Q_PROPERTY(QUrl iconSource READ iconSource NOTIFY changed)
    Q_PROPERTY(QString desktopStatus READ desktopStatus NOTIFY changed)
    Q_PROPERTY(QString desktopStatusText READ desktopStatusText NOTIFY changed)

public:
    explicit AppIconManager(QObject* parent);
    ~AppIconManager() override = default;

    static AppIconManager* instance();
    static AppIconManager* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    void bind(RavelConfig* cfg, bool desktopWritesAllowed);

    QString variant() const { return m_variant; }
    QUrl iconSource() const;
    QString desktopStatus() const { return m_desktopStatus; }
    QString desktopStatusText() const { return m_desktopStatusText; }

    Q_INVOKABLE QUrl previewSource(QString const& variant) const;
    Q_INVOKABLE void applyNow();

    static QIcon iconFor(QString const& variant);

signals:
    void changed();

private:
    void handleConfigChanged();
    void reconcileDesktopOverride();
    static QString normalizeVariant(QString const& variant);

    RavelConfig* m_config { nullptr };
    bool m_desktopWritesAllowed { false };
    QString m_variant { QStringLiteral("carbon") };
    bool m_appIconDesktop { true };
    QString m_desktopStatus { QStringLiteral("default") };
    QString m_desktopStatusText;
    QTimer m_reconcileTimer;
};

}

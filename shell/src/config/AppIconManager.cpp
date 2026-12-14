#include "config/AppIconManager.h"

#include "config/AppIconOverride.h"
#include "config/RavelConfig.h"

#include <QFile>
#include <QGuiApplication>
#include <QJSEngine>

namespace Ravel {

namespace {

QByteArray readQrcBytes(QString const& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return f.readAll();
}

} // namespace

AppIconManager::AppIconManager(QObject* parent)
    : QObject(parent)
{
    m_reconcileTimer.setSingleShot(true);
    m_reconcileTimer.setInterval(300);
    connect(&m_reconcileTimer, &QTimer::timeout, this, &AppIconManager::reconcileDesktopOverride);
}

AppIconManager* AppIconManager::instance()
{
    static AppIconManager* s_instance = new AppIconManager(nullptr);
    return s_instance;
}

AppIconManager* AppIconManager::create(QQmlEngine* qmlEngine, QJSEngine* jsEngine)
{
    Q_UNUSED(qmlEngine);
    Q_UNUSED(jsEngine);
    auto* inst = instance();
    QJSEngine::setObjectOwnership(inst, QJSEngine::CppOwnership);
    return inst;
}

QString AppIconManager::normalizeVariant(QString const& variant)
{
    if (RavelConfig::isValidAppIcon(variant))
        return variant;
    return QStringLiteral("carbon");
}

void AppIconManager::bind(RavelConfig* cfg, bool desktopWritesAllowed)
{
    if (m_config)
        disconnect(m_config, nullptr, this, nullptr);
    m_config = cfg;
    m_desktopWritesAllowed = desktopWritesAllowed;

    if (m_config) {
        m_variant = normalizeVariant(m_config->appIcon());
        m_appIconDesktop = m_config->appIconDesktop();
        connect(m_config, &RavelConfig::configChanged, this, &AppIconManager::handleConfigChanged);
    } else {
        m_variant = QStringLiteral("carbon");
        m_appIconDesktop = true;
    }

    if (QGuiApplication::instance())
        QGuiApplication::setWindowIcon(iconFor(m_variant));

    reconcileDesktopOverride();
    emit changed();
}

QUrl AppIconManager::iconSource() const
{
    if (m_variant == QStringLiteral("carbon"))
        return QUrl(QStringLiteral("qrc:/qt/qml/Ravel/Shell/icons/ravel.svg"));
    return previewSource(m_variant);
}

QUrl AppIconManager::previewSource(QString const& variant) const
{
    QString const v = normalizeVariant(variant);
    if (v == QStringLiteral("carbon"))
        return QUrl(QStringLiteral("qrc:/qt/qml/Ravel/Shell/icons/ravel-256.png"));
    return QUrl(QStringLiteral("qrc:/qt/qml/Ravel/Shell/icons/variants/ravel-%1-256.png").arg(v));
}

QIcon AppIconManager::iconFor(QString const& variant)
{
    QString const v = normalizeVariant(variant);
    QIcon icon;
    if (v == QStringLiteral("carbon")) {
        icon.addFile(QStringLiteral(":/qt/qml/Ravel/Shell/icons/ravel-64.png"), QSize(64, 64));
        icon.addFile(QStringLiteral(":/qt/qml/Ravel/Shell/icons/ravel-256.png"), QSize(256, 256));
        icon.addFile(QStringLiteral(":/qt/qml/Ravel/Shell/icons/ravel.svg"));
    } else {
        icon.addFile(QStringLiteral(":/qt/qml/Ravel/Shell/icons/variants/ravel-%1-64.png").arg(v), QSize(64, 64));
        icon.addFile(QStringLiteral(":/qt/qml/Ravel/Shell/icons/variants/ravel-%1-256.png").arg(v), QSize(256, 256));
    }
    return icon;
}

void AppIconManager::handleConfigChanged()
{
    if (!m_config)
        return;

    QString const nextVariant = normalizeVariant(m_config->appIcon());
    bool const nextDesktop = m_config->appIconDesktop();
    if (nextVariant == m_variant && nextDesktop == m_appIconDesktop)
        return;

    m_variant = nextVariant;
    m_appIconDesktop = nextDesktop;

    if (QGuiApplication::instance())
        QGuiApplication::setWindowIcon(iconFor(m_variant));

    emit changed();
    m_reconcileTimer.start();
}

void AppIconManager::applyNow()
{
    m_reconcileTimer.stop();
    if (m_config) {
        m_variant = normalizeVariant(m_config->appIcon());
        m_appIconDesktop = m_config->appIconDesktop();
        if (QGuiApplication::instance())
            QGuiApplication::setWindowIcon(iconFor(m_variant));
    }
    reconcileDesktopOverride();
    emit changed();
}

void AppIconManager::reconcileDesktopOverride()
{
    AppIconOverrideRequest req;
    req.variant = m_variant;
    req.desktopEnabled = m_appIconDesktop;
    req.writesAllowed = m_desktopWritesAllowed;

    if (m_variant != QStringLiteral("carbon")) {
        req.payloads.png64 = readQrcBytes(QStringLiteral(":/qt/qml/Ravel/Shell/icons/variants/ravel-%1-64.png").arg(m_variant));
        req.payloads.png256 = readQrcBytes(QStringLiteral(":/qt/qml/Ravel/Shell/icons/variants/ravel-%1-256.png").arg(m_variant));
    }

    AppIconOverrideResult const res = AppIconOverride::reconcile(req);
    bool const statusChanged = (m_desktopStatus != res.status) || (m_desktopStatusText != res.statusText());
    m_desktopStatus = res.status;
    m_desktopStatusText = res.statusText();
    if (statusChanged)
        emit changed();
}

}

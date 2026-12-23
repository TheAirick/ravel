#include "ipc/StuckRavelNotice.h"

#include "config/RavelConfig.h"

#if defined(RAVEL_HAS_QT_DBUS)
#    include <QDBusConnection>
#    include <QDBusMessage>
#endif
#include <QRegularExpression>
#include <QStringList>
#include <QVariantMap>

namespace Ravel {

StuckRavelNotice StuckRavelNotice::forLink(QString const& link)
{
    QString site;
    if (auto const typed = RavelConfig::judgeTypedText(link); typed.kind == RavelConfig::TypedTextKind::Address) {
        RavelConfig::goToAddressLabel(typed.url, 60, nullptr, &site);
        site.remove(QRegularExpression(QStringLiteral(":[0-9]+$"))); // the name only, not its port
    }
    return {
        QStringLiteral("Ravel isn't responding"),
        (site.isEmpty() ? QStringLiteral("Your link was not opened.") : QStringLiteral("Your link to %1 was not opened.").arg(site))
            + QStringLiteral(" If Ravel stays stuck, close it and open the link again."),
    };
}

bool StuckRavelNotice::show() const
{
#if defined(RAVEL_HAS_QT_DBUS)
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected())
        return false;
    QDBusMessage call = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.Notifications"),
        QStringLiteral("/org/freedesktop/Notifications"), QStringLiteral("org.freedesktop.Notifications"), QStringLiteral("Notify"));
    // The text may hold simple markup on many desktops, so a "&" or "<" is written out.
    call << QStringLiteral("Ravel") << quint32(0) << QStringLiteral("ravel") << title << text.toHtmlEscaped() << QStringList()
         << QVariantMap { { QStringLiteral("desktop-entry"), QStringLiteral("com.ravelbrowser.ravel") } } << -1;
    return bus.call(call, QDBus::Block, 5000).type() == QDBusMessage::ReplyMessage;
#else
    return false;
#endif
}

}

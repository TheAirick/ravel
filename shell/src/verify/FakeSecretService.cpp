#include "verify/FakeSecretService.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QStandardPaths>
#include <QThread>

#ifdef RAVEL_HAS_QT_DBUS
#    include <QDBusArgument>
#    include <QDBusConnection>
#    include <QDBusMessage>
#    include <QDBusMetaType>
#    include <QDBusObjectPath>
#    include <QDBusVariant>
#    include <QDBusVirtualObject>
#endif

#include <mutex>

#ifdef RAVEL_HAS_QT_DBUS
namespace RavelFakeKeyring {

struct Secret {
    QDBusObjectPath session;
    QByteArray parameters;
    QByteArray value;
    QString contentType;
};

QDBusArgument& operator<<(QDBusArgument& arg, Secret const& secret)
{
    arg.beginStructure();
    arg << secret.session << secret.parameters << secret.value << secret.contentType;
    arg.endStructure();
    return arg;
}

QDBusArgument const& operator>>(QDBusArgument const& arg, Secret& secret)
{
    arg.beginStructure();
    arg >> secret.session >> secret.parameters >> secret.value >> secret.contentType;
    arg.endStructure();
    return arg;
}

}

Q_DECLARE_METATYPE(RavelFakeKeyring::Secret)
#endif

namespace Ravel {

#ifdef RAVEL_HAS_QT_DBUS

namespace {
QString const kRoot = QStringLiteral("/org/freedesktop/secrets");
QString const kKeyring = QStringLiteral("/org/freedesktop/secrets/collection/login");
QString const kSession = QStringLiteral("/org/freedesktop/secrets/session/s1");
QString const kPrompt = QStringLiteral("/org/freedesktop/secrets/prompt/p1");
QString const kServiceName = QStringLiteral("org.freedesktop.secrets");
}

class FakeSecretService::Service final : public QDBusVirtualObject {
public:
    QString introspect(QString const&) const override { return {}; }

    bool handleMessage(QDBusMessage const& message, QDBusConnection const& connection) override
    {
        std::lock_guard lock(mutex);
        QString const member = message.member();
        QString const path = message.path();
        calls.append(member);
        if (mode == Mode::Hangs)
            return true; // taken, never answered
        bool const locked = mode == Mode::Locked || mode == Mode::LockedAndSilent;
        auto reply = [&](QVariantList const& arguments) { return connection.send(message.createReply(arguments)); };
        auto refuse = [&](QString const& name) { return connection.send(message.createErrorReply(name, QStringLiteral("refused"))); };
        QString const isLocked = QStringLiteral("org.freedesktop.Secret.Error.IsLocked");

        if (member == QStringLiteral("SearchItems")) {
            auto const wanted = qdbus_cast<QMap<QString, QString>>(message.arguments().value(0));
            QList<QDBusObjectPath> found;
            for (auto it = items.cbegin(); it != items.cend(); ++it) {
                bool matches = true;
                for (auto want = wanted.cbegin(); want != wanted.cend(); ++want)
                    matches = matches && it->attributes.value(want.key()) == want.value();
                if (matches && mode != Mode::LockedAndSilent)
                    found.append(QDBusObjectPath(it.key()));
            }
            QVariant const some = QVariant::fromValue(found);
            QVariant const none = QVariant::fromValue(QList<QDBusObjectPath>());
            return reply(locked ? QVariantList { none, some } : QVariantList { some, none });
        }
        if (member == QStringLiteral("ReadAlias"))
            return reply({ QVariant::fromValue(QDBusObjectPath(kKeyring)) });
        if (member == QStringLiteral("Get"))
            return reply({ QVariant::fromValue(QDBusVariant(locked)) });
        if (member == QStringLiteral("GetAll")) {
            Item const item = items.value(path);
            return reply({ QVariantMap {
                { QStringLiteral("Label"), item.label },
                { QStringLiteral("Locked"), locked },
                { QStringLiteral("Attributes"), QVariant::fromValue(item.attributes) },
            } });
        }
        if (member == QStringLiteral("OpenSession"))
            return reply({ QVariant::fromValue(QDBusVariant(QString())), QVariant::fromValue(QDBusObjectPath(kSession)) });
        if (member == QStringLiteral("Close") || member == QStringLiteral("Dismiss"))
            return reply({});
        if (member == QStringLiteral("CreateItem")) {
            if (locked)
                return refuse(isLocked);
            if (mode == Mode::AsksBeforeWriting)
                return reply({ QVariant::fromValue(QDBusObjectPath(QStringLiteral("/"))), QVariant::fromValue(QDBusObjectPath(kPrompt)) });
            auto const properties = qdbus_cast<QVariantMap>(message.arguments().value(0));
            auto const secret = qdbus_cast<RavelFakeKeyring::Secret>(message.arguments().value(1));
            Item item;
            item.label = properties.value(QStringLiteral("org.freedesktop.Secret.Item.Label")).toString();
            item.attributes = qdbus_cast<QMap<QString, QString>>(properties.value(QStringLiteral("org.freedesktop.Secret.Item.Attributes")));
            item.secret = secret.value;
            QString const itemPath = add(item);
            return reply({ QVariant::fromValue(QDBusObjectPath(itemPath)), QVariant::fromValue(QDBusObjectPath(QStringLiteral("/"))) });
        }
        if (!items.contains(path))
            return refuse(QStringLiteral("org.freedesktop.Secret.Error.NoSuchObject"));
        if (locked)
            return refuse(isLocked);
        if (member == QStringLiteral("GetSecret"))
            return reply({ QVariant::fromValue(RavelFakeKeyring::Secret {
                QDBusObjectPath(kSession), {}, items.value(path).secret, QStringLiteral("text/plain") }) });
        if (member == QStringLiteral("Delete")) {
            items.remove(path);
            return reply({ QVariant::fromValue(QDBusObjectPath(QStringLiteral("/"))) });
        }
        return refuse(QStringLiteral("org.freedesktop.DBus.Error.UnknownMethod"));
    }

    QString add(Item const& item)
    {
        QString const path = QStringLiteral("%1/%2").arg(kKeyring).arg(++lastItem);
        items.insert(path, item);
        return path;
    }

    std::mutex mutex;
    Mode mode { Mode::Open };
    QMap<QString, Item> items;
    QStringList calls;
    int lastItem { 0 };
};

struct FakeSecretService::Private {
    Service service;
    QThread thread;
    QProcess bus;
    QByteArray address;
    QString connectionName;
};

FakeSecretService::FakeSecretService()
    : d(std::make_unique<Private>())
{
    qDBusRegisterMetaType<QMap<QString, QString>>();
    qDBusRegisterMetaType<QList<QDBusObjectPath>>();
    qDBusRegisterMetaType<RavelFakeKeyring::Secret>();
}

bool FakeSecretService::start(QString const& dir, QString* errorOut)
{
    QString daemon = QStandardPaths::findExecutable(QStringLiteral("dbus-daemon"));
    if (daemon.isEmpty())
        daemon = QStandardPaths::findExecutable(QStringLiteral("dbus-daemon"),
            { QStringLiteral("/run/current-system/sw/bin"), QStringLiteral("/usr/bin"), QStringLiteral("/bin") });
    if (daemon.isEmpty()) {
        *errorOut = QStringLiteral("no dbus-daemon found");
        return false;
    }
    QString const socket = QDir(dir).filePath(QStringLiteral("keyring-bus"));
    QString const config = QDir(dir).filePath(QStringLiteral("keyring-bus.conf"));
    QFile file(config);
    if (!file.open(QIODevice::WriteOnly)) {
        *errorOut = QStringLiteral("could not write the bus configuration");
        return false;
    }
    // No <servicedir>: nothing (such as a real keyring) can be started on this bus.
    file.write(QStringLiteral(
        "<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN\" \"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">\n"
        "<busconfig><type>session</type><listen>unix:path=%1</listen><auth>EXTERNAL</auth>"
        "<policy context=\"default\"><allow send_destination=\"*\" eavesdrop=\"true\"/><allow eavesdrop=\"true\"/><allow own=\"*\"/></policy></busconfig>\n")
                   .arg(socket).toUtf8());
    file.close();
    d->bus.setProgram(daemon);
    d->bus.setArguments({ QStringLiteral("--config-file=") + config, QStringLiteral("--nofork"), QStringLiteral("--nopidfile") });
    d->bus.start();
    d->address = "unix:path=" + QFile::encodeName(socket);
    d->connectionName = QStringLiteral("ravel-fake-keyring-%1").arg(reinterpret_cast<quintptr>(this));
    d->thread.start();
    d->service.moveToThread(&d->thread);
    // The socket file appears a moment before the bus accepts connections, so connecting is the only test.
    QElapsedTimer waited;
    waited.start();
    QDBusConnection connection = QDBusConnection::connectToBus(QString::fromLatin1(d->address), d->connectionName);
    while (!connection.isConnected() && waited.elapsed() < 10000) {
        QDBusConnection::disconnectFromBus(d->connectionName);
        QThread::msleep(20);
        connection = QDBusConnection::connectToBus(QString::fromLatin1(d->address), d->connectionName);
    }
    if (!connection.isConnected()
        || !connection.registerVirtualObject(kRoot, &d->service, QDBusConnection::SubPath)
        || !connection.registerService(kServiceName)) {
        *errorOut = QStringLiteral("the private bus did not start");
        return false;
    }
    return true;
}

void FakeSecretService::stop()
{
    if (d->bus.state() == QProcess::NotRunning)
        return;
    QDBusConnection::disconnectFromBus(d->connectionName);
    d->thread.quit();
    d->thread.wait();
    d->bus.kill();
    d->bus.waitForFinished(3000);
}

void FakeSecretService::setMode(Mode mode)
{
    QDBusConnection connection(d->connectionName);
    Mode previous;
    {
        std::lock_guard lock(d->service.mutex);
        previous = std::exchange(d->service.mode, mode);
    }
    if (mode == Mode::Absent && previous != Mode::Absent)
        connection.unregisterService(kServiceName);
    else if (mode != Mode::Absent && previous == Mode::Absent)
        connection.registerService(kServiceName);
}

QVector<FakeSecretService::Item> FakeSecretService::items() const
{
    std::lock_guard lock(d->service.mutex);
    return d->service.items.values();
}

void FakeSecretService::addItem(Item const& item)
{
    std::lock_guard lock(d->service.mutex);
    d->service.add(item);
}

void FakeSecretService::removeAllItems()
{
    std::lock_guard lock(d->service.mutex);
    d->service.items.clear();
}

QStringList FakeSecretService::takeCalls()
{
    std::lock_guard lock(d->service.mutex);
    return std::exchange(d->service.calls, {});
}

#else

struct FakeSecretService::Private {
    QByteArray address;
};

FakeSecretService::FakeSecretService()
    : d(std::make_unique<Private>())
{
}

bool FakeSecretService::start(QString const&, QString* errorOut)
{
    *errorOut = QStringLiteral("built without Qt D-Bus");
    return false;
}

void FakeSecretService::stop() { }
void FakeSecretService::setMode(Mode) { }
QVector<FakeSecretService::Item> FakeSecretService::items() const { return {}; }
void FakeSecretService::addItem(Item const&) { }
void FakeSecretService::removeAllItems() { }
QStringList FakeSecretService::takeCalls() { return {}; }

#endif

FakeSecretService::~FakeSecretService()
{
    stop();
}

QByteArray FakeSecretService::address() const
{
    return d->address;
}

}

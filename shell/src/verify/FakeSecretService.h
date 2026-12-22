#pragma once

#include <QByteArray>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>

#include <memory>

namespace Ravel {

// A pretend system keyring (org.freedesktop.secrets) on a D-Bus of its own, for tests and gates.
// It never touches the person's session bus or keyring, and the bus it starts can't launch services.
class FakeSecretService {
public:
    enum class Mode {
        Open,
        Locked, // items are listed as locked
        LockedAndSilent, // locked, and it lists nothing (like some keyrings)
        AsksBeforeWriting, // looks open, but wants the person to confirm a new item
        Hangs, // takes calls and never answers
        Absent, // not on the bus
    };
    struct Item {
        QString label;
        QMap<QString, QString> attributes;
        QByteArray secret;
    };

    FakeSecretService();
    ~FakeSecretService();

    // `dir` holds the bus socket. False (with a reason) if there is no dbus-daemon.
    bool start(QString const& dir, QString* errorOut);
    void stop();
    QByteArray address() const;

    void setMode(Mode mode);
    QVector<Item> items() const;
    void addItem(Item const& item);
    void removeAllItems();
    // Method names called since the last take.
    QStringList takeCalls();

private:
    class Service;
    struct Private;
    std::unique_ptr<Private> d;
};

}

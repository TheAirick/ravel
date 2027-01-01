#pragma once

#include <QJsonObject>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <optional>

namespace Ravel {

// One store per live profile. No identifiers or page data survive shell exit.
class ResearchStore {
public:
    struct Binding {
        QPointer<QObject> job;
        QString space;
        QString login;
        QString source;
        int tab { -1 };
        int handle { -1 };
        quint64 grant {};
        quint64 document {};
        int policy {};
        int limit { 16000 };
        QString preference;
        int extractionVersion { 1 };
        bool operator==(Binding const&) const = default;
    };
    struct Entry {
        Binding binding;
        QString readId;
        QString cursor;
        QString address;
        QStringList destinations;
        QJsonObject page;
        qint64 created {};
        qsizetype bytes {};
        bool current { true };
    };
    struct Lease {
        QPointer<QObject> job;
        QString origin;
    };
    static qint64 now();
    bool reserve(QObject* job, QString const& space, int count, qint64 time);
    bool start(Lease*, QObject* job, QString const& origin);
    void release(Lease*);
    std::optional<Entry> lookup(QObject* job, QString const& readId, qint64 time);
    QJsonObject publish(Binding const&, QString const& address, QStringList const& destinations,
        QJsonObject page, QString const& since, QString const& observed, qint64 time);
    void expire(qint64);
    void clear() { m_entries.clear(); }
    void resetChargesForTesting() { m_history.clear(); }

private:
    struct Charge {
        QPointer<QObject> job;
        QString space;
        qint64 time;
    };
    QList<Charge> m_history;
    QSet<Lease*> m_running;
    QList<Entry> m_entries;
};

}

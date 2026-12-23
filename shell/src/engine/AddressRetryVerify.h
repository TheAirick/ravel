#pragma once

#include <QByteArray>
#include <QByteArrayList>
#include <QHash>
#include <QList>
#include <QSet>
#include <QString>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <thread>

class QQmlApplicationEngine;
class QQmlError;

namespace Ravel {

// RAV-193: a lookup server (DNS over UDP on 127.0.0.1) and a web server for --verify-address-retry,
// each on its own thread. Every host starts as Missing: "no such name", to be remembered for 60 s.
class AddressRetryFixtureServer {
public:
    enum class Answer {
        Missing,    // no such name
        Right,      // the web server's address
        Refused,    // an address where nothing listens
        Unanswered, // an address that takes connections and never answers
    };

    AddressRetryFixtureServer() = default;
    ~AddressRetryFixtureServer();
    AddressRetryFixtureServer(AddressRetryFixtureServer const&) = delete;
    AddressRetryFixtureServer& operator=(AddressRetryFixtureServer const&) = delete;

    bool start();
    void stop();

    uint16_t lookupPort() const { return m_lookupPort; }
    // `path` starts with '/'. /page is a plain page; /link?URL links nearly all over the page to URL, /newtab
    // does so into a new tab, /unsaved asks before it is left, /watch reports what it sees of being
    // left (takeLog); /popup?URL opens URL in a window on a click; /jump?URL goes to URL by itself;
    // /icon is a page with an icon, /nameless one without a title.
    QString url(QString const& host, QString const& path = QStringLiteral("/page")) const;

    void setAnswer(QString const& host, Answer);
    // While a site is down, its web server hangs up without an answer.
    void setDown(QString const& host, bool down);
    // How often the engine asked for the host's IPv4 address.
    int lookups(QString const& host) const;
    // Whether the browser has connected to the address that never answers.
    bool silentSiteContacted() const;
    QByteArrayList takeLog();

private:
    void lookupLoop();
    void webLoop();
    void serveWeb(int fd);

    int m_lookupFd { -1 };
    int m_webFd { -1 };
    int m_silentFd { -1 };
    uint16_t m_lookupPort { 0 };
    uint16_t m_webPort { 0 };
    std::atomic<bool> m_stop { false };
    std::thread m_lookupThread;
    std::thread m_webThread;
    mutable std::mutex m_mutex;
    QHash<QByteArray, Answer> m_answers;
    QHash<QByteArray, int> m_lookups;
    QSet<QByteArray> m_down;
    QByteArrayList m_log;
};

// --verify-address-retry: after "Can't reach <site>", each new try the person makes in Ravel itself
// (Try again, reload, a typed address, a search) asks the network for the address again instead of
// failing on the remembered answer; a missing site still fails promptly; pages, their links and agents
// cause no extra lookups, and a page can't tell which sites failed before. A failed visit also leaves
// History and every saved name and icon alone (RAV-239), a page without a name yet leaves its known one
// (RAV-250), and a web app that moved to another of its pages keeps its name (RAV-251).
void runAddressRetryVerify(QQmlApplicationEngine& engine, AddressRetryFixtureServer& server, QList<QQmlError> const& qmlWarnings);

}

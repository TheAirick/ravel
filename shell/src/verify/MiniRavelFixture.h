// What the Mini Ravel gates share: a small local site and the checks on a live page.
#pragma once

#include "engine/RavelWebViewItem.h"
#include "model/SidebarListModel.h"
#include "model/TabManager.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QThread>

#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

namespace Ravel::MiniRavelFixture {

// A tall page with a counter, a field, a looping muted video and a unique birth mark. `quiet` leaves
// out everything that repaints by itself (for the animation frames).
inline QByteArray fixturePage(QByteArray const& id, bool asksToLeave, bool quiet)
{
    QByteArray html = "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Page " + id + "</title><style>"
        "html,body{margin:0;background:#e8eefc;color:#1e293b;font:16px/1.6 sans-serif}"
        "header{background:#3b5bdb;color:#fff;padding:28px 40px;font-size:26px}"
        "main{padding:24px 40px}.row{height:96px;margin:0 0 14px;border-radius:10px;background:#c7d2fe}"
        ".row:nth-child(3n){background:#fcd34d}.row:nth-child(3n+1){background:#86efac}"
        "input{font:16px sans-serif;padding:8px;width:320px}</style></head><body><header>Page " + id + "</header><main>"
        "<p><input id=\"t\" placeholder=\"Type here\"></p>";
    if (!quiet)
        html += "<video id=\"v\" src=\"/clip.webm\" muted loop autoplay playsinline width=\"160\" height=\"90\"></video>";
    for (int i = 0; i < 40; ++i)
        html += "<div class=\"row\"></div>";
    html += "</main><script>window.__born=String(Math.random());window.__n=0;window.__hidden=0;window.__page='" + id + "';";
    if (!quiet)
        html += "setInterval(function(){window.__n++;},40);";
    html += "document.addEventListener('visibilitychange',function(){if(document.hidden)window.__hidden++;});";
    if (asksToLeave)
        html += "window.addEventListener('beforeunload',function(e){e.preventDefault();e.returnValue='x';});";
    html += "window.__clicks=0;document.addEventListener('click',function(){window.__clicks++;});"
        "window.__state=function(){var v=document.getElementById('v');return JSON.stringify({page:window.__page,born:window.__born,"
        "n:window.__n,hidden:window.__hidden,text:document.getElementById('t').value,y:Math.round(window.scrollY),"
        "hist:history.length,playing:v?(!v.paused&&v.readyState>1):false,time:v?v.currentTime:0,playError:window.__playError||'',cookie:document.cookie});};"
        "</script></body></html>";
    return html;
}

// Ten seconds of 16-bit mono silence.
inline QByteArray silentWav()
{
    constexpr quint32 rate = 16000;
    constexpr quint32 size = rate * 2 * 10;
    QByteArray out;
    auto le = [&](quint32 value, int bytes) {
        for (int i = 0; i < bytes; ++i)
            out.append(static_cast<char>((value >> (8 * i)) & 0xff));
    };
    out += "RIFF";
    le(36 + size, 4);
    out += "WAVEfmt ";
    le(16, 4);
    le(1, 2);
    le(1, 2);
    le(rate, 4);
    le(rate * 2, 4);
    le(2, 2);
    le(16, 2);
    out += "data";
    le(size, 4);
    out.append(static_cast<qsizetype>(size), '\0');
    return out;
}

class FixtureServer final {
public:
    ~FixtureServer() { stop(); }

    bool start()
    {
        // Shipped builds don't carry the test video, so there a silent sound plays instead.
        QFile clip(QStringLiteral(":/ravel/verify/resume-fixture.webm"));
        if (!qEnvironmentVariableIsSet("RAVEL_MINI_RAVEL_SOUND") && clip.open(QIODevice::ReadOnly))
            m_clip = clip.readAll();
        if (m_clip.isEmpty()) {
            m_clip = silentWav();
            m_clipType = "audio/wav";
        }
        m_fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_in addr {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t len = sizeof(addr);
        if (m_fd < 0 || ::bind(m_fd, reinterpret_cast<sockaddr const*>(&addr), sizeof(addr)) != 0
            || ::getsockname(m_fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0 || ::listen(m_fd, 64) != 0)
            return false;
        m_port = ntohs(addr.sin_port);
        // A second address, so a page from it is alone in its process.
        m_fd2 = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        addr.sin_addr.s_addr = htonl(0x7f000002u);
        if (m_fd2 < 0 || ::bind(m_fd2, reinterpret_cast<sockaddr const*>(&addr), sizeof(addr)) != 0 || ::listen(m_fd2, 64) != 0)
            return false;
        m_thread = std::thread([this]() { run(); });
        return true;
    }

    void stop()
    {
        m_stop = true;
        if (m_thread.joinable())
            m_thread.join();
        if (m_fd >= 0)
            ::close(m_fd);
        if (m_fd2 >= 0)
            ::close(m_fd2);
        m_fd = m_fd2 = -1;
    }

    QString url(QString const& id, QString const& kind = QStringLiteral("page")) const
    {
        return QStringLiteral("http://127.0.0.1:%1/%2?id=%3").arg(m_port).arg(kind, id);
    }
    QString urlAlone(QString const& id, QString const& kind = QStringLiteral("page")) const
    {
        return QStringLiteral("http://127.0.0.2:%1/%2?id=%3").arg(m_port).arg(kind, id);
    }

    // How often the page itself was asked for.
    int loads(QString const& id) const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return static_cast<int>(m_pageLoads.count(id));
    }
    // The page the last request for this one said it came from.
    QString referrer(QString const& id) const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_referrers.value(id);
    }
    QString originAlone() const { return QStringLiteral("http://127.0.0.2:%1/").arg(m_port); }

private:
    void run()
    {
        while (!m_stop) {
            pollfd p[2] { { m_fd, POLLIN, 0 }, { m_fd2, POLLIN, 0 } };
            if (::poll(p, 2, 50) <= 0)
                continue;
            for (pollfd const& ready : p) {
                int const c = (ready.revents & POLLIN) ? ::accept(ready.fd, nullptr, nullptr) : -1;
                if (c >= 0) {
                    serve(c);
                    ::close(c);
                }
            }
        }
    }

    void serve(int c)
    {
        QByteArray req;
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 2000 && !req.contains("\r\n\r\n")) {
            pollfd p { c, POLLIN, 0 };
            if (::poll(&p, 1, 100) <= 0)
                continue;
            char buf[4096];
            ssize_t const n = ::recv(c, buf, sizeof(buf), 0);
            if (n <= 0)
                break;
            req.append(buf, n);
        }
        QByteArray const target = req.left(req.indexOf('\n')).trimmed().split(' ').value(1);
        QByteArray const path = target.split('?').value(0);
        QByteArray const id = target.mid(target.indexOf("id=") + 3);
        QByteArray body;
        QByteArray extra;
        QByteArray type = "text/html; charset=utf-8";
        QByteArray status = "200 OK";
        if (path == "/link" || path == "/samelink") {
            // The whole page is a link (/link asks for a new tab) to a page of another site that takes a while.
            body = "<!DOCTYPE html><html><head><title>Link</title></head><body><script>window.__page='" + id + "'</script>"
                "<a " + QByteArray(path == "/link" ? "target=\"_blank\" " : "") + "style=\"position:fixed;inset:0;display:block\" href=\"" + url(QString::fromLatin1(id) + QStringLiteral("-to"), QStringLiteral("slow")).toUtf8()
                + "\">open</a></body></html>";
        } else if (path == "/moved") {
            // A link that the site sends on to another address.
            status = "302 Found";
            extra = "Location: /quiet?id=" + id + "\r\n";
        } else if (path == "/page" || path == "/ask" || path == "/quiet" || path == "/slow") {
            if (path == "/slow")
                QThread::msleep(350);
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_pageLoads.append(QString::fromLatin1(id));
                qsizetype const from = req.toLower().indexOf("\r\nreferer:");
                m_referrers.insert(QString::fromLatin1(id),
                    from < 0 ? QString() : QString::fromLatin1(req.mid(from + 10, req.indexOf("\r\n", from + 10) - from - 10).trimmed()));
            }
            body = fixturePage(id, path == "/ask", path == "/quiet");
        } else if (path == "/clip.webm") {
            // The media loader asks for ranges.
            qsizetype from = 0;
            qsizetype const at = req.toLower().indexOf("range: bytes=");
            if (at >= 0)
                from = req.mid(at + 13, req.indexOf('-', at + 13) - at - 13).toLongLong();
            body = m_clip.mid(from);
            type = m_clipType;
            extra = "Accept-Ranges: bytes\r\n";
            if (at >= 0) {
                status = "206 Partial Content";
                extra += "Content-Range: bytes " + QByteArray::number(from) + "-" + QByteArray::number(m_clip.size() - 1) + "/"
                    + QByteArray::number(m_clip.size()) + "\r\n";
            }
        } else {
            body = "none";
        }
        QByteArray out = "HTTP/1.1 " + status + "\r\nContent-Type: " + type + "\r\nCache-Control: no-store\r\nConnection: close\r\nContent-Length: "
            + QByteArray::number(body.size()) + "\r\n" + extra + "\r\n" + body;
        qsizetype sent = 0;
        while (sent < out.size()) {
            ssize_t const n = ::send(c, out.constData() + sent, static_cast<size_t>(out.size() - sent), MSG_NOSIGNAL);
            if (n <= 0)
                break;
            sent += n;
        }
    }

    int m_fd { -1 };
    int m_fd2 { -1 };
    uint16_t m_port { 0 };
    std::atomic<bool> m_stop { false };
    std::thread m_thread;
    mutable std::mutex m_mutex;
    QStringList m_pageLoads;
    QHash<QString, QString> m_referrers;
    QByteArray m_clip;
    QByteArray m_clipType { "video/webm" };
};

struct Gate {
    char const* name { "verify-mini-ravel-move" };
    QQuickWindow* window { nullptr };
    QQuickWindow* mini { nullptr };
    TabManager* tabs { nullptr };
    FixtureServer server;
    int failures { 0 };
    int passes { 0 };

    void check(bool ok, QString const& name, QString const& detail = {})
    {
        ok ? ++passes : ++failures;
        auto& out = ok ? std::cout : std::cerr;
        out << "ravel-shell: " << this->name << " [" << name.toStdString() << "] " << (ok ? "PASS" : "FAIL");
        if (!detail.isEmpty())
            out << " (" << detail.toStdString() << ")";
        out << "\n" << std::flush;
    }

    static bool waitUntil(std::function<bool()> const& pred, int ms)
    {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < ms) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            if (pred())
                return true;
            QThread::msleep(3);
        }
        return pred();
    }
    static void pumpMs(int ms)
    {
        waitUntil([]() { return false; }, ms);
    }

    static QString js(RavelWebViewItem* view, QString const& script, int ms = 3000)
    {
        if (!view)
            return {};
        auto done = std::make_shared<bool>(false);
        auto out = std::make_shared<QString>();
        view->evaluateJavaScript(script, [done, out](QString const& r) {
            *out = r;
            *done = true;
        });
        waitUntil([&]() { return *done; }, ms);
        return *out;
    }

    static QJsonObject state(RavelWebViewItem* view)
    {
        QString raw = js(view, QStringLiteral("window.__state ? window.__state() : '{}'"));
        QJsonDocument doc = QJsonDocument::fromJson(raw.toUtf8());
        if (!doc.isObject() && raw.startsWith(QLatin1Char('"'))) // a quoted string result
            doc = QJsonDocument::fromJson(QJsonDocument::fromJson("[" + raw.toUtf8() + "]").array().at(0).toString().toUtf8());
        return doc.object();
    }

    // The page Mini Ravel's window shows, whoever owns the view.
    RavelWebViewItem* miniView() const
    {
        if (!mini || !mini->isVisible() || !mini->property("peekActive").toBool())
            return nullptr;
        std::function<RavelWebViewItem*(QQuickItem*)> find = [&](QQuickItem* item) -> RavelWebViewItem* {
            if (auto* v = qobject_cast<RavelWebViewItem*>(item))
                return v;
            for (QQuickItem* child : item->childItems())
                if (auto* v = find(child))
                    return v;
            return nullptr;
        };
        return find(mini->contentItem());
    }

    bool ready(RavelWebViewItem* view, QString const& id, int ms = 12000)
    {
        QPointer<RavelWebViewItem> safe(view);
        return waitUntil([&]() {
            return safe && safe->hasLivePage() && !safe->isLoading()
                && js(safe, QStringLiteral("String(window.__page||'')"), 800).remove(QLatin1Char('"')) == id;
        }, ms);
    }

    int openTab(QString const& id, QString const& ws = {}, QString const& kind = QStringLiteral("page"), bool activate = true)
    {
        int const tab = tabs->createTabInWorkspace(ws.isEmpty() ? tabs->currentWorkspaceId() : ws, server.url(id, kind), activate);
        waitUntil([&]() { return tabs->webViewForTab(tab) != nullptr; }, 3000);
        ready(tabs->webViewForTab(tab), id);
        return tab;
    }

    void setUpPage(RavelWebViewItem* view, QString const& text)
    {
        js(view, QStringLiteral("(function(){document.getElementById('t').value='%1';window.scrollTo(0,900);"
            "var v=document.getElementById('v');if(v&&v.paused)v.play().catch(function(e){window.__playError=String(e);});return 'ok';})()").arg(text));
        check(waitUntil([&]() {
            QJsonObject const s = state(view);
            return s.value(QStringLiteral("y")).toInt() == 900 && s.value(QStringLiteral("text")).toString() == text;
        }, 3000), QStringLiteral("fixture-typed-and-scrolled"), QString::fromUtf8(QJsonDocument(state(view)).toJson(QJsonDocument::Compact)));
    }

    // Right-click > Open in Mini Ravel, through the menu's own handler.
    void menuOpenInMini(int tabId)
    {
        auto const* tab = tabs->tabById(tabId);
        QObject* menu = window->findChild<QObject*>(
            tab && tab->isEssential ? QStringLiteral("essentialTileContextMenu") : QStringLiteral("tabContextMenu"));
        if (!tab || !menu) {
            check(false, QStringLiteral("menu-found"), QString::number(tabId));
            return;
        }
        menu->setProperty("targetTabId", tabId);
        menu->setProperty("targetStackId", QString());
        menu->setProperty("targetUrl", tab->url);
        QMetaObject::invokeMethod(menu, "menuItemTriggered", Q_ARG(QString, QStringLiteral("open-in-peek")));
        waitUntil([&]() { return miniView() != nullptr; }, 3000);
    }

    int openInSpace(QString const& ws)
    {
        QVariant ret;
        QMetaObject::invokeMethod(mini, "promoteToSpace", Q_RETURN_ARG(QVariant, ret), Q_ARG(QVariant, ws));
        waitUntil([&]() { return !mini->isVisible(); }, 2500);
        return ret.toInt();
    }

    void closeMini()
    {
        QMetaObject::invokeMethod(mini, "dismissPeek");
        pumpMs(50);
    }

    int urlCount(QString const& id) const
    {
        QVector<TabEntry> const all = tabs->tabs();
        return static_cast<int>(std::count_if(all.begin(), all.end(), [&](TabEntry const& t) {
            return t.url.endsWith(QStringLiteral("id=") + id);
        }));
    }

    // Rows of the sidebar list on screen: "tab:<id>" and "group:<id>" in order.
    QStringList rows() const
    {
        QStringList out;
        SidebarListModel* model = nullptr;
        for (auto* m : window->findChildren<SidebarListModel*>())
            if (m->objectName() == QStringLiteral("sidebarListModel") && m->effectiveWorkspaceId() == tabs->currentWorkspaceId())
                model = m;
        for (int i = 0; model && i < model->rowCount(); ++i)
            out << model->data(model->index(i, 0), SidebarListModel::RowKeyRole).toString();
        return out;
    }
    bool hasRow(int tabId) const
    {
        QString const id = QString::number(tabId);
        QStringList const all = rows();
        return std::any_of(all.begin(), all.end(), [&](QString const& key) { return key.section(QLatin1Char(':'), -1) == id; });
    }

    // Same page: same engine view, same document, nothing asked of the server again, never hidden.
    bool samePage(RavelWebViewItem* view, quint64 engineId, QJsonObject const& before, int loadsBefore, QString const& id, QString* why)
    {
        QJsonObject const now = state(view);
        bool const ok = view && static_cast<quint64>(view->engineViewId()) == engineId
            && now.value(QStringLiteral("born")) == before.value(QStringLiteral("born")) && !now.isEmpty()
            && now.value(QStringLiteral("n")).toInt() >= before.value(QStringLiteral("n")).toInt()
            && now.value(QStringLiteral("text")) == before.value(QStringLiteral("text"))
            && now.value(QStringLiteral("y")).toInt() == before.value(QStringLiteral("y")).toInt()
            && now.value(QStringLiteral("hist")) == before.value(QStringLiteral("hist"))
            && now.value(QStringLiteral("hidden")).toInt() == before.value(QStringLiteral("hidden")).toInt()
            && now.value(QStringLiteral("playing")) == before.value(QStringLiteral("playing"))
            && server.loads(id) == loadsBefore;
        // Playing means the time moves, not only that nothing paused it (it may wrap: the media loops).
        bool const moving = !now.value(QStringLiteral("playing")).toBool() || waitUntil([&]() {
            return state(view).value(QStringLiteral("time")).toDouble() != now.value(QStringLiteral("time")).toDouble();
        }, 3000);
        *why = QStringLiteral("media %1, engine %2 -> %3, loads %4 -> %5, before %6 now %7")
                   .arg(moving ? QStringLiteral("moves") : QStringLiteral("stands still"))
                   .arg(engineId).arg(view ? static_cast<quint64>(view->engineViewId()) : 0).arg(loadsBefore).arg(server.loads(id))
                   .arg(QString::fromUtf8(QJsonDocument(before).toJson(QJsonDocument::Compact)),
                       QString::fromUtf8(QJsonDocument(now).toJson(QJsonDocument::Compact)));
        return ok && moving;
    }
};

} // namespace Ravel::MiniRavelFixture

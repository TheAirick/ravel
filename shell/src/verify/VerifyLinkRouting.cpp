#include "verify/VerifyGates.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebApplication.h"
#include "engine/RavelWebViewItem.h"
#include "media/MediaController.h"
#include "model/TabManager.h"
#include "verify/VerifyContext.h"

#include <QAbstractItemModel>
#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QHash>
#include <QImage>
#include <QKeyEvent>
#include <QMetaObject>
#include <QMouseEvent>
#include <QObject>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSet>
#include <QSignalBlocker>
#include <QString>
#include <QStringLiteral>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QVariant>

#include <arpa/inet.h>
#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdint>
#include <functional>
#include <iostream>
#include <mutex>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace Ravel {

namespace {

// Tiny dual-family loopback HTTP server so both http://127.0.0.1:<port> and
// http://localhost:<port> reach the exact same deterministic test routes offline.
class LinkRoutingHttpServer final {
public:
    ~LinkRoutingHttpServer() { stop(); }

    bool start()
    {
        stop();
        int const fd4 = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd4 < 0)
            return false;
        int opt = 1;
        ::setsockopt(fd4, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

        sockaddr_in addr4 {};
        addr4.sin_family = AF_INET;
        addr4.sin_addr.s_addr = htonl(0x7f000001u);
        addr4.sin_port = 0;
        if (::bind(fd4, reinterpret_cast<sockaddr const*>(&addr4), sizeof(addr4)) != 0) {
            ::close(fd4);
            return false;
        }
        socklen_t len4 = sizeof(addr4);
        if (::getsockname(fd4, reinterpret_cast<sockaddr*>(&addr4), &len4) != 0) {
            ::close(fd4);
            return false;
        }
        if (::listen(fd4, 16) != 0) {
            ::close(fd4);
            return false;
        }
        m_listenFd4 = fd4;
        m_port = ntohs(addr4.sin_port);

        // Best-effort ::1 listener on the same port in case localhost resolves to IPv6 first.
        int const fd6 = ::socket(AF_INET6, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd6 >= 0) {
            int v6only = 1;
            ::setsockopt(fd6, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
            ::setsockopt(fd6, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only));
            sockaddr_in6 addr6 {};
            addr6.sin6_family = AF_INET6;
            addr6.sin6_addr = in6addr_loopback;
            addr6.sin6_port = htons(m_port);
            if (::bind(fd6, reinterpret_cast<sockaddr const*>(&addr6), sizeof(addr6)) == 0
                && ::listen(fd6, 16) == 0) {
                m_listenFd6 = fd6;
            } else {
                ::close(fd6);
            }
        }

        // http://127.0.0.2:<port>: a site no other check uses, so its tab has a page process of its own.
        int const fdAlone = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fdAlone >= 0) {
            ::setsockopt(fdAlone, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
            sockaddr_in addrAlone = addr4;
            addrAlone.sin_addr.s_addr = htonl(0x7f000002u);
            if (::bind(fdAlone, reinterpret_cast<sockaddr const*>(&addrAlone), sizeof(addrAlone)) == 0
                && ::listen(fdAlone, 16) == 0) {
                m_listenFdAlone = fdAlone;
            } else {
                ::close(fdAlone);
            }
        }

        m_stop.store(false, std::memory_order_release);
        m_thread = std::thread([this]() { runLoop(); });
        return true;
    }

    void stop()
    {
        m_stop.store(true, std::memory_order_release);
        if (m_thread.joinable())
            m_thread.join();
        if (m_listenFd4 >= 0) {
            ::close(m_listenFd4);
            m_listenFd4 = -1;
        }
        if (m_listenFd6 >= 0) {
            ::close(m_listenFd6);
            m_listenFd6 = -1;
        }
        if (m_listenFdAlone >= 0) {
            ::close(m_listenFdAlone);
            m_listenFdAlone = -1;
        }
        m_port = 0;
    }

    uint16_t port() const { return m_port; }

    int ssoSourceHits() const { return m_ssoSourceHits.load(std::memory_order_acquire); }
    int onceDestHits() const { return m_onceDestHits.load(std::memory_order_acquire); }
    int onceSourceHits() const { return m_onceSourceHits.load(std::memory_order_acquire); }
    // Requests for /referrer-dest?from=<name>.
    int referrerDestHits(QString const& name) const
    {
        std::lock_guard<std::mutex> lock(m_referrerDestMutex);
        return m_referrerDestHits.value("from=" + name.toUtf8());
    }
    void resetHitCounters()
    {
        m_ssoSourceHits.store(0, std::memory_order_release);
        m_onceDestHits.store(0, std::memory_order_release);
        m_onceSourceHits.store(0, std::memory_order_release);
    }

private:
    static void sendResponse(int clientFd, QByteArray const& body, QByteArray const& extraHeaders = {})
    {
        QByteArray const resp = QByteArrayLiteral("HTTP/1.1 200 OK\r\n"
                                                  "Content-Type: text/html; charset=utf-8\r\n"
                                                  "Cache-Control: no-store\r\n")
            + extraHeaders
            + QByteArrayLiteral("Content-Length: ")
            + QByteArray::number(body.size())
            + QByteArrayLiteral("\r\nConnection: close\r\n\r\n")
            + body;
        (void)::send(clientFd, resp.constData(), static_cast<size_t>(resp.size()), MSG_NOSIGNAL);
    }

    void handleClient(int clientFd) const
    {
        char buf[4096];
        ssize_t const n = ::recv(clientFd, buf, sizeof(buf) - 1, 0);
        if (n <= 0) {
            ::close(clientFd);
            return;
        }
        QByteArray const req(buf, static_cast<qsizetype>(n));
        int const lineEnd = req.indexOf("\r\n");
        QByteArray const reqLine = lineEnd > 0 ? req.left(lineEnd) : req;
        QList<QByteArray> const parts = reqLine.split(' ');
        QByteArray const fullPath = parts.size() >= 2 ? parts.at(1) : QByteArrayLiteral("/");
        int const qIdx = fullPath.indexOf('?');
        QByteArray const path = qIdx >= 0 ? fullPath.left(qIdx) : fullPath;

        QByteArray const portStr = QByteArray::number(m_port);
        QByteArray const hostIp = QByteArrayLiteral("http://127.0.0.1:") + portStr;
        QByteArray const hostLocal = QByteArrayLiteral("http://localhost:") + portStr;
        QByteArray const encodedReadCookie = QUrl::toPercentEncoding(QString::fromLatin1(hostLocal + "/read-cookie"));
        auto queryTargetOrDefault = [&](QByteArray const& fallback) -> QByteArray {
            if (qIdx < 0)
                return fallback;
            QUrlQuery const q(QString::fromUtf8(fullPath.mid(qIdx + 1)));
            QString const rawVal = q.queryItemValue(QStringLiteral("q"), QUrl::FullyEncoded);
            if (rawVal.isEmpty())
                return fallback;
            QByteArray const decoded = QUrl::fromPercentEncoding(rawVal.toUtf8()).toUtf8();
            if (decoded.startsWith("http://") || decoded.startsWith("https://"))
                return decoded;
            return fallback;
        };

        if (path == "/cross") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Cross Source</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#0f172a;color:#fff}"
                "a{position:fixed;inset:0;display:block;width:100%;height:100%;color:#fff;font:600 24px sans-serif;padding:24px}</style>"
                "</head><body><a href=\"" + hostLocal + "/dest\">Open Cross-Site Link</a></body></html>");
        } else if (path == "/cross-blank") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Cross Blank Source</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#1e293b;color:#fff}"
                "a{position:fixed;inset:0;display:block;width:100%;height:100%;color:#fff;font:600 24px sans-serif;padding:24px}</style>"
                "</head><body><a href=\"" + hostLocal + "/dest\" target=\"_blank\">Open Target Blank</a></body></html>");
        } else if (path == "/same") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Same Source</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#064e3b;color:#fff}"
                "a{position:fixed;inset:0;display:block;width:100%;height:100%;color:#fff;font:600 24px sans-serif;padding:24px}</style>"
                "</head><body><a href=\"" + hostIp + "/same-dest\">Open Same-Site Link</a></body></html>");
        } else if (path == "/same-dest") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Same Dest</title></head>"
                "<body><h1>Same-Site Destination</h1></body></html>");
        } else if (path == "/dest") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Cross Dest</title></head>"
                "<body><h1>Cross-Site Destination</h1></body></html>");
        } else if (path == "/redirect") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Redirect Src</title></head>"
                "<body><h1>Redirecting</h1><script>"
                "setTimeout(function(){ window.location.href = \"" + hostLocal + "/dest\"; }, 160);"
                "</script></body></html>");
        } else if (path == "/form") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Form Src</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%}"
                "button{position:fixed;inset:0;width:100%;height:100%;border:0;background:#1d4ed8;color:#fff;font:600 24px sans-serif}</style>"
                "</head><body><form method=\"GET\" action=\"" + hostLocal + "/dest\">"
                "<button type=\"submit\">Submit Form</button></form></body></html>");
        } else if (path == "/set-cookie") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Cookie Set</title></head>"
                "<body><script>document.title='SET:'+document.cookie;</script></body></html>",
                QByteArrayLiteral("Set-Cookie: rav113=normal_secret; Path=/\r\n"));
        } else if (path == "/set-sandbox-cookie") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Sandbox Cookie Set</title></head>"
                "<body><script>document.title='SBSET:'+document.cookie;</script></body></html>",
                QByteArrayLiteral("Set-Cookie: rav120=sandbox_only; Path=/\r\n"));
        } else if (path == "/read-cookie") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Cookie Read</title></head>"
                "<body><script>document.title='READ:'+(document.cookie||'EMPTY');</script></body></html>");
        } else if (path == "/cross-cookie") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Cookie Source</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#3b0764;color:#fff}"
                "a{position:fixed;inset:0;display:block;width:100%;height:100%;color:#fff;font:600 24px sans-serif;padding:24px}</style>"
                "</head><body><a href=\"" + hostLocal + "/read-cookie\">Check Cookie</a></body></html>");
        } else if (path == "/window-open") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Window Open Source</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#1e293b;color:#fff}"
                "button{position:fixed;inset:0;width:100%;height:100%;border:0;background:#0f766e;color:#fff;font:600 24px sans-serif}</style>"
                "</head><body><button id=\"openBtn\">Open Popup</button><script>"
                "document.getElementById('openBtn').addEventListener('click', function(){"
                "  window.__w = window.open(\"" + hostLocal + "/dest\", \"rav113win\", \"width=600,height=400\");"
                "  document.title = (window.__w && !window.__w.closed) ? 'OPENED:ok' : 'OPENED:closed';"
                "});"
                "</script></body></html>");
        } else if (path == "/window-open-cookie") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Window Open Cookie Source</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#1e293b;color:#fff}"
                "button{position:fixed;inset:0;width:100%;height:100%;border:0;background:#7c3aed;color:#fff;font:600 24px sans-serif}</style>"
                "</head><body><button id=\"openBtn\">Open Cookie Popup</button><script>"
                "document.getElementById('openBtn').addEventListener('click', function(){"
                "  window.__w = window.open(\"" + hostLocal + "/read-cookie\", \"rav120win\", \"width=600,height=400\");"
                "});"
                "</script></body></html>");
        } else if (path == "/same-blank") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Same Blank Source</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#14532d;color:#fff}"
                "a{position:fixed;inset:0;display:block;width:100%;height:100%;color:#fff;font:600 24px sans-serif;padding:24px}</style>"
                "</head><body><a href=\"" + hostIp + "/same-dest\" target=\"_blank\">Open Same Blank</a></body></html>");
        } else if (path == "/cross-focus") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Cross Focus Source</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#312e81;color:#fff}"
                "a{position:fixed;inset:0;display:block;width:100%;height:100%;color:#fff;font:600 24px sans-serif;padding:24px}</style>"
                "</head><body><a id=\"lnk\" href=\"" + hostLocal + "/dest\" autofocus>Focused Cross Link</a>"
                "<script>document.getElementById('lnk').focus();</script></body></html>");
        } else if (path == "/script-noopener-popup") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Script Noopener Source</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#1e293b;color:#fff}"
                "button{position:fixed;inset:0;width:100%;height:100%;border:0;background:#334155;color:#fff;font:600 24px sans-serif}</style>"
                "</head><body><button id=\"openBtn\">Open Noopener Popup</button><script>"
                "document.getElementById('openBtn').addEventListener('click', function(){"
                "  window.open(\"" + hostIp + "/cross\", \"_blank\", \"noopener\");"
                "});"
                "</script></body></html>");
        } else if (path == "/script-popup-delayed") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Script Delayed Popup Source</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#1e293b;color:#fff}"
                "button{position:fixed;inset:0;width:100%;height:100%;border:0;background:#475569;color:#fff;font:600 24px sans-serif}</style>"
                "</head><body><button id=\"openBtn\">Open Delayed Popup</button><script>"
                "document.getElementById('openBtn').addEventListener('click', function(){"
                "  var w = window.open(\"\", \"rav113pop\");"
                "  setTimeout(function(){ w.location.href = \"" + hostIp + "/cross\"; }, 50);"
                "});"
                "</script></body></html>");
        } else if (path == "/url-redirect-302") {
            QByteArray const target = queryTargetOrDefault(hostLocal + "/read-cookie");
            QByteArray const redirResp = QByteArrayLiteral("HTTP/1.1 302 Found\r\n"
                                                           "Location: ")
                + target
                + QByteArrayLiteral("\r\n"
                                    "Cache-Control: no-store\r\n"
                                    "Content-Length: 0\r\n"
                                    "Connection: close\r\n\r\n");
            (void)::send(clientFd, redirResp.constData(), static_cast<size_t>(redirResp.size()), MSG_NOSIGNAL);
        } else if (path == "/url-redirect-meta") {
            QByteArray const target = queryTargetOrDefault(hostLocal + "/read-cookie");
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Redirecting...</title>"
                "<meta http-equiv=\"refresh\" content=\"0;url=" + target + "\">"
                "</head><body><script>window.location.replace(\"" + target + "\");</script></body></html>");
        } else if (path == "/gmail-blank-redirect") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Gmail Blank Redirect</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#0f172a;color:#fff}"
                "a{position:fixed;inset:0;display:block;width:100%;height:100%;color:#fff;font:600 24px sans-serif;padding:24px}</style>"
                "</head><body><a href=\"" + hostIp + "/url-redirect-302?q=" + encodedReadCookie + "\" target=\"_blank\" rel=\"noopener noreferrer\">Open Gmail Redirect</a></body></html>");
        } else if (path == "/gmail-blank-meta-redirect") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Gmail Meta Redirect</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#0f172a;color:#fff}"
                "a{position:fixed;inset:0;display:block;width:100%;height:100%;color:#fff;font:600 24px sans-serif;padding:24px}</style>"
                "</head><body><a href=\"" + hostIp + "/url-redirect-meta?q=" + encodedReadCookie + "\" target=\"_blank\" rel=\"noopener noreferrer\">Open Gmail Meta Redirect</a></body></html>");
        } else if (path == "/gmail-intab-redirect") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Gmail In-Tab Redirect</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#0f172a;color:#fff}"
                "a{position:fixed;inset:0;display:block;width:100%;height:100%;color:#fff;font:600 24px sans-serif;padding:24px}</style>"
                "</head><body><a href=\"" + hostIp + "/url-redirect-302?q=" + encodedReadCookie + "\">Open Gmail In-Tab Redirect</a></body></html>");
        } else if (path == "/gmail-window-open-noopener") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Gmail Window Open Noopener</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#1e293b;color:#fff}"
                "button{position:fixed;inset:0;width:100%;height:100%;border:0;background:#2563eb;color:#fff;font:600 24px sans-serif}</style>"
                "</head><body><button id=\"openBtn\">Open Noopener Redirect</button><script>"
                "document.getElementById('openBtn').addEventListener('click', function(){"
                "  window.open(\"" + hostIp + "/url-redirect-302?q=" + encodedReadCookie + "\", \"_blank\", \"noopener\");"
                "});"
                "</script></body></html>");
        } else if (path == "/gmail-window-open-noopener-direct") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Gmail Window Open Noopener Direct</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#1e293b;color:#fff}"
                "button{position:fixed;inset:0;width:100%;height:100%;border:0;background:#1d4ed8;color:#fff;font:600 24px sans-serif}</style>"
                "</head><body><button id=\"openBtn\">Open Noopener Direct</button><script>"
                "document.getElementById('openBtn').addEventListener('click', function(){"
                "  window.open(\"" + hostLocal + "/read-cookie\", \"_blank\", \"noopener\");"
                "});"
                "</script></body></html>");
        } else if (path == "/gmail-window-open-blank-then-nav") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Gmail Blank Then Nav</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#1e293b;color:#fff}"
                "button{position:fixed;inset:0;width:100%;height:100%;border:0;background:#0e7490;color:#fff;font:600 24px sans-serif}</style>"
                "</head><body><button id=\"openBtn\">Open Blank Then Nav</button><script>"
                "document.getElementById('openBtn').addEventListener('click', function(){"
                "  var w = window.open(\"\", \"rav120gmailblank\");"
                "  setTimeout(function(){ if (w) w.location.href = \"" + hostIp + "/url-redirect-302?q=" + encodedReadCookie + "\"; }, 30);"
                "});"
                "</script></body></html>");
        } else if (path == "/sso-source") {
            m_ssoSourceHits.fetch_add(1, std::memory_order_acq_rel);
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>SSO Source</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#0f172a;color:#fff}"
                "a{position:fixed;inset:0;display:block;width:100%;height:100%;color:#fff;font:600 24px sans-serif;padding:24px}</style>"
                "</head><body><a href=\"" + hostIp + "/sso-start\">Sign In</a></body></html>");
        } else if (path == "/sso-source-blank") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>SSO Source Blank</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#0f172a;color:#fff}"
                "a{position:fixed;inset:0;display:block;width:100%;height:100%;color:#fff;font:600 24px sans-serif;padding:24px}</style>"
                "</head><body><a href=\"" + hostIp + "/sso-start\" target=\"_blank\" rel=\"noopener noreferrer\">Sign In Blank</a></body></html>");
        } else if (path == "/sso-start") {
            QByteArray const redirResp = QByteArrayLiteral("HTTP/1.1 302 Found\r\n"
                                                           "Location: ")
                + hostLocal
                + QByteArrayLiteral("/idp?return=back\r\n"
                                    "Cache-Control: no-store\r\n"
                                    "Content-Length: 0\r\n"
                                    "Connection: close\r\n\r\n");
            (void)::send(clientFd, redirResp.constData(), static_cast<size_t>(redirResp.size()), MSG_NOSIGNAL);
        } else if (path == "/oauth2-source") {
            m_ssoSourceHits.fetch_add(1, std::memory_order_acq_rel);
            QByteArray const encIdp = QUrl::toPercentEncoding(QString::fromLatin1(hostLocal + "/idp?return=oauth2"));
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>OAuth2 Source</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#0f172a;color:#fff}"
                "a{position:fixed;inset:0;display:block;width:100%;height:100%;color:#fff;font:600 24px sans-serif;padding:24px}</style>"
                "</head><body><a href=\"" + hostIp + "/oauth2/redirect?url=" + encIdp + "\">Continue with OAuth2</a></body></html>");
        } else if (path == "/oauth2/redirect") {
            QByteArray const redirResp = QByteArrayLiteral("HTTP/1.1 302 Found\r\n"
                                                           "Location: ")
                + hostLocal
                + QByteArrayLiteral("/idp?return=oauth2\r\n"
                                    "Cache-Control: no-store\r\n"
                                    "Content-Length: 0\r\n"
                                    "Connection: close\r\n\r\n");
            (void)::send(clientFd, redirResp.constData(), static_cast<size_t>(redirResp.size()), MSG_NOSIGNAL);
        } else if (path == "/userinfo-wrapper-source") {
            QByteArray const encUserInfo = QUrl::toPercentEncoding(QString::fromLatin1("http://user:pass@localhost:" + portStr + "/idp"));
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Userinfo Wrapper Source</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#0f172a;color:#fff}"
                "a{position:fixed;inset:0;display:block;width:100%;height:100%;color:#fff;font:600 24px sans-serif;padding:24px}</style>"
                "</head><body><a href=\"" + hostIp + "/url-redirect-warn?q=" + encUserInfo + "\">Userinfo Link</a></body></html>");
        } else if (path == "/url-redirect-warn") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Wrapper Warning</title></head>"
                "<body><h1>Redirect Warning</h1></body></html>");
        } else if (path == "/idp") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>IdP Sign In</title></head>"
                "<body><h1>Identity Provider</h1></body></html>");
        } else if (path == "/referrer-blank" || path == "/referrer-blank-noreferrer" || path == "/referrer-same-tab"
            || path == "/referrer-window-open" || path == "/referrer-blank-wrapped") {
            // RAV-189: the same destination, reached by each way a click can end up in Mini Ravel.
            QByteArray const dest = hostLocal + "/referrer-dest?from=" + path.mid(1);
            QByteArray attrs = "href=\"" + dest + "\" target=\"_blank\" rel=\"noopener ugc\"";
            if (path == "/referrer-blank-noreferrer")
                attrs = "href=\"" + dest + "\" target=\"_blank\" rel=\"noopener noreferrer\"";
            else if (path == "/referrer-same-tab")
                attrs = "href=\"" + dest + "\"";
            else if (path == "/referrer-window-open")
                attrs = "href=\"#\" onclick=\"window.open('" + dest + "', '_blank'); return false;\"";
            else if (path == "/referrer-blank-wrapped")
                attrs = "href=\"" + hostIp + "/url-redirect-302?q=" + QUrl::toPercentEncoding(QString::fromLatin1(dest)) + "\" target=\"_blank\" rel=\"noopener\"";
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Referrer Source</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#0f172a;color:#fff}"
                "a{position:fixed;inset:0;display:block;width:100%;height:100%;color:#fff;font:600 24px sans-serif;padding:24px}</style>"
                "</head><body><a " + attrs + ">Open Link</a></body></html>");
        } else if (path == "/link-to") {
            // A target=_blank link to the address in ?q=.
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Link Source</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#0f172a;color:#fff}"
                "a{position:fixed;inset:0;display:block;width:100%;height:100%;color:#fff;font:600 24px sans-serif;padding:24px}</style>"
                "</head><body><a href=\"" + queryTargetOrDefault(hostLocal + "/dest") + "\" target=\"_blank\" rel=\"noopener\">Open Link</a></body></html>");
        } else if (path == "/referrer-dest") {
            {
                std::lock_guard<std::mutex> lock(m_referrerDestMutex);
                ++m_referrerDestHits[qIdx >= 0 ? fullPath.mid(qIdx + 1) : QByteArray()];
            }
            // Like an image host that shows the picture only when the click came from its own site.
            QByteArray referer = "none";
            for (QByteArray const& line : req.split('\n')) {
                if (line.toLower().startsWith("referer:"))
                    referer = line.mid(8).trimmed();
            }
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>REFERRER:" + referer + "</title></head>"
                "<body><h1>Referrer destination</h1></body></html>");
        } else if (path == "/middle-script" || path == "/middle-direct" || path == "/middle-redirect") {
            m_onceSourceHits.fetch_add(1, std::memory_order_acq_rel);
            QByteArray const dest = hostLocal + "/once-dest";
            QByteArray const href = path == "/middle-redirect"
                ? hostIp + "/url-redirect-302?q=" + QUrl::toPercentEncoding(QString::fromLatin1(dest))
                : dest;
            QByteArray handler;
            if (path == "/middle-script")
                handler = " onauxclick=\"event.preventDefault(); window.open(this.href, '_blank');\"";
            if (path == "/middle-redirect")
                handler = " onauxclick=\"event.preventDefault(); const w = window.open(this.href, '_blank');"
                          " setTimeout(() => w?.focus(), 150);\"";
            sendResponse(clientFd, "<!doctype html><a style='position:fixed;inset:0' href='"
                + href + "'" + handler + ">Read more</a>");
        } else if (path == "/clicks") {
            // A link above a blank area. The page's own script comes with the address; busy(ms) keeps the page from
            // answering, as a slow site does.
            QUrlQuery const query(QString::fromUtf8(fullPath.mid(qIdx + 1)));
            sendResponse(clientFd,
                "<!doctype html><title>Clicks</title>"
                "<a id=a style='position:fixed;left:0;top:0;right:0;height:300px' href='" + hostLocal + "/once-dest'>Read more</a>"
                "<script>const busy = ms => { const end = performance.now() + ms; while (performance.now() < end); };"
                "const show = () => window.open(a.href, '_blank');"
                + query.queryItemValue(QStringLiteral("js"), QUrl::FullyDecoded).toUtf8() + "</script>");
        } else if (path == "/once-dest") {
            int const hit = m_onceDestHits.fetch_add(1, std::memory_order_acq_rel) + 1;
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>ONCE:" + QByteArray::number(hit) + "</title></head>"
                "<body><h1>One-time destination hit " + QByteArray::number(hit) + "</h1></body></html>");
        } else if (path == "/once-source-blank-302") {
            m_onceSourceHits.fetch_add(1, std::memory_order_acq_rel);
            QByteArray const encOnce = QUrl::toPercentEncoding(QString::fromLatin1(hostLocal + "/once-dest?case=blank302"));
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Once Blank 302</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#0f172a;color:#fff}"
                "a{position:fixed;inset:0;display:block;width:100%;height:100%;color:#fff;font:600 24px sans-serif;padding:24px}</style>"
                "</head><body><a href=\"" + hostIp + "/url-redirect-302?q=" + encOnce + "\" target=\"_blank\" rel=\"noopener noreferrer\">Once Blank 302</a></body></html>");
        } else if (path == "/once-source-blank-meta") {
            m_onceSourceHits.fetch_add(1, std::memory_order_acq_rel);
            QByteArray const encOnce = QUrl::toPercentEncoding(QString::fromLatin1(hostLocal + "/once-dest?case=blankmeta"));
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Once Blank Meta</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#0f172a;color:#fff}"
                "a{position:fixed;inset:0;display:block;width:100%;height:100%;color:#fff;font:600 24px sans-serif;padding:24px}</style>"
                "</head><body><a href=\"" + hostIp + "/url-redirect-meta?q=" + encOnce + "\" target=\"_blank\" rel=\"noopener noreferrer\">Once Blank Meta</a></body></html>");
        } else if (path == "/once-source-intab-302") {
            m_onceSourceHits.fetch_add(1, std::memory_order_acq_rel);
            QByteArray const encOnce = QUrl::toPercentEncoding(QString::fromLatin1(hostLocal + "/once-dest?case=intab302"));
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Once InTab 302</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#0f172a;color:#fff}"
                "a{position:fixed;inset:0;display:block;width:100%;height:100%;color:#fff;font:600 24px sans-serif;padding:24px}</style>"
                "</head><body><a href=\"" + hostIp + "/url-redirect-302?q=" + encOnce + "\">Once InTab 302</a></body></html>");
        } else if (path == "/once-source-intab-meta") {
            m_onceSourceHits.fetch_add(1, std::memory_order_acq_rel);
            QByteArray const encOnce = QUrl::toPercentEncoding(QString::fromLatin1(hostLocal + "/once-dest?case=intabmeta"));
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Once InTab Meta</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#0f172a;color:#fff}"
                "a{position:fixed;inset:0;display:block;width:100%;height:100%;color:#fff;font:600 24px sans-serif;padding:24px}</style>"
                "</head><body><a href=\"" + hostIp + "/url-redirect-meta?q=" + encOnce + "\">Once InTab Meta</a></body></html>");
        } else if (path == "/gmail-window-open-click") {
            QByteArray const encOnce = QUrl::toPercentEncoding(QString::fromLatin1(hostLocal + "/once-dest?case=winopen"));
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Gmail Window Open Click</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#1e293b;color:#fff}"
                "button{position:fixed;inset:0;width:100%;height:100%;border:0;background:#2563eb;color:#fff;font:600 24px sans-serif}</style>"
                "</head><body><button id=\"openBtn\">Open Window</button><script>"
                "document.getElementById('openBtn').addEventListener('click', function(){"
                "  window.open(\"" + hostLocal + "/once-dest?case=winopen\", \"_blank\");"
                "});"
                "</script></body></html>");
        } else if (path == "/gmail-window-open-wrapped") {
            QByteArray const encOnce = QUrl::toPercentEncoding(QString::fromLatin1(hostLocal + "/once-dest?case=winopenwrap"));
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Gmail Window Open Wrapped</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#1e293b;color:#fff}"
                "button{position:fixed;inset:0;width:100%;height:100%;border:0;background:#1d4ed8;color:#fff;font:600 24px sans-serif}</style>"
                "</head><body><button id=\"openBtn\">Open Wrapped</button><script>"
                "document.getElementById('openBtn').addEventListener('click', function(){"
                "  window.open(\"" + hostIp + "/url-redirect-302?q=" + encOnce + "\", \"_blank\");"
                "});"
                "</script></body></html>");
        } else if (path == "/gmail-window-open-cookie") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Gmail Window Open Cookie</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#1e293b;color:#fff}"
                "button{position:fixed;inset:0;width:100%;height:100%;border:0;background:#0284c7;color:#fff;font:600 24px sans-serif}</style>"
                "</head><body><button id=\"openBtn\">Open Cookie</button><script>"
                "document.getElementById('openBtn').addEventListener('click', function(){"
                "  window.open(\"" + hostLocal + "/read-cookie\", \"_blank\");"
                "});"
                "</script></body></html>");
        } else if (path == "/cross-blank-opener") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Cross Blank Opener</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#1e293b;color:#fff}"
                "a{position:fixed;inset:0;display:block;width:100%;height:100%;color:#fff;font:600 24px sans-serif;padding:24px}</style>"
                "</head><body><a href=\"" + hostLocal + "/once-dest?case=relopener\" target=\"_blank\" rel=\"opener\">Open Rel Opener</a></body></html>");
        } else if (path == "/blank-then-nav-sync") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Blank Then Nav Sync</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#1e293b;color:#fff}"
                "button{position:fixed;inset:0;width:100%;height:100%;border:0;background:#0f766e;color:#fff;font:600 24px sans-serif}</style>"
                "</head><body><button id=\"openBtn\">Open Blank Sync</button><script>"
                "document.getElementById('openBtn').addEventListener('click', function(){"
                "  var w = window.open(\"\", \"_blank\");"
                "  if (w) { w.location.href = \"" + hostLocal + "/once-dest?case=blanksync\"; }"
                "});"
                "</script></body></html>");
        } else if (path == "/blank-then-nav-delayed-wrapped") {
            QByteArray const encOnce = QUrl::toPercentEncoding(QString::fromLatin1(hostLocal + "/once-dest?case=blankwrap"));
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Blank Then Nav Delayed Wrapped</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#1e293b;color:#fff}"
                "button{position:fixed;inset:0;width:100%;height:100%;border:0;background:#0e7490;color:#fff;font:600 24px sans-serif}</style>"
                "</head><body><button id=\"openBtn\">Open Blank Delayed</button><script>"
                "document.getElementById('openBtn').addEventListener('click', function(){"
                "  var w = window.open(\"about:blank\", \"_blank\");"
                "  setTimeout(function(){ if (w) { w.opener = null; w.location.href = \"" + hostIp + "/url-redirect-302?q=" + encOnce + "\"; } }, 40);"
                "});"
                "</script></body></html>");
        } else if (path == "/blank-then-nav-same-site") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Blank Then Nav Same Site</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#14532d;color:#fff}"
                "button{position:fixed;inset:0;width:100%;height:100%;border:0;background:#15803d;color:#fff;font:600 24px sans-serif}</style>"
                "</head><body><button id=\"openBtn\">Open Blank Same</button><script>"
                "document.getElementById('openBtn').addEventListener('click', function(){"
                "  var w = window.open(\"\", \"_blank\");"
                "  setTimeout(function(){ if (w) { w.location.href = \"" + hostIp + "/same-dest\"; } }, 40);"
                "});"
                "</script></body></html>");
        } else if (path == "/oauth-popup-features-src") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>OAuth Features Src</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#1e293b;color:#fff}"
                "button{position:fixed;inset:0;width:100%;height:100%;border:0;background:#7c3aed;color:#fff;font:600 24px sans-serif}</style>"
                "</head><body><button id=\"openBtn\">Sign in Popup</button><script>"
                "window.addEventListener('message', function(ev){ document.title = 'OAUTH:' + ev.data; });"
                "document.getElementById('openBtn').addEventListener('click', function(){"
                "  window.__oauthWin = window.open(\"" + hostLocal + "/oauth-reply\", \"oauth_win\", \"width=500,height=600\");"
                "});"
                "</script></body></html>");
        } else if (path == "/oauth-popup-blank-src") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>OAuth Blank Src</title>"
                "<style>html,body{margin:0;padding:0;width:100%;height:100%;background:#1e293b;color:#fff}"
                "button{position:fixed;inset:0;width:100%;height:100%;border:0;background:#6d28d9;color:#fff;font:600 24px sans-serif}</style>"
                "</head><body><button id=\"openBtn\">Sign in Blank</button><script>"
                "window.addEventListener('message', function(ev){ document.title = 'OAUTH:' + ev.data; });"
                "document.getElementById('openBtn').addEventListener('click', function(){"
                "  window.__oauthWin = window.open(\"" + hostLocal + "/oauth/authorize?client_id=rav113\", \"_blank\");"
                "});"
                "</script></body></html>");
        } else if (path == "/oauth-reply" || path == "/oauth/authorize") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>OAuth Reply</title></head>"
                "<body><script>"
                "if (window.opener) { window.opener.postMessage('DONE', '*'); document.title = 'OPENER:OK'; }"
                "else { document.title = 'OPENER:MISSING'; }"
                "</script></body></html>");
        } else if (path == "/no-gesture-popup") {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>No Gesture Popup</title></head>"
                "<body><script>"
                "setTimeout(function(){ window.open(\"" + hostLocal + "/dest\", \"_blank\"); }, 80);"
                "</script></body></html>");
        } else {
            sendResponse(clientFd,
                "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Idle</title></head><body>OK</body></html>");
        }
        ::close(clientFd);
    }

    void runLoop()
    {
        while (!m_stop.load(std::memory_order_acquire)) {
            struct pollfd fds[3] {};
            nfds_t count = 0;
            if (m_listenFd4 >= 0) {
                fds[count].fd = m_listenFd4;
                fds[count].events = POLLIN;
                ++count;
            }
            if (m_listenFd6 >= 0) {
                fds[count].fd = m_listenFd6;
                fds[count].events = POLLIN;
                ++count;
            }
            if (m_listenFdAlone >= 0) {
                fds[count].fd = m_listenFdAlone;
                fds[count].events = POLLIN;
                ++count;
            }
            if (count == 0 || ::poll(fds, count, 40) <= 0)
                continue;
            for (nfds_t i = 0; i < count; ++i) {
                if (!(fds[i].revents & POLLIN))
                    continue;
                int const clientFd = ::accept(fds[i].fd, nullptr, nullptr);
                if (clientFd >= 0)
                    handleClient(clientFd);
            }
        }
    }

    int m_listenFd4 { -1 };
    int m_listenFd6 { -1 };
    int m_listenFdAlone { -1 };
    uint16_t m_port { 0 };
    std::atomic<bool> m_stop { false };
    mutable std::atomic<int> m_ssoSourceHits { 0 };
    mutable std::atomic<int> m_onceDestHits { 0 };
    mutable std::atomic<int> m_onceSourceHits { 0 };
    mutable std::mutex m_referrerDestMutex;
    mutable QHash<QByteArray, int> m_referrerDestHits;
    std::thread m_thread;
};

void pumpMs(int ms)
{
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

bool waitUntil(std::function<bool()> const& pred, int timeoutMs = 8000)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (pred())
            return true;
        pumpMs(25);
    }
    return pred();
}

QQuickItem* findQuickItem(QQuickItem* root, QString const& objectName)
{
    if (!root)
        return nullptr;
    if (root->objectName() == objectName)
        return root;
    for (QQuickItem* child : root->childItems()) {
        if (auto* found = findQuickItem(child, objectName))
            return found;
    }
    return nullptr;
}

} // namespace

class LinkRoutingPromoteSpy final : public QObject {
    Q_OBJECT
public:
    int tabId { -1 };
    QString workspaceId;
    void reset()
    {
        tabId = -1;
        workspaceId.clear();
    }
public slots:
    void onPromoted(QString const& wsId, QString const&, int createdTabId)
    {
        workspaceId = wsId;
        tabId = createdTabId;
    }
};

bool runVerifyLinkRouting(VerifyContext& ctx)
{
    QApplication& app = *ctx.app;
    QQmlApplicationEngine& engine = *ctx.engine;
    RavelConfig* config = ctx.config;

    QTimer::singleShot(0, &app, [&app, &engine, config, sandboxCfgPath = ctx.verifySandboxConfigPath, sandboxThemePath = ctx.verifySandboxThemePath]() {
        int failures = 0;
        auto check = [&](bool ok, QString const& name, QString const& detail = {}) {
            if (ok) {
                std::cout << "PASS " << name.toStdString() << "\n";
            } else {
                ++failures;
                std::cerr << "FAIL " << name.toStdString();
                if (!detail.isEmpty())
                    std::cerr << " (" << detail.toStdString() << ")";
                std::cerr << "\n";
            }
        };

        auto finish = [&](int code) {
            QTimer::singleShot(0, &app, [code]() { QCoreApplication::exit(code); });
        };

        if (engine.rootObjects().isEmpty()) {
            std::cerr << "FAIL verify-link-routing: missing root object\n";
            finish(1);
            return;
        }
        QObject* rootObj = engine.rootObjects().first();
        auto* rootWindow = qobject_cast<QQuickWindow*>(rootObj);
        auto* peekWin = rootObj->findChild<QQuickWindow*>(QStringLiteral("peekWindow"));
        auto* tabMgr = rootObj->findChild<TabManager*>(QStringLiteral("tabManager"));
        auto* siteControls = rootObj->findChild<QObject*>(QStringLiteral("siteControlsPopover"));
        auto* urlPill = rootObj->findChild<QQuickItem*>(QStringLiteral("urlPill"));
        if (!rootWindow || !peekWin || !tabMgr || !config || !siteControls || !urlPill) {
            std::cerr << "FAIL verify-link-routing: missing core QML/C++ objects\n";
            finish(1);
            return;
        }

        LinkRoutingHttpServer server;
        if (!server.start()) {
            std::cerr << "FAIL verify-link-routing: failed to start loopback HTTP server\n";
            finish(1);
            return;
        }
        QString const ipBase = QStringLiteral("http://127.0.0.1:%1").arg(server.port());
        QString const localBase = QStringLiteral("http://localhost:%1").arg(server.port());

        rootWindow->setWidth(1280);
        rootWindow->setHeight(800);
        rootWindow->show();
        config->setThemeMode(QStringLiteral("dark"));
        config->setPeekEnabled(true);
        config->setPeekPinnedLinks(QStringLiteral("peek"));
        config->setPeekTabLinks(QStringLiteral("normal"));
        config->flushPendingWrites();
        pumpMs(250);

        auto peekActive = [&]() {
            return peekWin->property("peekActive").toBool() && peekWin->isVisible();
        };
        auto peekUrl = [&]() {
            return peekWin->property("currentUrl").toString();
        };
        auto peekWebView = [&]() -> RavelWebViewItem* {
            return peekWin->property("activeWebView").value<RavelWebViewItem*>();
        };
        // A link clicked while another Mini Ravel is showing has a second
        // window. Follow that page through its own load, promotion and close.
        auto linkWindow = [&]() -> QQuickWindow* {
            for (auto* w : rootObj->findChildren<QQuickWindow*>(QStringLiteral("miniRavelWindow"))) {
                if (w->isVisible() && w->property("peekActive").toBool())
                    return w;
            }
            return nullptr;
        };
        auto latestView = [&]() -> RavelWebViewItem* {
            auto* w = linkWindow();
            return w ? w->property("activeWebView").value<RavelWebViewItem*>() : peekWebView();
        };
        auto dismissPeek = [&]() {
            if (auto* w = linkWindow()) {
                QMetaObject::invokeMethod(w, "dismissPeek");
                waitUntil([&]() { return !linkWindow(); }, 3000);
            }
            if (peekWin->property("peekActive").toBool() || peekWin->isVisible()) {
                QMetaObject::invokeMethod(peekWin, "dismissPeek");
                waitUntil([&]() { return !peekWin->property("peekActive").toBool() && !peekWin->isVisible(); }, 3000);
                pumpMs(100);
            }
        };
        auto loadAndReady = [&](int tabId, QString const& url) -> RavelWebViewItem* {
            tabMgr->activateTab(tabId);
            RavelWebViewItem* view = nullptr;
            waitUntil([&]() {
                view = tabMgr->webViewForTab(tabId);
                return view && view->hasLivePageView();
            }, 5000);
            if (!view)
                return nullptr;
            if (view->url() != url)
                view->loadUrl(url);
            // url() changes at once and isLoading() a little later, so only committedUrl() shows the page arrived.
            waitUntil([&]() {
                return view->committedUrl() == url && !view->isLoading() && view->width() > 200 && view->height() > 200;
            }, 7000);
            pumpMs(220);
            return view;
        };
        auto clickViewport = [&](RavelWebViewItem* view, Qt::MouseButton btn = Qt::LeftButton, Qt::KeyboardModifiers mods = Qt::NoModifier) {
            if (!view)
                return;
            view->forceActiveFocus();
            qreal const cx = std::min<qreal>(140.0, view->width() * 0.5);
            qreal const cy = std::min<qreal>(140.0, view->height() * 0.5);
            view->sendSyntheticClickForTesting(cx, cy, btn, mods);
        };

        // 1. Essential tab: default is Mini Ravel, tab URL stays unchanged.
        int const essTab = tabMgr->createTab(ipBase + QStringLiteral("/cross"), true);
        tabMgr->setTabEssential(essTab, true);
        if (auto* v = loadAndReady(essTab, ipBase + QStringLiteral("/cross"))) {
            clickViewport(v);
            bool const opened = waitUntil([&]() { return peekActive() && peekUrl().startsWith(localBase + QStringLiteral("/dest")); }, 5000);
            pumpMs(220);
            check(opened && v->url() == ipBase + QStringLiteral("/cross"),
                QStringLiteral("1.essential-default-mini-ravel"),
                QStringLiteral("opened=%1 peekUrl=%2 tabUrl=%3").arg(opened).arg(peekUrl(), v->url()));
            dismissPeek();

            config->setPeekPinnedLinks(QStringLiteral("normal"));
            clickViewport(v);
            bool const stayed = waitUntil([&]() { return v->url().startsWith(localBase + QStringLiteral("/dest")); }, 5000);
            check(stayed && !peekActive(),
                QStringLiteral("2.essential-setting-normal"),
                QStringLiteral("stayed=%1 peekActive=%2 tabUrl=%3").arg(stayed).arg(peekActive()).arg(v->url()));
        } else {
            check(false, QStringLiteral("1.essential-load-ready"));
        }

        // 2. Pinned tab: default is Mini Ravel, setting normal opens in tab.
        config->setPeekPinnedLinks(QStringLiteral("peek"));
        int const pinTab = tabMgr->createTab(ipBase + QStringLiteral("/cross"), true);
        tabMgr->setTabPinned(pinTab, true);
        if (auto* v = loadAndReady(pinTab, ipBase + QStringLiteral("/cross"))) {
            clickViewport(v);
            bool const opened = waitUntil([&]() { return peekActive() && peekUrl().startsWith(localBase + QStringLiteral("/dest")); }, 5000);
            pumpMs(220);
            check(opened && v->url() == ipBase + QStringLiteral("/cross"),
                QStringLiteral("3.pinned-default-mini-ravel"),
                QStringLiteral("opened=%1 peekUrl=%2 tabUrl=%3").arg(opened).arg(peekUrl(), v->url()));
            dismissPeek();

            config->setPeekPinnedLinks(QStringLiteral("normal"));
            clickViewport(v);
            bool const stayed = waitUntil([&]() { return v->url().startsWith(localBase + QStringLiteral("/dest")); }, 5000);
            check(stayed && !peekActive(),
                QStringLiteral("4.pinned-setting-normal"),
                QStringLiteral("stayed=%1 peekActive=%2 tabUrl=%3").arg(stayed).arg(peekActive()).arg(v->url()));
        } else {
            check(false, QStringLiteral("3.pinned-load-ready"));
        }

        // 3. Ordinary tab: default is normal, tab_links = peek opens Mini Ravel.
        config->setPeekPinnedLinks(QStringLiteral("peek"));
        config->setPeekTabLinks(QStringLiteral("normal"));
        int const ordTab = tabMgr->createTab(ipBase + QStringLiteral("/cross"), true);
        if (auto* v = loadAndReady(ordTab, ipBase + QStringLiteral("/cross"))) {
            clickViewport(v);
            bool const stayed = waitUntil([&]() { return v->url().startsWith(localBase + QStringLiteral("/dest")); }, 5000);
            check(stayed && !peekActive(),
                QStringLiteral("5.ordinary-default-normal"),
                QStringLiteral("stayed=%1 peekActive=%2 tabUrl=%3").arg(stayed).arg(peekActive()).arg(v->url()));
        } else {
            check(false, QStringLiteral("5.ordinary-load-ready"));
        }

        config->setPeekTabLinks(QStringLiteral("peek"));
        if (auto* v = loadAndReady(ordTab, ipBase + QStringLiteral("/cross"))) {
            clickViewport(v);
            bool const opened = waitUntil([&]() { return peekActive() && peekUrl().startsWith(localBase + QStringLiteral("/dest")); }, 5000);
            pumpMs(220);
            check(opened && v->url() == ipBase + QStringLiteral("/cross"),
                QStringLiteral("6.ordinary-setting-mini-ravel"),
                QStringLiteral("opened=%1 peekUrl=%2 tabUrl=%3").arg(opened).arg(peekUrl(), v->url()));
            dismissPeek();
        } else {
            check(false, QStringLiteral("6.ordinary-load-ready"));
        }

        // 4. Site Controls override wins over tab-kind setting, persists in config.toml, and resets.
        config->setPeekTabLinks(QStringLiteral("peek"));
        if (auto* v = loadAndReady(ordTab, ipBase + QStringLiteral("/cross"))) {
            QMetaObject::invokeMethod(siteControls, "openNear", Q_ARG(QQuickItem*, urlPill), Q_ARG(bool, true));
            pumpMs(240);
            auto* scContent = siteControls->property("contentItem").value<QQuickItem*>();
            auto* row = scContent ? scContent->findChild<QQuickItem*>(QStringLiteral("siteControlPeekLinksRow")) : nullptr;
            bool const rowVis = row && row->isVisible();
            QMetaObject::invokeMethod(siteControls, "openPeekLinksMenu");
            pumpMs(150);
            auto* flyout = scContent ? scContent->findChild<QObject*>(QStringLiteral("siteControlPeekLinksFlyout")) : nullptr;
            if (!flyout)
                flyout = siteControls->findChild<QObject*>(QStringLiteral("siteControlPeekLinksFlyout"));
            bool const flyoutVis = flyout && flyout->property("visible").toBool();
            if (flyout)
                QMetaObject::invokeMethod(flyout, "menuItemTriggered", Q_ARG(QString, QStringLiteral("normal")));
            config->flushPendingWrites();
            pumpMs(150);

            RavelConfig reloaded(false);
            reloaded.loadFromPaths(sandboxCfgPath, sandboxThemePath, false);
            bool const persisted = reloaded.lastConfigValid()
                && reloaded.peekSiteOverrideForUrl(ipBase + QStringLiteral("/cross")) == QStringLiteral("normal");

            clickViewport(v);
            bool const stayed = waitUntil([&]() { return v->url().startsWith(localBase + QStringLiteral("/dest")); }, 5000);
            check(rowVis && flyoutVis && persisted && stayed && !peekActive(),
                QStringLiteral("7.site-override-wins-and-persists"),
                QStringLiteral("rowVis=%1 flyoutVis=%2 persisted=%3 stayed=%4 peekActive=%5").arg(rowVis).arg(flyoutVis).arg(persisted).arg(stayed).arg(peekActive()));
            QMetaObject::invokeMethod(siteControls, "close");

            // Reset back to Default and confirm it removes [peek.sites].
            config->setPeekSiteOverrideForUrl(ipBase + QStringLiteral("/cross"), QStringLiteral("default"));
            config->flushPendingWrites();
            RavelConfig reloadedAfterClear(false);
            reloadedAfterClear.loadFromPaths(sandboxCfgPath, sandboxThemePath, false);
            check(reloadedAfterClear.peekSiteOverrideForUrl(ipBase + QStringLiteral("/cross")).isEmpty(),
                QStringLiteral("8.site-override-reset-default"));
        } else {
            check(false, QStringLiteral("7.site-override-load-ready"));
        }

        // Capture screenshots when requested (dark & light for Settings rows + Site Controls row).
        QString const shotDir = qEnvironmentVariable("RAVEL_RAV113_SHOT_DIR");
        if (!shotDir.isEmpty()) {
            QDir().mkpath(shotDir);
            config->setPeekTabLinks(QStringLiteral("normal"));
            config->setPeekPinnedLinks(QStringLiteral("peek"));
            config->setPeekSiteOverrideForUrl(ipBase + QStringLiteral("/cross"), QStringLiteral("peek"));
            config->flushPendingWrites();

            loadAndReady(ordTab, ipBase + QStringLiteral("/cross"));
            config->setThemeMode(QStringLiteral("dark"));
            pumpMs(220);
            QMetaObject::invokeMethod(siteControls, "openNear", Q_ARG(QQuickItem*, urlPill), Q_ARG(bool, true));
            pumpMs(300);
            rootWindow->grabWindow().save(QDir(shotDir).filePath(QStringLiteral("site-controls-links-dark.png")));
            config->setThemeMode(QStringLiteral("light"));
            pumpMs(300);
            rootWindow->grabWindow().save(QDir(shotDir).filePath(QStringLiteral("site-controls-links-light.png")));
            QMetaObject::invokeMethod(siteControls, "close");
            pumpMs(150);

            // Reset override before continuing behavioral checks.
            config->setPeekSiteOverrideForUrl(ipBase + QStringLiteral("/cross"), QStringLiteral("default"));
            config->flushPendingWrites();

            // Open Settings -> General and scroll to the Mini Ravel rows.
            tabMgr->openSettings(QStringLiteral("general"));
            QQuickItem* settingsRow = nullptr;
            waitUntil([&]() {
                settingsRow = findQuickItem(rootWindow->contentItem(), QStringLiteral("settingsRow_peek_pinned_links"));
                return settingsRow != nullptr;
            }, 4000);
            if (settingsRow) {
                QQuickItem* settingsPage = findQuickItem(
                    rootWindow->contentItem(),
                    QStringLiteral("settingsPage_%1").arg(tabMgr->activeTabId()));
                if (!settingsPage) {
                    for (QQuickItem* p = settingsRow->parentItem(); p; p = p->parentItem()) {
                        if (p->objectName().startsWith(QStringLiteral("settingsPage_"))
                            || p->objectName() == QStringLiteral("peekSettingsPage")) {
                            settingsPage = p;
                            break;
                        }
                    }
                }
                if (settingsPage)
                    QMetaObject::invokeMethod(settingsPage, "scrollToRow", Q_ARG(QVariant, QVariant::fromValue(settingsRow)), Q_ARG(QVariant, false));
                config->setThemeMode(QStringLiteral("dark"));
                pumpMs(320);
                rootWindow->grabWindow().save(QDir(shotDir).filePath(QStringLiteral("settings-mini-ravel-dark.png")));
                config->setThemeMode(QStringLiteral("light"));
                pumpMs(320);
                rootWindow->grabWindow().save(QDir(shotDir).filePath(QStringLiteral("settings-mini-ravel-light.png")));
            } else {
                std::cerr << "WARN verify-link-routing: settingsRow_peek_pinned_links not found for screenshot\n";
            }
            config->setThemeMode(QStringLiteral("dark"));
            tabMgr->activateTab(ordTab);
            pumpMs(150);
        }

        // 5. Same-site links always open normally even when tab_links = peek + site override = peek.
        config->setPeekTabLinks(QStringLiteral("peek"));
        config->setPeekSiteOverrideForUrl(ipBase + QStringLiteral("/same"), QStringLiteral("peek"));
        if (auto* v = loadAndReady(ordTab, ipBase + QStringLiteral("/same"))) {
            clickViewport(v);
            bool const stayed = waitUntil([&]() { return v->url().startsWith(ipBase + QStringLiteral("/same-dest")); }, 5000);
            check(stayed && !peekActive(),
                QStringLiteral("9.same-site-always-normal"),
                QStringLiteral("stayed=%1 peekActive=%2 url=%3").arg(stayed).arg(peekActive()).arg(v->url()));
        } else {
            check(false, QStringLiteral("9.same-site-load-ready"));
        }
        config->setPeekSiteOverrideForUrl(ipBase + QStringLiteral("/same"), QStringLiteral("default"));

        // 6. Ctrl+click and middle-click still open a background tab.
        config->setPeekTabLinks(QStringLiteral("peek"));
        int const tabsBeforeCtrl = tabMgr->rowCount();
        if (auto* v = loadAndReady(ordTab, ipBase + QStringLiteral("/cross"))) {
            clickViewport(v, Qt::LeftButton, Qt::ControlModifier);
            bool const spawned = waitUntil([&]() { return tabMgr->rowCount() == tabsBeforeCtrl + 1; }, 5000);
            pumpMs(180);
            check(spawned && tabMgr->activeTabId() == ordTab && !peekActive(),
                QStringLiteral("10.ctrl-click-background-tab"),
                QStringLiteral("spawned=%1 active=%2 ord=%3 peek=%4").arg(spawned).arg(tabMgr->activeTabId()).arg(ordTab).arg(peekActive()));
        } else {
            check(false, QStringLiteral("10.ctrl-click-load-ready"));
        }
        int const tabsBeforeMid = tabMgr->rowCount();
        if (auto* v = loadAndReady(ordTab, ipBase + QStringLiteral("/cross"))) {
            clickViewport(v, Qt::MiddleButton, Qt::NoModifier);
            bool const spawned = waitUntil([&]() { return tabMgr->rowCount() == tabsBeforeMid + 1; }, 5000);
            pumpMs(180);
            check(spawned && tabMgr->activeTabId() == ordTab && !peekActive(),
                QStringLiteral("11.middle-click-background-tab"),
                QStringLiteral("spawned=%1 active=%2 ord=%3 peek=%4").arg(spawned).arg(tabMgr->activeTabId()).arg(ordTab).arg(peekActive()));
        } else {
            check(false, QStringLiteral("11.middle-click-load-ready"));
        }

        // 7. Script redirect without click stays in tab.
        if (auto* v = loadAndReady(ordTab, ipBase + QStringLiteral("/redirect"))) {
            bool const redirected = waitUntil([&]() { return v->url().startsWith(localBase + QStringLiteral("/dest")); }, 5000);
            check(redirected && !peekActive(),
                QStringLiteral("12.script-redirect-unaffected"),
                QStringLiteral("redirected=%1 peek=%2 url=%3").arg(redirected).arg(peekActive()).arg(v->url()));
        } else {
            check(false, QStringLiteral("12.script-redirect-load-ready"));
        }

        // 8. Form submit stays in tab.
        if (auto* v = loadAndReady(ordTab, ipBase + QStringLiteral("/form"))) {
            clickViewport(v);
            bool const submitted = waitUntil([&]() { return v->url().startsWith(localBase + QStringLiteral("/dest")); }, 5000);
            check(submitted && !peekActive(),
                QStringLiteral("13.form-submit-unaffected"),
                QStringLiteral("submitted=%1 peek=%2 url=%3").arg(submitted).arg(peekActive()).arg(v->url()));
        } else {
            check(false, QStringLiteral("13.form-submit-load-ready"));
        }

        // 9. target="_blank" follows the rules.
        config->setPeekTabLinks(QStringLiteral("peek"));
        if (auto* v = loadAndReady(ordTab, ipBase + QStringLiteral("/cross-blank"))) {
            int const countBefore = tabMgr->rowCount();
            clickViewport(v);
            bool const opened = waitUntil([&]() { return peekActive() && peekUrl().startsWith(localBase + QStringLiteral("/dest")); }, 5000);
            pumpMs(150);
            check(opened && tabMgr->rowCount() == countBefore,
                QStringLiteral("14.target-blank-mini-ravel"),
                QStringLiteral("opened=%1 countBefore=%2 countAfter=%3").arg(opened).arg(countBefore).arg(tabMgr->rowCount()));
            dismissPeek();
        } else {
            check(false, QStringLiteral("14.target-blank-load-ready"));
        }

        // 10. Peek disabled opens everything normally.
        config->setPeekEnabled(false);
        config->setPeekPinnedLinks(QStringLiteral("peek"));
        config->setPeekTabLinks(QStringLiteral("peek"));
        if (auto* v = loadAndReady(ordTab, ipBase + QStringLiteral("/cross"))) {
            clickViewport(v);
            bool const stayed = waitUntil([&]() { return v->url().startsWith(localBase + QStringLiteral("/dest")); }, 5000);
            check(stayed && !peekActive(),
                QStringLiteral("15.peek-disabled-opens-normally"),
                QStringLiteral("stayed=%1 peek=%2 url=%3").arg(stayed).arg(peekActive()).arg(v->url()));
        } else {
            check(false, QStringLiteral("15.peek-disabled-load-ready"));
        }
        config->setPeekEnabled(true);

        // 11. Second Space ("Work") + "open as full tab" promotes to "Work".
        LinkRoutingPromoteSpy promoteSpy;
        auto const promoteConn = QObject::connect(
            peekWin,
            SIGNAL(promotedToSpace(QString, QString, int)),
            &promoteSpy,
            SLOT(onPromoted(QString, QString, int)));
        QString const workWs = tabMgr->createWorkspace(QStringLiteral("Work"), QString(), QColor(QStringLiteral("#7AA2F7")));
        tabMgr->switchWorkspace(workWs);
        int const workTab = tabMgr->createTabInWorkspace(workWs, ipBase + QStringLiteral("/cross"), true);
        if (auto* v = loadAndReady(workTab, ipBase + QStringLiteral("/cross"))) {
            clickViewport(v);
            bool const opened = waitUntil([&]() { return peekActive() && peekUrl().startsWith(localBase + QStringLiteral("/dest")); }, 5000);
            QString const peekSpaceId = peekWin->property("activeSpaceId").toString();
            int promotedTabId = -1;
            if (opened) {
                promoteSpy.reset();
                QVariant ret;
                QMetaObject::invokeMethod(peekWin, "promoteToSpace", Q_RETURN_ARG(QVariant, ret), Q_ARG(QVariant, QString()));
                promotedTabId = ret.toInt();
                waitUntil([&]() {
                    return (promotedTabId >= 0 || promoteSpy.tabId >= 0) && !peekWin->property("peekActive").toBool();
                }, 4000);
                if (promotedTabId < 0)
                    promotedTabId = promoteSpy.tabId;
            }
            auto const* promoted = tabMgr->tabById(promotedTabId);
            check(opened && peekSpaceId == workWs && promoted && promoted->workspaceId == workWs,
                QStringLiteral("16.promote-to-source-space"),
                QStringLiteral("opened=%1 peekSpace=%2 workWs=%3 promotedWs=%4").arg(opened).arg(peekSpaceId, workWs, promoted ? promoted->workspaceId : QString()));
        } else {
            check(false, QStringLiteral("16.work-space-load-ready"));
        }

        // 12. Sandboxed Space: private Mini Ravel, cookie isolation, promote back to Sandboxed Space, and fallback when privacy unsupported.
        int const cookieSetterTab = tabMgr->createTabInWorkspace(QStringLiteral("default"), localBase + QStringLiteral("/set-cookie"), true);
        tabMgr->switchWorkspace(QStringLiteral("default"));
        if (auto* cv = loadAndReady(cookieSetterTab, localBase + QStringLiteral("/set-cookie"))) {
            waitUntil([&]() { return cv->title().contains(QStringLiteral("rav113=normal_secret")); }, 4000);
        }
        QString const sbWs = tabMgr->createWorkspace(QStringLiteral("Sandbox"), QString(), QColor(QStringLiteral("#F7768E")));
        config->setSpaceLoginsMode(sbWs, QStringLiteral("sandboxed"));
        pumpMs(150);
        tabMgr->switchWorkspace(sbWs);
        int const sbTab = tabMgr->createTabInWorkspace(sbWs, ipBase + QStringLiteral("/cross-cookie"), true);
        if (auto* sv = loadAndReady(sbTab, ipBase + QStringLiteral("/cross-cookie"))) {
            clickViewport(sv);
            bool const opened = waitUntil([&]() {
                auto* pv = peekWebView();
                return peekActive() && pv && pv->url().startsWith(localBase + QStringLiteral("/read-cookie")) && pv->title().startsWith(QStringLiteral("READ:"));
            }, 6000);
            auto* pv = peekWebView();
            bool const isPriv = pv && pv->isPageViewPrivate();
            QString const cookieTitle = pv ? pv->title() : QString();
            int sbPromotedId = -1;
            if (opened) {
                promoteSpy.reset();
                QVariant ret;
                QMetaObject::invokeMethod(peekWin, "promoteToSpace", Q_RETURN_ARG(QVariant, ret), Q_ARG(QVariant, QString()));
                sbPromotedId = ret.toInt();
                waitUntil([&]() {
                    return (sbPromotedId >= 0 || promoteSpy.tabId >= 0) && !peekWin->property("peekActive").toBool();
                }, 4000);
                if (sbPromotedId < 0)
                    sbPromotedId = promoteSpy.tabId;
            }
            auto const* sbPromoted = tabMgr->tabById(sbPromotedId);
            check(opened && isPriv && cookieTitle == QStringLiteral("READ:EMPTY") && sbPromoted && sbPromoted->workspaceId == sbWs,
                QStringLiteral("17.sandboxed-private-peek-isolated-and-promotes"),
                QStringLiteral("opened=%1 isPriv=%2 title=%3 promotedWs=%4").arg(opened).arg(isPriv).arg(cookieTitle, sbPromoted ? sbPromoted->workspaceId : QString()));

            // When Mini Ravel can't honour privacy, open normally in the tab without cancelling.
            tabMgr->setPeekSupportsPrivate(false);
            if (auto* sv2 = loadAndReady(sbTab, ipBase + QStringLiteral("/cross"))) {
                clickViewport(sv2);
                bool const stayed = waitUntil([&]() { return sv2->url().startsWith(localBase + QStringLiteral("/dest")); }, 5000);
                check(stayed && !peekActive(),
                    QStringLiteral("18.sandboxed-privacy-fallback-normal"),
                    QStringLiteral("stayed=%1 peek=%2 url=%3").arg(stayed).arg(peekActive()).arg(sv2->url()));
            } else {
                check(false, QStringLiteral("18.sandboxed-fallback-load-ready"));
            }
            tabMgr->setPeekSupportsPrivate(true);
        } else {
            check(false, QStringLiteral("17.sandboxed-load-ready"));
        }
        QObject::disconnect(promoteConn);

        auto currentTabIds = [&]() {
            QSet<int> ids;
            for (int r = 0; r < tabMgr->rowCount(); ++r)
                ids.insert(tabMgr->index(r, 0).data(TabManager::TabIdRole).toInt());
            return ids;
        };
        auto findNewTabId = [&](QSet<int> const& before) {
            for (int r = 0; r < tabMgr->rowCount(); ++r) {
                int const id = tabMgr->index(r, 0).data(TabManager::TabIdRole).toInt();
                if (!before.contains(id))
                    return id;
            }
            return -1;
        };

        // Switch back to the default workspace for review-fix regression checks 19-24.
        tabMgr->switchWorkspace(QStringLiteral("default"));
        config->setPeekEnabled(true);
        config->setPeekPinnedLinks(QStringLiteral("peek"));
        config->setPeekTabLinks(QStringLiteral("normal"));
        pumpMs(150);

        // 19. Intercepted cross-site click emits no navigationStarted or isLoadingChanged and keeps media state.
        if (auto* v = loadAndReady(pinTab, ipBase + QStringLiteral("/cross"))) {
            auto* media = rootObj->findChild<MediaController*>(QStringLiteral("mediaController"));
            bool mediaArmed = false;
            if (media) {
                media->setMediaStateForTesting(pinTab, QVariantMap {
                    { QStringLiteral("isPlaying"), true },
                    { QStringLiteral("isAudible"), true },
                    { QStringLiteral("playedMs"), MediaController::kMinPlayedMs },
                    { QStringLiteral("qualified"), true },
                    { QStringLiteral("title"), QStringLiteral("RAV-113 Track") },
                });
                mediaArmed = waitUntil([&]() { return media->isPlaying(); }, 1500);
            }
            int navStartedCount = 0;
            int loadingChangedCount = 0;
            auto const navConn = QObject::connect(v, &RavelWebViewItem::navigationStarted, v, [&]() { ++navStartedCount; });
            auto const loadConn = QObject::connect(v, &RavelWebViewItem::isLoadingChanged, v, [&]() { ++loadingChangedCount; });
            clickViewport(v);
            bool const opened = waitUntil([&]() { return peekActive() && peekUrl().startsWith(localBase + QStringLiteral("/dest")); }, 5000);
            pumpMs(250);
            QObject::disconnect(navConn);
            QObject::disconnect(loadConn);
            bool const mediaStillPlaying = media && media->isPlaying();
            if (media)
                media->clearMediaStateForTesting();
            check(opened && mediaArmed && navStartedCount == 0 && loadingChangedCount == 0 && mediaStillPlaying,
                QStringLiteral("19.no-navigation-started-preserves-media"),
                QStringLiteral("opened=%1 mediaArmed=%2 navStarted=%3 loadingChanged=%4 mediaPlaying=%5")
                    .arg(opened).arg(mediaArmed).arg(navStartedCount).arg(loadingChangedCount).arg(mediaStillPlaying));
            dismissPeek();
        } else {
            check(false, QStringLiteral("19.no-navigation-started-load-ready"));
        }

        // 20. Click-handler window.open() keeps its opener and is never routed into Mini Ravel or closed.
        if (auto* v = loadAndReady(pinTab, ipBase + QStringLiteral("/window-open"))) {
            QSet<int> const idsBefore = currentTabIds();
            clickViewport(v);
            int popupTabId = -1;
            bool const popupOpened = waitUntil([&]() {
                popupTabId = findNewTabId(idsBefore);
                auto* pv = popupTabId >= 0 ? tabMgr->webViewForTab(popupTabId) : nullptr;
                return pv && pv->url().startsWith(localBase + QStringLiteral("/dest"));
            }, 6000);
            pumpMs(250);
            bool openerAlive = false;
            bool jsDone = false;
            QString jsResult;
            v->evaluateJavaScript(
                QStringLiteral("(function(){ return (window.__w && !window.__w.closed) ? 'alive' : 'closed'; })()"),
                [&](QString const& res) {
                    jsResult = res;
                    openerAlive = res.contains(QStringLiteral("alive"));
                    jsDone = true;
                });
            waitUntil([&]() { return jsDone; }, 3000);
            auto const* popupTab = popupTabId >= 0 ? tabMgr->tabById(popupTabId) : nullptr;
            check(popupOpened && !peekActive() && popupTab != nullptr
                    && v->title() == QStringLiteral("OPENED:ok") && openerAlive,
                QStringLiteral("20.window-open-opener-not-routed"),
                QStringLiteral("popupOpened=%1 peek=%2 tabAlive=%3 title=%4 openerAlive=%5 js=%6")
                    .arg(popupOpened).arg(peekActive()).arg(popupTab != nullptr).arg(v->title()).arg(openerAlive).arg(jsResult));
            if (popupTabId >= 0)
                tabMgr->closeTab(popupTabId);
            dismissPeek();
        } else {
            check(false, QStringLiteral("20.window-open-load-ready"));
        }

        // 21. target="_blank" routed to Mini Ravel creates zero temporary rows and emits zero activeTabChanged.
        config->setPeekTabLinks(QStringLiteral("peek"));
        if (auto* v = loadAndReady(ordTab, ipBase + QStringLiteral("/cross-blank"))) {
            int const rowsBefore = tabMgr->rowCount();
            int maxRows = rowsBefore;
            int rowsInsertedCount = 0;
            int activeChangedCount = 0;
            auto const rowConn = QObject::connect(tabMgr, &QAbstractItemModel::rowsInserted, tabMgr, [&](QModelIndex const&, int, int) {
                ++rowsInsertedCount;
                maxRows = std::max(maxRows, tabMgr->rowCount());
            });
            auto const activeConn = QObject::connect(tabMgr, &TabManager::activeTabChanged, tabMgr, [&]() {
                ++activeChangedCount;
            });
            clickViewport(v);
            bool const opened = waitUntil([&]() { return peekActive() && peekUrl().startsWith(localBase + QStringLiteral("/dest")); }, 5000);
            pumpMs(200);
            QObject::disconnect(rowConn);
            QObject::disconnect(activeConn);
            check(opened && activeChangedCount == 0 && rowsInsertedCount == 0 && maxRows == rowsBefore,
                QStringLiteral("21.target-blank-zero-flash"),
                QStringLiteral("opened=%1 activeChanged=%2 rowsInserted=%3 rowsBefore=%4 maxRows=%5")
                    .arg(opened).arg(activeChangedCount).arg(rowsInsertedCount).arg(rowsBefore).arg(maxRows));
            dismissPeek();
        } else {
            check(false, QStringLiteral("21.target-blank-zero-flash-load-ready"));
        }

        // 22. Same-site target="_blank" in an ordinary tab: opens in Mini Ravel by default
        // (peek.new_tab_links = true), and promotes cleanly into a normal tab when peek.new_tab_links = false.
        config->setPeekNewTabLinks(true);
        config->setPeekTabLinks(QStringLiteral("normal"));
        if (auto* v = loadAndReady(ordTab, ipBase + QStringLiteral("/same-blank"))) {
            int const rowsBefore = tabMgr->rowCount();
            clickViewport(v);
            bool const openedPeek = waitUntil([&]() { return peekActive() && peekUrl().startsWith(ipBase + QStringLiteral("/same-dest")); }, 5000);
            pumpMs(200);
            bool const noExtraRows = tabMgr->rowCount() == rowsBefore;
            dismissPeek();

            config->setPeekNewTabLinks(false);
            QSet<int> const idsBefore = currentTabIds();
            clickViewport(v);
            int promotedTabId = -1;
            QString promotedUrl;
            bool const promoted = waitUntil([&]() {
                promotedTabId = findNewTabId(idsBefore);
                auto* pv = promotedTabId >= 0 ? tabMgr->webViewForTab(promotedTabId) : nullptr;
                if (pv)
                    promotedUrl = pv->committedUrl();
                return pv && promotedUrl.startsWith(ipBase + QStringLiteral("/same-dest")) && !pv->isLoading();
            }, 6000);
            pumpMs(200);
            check(openedPeek && noExtraRows && promoted && !peekActive() && promotedTabId >= 0 && promotedTabId != ordTab
                    && tabMgr->activeTabId() == promotedTabId,
                QStringLiteral("22.target-blank-same-site-promotes"),
                QStringLiteral("openedPeek=%1 noExtra=%2 promoted=%3 peek=%4 newId=%5 active=%6 url=%7")
                    .arg(openedPeek).arg(noExtraRows).arg(promoted).arg(peekActive()).arg(promotedTabId).arg(tabMgr->activeTabId()).arg(promotedUrl));
            if (promotedTabId >= 0)
                tabMgr->closeTab(promotedTabId);
            tabMgr->activateTab(ordTab);
            config->setPeekNewTabLinks(true);
        } else {
            check(false, QStringLiteral("22.target-blank-same-site-load-ready"));
        }

        // 23. Noopener and delayed-script popups (when opened as normal tabs): clicking a cross-site link inside them immediately never closes them.
        config->setPeekNewTabLinks(false);
        config->setPeekPinnedLinks(QStringLiteral("peek"));
        config->setPeekTabLinks(QStringLiteral("normal"));
        {
            auto runPopupClickCheck = [&](QString const& routePath, QString const& label, QString& detailOut) -> bool {
                QSet<int> const idsBefore = currentTabIds();
                auto* src = loadAndReady(pinTab, ipBase + routePath);
                if (!src) {
                    detailOut = label + QStringLiteral(":srcNotReady");
                    return false;
                }
                clickViewport(src);
                int popupTabId = -1;
                RavelWebViewItem* popupView = nullptr;
                bool const popupReady = waitUntil([&]() {
                    popupTabId = findNewTabId(idsBefore);
                    popupView = popupTabId >= 0 ? tabMgr->webViewForTab(popupTabId) : nullptr;
                    return popupView && popupView->committedUrl().startsWith(ipBase + QStringLiteral("/cross"))
                        && !popupView->isLoading() && popupView->width() > 200 && popupView->height() > 200;
                }, 7000);
                bool navigated = false;
                QString popupUrl;
                if (popupReady && popupView) {
                    tabMgr->activateTab(popupTabId);
                    pumpMs(100);
                    clickViewport(popupView);
                    navigated = waitUntil([&]() {
                        auto* cur = tabMgr->webViewForTab(popupTabId);
                        if (cur)
                            popupUrl = cur->url();
                        return cur && popupUrl.startsWith(localBase + QStringLiteral("/dest"));
                    }, 5000);
                    pumpMs(200);
                }
                bool const popupAlive = popupTabId >= 0 && tabMgr->tabById(popupTabId) != nullptr;
                bool const ok = popupReady && navigated && popupAlive && !peekActive();
                detailOut = QStringLiteral("%1(ready=%2 nav=%3 alive=%4 peek=%5 url=%6)")
                                .arg(label).arg(popupReady).arg(navigated).arg(popupAlive).arg(peekActive()).arg(popupUrl);
                if (popupTabId >= 0)
                    tabMgr->closeTab(popupTabId);
                dismissPeek();
                return ok;
            };
            QString noopenerDetail;
            QString delayedDetail;
            bool const noopenerOk = runPopupClickCheck(
                QStringLiteral("/script-noopener-popup"), QStringLiteral("noopener"), noopenerDetail);
            bool const delayedOk = runPopupClickCheck(
                QStringLiteral("/script-popup-delayed"), QStringLiteral("delayed"), delayedDetail);
            check(noopenerOk && delayedOk,
                QStringLiteral("23.script-noopener-popup-subsequent-click-safe"),
                noopenerDetail + QStringLiteral(" ") + delayedDetail);
            config->setPeekNewTabLinks(true);
        }

        // 24. Agent Enter press and agent-active tabs never route to Mini Ravel.
        config->setPeekPinnedLinks(QStringLiteral("peek"));
        config->setPeekTabLinks(QStringLiteral("normal"));
        if (auto* v = loadAndReady(pinTab, ipBase + QStringLiteral("/cross-focus"))) {
            v->forceActiveFocus();
            pumpMs(200);
            bool const sent = v->dispatchAutomationKey(QStringLiteral("Enter"));
            bool const enterStayed = waitUntil([&]() { return v->url().startsWith(localBase + QStringLiteral("/dest")); }, 5000);
            pumpMs(200);
            bool const enterOk = sent && enterStayed && !peekActive();
            dismissPeek();

            bool agentTabOk = false;
            bool agentTabStayed = false;
            if (auto* v2 = loadAndReady(pinTab, ipBase + QStringLiteral("/cross"))) {
                tabMgr->setTabAgentActive(pinTab, true);
                clickViewport(v2);
                agentTabStayed = waitUntil([&]() { return v2->url().startsWith(localBase + QStringLiteral("/dest")); }, 5000);
                pumpMs(200);
                agentTabOk = agentTabStayed && !peekActive();
                tabMgr->setTabAgentActive(pinTab, false);
            }
            check(enterOk && agentTabOk,
                QStringLiteral("24.agent-enter-and-agent-tab-never-route"),
                QStringLiteral("sent=%1 enterStayed=%2 enterOk=%3 agentTabStayed=%4 agentTabOk=%5 peek=%6")
                    .arg(sent).arg(enterStayed).arg(enterOk).arg(agentTabStayed).arg(agentTabOk).arg(peekActive()));
            dismissPeek();
        } else {
            check(false, QStringLiteral("24.agent-enter-load-ready"));
        }

        // 25. RAV-120: Context menu "Open Link in Mini Ravel" from a Sandboxed Space keeps the
        // Space's private session alongside a normal Mini Ravel and Open as tab (Ctrl+O)
        // lands back in that Sandboxed Space with its private cookies.
        {
            auto const promoteConn2 = QObject::connect(
                peekWin,
                SIGNAL(promotedToSpace(QString, QString, int)),
                &promoteSpy,
                SLOT(onPromoted(QString, QString, int)));
            auto* webCanvas = rootObj->findChild<QObject*>(QStringLiteral("webCanvasFrame"));
            auto* webContextMenu = rootObj->findChild<QObject*>(QStringLiteral("webContextMenu"));

            tabMgr->switchWorkspace(sbWs);
            pumpMs(150);
            int const sbCookieTab = tabMgr->createTabInWorkspace(sbWs, localBase + QStringLiteral("/set-sandbox-cookie"), true);
            bool sbCookieSet = false;
            if (auto* sbcv = loadAndReady(sbCookieTab, localBase + QStringLiteral("/set-sandbox-cookie"))) {
                sbCookieSet = waitUntil([&]() {
                    return sbcv->title().contains(QStringLiteral("rav120=sandbox_only"));
                }, 4000) && !sbcv->title().contains(QStringLiteral("rav113=normal_secret"));
            }

            // An already open page with shared logins must stay in its own window.
            dismissPeek();
            QMetaObject::invokeMethod(
                rootObj,
                "openPeekWindowForSpace",
                Q_ARG(QVariant, localBase + QStringLiteral("/dest")),
                Q_ARG(QVariant, false),
                Q_ARG(QVariant, QStringLiteral("default")),
                Q_ARG(QVariant, false));
            bool const normalPeekReady = waitUntil([&]() {
                auto* pv = peekWebView();
                return peekActive() && pv && pv->committedUrl().startsWith(localBase + QStringLiteral("/dest")) && !pv->isLoading();
            }, 5000);

            bool hasMenuItem = false;
            bool ctxOpened = false;
            bool peekIsPriv = false;
            QString peekSourceSpace;
            QString peekActiveSpace;
            QString peekCookieTitle;
            bool promotedOk = false;
            QString promotedWs;
            QString promotedTitle;
            bool promotedPriv = false;

            if (webCanvas && webContextMenu && sbCookieSet && normalPeekReady) {
                if (auto* sv = loadAndReady(sbTab, ipBase + QStringLiteral("/cross-cookie"))) {
                    QVariantMap ctx;
                    ctx.insert(QStringLiteral("x"), 60.0);
                    ctx.insert(QStringLiteral("y"), 60.0);
                    ctx.insert(QStringLiteral("tabId"), sbTab);
                    ctx.insert(QStringLiteral("kind"), QStringLiteral("link"));
                    ctx.insert(QStringLiteral("scopes"), QStringList({ QStringLiteral("link"), QStringLiteral("page") }));
                    ctx.insert(QStringLiteral("pageUrl"), sv->url());
                    ctx.insert(QStringLiteral("linkUrl"), localBase + QStringLiteral("/read-cookie"));
                    ctx.insert(QStringLiteral("canGoBack"), false);
                    ctx.insert(QStringLiteral("canGoForward"), false);
                    sv->triggerContextMenuForTesting(ctx);
                    pumpMs(80);

                    for (QVariant const& entry : webContextMenu->property("menuItems").toList()) {
                        if (entry.toMap().value(QStringLiteral("id")).toString() == QStringLiteral("web:open-link-peek")) {
                            hasMenuItem = true;
                            break;
                        }
                    }
                    QMetaObject::invokeMethod(
                        webCanvas,
                        "handleWebContextMenuAction",
                        Q_ARG(QVariant, QStringLiteral("web:open-link-peek")));
                    QMetaObject::invokeMethod(webContextMenu, "closeInternally");

                    ctxOpened = waitUntil([&]() {
                        auto* pv = latestView();
                        return linkWindow() && peekActive() && peekWebView() && !peekWebView()->isPageViewPrivate()
                            && pv
                            && pv->url().startsWith(localBase + QStringLiteral("/read-cookie"))
                            && pv->title().startsWith(QStringLiteral("READ:"));
                    }, 6000);
                    auto* pv = latestView();
                    peekIsPriv = pv && pv->isPageViewPrivate();
                    if (auto* link = linkWindow()) {
                        peekSourceSpace = link->property("sourceWorkspaceId").toString();
                        peekActiveSpace = link->property("activeSpaceId").toString();
                    }
                    peekCookieTitle = pv ? pv->title() : QString();

                    // Switch main window away before Ctrl+O promote so Open as tab must follow Mini Ravel's Space.
                    int promotedId = -1;
                    if (ctxOpened) {
                        tabMgr->switchWorkspace(QStringLiteral("default"));
                        pumpMs(100);
                        promoteSpy.reset();
                        QVariant ret;
                        QMetaObject::invokeMethod(
                            linkWindow(),
                            "promoteToSpace",
                            Q_RETURN_ARG(QVariant, ret),
                            Q_ARG(QVariant, peekActiveSpace));
                        promotedId = ret.toInt();
                        waitUntil([&]() {
                            return (promotedId >= 0 || promoteSpy.tabId >= 0) && !linkWindow();
                        }, 4000);
                        if (promotedId < 0)
                            promotedId = promoteSpy.tabId;
                        auto const* promotedTab = tabMgr->tabById(promotedId);
                        promotedWs = promotedTab ? promotedTab->workspaceId : QString();
                        bool const promotedLoaded = promotedTab && waitUntil([&]() {
                            auto* prView = tabMgr->webViewForTab(promotedId);
                            return prView
                                && prView->url().startsWith(localBase + QStringLiteral("/read-cookie"))
                                && prView->title().startsWith(QStringLiteral("READ:"));
                        }, 6000);
                        auto* prView = tabMgr->webViewForTab(promotedId);
                        promotedPriv = prView && prView->privateSession() && prView->isPageViewPrivate();
                        promotedTitle = prView ? prView->title() : QString();
                        promotedOk = promotedLoaded
                            && promotedWs == sbWs
                            && tabMgr->activeWorkspaceId() == sbWs
                            && promotedPriv
                            && promotedTitle.contains(QStringLiteral("rav120=sandbox_only"))
                            && !promotedTitle.contains(QStringLiteral("rav113=normal_secret"));
                        if (promotedId >= 0)
                            tabMgr->closeTab(promotedId);
                    }
                }
            }

            check(sbCookieSet && normalPeekReady && hasMenuItem && ctxOpened
                    && peekIsPriv
                    && peekSourceSpace == sbWs
                    && peekActiveSpace == sbWs
                    && peekCookieTitle.contains(QStringLiteral("rav120=sandbox_only"))
                    && !peekCookieTitle.contains(QStringLiteral("rav113=normal_secret"))
                    && promotedOk,
                QStringLiteral("25.context-menu-open-link-peek-sandboxed-and-promote"),
                QStringLiteral("sbSet=%1 normPeek=%2 hasItem=%3 opened=%4 isPriv=%5 srcSpace=%6 actSpace=%7 sbWs=%8 peekTitle=%9 promotedOk=%10 promWs=%11 promPriv=%12 promTitle=%13")
                    .arg(sbCookieSet).arg(normalPeekReady).arg(hasMenuItem).arg(ctxOpened).arg(peekIsPriv)
                    .arg(peekSourceSpace, peekActiveSpace, sbWs, peekCookieTitle)
                    .arg(promotedOk).arg(promotedWs).arg(promotedPriv).arg(promotedTitle));
            dismissPeek();

            // 26. RAV-120: Other routes into Mini Ravel keep the Sandboxed Space's private session.
            tabMgr->switchWorkspace(sbWs);
            pumpMs(100);

            // (a) Shortcut / App Menu / Palette route: openPeekWindow("", true) + navigateTo().
            QMetaObject::invokeMethod(rootObj, "openPeekWindow", Q_ARG(QVariant, QString()), Q_ARG(QVariant, true));
            pumpMs(100);
            bool const routeAFlagsOk = peekWin->property("peekPrivateSession").toBool()
                && peekWin->property("sourceWorkspaceId").toString() == sbWs;
            QMetaObject::invokeMethod(peekWin, "navigateTo", Q_ARG(QVariant, localBase + QStringLiteral("/read-cookie")));
            bool const routeALoaded = waitUntil([&]() {
                auto* pv = peekWebView();
                return peekActive()
                    && pv
                    && pv->url().startsWith(localBase + QStringLiteral("/read-cookie"))
                    && pv->title().startsWith(QStringLiteral("READ:"));
            }, 6000);
            auto* pvA = peekWebView();
            bool const routeAPriv = pvA && pvA->isPageViewPrivate();
            QString const routeATitle = pvA ? pvA->title() : QString();
            bool const routeAOk = routeAFlagsOk && routeALoaded && routeAPriv
                && routeATitle.contains(QStringLiteral("rav120=sandbox_only"))
                && !routeATitle.contains(QStringLiteral("rav113=normal_secret"));
            dismissPeek();

            // (b) ShellHandoff route: openPeekWindow(url, false).
            QMetaObject::invokeMethod(
                rootObj,
                "openPeekWindow",
                Q_ARG(QVariant, localBase + QStringLiteral("/read-cookie")),
                Q_ARG(QVariant, false));
            bool const routeBLoaded = waitUntil([&]() {
                auto* pv = peekWebView();
                return peekActive()
                    && pv
                    && pv->url().startsWith(localBase + QStringLiteral("/read-cookie"))
                    && pv->title().startsWith(QStringLiteral("READ:"));
            }, 6000);
            auto* pvB = peekWebView();
            bool const routeBPriv = pvB && pvB->isPageViewPrivate();
            QString const routeBSpace = peekWin->property("sourceWorkspaceId").toString();
            QString const routeBTitle = pvB ? pvB->title() : QString();
            bool const routeBOk = routeBLoaded && routeBPriv
                && routeBSpace == sbWs
                && routeBTitle.contains(QStringLiteral("rav120=sandbox_only"))
                && !routeBTitle.contains(QStringLiteral("rav113=normal_secret"));
            dismissPeek();

            // (c) Sidebar tab context menu route: the tab's own live page moves into Mini Ravel (RAV-192) and keeps
            // its Space and private session even when another Space is active.
            auto* sidebarList = rootObj->findChild<QObject*>(QStringLiteral("sidebarList"));
            auto* tabCtxMenu = sidebarList
                ? sidebarList->findChild<QObject*>(QStringLiteral("tabContextMenu"))
                : rootObj->findChild<QObject*>(QStringLiteral("tabContextMenu"));
            bool routeCLoaded = false;
            bool routeCPriv = false;
            QString routeCSpace;
            QString routeCTitle;
            bool routeCSamePage = false;
            if (tabCtxMenu) {
                int const cookieTab = tabMgr->createTabInWorkspace(sbWs, localBase + QStringLiteral("/read-cookie"), true);
                auto* cookieView = loadAndReady(cookieTab, localBase + QStringLiteral("/read-cookie"));
                tabCtxMenu->setProperty("targetTabId", cookieTab);
                tabCtxMenu->setProperty("targetUrl", localBase + QStringLiteral("/read-cookie"));
                tabMgr->switchWorkspace(QStringLiteral("default"));
                pumpMs(80);
                QMetaObject::invokeMethod(tabCtxMenu, "menuItemTriggered", Q_ARG(QString, QStringLiteral("open-in-peek")));
                routeCLoaded = waitUntil([&]() {
                    auto* pv = peekWebView();
                    return peekActive()
                        && pv
                        && pv->url().startsWith(localBase + QStringLiteral("/read-cookie"))
                        && pv->title().startsWith(QStringLiteral("READ:"));
                }, 6000);
                auto* pvC = peekWebView();
                routeCPriv = pvC && pvC->isPageViewPrivate();
                routeCSamePage = cookieView && pvC == cookieView;
                routeCSpace = peekWin->property("sourceWorkspaceId").toString();
                routeCTitle = pvC ? pvC->title() : QString();
            }
            bool const routeCOk = tabCtxMenu != nullptr && routeCLoaded && routeCPriv && routeCSamePage
                && routeCSpace == sbWs
                && routeCTitle.contains(QStringLiteral("rav120=sandbox_only"))
                && !routeCTitle.contains(QStringLiteral("rav113=normal_secret"));
            dismissPeek();

            check(routeAOk && routeBOk && routeCOk,
                QStringLiteral("26.other-peek-routes-keep-sandboxed-session"),
                QStringLiteral("a(flags=%1 load=%2 priv=%3 title=%4) b(load=%5 priv=%6 space=%7 title=%8) c(menu=%9 load=%10 priv=%11 space=%12 title=%13 samePage=%14)")
                    .arg(routeAFlagsOk).arg(routeALoaded).arg(routeAPriv).arg(routeATitle)
                    .arg(routeBLoaded).arg(routeBPriv).arg(routeBSpace, routeBTitle)
                    .arg(tabCtxMenu != nullptr).arg(routeCLoaded).arg(routeCPriv).arg(routeCSpace, routeCTitle).arg(routeCSamePage));

            // 27. RAV-120 review: Middle-click, Ctrl+click, and window.open pop-ups from a Sandboxed
            // Mini Ravel after the main window switched to an ordinary Space must stay in Mini Ravel's
            // Sandboxed Space with its private session (and never crash on a Ladybird privacy assertion).
            {
                QString const crossCookieUrl = ipBase + QStringLiteral("/cross-cookie");
                QString const readCookieUrl = localBase + QStringLiteral("/read-cookie");
                tabMgr->requestOpenInPeekForSpace(crossCookieUrl, false, sbWs, true);
                bool const peekCrossReady = waitUntil([&]() {
                    auto* pv = peekWebView();
                    return peekActive()
                        && pv
                        && pv->committedUrl() == crossCookieUrl
                        && !pv->isLoading()
                        && pv->title() == QStringLiteral("Cookie Source")
                        && pv->width() > 200
                        && pv->height() > 200;
                }, 6000);
                pumpMs(250);
                tabMgr->switchWorkspace(QStringLiteral("default"));
                pumpMs(150);

                auto runPeekClickCheck = [&](Qt::MouseButton btn, Qt::KeyboardModifiers mods, QString& detailOut) -> bool {
                    if (!peekCrossReady || !peekWebView()) {
                        detailOut = QStringLiteral("not-ready");
                        return false;
                    }
                    QSet<int> const idsBefore = currentTabIds();
                    clickViewport(peekWebView(), btn, mods);
                    int newTabId = -1;
                    bool const loaded = waitUntil([&]() {
                        newTabId = findNewTabId(idsBefore);
                        auto* nv = newTabId >= 0 ? tabMgr->webViewForTab(newTabId) : nullptr;
                        return nv
                            && nv->url().startsWith(readCookieUrl)
                            && nv->title().startsWith(QStringLiteral("READ:"));
                    }, 6000);
                    auto const* newTab = newTabId >= 0 ? tabMgr->tabById(newTabId) : nullptr;
                    auto* nv = newTabId >= 0 ? tabMgr->webViewForTab(newTabId) : nullptr;
                    QString const ws = newTab ? newTab->workspaceId : QString();
                    QString const activeWs = tabMgr->activeWorkspaceId();
                    bool const isPriv = nv && nv->privateSession() && nv->isPageViewPrivate();
                    QString const title = nv ? nv->title() : QString();
                    bool const ok = loaded
                        && ws == sbWs
                        && activeWs == QStringLiteral("default")
                        && isPriv
                        && title.contains(QStringLiteral("rav120=sandbox_only"))
                        && !title.contains(QStringLiteral("rav113=normal_secret"));
                    detailOut = QStringLiteral("loaded=%1 ws=%2 active=%3 priv=%4 title=%5")
                        .arg(loaded).arg(ws, activeWs).arg(isPriv).arg(title);
                    if (newTabId >= 0)
                        tabMgr->closeTab(newTabId);
                    return ok;
                };

                QString midDetail;
                QString ctrlDetail;
                bool const midOk = runPeekClickCheck(Qt::MiddleButton, Qt::NoModifier, midDetail);
                bool const ctrlOk = runPeekClickCheck(Qt::LeftButton, Qt::ControlModifier, ctrlDetail);
                dismissPeek();

                QString const popupSrcUrl = ipBase + QStringLiteral("/window-open-cookie");
                tabMgr->requestOpenInPeekForSpace(popupSrcUrl, false, sbWs, true);
                bool const peekPopReady = waitUntil([&]() {
                    auto* pv = peekWebView();
                    return peekActive()
                        && pv
                        && pv->committedUrl() == popupSrcUrl
                        && !pv->isLoading()
                        && pv->title() == QStringLiteral("Window Open Cookie Source")
                        && pv->width() > 200
                        && pv->height() > 200;
                }, 6000);
                pumpMs(250);
                tabMgr->switchWorkspace(QStringLiteral("default"));
                pumpMs(150);

                bool popLoaded = false;
                QString popWs;
                bool popPriv = false;
                QString popTitle;
                if (peekPopReady && peekWebView()) {
                    QSet<int> const idsBefore = currentTabIds();
                    clickViewport(peekWebView(), Qt::LeftButton, Qt::NoModifier);
                    int popTabId = -1;
                    popLoaded = waitUntil([&]() {
                        popTabId = findNewTabId(idsBefore);
                        auto* nv = popTabId >= 0 ? tabMgr->webViewForTab(popTabId) : nullptr;
                        return nv
                            && nv->url().startsWith(readCookieUrl)
                            && nv->title().startsWith(QStringLiteral("READ:"));
                    }, 6000);
                    auto const* popTab = popTabId >= 0 ? tabMgr->tabById(popTabId) : nullptr;
                    auto* nv = popTabId >= 0 ? tabMgr->webViewForTab(popTabId) : nullptr;
                    popWs = popTab ? popTab->workspaceId : QString();
                    popPriv = nv && nv->privateSession() && nv->isPageViewPrivate();
                    popTitle = nv ? nv->title() : QString();
                    if (popTabId >= 0)
                        tabMgr->closeTab(popTabId);
                }
                bool const popOk = peekPopReady && popLoaded
                    && popWs == sbWs
                    && popPriv
                    && popTitle.contains(QStringLiteral("rav120=sandbox_only"))
                    && !popTitle.contains(QStringLiteral("rav113=normal_secret"));
                dismissPeek();

                check(peekCrossReady && midOk && ctrlOk && popOk,
                    QStringLiteral("27.sandboxed-peek-middle-ctrl-and-popup-after-switch-away"),
                    QStringLiteral("crossReady=%1 mid(%2) ctrl(%3) popReady=%4 pop(loaded=%5 ws=%6 priv=%7 title=%8)")
                        .arg(peekCrossReady).arg(midDetail, ctrlDetail).arg(peekPopReady)
                        .arg(popLoaded).arg(popWs).arg(popPriv).arg(popTitle));
            }

            // 28. RAV-120 review note: Right-clicking a link in an Essential tab while a Sandboxed
            // Space is active opens a normal non-private Mini Ravel labelled with the default shared
            // Space (not the Sandboxed Space).
            {
                tabMgr->switchWorkspace(sbWs);
                pumpMs(120);
                bool essLoaded = false;
                bool essPeekOpened = false;
                bool essPeekPriv = true;
                QString essSrcSpace;
                QString essActSpace;
                QString essTitle;
                if (webCanvas && webContextMenu) {
                    if (auto* ev = loadAndReady(essTab, ipBase + QStringLiteral("/cross-cookie"))) {
                        essLoaded = true;
                        QVariantMap ctx;
                        ctx.insert(QStringLiteral("x"), 60.0);
                        ctx.insert(QStringLiteral("y"), 60.0);
                        ctx.insert(QStringLiteral("tabId"), essTab);
                        ctx.insert(QStringLiteral("kind"), QStringLiteral("link"));
                        ctx.insert(QStringLiteral("scopes"), QStringList({ QStringLiteral("link"), QStringLiteral("page") }));
                        ctx.insert(QStringLiteral("pageUrl"), ev->url());
                        ctx.insert(QStringLiteral("linkUrl"), localBase + QStringLiteral("/read-cookie"));
                        ctx.insert(QStringLiteral("canGoBack"), false);
                        ctx.insert(QStringLiteral("canGoForward"), false);
                        ev->triggerContextMenuForTesting(ctx);
                        pumpMs(80);
                        QMetaObject::invokeMethod(
                            webCanvas,
                            "handleWebContextMenuAction",
                            Q_ARG(QVariant, QStringLiteral("web:open-link-peek")));
                        QMetaObject::invokeMethod(webContextMenu, "closeInternally");
                        essPeekOpened = waitUntil([&]() {
                            auto* pv = peekWebView();
                            return peekActive()
                                && pv
                                && pv->url().startsWith(localBase + QStringLiteral("/read-cookie"))
                                && pv->title().startsWith(QStringLiteral("READ:"));
                        }, 6000);
                        auto* pv = peekWebView();
                        essPeekPriv = pv && pv->isPageViewPrivate();
                        essSrcSpace = peekWin->property("sourceWorkspaceId").toString();
                        essActSpace = peekWin->property("activeSpaceId").toString();
                        essTitle = pv ? pv->title() : QString();
                    }
                }
                check(essLoaded && essPeekOpened
                        && !essPeekPriv
                        && essSrcSpace == QStringLiteral("default")
                        && essActSpace == QStringLiteral("default")
                        && essTitle.contains(QStringLiteral("rav113=normal_secret"))
                        && !essTitle.contains(QStringLiteral("rav120=sandbox_only")),
                    QStringLiteral("28.essential-context-menu-peek-in-sandboxed-space"),
                    QStringLiteral("loaded=%1 opened=%2 priv=%3 src=%4 act=%5 title=%6")
                        .arg(essLoaded).arg(essPeekOpened).arg(essPeekPriv)
                        .arg(essSrcSpace, essActSpace, essTitle));
                dismissPeek();
            }

            // 29. RAV-120 / RAV-86: Essentials right-click menu includes "Open in Mini Ravel"
            // (hidden when peekEnabled=false), opens a normal non-sandboxed Mini Ravel even from
            // a Sandboxed Space, and the tab right-click menu uses "Open in Mini Ravel" (not Peek).
            {
                tabMgr->switchWorkspace(sbWs);
                pumpMs(120);
                auto* essGrid = rootObj->findChild<QQuickItem*>(QStringLiteral("essentialsGrid"));
                auto* essMenu = rootObj->findChild<QObject*>(QStringLiteral("essentialTileContextMenu"));
                auto findMenuLabel = [](QObject* menuObj, QString const& itemId) -> QString {
                    if (!menuObj)
                        return QString();
                    for (QVariant const& entry : menuObj->property("menuItems").toList()) {
                        QVariantMap const m = entry.toMap();
                        if (m.value(QStringLiteral("id")).toString() == itemId)
                            return m.value(QStringLiteral("label")).toString();
                    }
                    return QString();
                };

                bool essLoaded29 = false;
                QString essLabelOn;
                QString essLabelOff;
                bool essPeekOpened29 = false;
                bool essPeekPriv29 = true;
                QString essSrc29;
                QString essAct29;
                QString essPageTitle29;
                QString essWinTitle29;
                if (essGrid && essMenu) {
                    if (loadAndReady(essTab, localBase + QStringLiteral("/read-cookie"))) {
                        essLoaded29 = true;
                        pumpMs(80);
                        QMetaObject::invokeMethod(essGrid, "openTileContextMenu",
                            Q_ARG(QVariant, essTab),
                            Q_ARG(QVariant, QString()),
                            Q_ARG(QVariant, false),
                            Q_ARG(QVariant, 16.0),
                            Q_ARG(QVariant, 16.0),
                            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(essGrid))));
                        pumpMs(40);
                        essLabelOn = findMenuLabel(essMenu, QStringLiteral("open-in-peek"));
                        QMetaObject::invokeMethod(essMenu, "closeInternally");

                        config->setPeekEnabled(false);
                        pumpMs(30);
                        QMetaObject::invokeMethod(essGrid, "openTileContextMenu",
                            Q_ARG(QVariant, essTab),
                            Q_ARG(QVariant, QString()),
                            Q_ARG(QVariant, false),
                            Q_ARG(QVariant, 16.0),
                            Q_ARG(QVariant, 16.0),
                            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(essGrid))));
                        pumpMs(40);
                        essLabelOff = findMenuLabel(essMenu, QStringLiteral("open-in-peek"));
                        QMetaObject::invokeMethod(essMenu, "closeInternally");

                        config->setPeekEnabled(true);
                        pumpMs(30);
                        QMetaObject::invokeMethod(essGrid, "openTileContextMenu",
                            Q_ARG(QVariant, essTab),
                            Q_ARG(QVariant, QString()),
                            Q_ARG(QVariant, false),
                            Q_ARG(QVariant, 16.0),
                            Q_ARG(QVariant, 16.0),
                            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(essGrid))));
                        pumpMs(40);
                        QMetaObject::invokeMethod(essMenu, "menuItemTriggered",
                            Q_ARG(QString, QStringLiteral("open-in-peek")));
                        QMetaObject::invokeMethod(essMenu, "closeInternally");

                        essPeekOpened29 = waitUntil([&]() {
                            auto* pv = peekWebView();
                            return peekActive()
                                && pv
                                && pv->url().startsWith(localBase + QStringLiteral("/read-cookie"))
                                && pv->title().startsWith(QStringLiteral("READ:"));
                        }, 6000);
                        auto* pv = peekWebView();
                        essPeekPriv29 = pv && pv->isPageViewPrivate();
                        essSrc29 = peekWin->property("sourceWorkspaceId").toString();
                        essAct29 = peekWin->property("activeSpaceId").toString();
                        essPageTitle29 = pv ? pv->title() : QString();
                        essWinTitle29 = peekWin->property("title").toString();
                    }
                }

                QString tabMenuLabel;
                if (sidebarList && tabCtxMenu) {
                    QMetaObject::invokeMethod(sidebarList, "openTabContextMenu",
                        Q_ARG(QVariant, sbCookieTab),
                        Q_ARG(QVariant, false),
                        Q_ARG(QVariant, QString()),
                        Q_ARG(QVariant, 20.0),
                        Q_ARG(QVariant, 20.0),
                        Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(sidebarList))));
                    pumpMs(40);
                    tabMenuLabel = findMenuLabel(tabCtxMenu, QStringLiteral("open-in-peek"));
                    QMetaObject::invokeMethod(tabCtxMenu, "closeInternally");
                }

                bool const step29Ok = essLoaded29
                    && essLabelOn == QStringLiteral("Open in Mini Ravel")
                    && essLabelOff.isEmpty()
                    && essPeekOpened29
                    && !essPeekPriv29
                    && essSrc29 == QStringLiteral("default")
                    && essAct29 == QStringLiteral("default")
                    && essPageTitle29.contains(QStringLiteral("rav113=normal_secret"))
                    && !essPageTitle29.contains(QStringLiteral("rav120=sandbox_only"))
                    && essWinTitle29.contains(QStringLiteral("Mini Ravel"))
                    && !essWinTitle29.contains(QStringLiteral("Peek"), Qt::CaseInsensitive)
                    && tabMenuLabel == QStringLiteral("Open in Mini Ravel");
                check(step29Ok,
                    QStringLiteral("29.essential-menu-open-in-mini-ravel-and-naming"),
                    QStringLiteral("loaded=%1 essOn='%2' essOff='%3' opened=%4 priv=%5 src=%6 act=%7 page='%8' winTitle='%9' tabLabel='%10'")
                        .arg(essLoaded29).arg(essLabelOn, essLabelOff)
                        .arg(essPeekOpened29).arg(essPeekPriv29)
                        .arg(essSrc29, essAct29, essPageTitle29, essWinTitle29, tabMenuLabel));
                dismissPeek();
            }

            tabMgr->closeTab(sbCookieTab);
            QObject::disconnect(promoteConn2);
        }

        // 29. RAV-120 (Symptom 1 + Symptom 2 in Sandboxed Space): Gmail-like Essential links
        // (target=_blank via 302 and meta/JS redirects, window.open noopener, ordinary in-tab
        // 302 redirect, same-site target=_blank, and blank-then-navigate opener popup) while a
        // Sandboxed Space with an active tab is current must open with shared logins (never
        // sandboxed, never dropped, never jumping to the Sandboxed Space's unrelated tab).
        {
            config->setPeekEnabled(true);
            config->setPeekPinnedLinks(QStringLiteral("peek"));
            config->setPeekTabLinks(QStringLiteral("normal"));
            config->flushPendingWrites();

            auto runEssentialMiniRavelInSandboxed = [&](QString const& route,
                                                        QString const& expectedUrlPrefix,
                                                        bool expectCookie,
                                                        QString& detailOut) -> bool {
                dismissPeek();
                tabMgr->switchWorkspace(sbWs);
                tabMgr->activateTab(sbTab);
                pumpMs(100);
                auto* ev = loadAndReady(essTab, ipBase + route);
                if (!ev) {
                    detailOut = QStringLiteral("not-ready");
                    return false;
                }
                int const rowsBefore = tabMgr->rowCount();
                bool jumpedToSbTab = false;
                auto const activeConn = QObject::connect(tabMgr, &TabManager::activeTabChanged, tabMgr, [&]() {
                    if (tabMgr->activeTabId() == sbTab)
                        jumpedToSbTab = true;
                });
                clickViewport(ev);
                bool const opened = waitUntil([&]() {
                    auto* pv = peekWebView();
                    if (!peekActive() || !pv || !pv->url().startsWith(expectedUrlPrefix))
                        return false;
                    return expectCookie ? pv->title().startsWith(QStringLiteral("READ:")) : !pv->isLoading();
                }, 6000);
                pumpMs(250);
                QObject::disconnect(activeConn);
                auto* pv = peekWebView();
                bool const isPriv = pv && pv->isPageViewPrivate();
                QString const srcSpace = peekWin->property("sourceWorkspaceId").toString();
                QString const actSpace = peekWin->property("activeSpaceId").toString();
                QString const title = pv ? pv->title() : QString();
                bool const cookieOk = !expectCookie
                    || (title.contains(QStringLiteral("rav113=normal_secret"))
                        && !title.contains(QStringLiteral("rav120=sandbox_only")));
                bool const stayedOnEss = tabMgr->activeTabId() == essTab && !jumpedToSbTab
                    && ev->url() == ipBase + route;
                bool const noExtraTabs = tabMgr->rowCount() == rowsBefore;
                detailOut = QStringLiteral("opened=%1 priv=%2 src=%3 act=%4 title=%5 active=%6 ess=%7 jumped=%8 rows=%9/%10 url=%11")
                    .arg(opened).arg(isPriv).arg(srcSpace, actSpace, title)
                    .arg(tabMgr->activeTabId()).arg(essTab).arg(jumpedToSbTab)
                    .arg(tabMgr->rowCount()).arg(rowsBefore).arg(ev->url());
                dismissPeek();
                return opened && !isPriv && srcSpace == QStringLiteral("default")
                    && actSpace == QStringLiteral("default") && cookieOk && stayedOnEss && noExtraTabs;
            };

            QString d302, dMeta, dNoopRedir, dNoopDirect, dInTab, dSameBlank;
            bool const ok302 = runEssentialMiniRavelInSandboxed(
                QStringLiteral("/gmail-blank-redirect"), localBase + QStringLiteral("/read-cookie"), true, d302);
            bool const okMeta = runEssentialMiniRavelInSandboxed(
                QStringLiteral("/gmail-blank-meta-redirect"), localBase + QStringLiteral("/read-cookie"), true, dMeta);
            bool const okNoopRedir = runEssentialMiniRavelInSandboxed(
                QStringLiteral("/gmail-window-open-noopener"), localBase + QStringLiteral("/read-cookie"), true, dNoopRedir);
            bool const okNoopDirect = runEssentialMiniRavelInSandboxed(
                QStringLiteral("/gmail-window-open-noopener-direct"), localBase + QStringLiteral("/read-cookie"), true, dNoopDirect);
            bool const okInTab = runEssentialMiniRavelInSandboxed(
                QStringLiteral("/gmail-intab-redirect"), localBase + QStringLiteral("/read-cookie"), true, dInTab);
            bool const okSameBlank = runEssentialMiniRavelInSandboxed(
                QStringLiteral("/same-blank"), ipBase + QStringLiteral("/same-dest"), false, dSameBlank);

            // Opener-linked blank-then-navigate popup from Essential while in Sandboxed Space:
            // opens with shared logins (either in Mini Ravel or in default shared Space), never
            // drops the page and never jumps back to sbTab.
            bool okBlankThenNav = false;
            QString dBlankThenNav;
            {
                dismissPeek();
                tabMgr->switchWorkspace(sbWs);
                tabMgr->activateTab(sbTab);
                pumpMs(100);
                if (auto* ev = loadAndReady(essTab, ipBase + QStringLiteral("/gmail-window-open-blank-then-nav"))) {
                    QSet<int> const idsBefore = currentTabIds();
                    bool jumpedToSbTab = false;
                    auto const activeConn = QObject::connect(tabMgr, &TabManager::activeTabChanged, tabMgr, [&]() {
                        if (tabMgr->activeTabId() == sbTab)
                            jumpedToSbTab = true;
                    });
                    clickViewport(ev);
                    int popTabId = -1;
                    bool const landed = waitUntil([&]() {
                        if (peekActive()) {
                            auto* pv = peekWebView();
                            if (pv && pv->url().startsWith(localBase + QStringLiteral("/read-cookie"))
                                && pv->title().startsWith(QStringLiteral("READ:"))) {
                                return true;
                            }
                        }
                        popTabId = findNewTabId(idsBefore);
                        auto* nv = popTabId >= 0 ? tabMgr->webViewForTab(popTabId) : nullptr;
                        return nv && nv->url().startsWith(localBase + QStringLiteral("/read-cookie"))
                            && nv->title().startsWith(QStringLiteral("READ:"));
                    }, 6000);
                    pumpMs(250);
                    QObject::disconnect(activeConn);
                    if (peekActive()) {
                        auto* pv = peekWebView();
                        bool const isPriv = pv && pv->isPageViewPrivate();
                        QString const title = pv ? pv->title() : QString();
                        okBlankThenNav = landed && !isPriv && !jumpedToSbTab
                            && title.contains(QStringLiteral("rav113=normal_secret"))
                            && !title.contains(QStringLiteral("rav120=sandbox_only"))
                            && tabMgr->activeTabId() == essTab;
                        dBlankThenNav = QStringLiteral("via=peek landed=%1 priv=%2 jumped=%3 title=%4 active=%5")
                            .arg(landed).arg(isPriv).arg(jumpedToSbTab).arg(title).arg(tabMgr->activeTabId());
                        dismissPeek();
                    } else {
                        auto const* popTab = popTabId >= 0 ? tabMgr->tabById(popTabId) : nullptr;
                        auto* nv = popTabId >= 0 ? tabMgr->webViewForTab(popTabId) : nullptr;
                        bool const isPriv = nv && (nv->privateSession() || nv->isPageViewPrivate());
                        QString const ws = popTab ? popTab->workspaceId : QString();
                        QString const title = nv ? nv->title() : QString();
                        okBlankThenNav = landed && popTab != nullptr && !isPriv && !jumpedToSbTab
                            && ws == QStringLiteral("default")
                            && tabMgr->activeWorkspaceId() == QStringLiteral("default")
                            && tabMgr->activeTabId() == popTabId
                            && title.contains(QStringLiteral("rav113=normal_secret"))
                            && !title.contains(QStringLiteral("rav120=sandbox_only"));
                        dBlankThenNav = QStringLiteral("via=tab landed=%1 priv=%2 jumped=%3 ws=%4 actWs=%5 active=%6 pop=%7 title=%8")
                            .arg(landed).arg(isPriv).arg(jumpedToSbTab).arg(ws, tabMgr->activeWorkspaceId())
                            .arg(tabMgr->activeTabId()).arg(popTabId).arg(title);
                        if (popTabId >= 0)
                            tabMgr->closeTab(popTabId);
                    }
                } else {
                    dBlankThenNav = QStringLiteral("not-ready");
                }
            }

            check(ok302 && okMeta && okNoopRedir && okNoopDirect && okInTab && okSameBlank && okBlankThenNav,
                QStringLiteral("29.essential-gmail-redirect-and-noopener-in-sandboxed-space"),
                QStringLiteral("302(%1) meta(%2) noopRedir(%3) noopDir(%4) inTab(%5) sameBlank(%6) blankNav(%7)")
                    .arg(d302, dMeta, dNoopRedir, dNoopDirect, dInTab, dSameBlank, dBlankThenNav));
        }

        // 30. RAV-120 (Symptom 2 in Personal / non-sandboxed Space): Gmail-like redirect links
        // and window.open noopener from an Essential open in Mini Ravel, while same-site
        // target=_blank opens a normal tab in the current Space.
        {
            config->setPeekEnabled(true);
            config->setPeekPinnedLinks(QStringLiteral("peek"));
            config->setPeekTabLinks(QStringLiteral("normal"));
            config->flushPendingWrites();
            tabMgr->switchWorkspace(QStringLiteral("default"));
            pumpMs(120);

            auto runEssentialMiniRavelInNormal = [&](QString const& route, QString& detailOut) -> bool {
                dismissPeek();
                auto* ev = loadAndReady(essTab, ipBase + route);
                if (!ev) {
                    detailOut = QStringLiteral("not-ready");
                    return false;
                }
                int const rowsBefore = tabMgr->rowCount();
                clickViewport(ev);
                bool const opened = waitUntil([&]() {
                    auto* pv = peekWebView();
                    return peekActive() && pv
                        && pv->url().startsWith(localBase + QStringLiteral("/read-cookie"))
                        && pv->title().startsWith(QStringLiteral("READ:"));
                }, 6000);
                pumpMs(250);
                auto* pv = peekWebView();
                bool const isPriv = pv && pv->isPageViewPrivate();
                QString const title = pv ? pv->title() : QString();
                bool const ok = opened && !isPriv
                    && title.contains(QStringLiteral("rav113=normal_secret"))
                    && !title.contains(QStringLiteral("rav120=sandbox_only"))
                    && tabMgr->activeTabId() == essTab
                    && tabMgr->rowCount() == rowsBefore;
                detailOut = QStringLiteral("opened=%1 priv=%2 title=%3 active=%4 rows=%5/%6")
                    .arg(opened).arg(isPriv).arg(title).arg(tabMgr->activeTabId())
                    .arg(tabMgr->rowCount()).arg(rowsBefore);
                dismissPeek();
                return ok;
            };

            QString d302, dMeta, dNoopRedir, dNoopDirect, dSameNormal;
            bool const ok302 = runEssentialMiniRavelInNormal(QStringLiteral("/gmail-blank-redirect"), d302);
            bool const okMeta = runEssentialMiniRavelInNormal(QStringLiteral("/gmail-blank-meta-redirect"), dMeta);
            bool const okNoopRedir = runEssentialMiniRavelInNormal(QStringLiteral("/gmail-window-open-noopener"), dNoopRedir);
            bool const okNoopDirect = runEssentialMiniRavelInNormal(QStringLiteral("/gmail-window-open-noopener-direct"), dNoopDirect);

            bool okSameNormal = false;
            config->setPeekNewTabLinks(false);
            config->flushPendingWrites();
            if (auto* ev = loadAndReady(essTab, ipBase + QStringLiteral("/same-blank"))) {
                QSet<int> const idsBefore = currentTabIds();
                clickViewport(ev);
                int newId = -1;
                bool const promoted = waitUntil([&]() {
                    newId = findNewTabId(idsBefore);
                    auto* nv = newId >= 0 ? tabMgr->webViewForTab(newId) : nullptr;
                    return nv && nv->committedUrl().startsWith(ipBase + QStringLiteral("/same-dest")) && !nv->isLoading();
                }, 6000);
                pumpMs(200);
                auto const* nt = newId >= 0 ? tabMgr->tabById(newId) : nullptr;
                okSameNormal = promoted && !peekActive() && nt != nullptr
                    && nt->workspaceId == QStringLiteral("default")
                    && tabMgr->activeTabId() == newId;
                dSameNormal = QStringLiteral("promoted=%1 peek=%2 ws=%3 active=%4 newId=%5")
                    .arg(promoted).arg(peekActive()).arg(nt ? nt->workspaceId : QString())
                    .arg(tabMgr->activeTabId()).arg(newId);
                if (newId >= 0)
                    tabMgr->closeTab(newId);
            } else {
                dSameNormal = QStringLiteral("not-ready");
            }
            config->setPeekNewTabLinks(true);
            config->flushPendingWrites();

            check(ok302 && okMeta && okNoopRedir && okNoopDirect && okSameNormal,
                QStringLiteral("30.essential-gmail-redirect-and-noopener-in-normal-space"),
                QStringLiteral("302(%1) meta(%2) noopRedir(%3) noopDir(%4) sameNorm(%5)")
                    .arg(d302, dMeta, dNoopRedir, dNoopDirect, dSameNormal));
        }

        // RAV-357: enter through the window, including Qt Quick hit testing and both mouse events.
        auto middleClick = [&](int source, QString const& route, bool foreground) {
            dismissPeek();
            QString const space = source == sbTab ? sbWs : QStringLiteral("default");
            tabMgr->switchWorkspace(space);
            server.resetHitCounters();
            auto* view = loadAndReady(source, ipBase + route);
            if (!view) {
                check(false, QStringLiteral("357.load") + route);
                return;
            }
            auto const before = currentTabIds();
            int const sourceHits = server.onceSourceHits();
            bool switched = false;
            auto const conn = QObject::connect(tabMgr, &TabManager::activeTabChanged, tabMgr, [&]() {
                switched |= tabMgr->activeTabId() != source;
            });
            QPointF const pos = view->mapToScene(QPointF(140, 140));
            for (auto type : { QEvent::MouseButtonPress, QEvent::MouseButtonRelease }) {
                QMouseEvent event(type, pos, rootWindow->mapToGlobal(pos), Qt::MiddleButton,
                    type == QEvent::MouseButtonPress ? Qt::MiddleButton : Qt::NoButton, Qt::NoModifier);
                QCoreApplication::sendEvent(rootWindow, &event);
            }
            int id = -1;
            bool const arrived = waitUntil([&]() {
                id = findNewTabId(before);
                auto* dest = tabMgr->webViewForTab(id);
                return dest && dest->committedUrl().startsWith(localBase + QStringLiteral("/once-dest"))
                    && dest->title() == QStringLiteral("ONCE:1") && !dest->isLoading();
            }, 5000);
            pumpMs(300);
            QObject::disconnect(conn);
            auto const added = currentTabIds() - before;
            auto const* tab = tabMgr->tabById(id);
            check(arrived && added.size() == 1 && server.onceDestHits() == 1 && !peekActive()
                    && server.onceSourceHits() == sourceHits && view->committedUrl() == ipBase + route
                    && tab && !tab->isEssential && !tab->isPinned && tab->workspaceId == space
                    && tab->webView && tab->webView->isPageViewPrivate() == (source == sbTab)
                    && tabMgr->activeWorkspaceId() == space && switched == foreground
                    && tabMgr->activeTabId() == (foreground ? id : source),
                QStringLiteral("357.middle-%1-%2%3").arg(source).arg(foreground).arg(route),
                QStringLiteral("source=%1 active=%2 new=%3 count=%4 hits=%5 switched=%6 arrived=%7")
                    .arg(source).arg(tabMgr->activeTabId()).arg(id).arg(added.size()).arg(server.onceDestHits()).arg(switched).arg(arrived));
            for (int newId : added)
                tabMgr->closeTab(newId);
        };
        for (bool foreground : { false, true }) {
            config->setSwitchOnMiddleClick(foreground);
            config->flushPendingWrites();
            RavelConfig reloaded(false);
            reloaded.loadFromPaths(config->configFilePath(), config->themeFilePath(), false);
            check(reloaded.lastConfigValid() && reloaded.switchOnMiddleClick() == foreground, QStringLiteral("357.reload-%1").arg(foreground));
            middleClick(essTab, QStringLiteral("/once-source-blank-302"), foreground);
            middleClick(essTab, QStringLiteral("/once-source-blank-meta"), foreground);
            middleClick(essTab, QStringLiteral("/middle-script"), foreground);
            middleClick(essTab, QStringLiteral("/middle-redirect"), foreground);
            middleClick(pinTab, QStringLiteral("/once-source-intab-302"), foreground);
            middleClick(ordTab, QStringLiteral("/middle-direct"), foreground);
            middleClick(sbTab, QStringLiteral("/once-source-blank-302"), foreground);
            middleClick(sbTab, QStringLiteral("/middle-script"), foreground);
        }

        config->resetKey(QStringLiteral("tabs"), QStringLiteral("switch_on_middle_click"));
        check(!config->switchOnMiddleClick(), QStringLiteral("357.reset"));

        // RAV-357: other input while a page is still busy with a middle-click, and middle-clicks that open nothing.
        {
            QPointF const onLink(140, 140);
            QPointF const onBlank(200, 450);
            auto mouse = [&](RavelWebViewItem* view, QEvent::Type type, Qt::MouseButton button, QPointF at, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
                QPointF const pos = view->mapToScene(at);
                QMouseEvent event(type, pos, rootWindow->mapToGlobal(pos), type == QEvent::MouseMove ? Qt::NoButton : button,
                    type == QEvent::MouseButtonPress ? button : Qt::NoButton, modifiers);
                QCoreApplication::sendEvent(rootWindow, &event);
            };
            auto click = [&](RavelWebViewItem* view, Qt::MouseButton button, QPointF at, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
                mouse(view, QEvent::MouseMove, button, at, modifiers);
                mouse(view, QEvent::MouseButtonPress, button, at, modifiers);
                mouse(view, QEvent::MouseButtonRelease, button, at, modifiers);
            };
            // A person's pointer gets there a while before the click.
            auto rest = [&](RavelWebViewItem* view, QPointF at) {
                mouse(view, QEvent::MouseMove, Qt::NoButton, at);
                waitUntil([&]() { return view->hoveredUrl().isEmpty() == (at == onBlank); }, 1000);
            };
            auto key = [&](RavelWebViewItem* view) {
                for (auto type : { QEvent::KeyPress, QEvent::KeyRelease }) {
                    QKeyEvent event(type, Qt::Key_J, Qt::NoModifier, QStringLiteral("j"));
                    QCoreApplication::sendEvent(view, &event);
                }
            };
            // What the clicks led to: how many tabs, whether one of them came to the front, and Mini Ravel.
            struct Result {
                int tabs { 0 };
                bool switched { false };
                bool peek { false };
            };
            auto clicks = [&](QString const& name, bool foreground, QString const& js, std::function<void(RavelWebViewItem*)> const& act, Result const& expected) {
                dismissPeek();
                config->setSwitchOnMiddleClick(foreground);
                tabMgr->switchWorkspace(QStringLiteral("default"));
                auto* view = loadAndReady(ordTab, ipBase + QStringLiteral("/clicks?js=") + QString::fromLatin1(QUrl::toPercentEncoding(js)));
                if (!view) {
                    check(false, QStringLiteral("357.load-") + name);
                    return;
                }
                auto const before = currentTabIds();
                Result got;
                auto const conn = QObject::connect(tabMgr, &TabManager::activeTabChanged, tabMgr, [&]() {
                    got.switched |= tabMgr->activeTabId() != ordTab;
                });
                act(view);
                waitUntil([&]() {
                    return (currentTabIds() - before).size() >= expected.tabs && got.switched == expected.switched && peekActive() == expected.peek;
                }, 3000);
                pumpMs(350); // nothing more may open
                QObject::disconnect(conn);
                auto const added = currentTabIds() - before;
                got.tabs = added.size();
                got.peek = peekActive();
                check(got.tabs == expected.tabs && got.switched == expected.switched && got.peek == expected.peek, QStringLiteral("357.") + name,
                    QStringLiteral("tabs=%1/%2 switched=%3/%4 peek=%5/%6 (got/expected)").arg(got.tabs).arg(expected.tabs)
                        .arg(got.switched).arg(expected.switched).arg(got.peek).arg(expected.peek));
                dismissPeek();
                for (int id : added)
                    tabMgr->closeTab(id);
                tabMgr->activateTab(ordTab);
            };
            auto onMiddle = [](QString const& what) { return QStringLiteral("a.onauxclick = e => { e.preventDefault(); %1 };").arg(what); };
            QString const leftOpens = QStringLiteral("a.onclick = e => { e.preventDefault(); show(); };");
            QString const leftOpensLate = QStringLiteral("a.onclick = e => { e.preventDefault(); setTimeout(show, 150); };");
            Result const oneBehind { 1, false, false };
            Result const oneInFront { 1, true, false };
            Result const miniRavel { 0, false, true };

            // The page answers each middle-click only after the next input arrived.
            auto twoMiddle = [&](int gap) {
                return [&, gap](RavelWebViewItem* view) {
                    rest(view, onLink);
                    click(view, Qt::MiddleButton, onLink);
                    pumpMs(gap);
                    click(view, Qt::MiddleButton, onLink);
                };
            };
            auto middleThenKey = [&](int gap) {
                return [&, gap](RavelWebViewItem* view) {
                    rest(view, onLink);
                    click(view, Qt::MiddleButton, onLink);
                    pumpMs(gap);
                    key(view);
                };
            };
            auto middleThenBlankLeft = [&](int gap) {
                return [&, gap](RavelWebViewItem* view) {
                    rest(view, onLink);
                    click(view, Qt::MiddleButton, onLink);
                    pumpMs(gap);
                    click(view, Qt::LeftButton, onBlank);
                };
            };
            QString const slow200 = onMiddle(QStringLiteral("busy(200); show();"));
            clicks(QStringLiteral("two-middle-slow"), false, onMiddle(QStringLiteral("busy(300); show();")), twoMiddle(250), { 2, false, false });
            clicks(QStringLiteral("middle-then-key-slow"), false, slow200, middleThenKey(150), oneBehind);
            clicks(QStringLiteral("middle-then-left-slow"), false, slow200, middleThenBlankLeft(60), oneBehind);
            clicks(QStringLiteral("middle-then-key-slow-front"), true, slow200, middleThenKey(150), oneInFront);
            clicks(QStringLiteral("middle-then-left-slow-front"), true, slow200, middleThenBlankLeft(60), oneInFront);

            // The page opens the link from a timer, long after it finished with the click itself.
            QString const later = onMiddle(QStringLiteral("setTimeout(show, 300);"));
            clicks(QStringLiteral("middle-then-key-timer"), false, later, middleThenKey(150), oneBehind);
            clicks(QStringLiteral("middle-then-left-timer"), false, later, middleThenBlankLeft(150), oneBehind);

            // One tab per click, however often the page asks.
            clicks(QStringLiteral("one-tab-per-click"), false, onMiddle(QStringLiteral("show(); show();")), twoMiddle(120), { 2, false, false });

            // A middle-click that opened nothing leaves what comes after it alone.
            auto thenLeft = [&](QPointF middleAt, int gap) {
                return [&, middleAt, gap](RavelWebViewItem* view) {
                    rest(view, middleAt);
                    click(view, Qt::MiddleButton, middleAt);
                    pumpMs(gap);
                    click(view, Qt::LeftButton, onLink);
                };
            };
            QString const unused = onMiddle(QString());
            clicks(QStringLiteral("unused-middle-then-left"), false, unused + leftOpens, thenLeft(onLink, 200), miniRavel);
            clicks(QStringLiteral("blank-middle-then-left-timer"), false, leftOpensLate, thenLeft(onBlank, 200), miniRavel);
            clicks(QStringLiteral("expired-middle-then-left-timer"), false, unused + leftOpensLate, thenLeft(onLink, 1700), miniRavel);
            clicks(QStringLiteral("blank-middle-then-key-opens"), false, QStringLiteral("onkeydown = show;"), [&](RavelWebViewItem* view) {
                rest(view, onBlank);
                click(view, Qt::MiddleButton, onBlank);
                pumpMs(200);
                key(view);
            }, oneInFront);
            clicks(QStringLiteral("cancelled-middle-then-left"), false, onMiddle(QStringLiteral("show();")) + leftOpensLate, [&](RavelWebViewItem* view) {
                mouse(view, QEvent::MouseMove, Qt::MiddleButton, onLink);
                mouse(view, QEvent::MouseButtonPress, Qt::MiddleButton, onLink);
                pumpMs(60);
                view->ungrabMouse();
                pumpMs(60);
                click(view, Qt::LeftButton, onLink);
            }, miniRavel);
            clicks(QStringLiteral("unused-middle-then-new-page"), false, unused, [&](RavelWebViewItem* view) {
                rest(view, onLink);
                click(view, Qt::MiddleButton, onLink);
                pumpMs(60);
                loadAndReady(ordTab, ipBase + QStringLiteral("/clicks?js=") + QString::fromLatin1(QUrl::toPercentEncoding(leftOpensLate)));
                click(view, Qt::LeftButton, onLink);
            }, miniRavel);
            // The page is still busy with an ordinary click when a middle-click on nothing comes in.
            clicks(QStringLiteral("slow-left-then-blank-middle"), false, QStringLiteral("a.onclick = e => { e.preventDefault(); busy(300); show(); };"), [&](RavelWebViewItem* view) {
                click(view, Qt::LeftButton, onLink);
                pumpMs(250);
                click(view, Qt::MiddleButton, onBlank);
            }, miniRavel);

            // The page has answered the first click, and is busy with a script that opens its link when the second comes.
            auto onLeft = [](QString const& what) { return QStringLiteral("a.onclick = e => { e.preventDefault(); %1 };").arg(what); };
            QString const deferred = QStringLiteral("setTimeout(() => { busy(300); show(); }, 0);");
            auto firstThenSecond = [&](Qt::MouseButton first, Qt::MouseButton second, QPointF secondAt) {
                return [&, first, second, secondAt](RavelWebViewItem* view) {
                    rest(view, onLink);
                    click(view, first, onLink);
                    pumpMs(60);
                    click(view, second, secondAt);
                };
            };
            for (bool foreground : { false, true }) {
                QString const suffix = foreground ? QStringLiteral("-front") : QString();
                Result const middleTab = foreground ? oneInFront : oneBehind;
                clicks(QStringLiteral("middle-then-left-deferred") + suffix, foreground, onMiddle(deferred), firstThenSecond(Qt::MiddleButton, Qt::LeftButton, onBlank), middleTab);
                clicks(QStringLiteral("middle-then-key-deferred") + suffix, foreground, onMiddle(deferred), middleThenKey(60), middleTab);
                clicks(QStringLiteral("left-then-middle-deferred") + suffix, foreground, onLeft(deferred), firstThenSecond(Qt::LeftButton, Qt::MiddleButton, onBlank), miniRavel);
                // Two links: each goes where its own click sends it.
                Result const both { 1, foreground, true };
                clicks(QStringLiteral("middle-link-then-left-link-deferred") + suffix, foreground, onMiddle(deferred) + leftOpens,
                    firstThenSecond(Qt::MiddleButton, Qt::LeftButton, onLink), both);
                clicks(QStringLiteral("left-link-then-middle-link-deferred") + suffix, foreground, onLeft(deferred) + onMiddle(QStringLiteral("show();")),
                    firstThenSecond(Qt::LeftButton, Qt::MiddleButton, onLink), both);
            }
            // The left button is still down on the blank area when the page gets busy, and comes up meanwhile.
            clicks(QStringLiteral("middle-then-held-left-deferred"), false, onMiddle(QStringLiteral("setTimeout(() => { busy(300); show(); }, 400);")), [&](RavelWebViewItem* view) {
                rest(view, onLink);
                click(view, Qt::MiddleButton, onLink);
                rest(view, onBlank);
                mouse(view, QEvent::MouseButtonPress, Qt::LeftButton, onBlank);
                pumpMs(500);
                mouse(view, QEvent::MouseButtonRelease, Qt::LeftButton, onBlank);
            }, oneBehind);
            // Both clicks are answered before the timer opens the first one's link.
            clicks(QStringLiteral("left-then-blank-middle-timer"), false, onLeft(QStringLiteral("setTimeout(show, 500);")), [&](RavelWebViewItem* view) {
                rest(view, onLink);
                click(view, Qt::LeftButton, onLink);
                rest(view, onBlank);
                click(view, Qt::MiddleButton, onBlank);
            }, miniRavel);
            // A site that opens links at the press.
            clicks(QStringLiteral("mousedown-middle-then-left"), false,
                QStringLiteral("a.onmousedown = () => { busy(200); show(); }; a.onclick = a.onauxclick = e => e.preventDefault();"),
                firstThenSecond(Qt::MiddleButton, Qt::LeftButton, onLink), { 1, false, true });
            // A pop-up with a size of its own stays one.
            clicks(QStringLiteral("left-popup-then-middle-deferred"), false,
                onLeft(QStringLiteral("setTimeout(() => { busy(300); window.open(a.href, '_blank', 'width=300,height=200'); }, 0);")),
                firstThenSecond(Qt::LeftButton, Qt::MiddleButton, onBlank), oneInFront);
            // Only a plain middle-click is covered.
            clicks(QStringLiteral("shift-middle"), false, onMiddle(QStringLiteral("show();")), [&](RavelWebViewItem* view) {
                click(view, Qt::MiddleButton, onLink, Qt::ShiftModifier);
            }, oneInFront);
            config->resetKey(QStringLiteral("tabs"), QStringLiteral("switch_on_middle_click"));
        }

        // 31. RAV-120: With new-tab Mini Ravel switch off, an Essential target=_blank
        // link while in a Sandboxed Space opens a normal tab in the shared Space (never sandboxed,
        // never jumping to sbTab). With setting on, middle-click opens a background tab in the
        // shared Space without leaving the Essential or jumping to sbTab.
        {
            dismissPeek();
            tabMgr->switchWorkspace(sbWs);
            tabMgr->activateTab(sbTab);
            pumpMs(100);
            config->setPeekNewTabLinks(false);
            config->setPeekPinnedLinks(QStringLiteral("normal"));
            config->flushPendingWrites();

            bool okSettingOff = false;
            QString dSettingOff;
            if (auto* ev = loadAndReady(essTab, ipBase + QStringLiteral("/gmail-blank-redirect"))) {
                QSet<int> const idsBefore = currentTabIds();
                bool jumpedToSbTab = false;
                auto const activeConn = QObject::connect(tabMgr, &TabManager::activeTabChanged, tabMgr, [&]() {
                    if (tabMgr->activeTabId() == sbTab)
                        jumpedToSbTab = true;
                });
                clickViewport(ev);
                int newId = -1;
                bool const opened = waitUntil([&]() {
                    newId = findNewTabId(idsBefore);
                    auto* nv = newId >= 0 ? tabMgr->webViewForTab(newId) : nullptr;
                    return nv && nv->url().startsWith(localBase + QStringLiteral("/read-cookie"))
                        && nv->title().startsWith(QStringLiteral("READ:"));
                }, 6000);
                pumpMs(250);
                QObject::disconnect(activeConn);
                auto const* nt = newId >= 0 ? tabMgr->tabById(newId) : nullptr;
                auto* nv = newId >= 0 ? tabMgr->webViewForTab(newId) : nullptr;
                bool const isPriv = nv && (nv->privateSession() || nv->isPageViewPrivate());
                QString const title = nv ? nv->title() : QString();
                okSettingOff = opened && !peekActive() && !jumpedToSbTab && nt != nullptr && !isPriv
                    && nt->workspaceId == QStringLiteral("default")
                    && tabMgr->activeWorkspaceId() == QStringLiteral("default")
                    && tabMgr->activeTabId() == newId
                    && title.contains(QStringLiteral("rav113=normal_secret"))
                    && !title.contains(QStringLiteral("rav120=sandbox_only"));
                dSettingOff = QStringLiteral("opened=%1 peek=%2 jumped=%3 priv=%4 ws=%5 actWs=%6 active=%7 newId=%8 title=%9")
                    .arg(opened).arg(peekActive()).arg(jumpedToSbTab).arg(isPriv)
                    .arg(nt ? nt->workspaceId : QString(), tabMgr->activeWorkspaceId())
                    .arg(tabMgr->activeTabId()).arg(newId).arg(title);
                if (newId >= 0)
                    tabMgr->closeTab(newId);
            } else {
                dSettingOff = QStringLiteral("not-ready");
            }

            config->setPeekNewTabLinks(true);
            config->setPeekPinnedLinks(QStringLiteral("peek"));
            config->flushPendingWrites();
            tabMgr->switchWorkspace(sbWs);
            tabMgr->activateTab(sbTab);
            pumpMs(100);

            bool okMiddleClick = false;
            QString dMiddleClick;
            if (auto* ev = loadAndReady(essTab, ipBase + QStringLiteral("/cross-cookie"))) {
                QSet<int> const idsBefore = currentTabIds();
                bool jumpedToSbTab = false;
                auto const activeConn = QObject::connect(tabMgr, &TabManager::activeTabChanged, tabMgr, [&]() {
                    if (tabMgr->activeTabId() == sbTab)
                        jumpedToSbTab = true;
                });
                clickViewport(ev, Qt::MiddleButton, Qt::NoModifier);
                int newId = -1;
                bool const spawned = waitUntil([&]() {
                    newId = findNewTabId(idsBefore);
                    auto* nv = newId >= 0 ? tabMgr->webViewForTab(newId) : nullptr;
                    return nv && nv->url().startsWith(localBase + QStringLiteral("/read-cookie"))
                        && nv->title().startsWith(QStringLiteral("READ:"));
                }, 6000);
                pumpMs(200);
                QObject::disconnect(activeConn);
                auto const* nt = newId >= 0 ? tabMgr->tabById(newId) : nullptr;
                auto* nv = newId >= 0 ? tabMgr->webViewForTab(newId) : nullptr;
                bool const isPriv = nv && (nv->privateSession() || nv->isPageViewPrivate());
                QString const title = nv ? nv->title() : QString();
                okMiddleClick = spawned && !peekActive() && !jumpedToSbTab && nt != nullptr && !isPriv
                    && nt->workspaceId == QStringLiteral("default")
                    && tabMgr->activeWorkspaceId() == sbWs
                    && tabMgr->activeTabId() == essTab
                    && title.contains(QStringLiteral("rav113=normal_secret"))
                    && !title.contains(QStringLiteral("rav120=sandbox_only"));
                dMiddleClick = QStringLiteral("spawned=%1 peek=%2 jumped=%3 priv=%4 ws=%5 actWs=%6 active=%7 ess=%8 title=%9")
                    .arg(spawned).arg(peekActive()).arg(jumpedToSbTab).arg(isPriv)
                    .arg(nt ? nt->workspaceId : QString(), tabMgr->activeWorkspaceId())
                    .arg(tabMgr->activeTabId()).arg(essTab).arg(title);
                if (newId >= 0)
                    tabMgr->closeTab(newId);
            } else {
                dMiddleClick = QStringLiteral("not-ready");
            }

            check(okSettingOff && okMiddleClick,
                QStringLiteral("31.essential-setting-off-and-middle-click-in-sandboxed-space"),
                QStringLiteral("settingOff(%1) middleClick(%2)").arg(dSettingOff, dMiddleClick));
        }

        // 32. RAV-120: Pinned tabs in both normal and Sandboxed Spaces route cross-site redirect
        // wrappers and window.open noopener into Mini Ravel while keeping each Space's session
        // isolation (Sandboxed Pinned tab stays signed out; same-site target=_blank opens in its
        // own Space; setting off opens a normal tab in its own Space).
        {
            config->setPeekEnabled(true);
            config->setPeekPinnedLinks(QStringLiteral("peek"));
            config->setPeekTabLinks(QStringLiteral("normal"));
            config->flushPendingWrites();

            // (a) Normal Space pinned tab.
            tabMgr->switchWorkspace(QStringLiteral("default"));
            pumpMs(100);
            auto runPinnedPeekCheck = [&](int targetPinTab, QString const& expectedWs, bool expectPriv,
                                          QString const& route, QString& detailOut) -> bool {
                dismissPeek();
                auto* pvSrc = loadAndReady(targetPinTab, ipBase + route);
                if (!pvSrc) {
                    detailOut = QStringLiteral("not-ready");
                    return false;
                }
                int const rowsBefore = tabMgr->rowCount();
                clickViewport(pvSrc);
                bool const opened = waitUntil([&]() {
                    auto* pv = peekWebView();
                    return peekActive() && pv
                        && pv->url().startsWith(localBase + QStringLiteral("/read-cookie"))
                        && pv->title().startsWith(QStringLiteral("READ:"));
                }, 6000);
                pumpMs(200);
                auto* pv = peekWebView();
                bool const isPriv = pv && pv->isPageViewPrivate();
                QString const srcSpace = peekWin->property("sourceWorkspaceId").toString();
                QString const title = pv ? pv->title() : QString();
                bool const cookieOk = expectPriv
                    ? (!title.contains(QStringLiteral("rav113=normal_secret")))
                    : (title.contains(QStringLiteral("rav113=normal_secret"))
                       && !title.contains(QStringLiteral("rav120=sandbox_only")));
                bool const ok = opened && isPriv == expectPriv && srcSpace == expectedWs
                    && cookieOk && tabMgr->rowCount() == rowsBefore;
                detailOut = QStringLiteral("opened=%1 priv=%2/%3 src=%4/%5 title=%6 rows=%7/%8")
                    .arg(opened).arg(isPriv).arg(expectPriv).arg(srcSpace, expectedWs).arg(title)
                    .arg(tabMgr->rowCount()).arg(rowsBefore);
                dismissPeek();
                return ok;
            };

            QString dNormRedir, dNormNoop, dSbRedir, dSbNoop, dSbSame, dSbOff;
            bool const okNormRedir = runPinnedPeekCheck(pinTab, QStringLiteral("default"), false, QStringLiteral("/gmail-blank-redirect"), dNormRedir);
            bool const okNormNoop = runPinnedPeekCheck(pinTab, QStringLiteral("default"), false, QStringLiteral("/gmail-window-open-noopener"), dNormNoop);

            // (b) Sandboxed Space pinned tab.
            tabMgr->switchWorkspace(sbWs);
            pumpMs(100);
            int const sbPinTab = tabMgr->createTabInWorkspace(sbWs, ipBase + QStringLiteral("/gmail-blank-redirect"), true);
            tabMgr->setTabPinned(sbPinTab, true);
            pumpMs(100);
            bool const okSbRedir = runPinnedPeekCheck(sbPinTab, sbWs, true, QStringLiteral("/gmail-blank-redirect"), dSbRedir);
            bool const okSbNoop = runPinnedPeekCheck(sbPinTab, sbWs, true, QStringLiteral("/gmail-window-open-noopener"), dSbNoop);

            // Same-site target=_blank from Sandboxed pinned tab stays in Sandboxed Space (normal tab when switch off).
            config->setPeekNewTabLinks(false);
            config->flushPendingWrites();
            bool okSbSame = false;
            if (auto* pvSrc = loadAndReady(sbPinTab, ipBase + QStringLiteral("/same-blank"))) {
                QSet<int> const idsBefore = currentTabIds();
                clickViewport(pvSrc);
                int newId = -1;
                bool const opened = waitUntil([&]() {
                    newId = findNewTabId(idsBefore);
                    auto* nv = newId >= 0 ? tabMgr->webViewForTab(newId) : nullptr;
                    return nv && nv->committedUrl().startsWith(ipBase + QStringLiteral("/same-dest")) && !nv->isLoading();
                }, 6000);
                pumpMs(200);
                auto const* nt = newId >= 0 ? tabMgr->tabById(newId) : nullptr;
                auto* nv = newId >= 0 ? tabMgr->webViewForTab(newId) : nullptr;
                bool const isPriv = nv && nv->privateSession() && nv->isPageViewPrivate();
                okSbSame = opened && !peekActive() && nt != nullptr && nt->workspaceId == sbWs && isPriv;
                dSbSame = QStringLiteral("opened=%1 peek=%2 ws=%3 priv=%4")
                    .arg(opened).arg(peekActive()).arg(nt ? nt->workspaceId : QString()).arg(isPriv);
                if (newId >= 0)
                    tabMgr->closeTab(newId);
            } else {
                dSbSame = QStringLiteral("not-ready");
            }

            // Setting off on Sandboxed pinned tab opens normal sandboxed tab (no shared cookie).
            config->setPeekPinnedLinks(QStringLiteral("normal"));
            config->flushPendingWrites();
            bool okSbOff = false;
            if (auto* pvSrc = loadAndReady(sbPinTab, ipBase + QStringLiteral("/gmail-blank-redirect"))) {
                QSet<int> const idsBefore = currentTabIds();
                clickViewport(pvSrc);
                int newId = -1;
                bool const opened = waitUntil([&]() {
                    newId = findNewTabId(idsBefore);
                    auto* nv = newId >= 0 ? tabMgr->webViewForTab(newId) : nullptr;
                    return nv && nv->url().startsWith(localBase + QStringLiteral("/read-cookie"))
                        && nv->title().startsWith(QStringLiteral("READ:"));
                }, 6000);
                pumpMs(200);
                auto const* nt = newId >= 0 ? tabMgr->tabById(newId) : nullptr;
                auto* nv = newId >= 0 ? tabMgr->webViewForTab(newId) : nullptr;
                bool const isPriv = nv && nv->privateSession() && nv->isPageViewPrivate();
                QString const title = nv ? nv->title() : QString();
                okSbOff = opened && !peekActive() && nt != nullptr && nt->workspaceId == sbWs && isPriv
                    && !title.contains(QStringLiteral("rav113=normal_secret"));
                dSbOff = QStringLiteral("opened=%1 peek=%2 ws=%3 priv=%4 title=%5")
                    .arg(opened).arg(peekActive()).arg(nt ? nt->workspaceId : QString()).arg(isPriv).arg(title);
                if (newId >= 0)
                    tabMgr->closeTab(newId);
            } else {
                dSbOff = QStringLiteral("not-ready");
            }
            tabMgr->closeTab(sbPinTab);
            config->setPeekNewTabLinks(true);
            config->setPeekPinnedLinks(QStringLiteral("peek"));
            config->flushPendingWrites();

            check(okNormRedir && okNormNoop && okSbRedir && okSbNoop && okSbSame && okSbOff,
                QStringLiteral("32.pinned-tab-redirect-and-noopener-normal-and-sandboxed"),
                QStringLiteral("normRedir(%1) normNoop(%2) sbRedir(%3) sbNoop(%4) sbSame(%5) sbOff(%6)")
                    .arg(dNormRedir, dNormNoop, dSbRedir, dSbNoop, dSbSame, dSbOff));
        }

        // 33. RAV-120 review MUST-FIX 1: A same-site link that 302-redirects to another site
        // (such as a Sign in / SSO button) must stay in the tab (or normal tab for target=_blank
        // in a normal Space) with no Mini Ravel and no reload of the source page.
        {
            config->setPeekEnabled(true);
            config->setPeekPinnedLinks(QStringLiteral("peek"));
            config->setPeekTabLinks(QStringLiteral("normal"));
            config->flushPendingWrites();
            tabMgr->switchWorkspace(QStringLiteral("default"));
            pumpMs(100);

            auto runSsoInTabCheck = [&](int targetTab, QString& detailOut) -> bool {
                dismissPeek();
                server.resetHitCounters();
                auto* v = loadAndReady(targetTab, ipBase + QStringLiteral("/sso-source"));
                if (!v) {
                    detailOut = QStringLiteral("not-ready");
                    return false;
                }
                int const srcHitsBefore = server.ssoSourceHits();
                clickViewport(v);
                bool const landed = waitUntil([&]() {
                    return v->committedUrl().startsWith(localBase + QStringLiteral("/idp")) && !v->isLoading();
                }, 6000);
                pumpMs(250);
                int const srcReloads = server.ssoSourceHits() - srcHitsBefore;
                bool const ok = landed && !peekActive() && srcReloads == 0;
                detailOut = QStringLiteral("landed=%1 peek=%2 reloads=%3 url=%4")
                    .arg(landed).arg(peekActive()).arg(srcReloads).arg(v->url());
                dismissPeek();
                return ok;
            };

            auto runSsoBlankCheck = [&](int targetTab, QString& detailOut) -> bool {
                dismissPeek();
                auto* v = loadAndReady(targetTab, ipBase + QStringLiteral("/sso-source-blank"));
                if (!v) {
                    detailOut = QStringLiteral("not-ready");
                    return false;
                }
                QSet<int> const idsBefore = currentTabIds();
                clickViewport(v);
                int newId = -1;
                bool const landed = waitUntil([&]() {
                    newId = findNewTabId(idsBefore);
                    auto* nv = newId >= 0 ? tabMgr->webViewForTab(newId) : nullptr;
                    return nv && nv->committedUrl().startsWith(localBase + QStringLiteral("/idp")) && !nv->isLoading();
                }, 6000);
                pumpMs(250);
                bool const ok = landed && !peekActive() && newId >= 0;
                detailOut = QStringLiteral("landed=%1 peek=%2 newId=%3")
                    .arg(landed).arg(peekActive()).arg(newId);
                if (newId >= 0)
                    tabMgr->closeTab(newId);
                dismissPeek();
                return ok;
            };

            QString dPinInTab, dEssInTab, dPinBlank, dEssBlank;
            bool const okPinInTab = runSsoInTabCheck(pinTab, dPinInTab);
            bool const okEssInTab = runSsoInTabCheck(essTab, dEssInTab);
            bool const okPinBlank = runSsoBlankCheck(pinTab, dPinBlank);
            bool const okEssBlank = runSsoBlankCheck(essTab, dEssBlank);

            check(okPinInTab && okEssInTab && okPinBlank && okEssBlank,
                QStringLiteral("33.same-site-signin-302-stays-in-tab"),
                QStringLiteral("pinInTab(%1) essInTab(%2) pinBlank(%3) essBlank(%4)")
                    .arg(dPinInTab, dEssInTab, dPinBlank, dEssBlank));
        }

        // 34. RAV-120 review MUST-FIX 2: Wrapped links (302 and meta-refresh, target=_blank and
        // in-tab) must load the destination exactly once and never reload the source page.
        {
            config->setPeekEnabled(true);
            config->setPeekPinnedLinks(QStringLiteral("peek"));
            config->setPeekTabLinks(QStringLiteral("normal"));
            config->flushPendingWrites();
            tabMgr->switchWorkspace(QStringLiteral("default"));
            pumpMs(100);

            auto runOnceCheck = [&](QString const& route, QString const& expectedCase, QString& detailOut) -> bool {
                dismissPeek();
                server.resetHitCounters();
                auto* ev = loadAndReady(essTab, ipBase + route);
                if (!ev) {
                    detailOut = QStringLiteral("not-ready");
                    return false;
                }
                int const srcHitsBefore = server.onceSourceHits();
                int const rowsBefore = tabMgr->rowCount();
                clickViewport(ev);
                bool const opened = waitUntil([&]() {
                    auto* pv = peekWebView();
                    return peekActive() && pv
                        && pv->url().startsWith(localBase + QStringLiteral("/once-dest?case=") + expectedCase)
                        && pv->title().startsWith(QStringLiteral("ONCE:"))
                        && !pv->isLoading();
                }, 6000);
                pumpMs(300);
                int const destHits = server.onceDestHits();
                int const srcReloads = server.onceSourceHits() - srcHitsBefore;
                bool const srcUnchanged = ev->url() == ipBase + route;
                bool const noExtraTabs = tabMgr->rowCount() == rowsBefore;
                bool const ok = opened && destHits == 1 && srcReloads == 0 && srcUnchanged && noExtraTabs;
                detailOut = QStringLiteral("opened=%1 hits=%2 reloads=%3 srcUrl=%4 rows=%5/%6")
                    .arg(opened).arg(destHits).arg(srcReloads).arg(ev->url())
                    .arg(tabMgr->rowCount()).arg(rowsBefore);
                dismissPeek();
                return ok;
            };

            QString dBlank302, dBlankMeta, dInTab302, dInTabMeta;
            bool const okBlank302 = runOnceCheck(QStringLiteral("/once-source-blank-302"), QStringLiteral("blank302"), dBlank302);
            bool const okBlankMeta = runOnceCheck(QStringLiteral("/once-source-blank-meta"), QStringLiteral("blankmeta"), dBlankMeta);
            bool const okInTab302 = runOnceCheck(QStringLiteral("/once-source-intab-302"), QStringLiteral("intab302"), dInTab302);
            bool const okInTabMeta = runOnceCheck(QStringLiteral("/once-source-intab-meta"), QStringLiteral("intabmeta"), dInTabMeta);

            check(okBlank302 && okBlankMeta && okInTab302 && okInTabMeta,
                QStringLiteral("34.wrapped-links-load-destination-once-no-source-reload"),
                QStringLiteral("blank302(%1) blankMeta(%2) inTab302(%3) inTabMeta(%4)")
                    .arg(dBlank302, dBlankMeta, dInTab302, dInTabMeta));
        }

        // 35. RAV-120 review Round 4: /oauth2/redirect?url=... stays in the tab (never unwrapped
        // into Mini Ravel), and a wrapper targeting a user:pass@ URL is refused and stays in tab.
        {
            config->setPeekEnabled(true);
            config->setPeekPinnedLinks(QStringLiteral("peek"));
            config->setPeekTabLinks(QStringLiteral("normal"));
            config->flushPendingWrites();
            tabMgr->switchWorkspace(QStringLiteral("default"));
            pumpMs(100);

            dismissPeek();
            server.resetHitCounters();
            bool okOauth = false;
            QString dOauth;
            if (auto* v = loadAndReady(pinTab, ipBase + QStringLiteral("/oauth2-source"))) {
                int const srcHitsBefore = server.ssoSourceHits();
                clickViewport(v);
                bool const landed = waitUntil([&]() {
                    return v->committedUrl().startsWith(localBase + QStringLiteral("/idp?return=oauth2")) && !v->isLoading();
                }, 6000);
                pumpMs(250);
                int const srcReloads = server.ssoSourceHits() - srcHitsBefore;
                okOauth = landed && !peekActive() && srcReloads == 0;
                dOauth = QStringLiteral("landed=%1 peek=%2 reloads=%3 url=%4")
                    .arg(landed).arg(peekActive()).arg(srcReloads).arg(v->url());
                dismissPeek();
            } else {
                dOauth = QStringLiteral("not-ready");
            }

            bool okUserinfo = false;
            QString dUserinfo;
            if (auto* v = loadAndReady(essTab, ipBase + QStringLiteral("/userinfo-wrapper-source"))) {
                clickViewport(v);
                bool const stayed = waitUntil([&]() {
                    return v->committedUrl().startsWith(ipBase + QStringLiteral("/url-redirect-warn")) && !v->isLoading();
                }, 6000);
                pumpMs(250);
                okUserinfo = stayed && !peekActive();
                dUserinfo = QStringLiteral("stayed=%1 peek=%2 url=%3")
                    .arg(stayed).arg(peekActive()).arg(v->url());
                dismissPeek();
            } else {
                dUserinfo = QStringLiteral("not-ready");
            }

            check(okOauth && okUserinfo,
                QStringLiteral("35.oauth2-and-userinfo-wrappers-refused"),
                QStringLiteral("oauth2(%1) userinfo(%2)").arg(dOauth, dUserinfo));
        }

        // 36. RAV-113 Gmail Essential bug: window.open(url, "_blank") (without noopener),
        // wrapped window.open, and target="_blank" rel="opener" from Essential & Pinned tabs
        // open in Mini Ravel with zero tab flash, single destination load, and proper login isolation.
        {
            config->setPeekEnabled(true);
            config->setPeekPinnedLinks(QStringLiteral("peek"));
            config->setPeekTabLinks(QStringLiteral("normal"));
            config->flushPendingWrites();
            tabMgr->switchWorkspace(QStringLiteral("default"));
            pumpMs(100);

            auto runZeroFlashOnceCheck = [&](int targetTab, QString const& route, QString const& expectedCase, QString& detailOut) -> bool {
                dismissPeek();
                server.resetHitCounters();
                auto* v = loadAndReady(targetTab, ipBase + route);
                if (!v) {
                    detailOut = QStringLiteral("not-ready");
                    return false;
                }
                int const rowsBefore = tabMgr->rowCount();
                int rowsInserted = 0;
                int activeChanged = 0;
                auto const rowConn = QObject::connect(tabMgr, &QAbstractItemModel::rowsInserted, tabMgr, [&](QModelIndex const&, int, int) {
                    ++rowsInserted;
                });
                auto const activeConn = QObject::connect(tabMgr, &TabManager::activeTabChanged, tabMgr, [&]() {
                    ++activeChanged;
                });
                clickViewport(v);
                bool const opened = waitUntil([&]() {
                    auto* pv = peekWebView();
                    return peekActive() && pv
                        && pv->url().startsWith(localBase + QStringLiteral("/once-dest?case=") + expectedCase)
                        && pv->title().startsWith(QStringLiteral("ONCE:"))
                        && !pv->isLoading();
                }, 6000);
                pumpMs(250);
                QObject::disconnect(rowConn);
                QObject::disconnect(activeConn);
                int const hits = server.onceDestHits();
                bool const ok = opened && hits == 1 && rowsInserted == 0 && activeChanged == 0 && tabMgr->rowCount() == rowsBefore;
                detailOut = QStringLiteral("opened=%1 hits=%2 rowsIns=%3 actChg=%4 rows=%5/%6")
                    .arg(opened).arg(hits).arg(rowsInserted).arg(activeChanged).arg(tabMgr->rowCount()).arg(rowsBefore);
                dismissPeek();
                return ok;
            };

            QString dEssOpen, dEssWrap, dEssRelOpener, dPinOpen, dEssCookie, dSbPinCookie;
            bool const okEssOpen = runZeroFlashOnceCheck(essTab, QStringLiteral("/gmail-window-open-click"), QStringLiteral("winopen"), dEssOpen);
            bool const okEssWrap = runZeroFlashOnceCheck(essTab, QStringLiteral("/gmail-window-open-wrapped"), QStringLiteral("winopenwrap"), dEssWrap);
            bool const okEssRelOpener = runZeroFlashOnceCheck(essTab, QStringLiteral("/cross-blank-opener"), QStringLiteral("relopener"), dEssRelOpener);
            bool const okPinOpen = runZeroFlashOnceCheck(pinTab, QStringLiteral("/gmail-window-open-click"), QStringLiteral("winopen"), dPinOpen);

            // Verify Essential window.open keeps shared logins and Sandboxed Pinned stays signed out.
            bool okEssCookie = false;
            if (auto* ev = loadAndReady(essTab, ipBase + QStringLiteral("/gmail-window-open-cookie"))) {
                clickViewport(ev);
                bool const opened = waitUntil([&]() {
                    auto* pv = peekWebView();
                    return peekActive() && pv && pv->url().startsWith(localBase + QStringLiteral("/read-cookie"))
                        && pv->title().startsWith(QStringLiteral("READ:"));
                }, 6000);
                auto* pv = peekWebView();
                bool const isPriv = pv && pv->isPageViewPrivate();
                QString const title = pv ? pv->title() : QString();
                okEssCookie = opened && !isPriv && title.contains(QStringLiteral("rav113=normal_secret"));
                dEssCookie = QStringLiteral("opened=%1 priv=%2 title=%3").arg(opened).arg(isPriv).arg(title);
                dismissPeek();
            } else {
                dEssCookie = QStringLiteral("not-ready");
            }

            bool okSbPinCookie = false;
            tabMgr->switchWorkspace(sbWs);
            pumpMs(100);
            int const sbPin36 = tabMgr->createTabInWorkspace(sbWs, ipBase + QStringLiteral("/gmail-window-open-cookie"), true);
            tabMgr->setTabPinned(sbPin36, true);
            pumpMs(100);
            if (auto* sv = loadAndReady(sbPin36, ipBase + QStringLiteral("/gmail-window-open-cookie"))) {
                clickViewport(sv);
                bool const opened = waitUntil([&]() {
                    auto* pv = peekWebView();
                    return peekActive() && pv && pv->url().startsWith(localBase + QStringLiteral("/read-cookie"))
                        && pv->title().startsWith(QStringLiteral("READ:"));
                }, 6000);
                auto* pv = peekWebView();
                bool const isPriv = pv && pv->isPageViewPrivate();
                QString const title = pv ? pv->title() : QString();
                okSbPinCookie = opened && isPriv && !title.contains(QStringLiteral("rav113=normal_secret"));
                dSbPinCookie = QStringLiteral("opened=%1 priv=%2 title=%3").arg(opened).arg(isPriv).arg(title);
                dismissPeek();
            } else {
                dSbPinCookie = QStringLiteral("not-ready");
            }
            tabMgr->closeTab(sbPin36);
            tabMgr->switchWorkspace(QStringLiteral("default"));
            pumpMs(100);

            check(okEssOpen && okEssWrap && okEssRelOpener && okPinOpen && okEssCookie && okSbPinCookie,
                QStringLiteral("36.window-open-and-rel-opener-mini-ravel-zero-flash"),
                QStringLiteral("essOpen(%1) essWrap(%2) relOpener(%3) pinOpen(%4) essCookie(%5) sbPinCookie(%6)")
                    .arg(dEssOpen, dEssWrap, dEssRelOpener, dPinOpen, dEssCookie, dSbPinCookie));
        }

        // 37. RAV-113: window.open about:blank then location set (sync direct, delayed wrapped,
        // and delayed same-site) decides on the first real navigation without double-load or tab flash.
        {
            config->setPeekEnabled(true);
            config->setPeekPinnedLinks(QStringLiteral("peek"));
            config->setPeekTabLinks(QStringLiteral("normal"));
            config->flushPendingWrites();
            tabMgr->switchWorkspace(QStringLiteral("default"));
            pumpMs(100);

            auto runBlankNavPeek = [&](QString const& route, QString const& expectedCase, QString& detailOut) -> bool {
                dismissPeek();
                server.resetHitCounters();
                auto* ev = loadAndReady(essTab, ipBase + route);
                if (!ev) {
                    detailOut = QStringLiteral("not-ready");
                    return false;
                }
                int const rowsBefore = tabMgr->rowCount();
                int rowsInserted = 0;
                int activeChanged = 0;
                auto const rowConn = QObject::connect(tabMgr, &QAbstractItemModel::rowsInserted, tabMgr, [&](QModelIndex const&, int, int) {
                    ++rowsInserted;
                });
                auto const activeConn = QObject::connect(tabMgr, &TabManager::activeTabChanged, tabMgr, [&]() {
                    ++activeChanged;
                });
                clickViewport(ev);
                bool const opened = waitUntil([&]() {
                    auto* pv = peekWebView();
                    return peekActive() && pv
                        && pv->url().startsWith(localBase + QStringLiteral("/once-dest?case=") + expectedCase)
                        && pv->title().startsWith(QStringLiteral("ONCE:"))
                        && !pv->isLoading();
                }, 6000);
                pumpMs(250);
                QObject::disconnect(rowConn);
                QObject::disconnect(activeConn);
                int const hits = server.onceDestHits();
                bool const ok = opened && hits == 1 && rowsInserted == 0 && activeChanged == 0 && tabMgr->rowCount() == rowsBefore;
                detailOut = QStringLiteral("opened=%1 hits=%2 rowsIns=%3 actChg=%4 rows=%5/%6")
                    .arg(opened).arg(hits).arg(rowsInserted).arg(activeChanged).arg(tabMgr->rowCount()).arg(rowsBefore);
                dismissPeek();
                return ok;
            };

            QString dSync, dDelayedWrap, dSameSite;
            bool const okSync = runBlankNavPeek(QStringLiteral("/blank-then-nav-sync"), QStringLiteral("blanksync"), dSync);
            bool const okDelayedWrap = runBlankNavPeek(QStringLiteral("/blank-then-nav-delayed-wrapped"), QStringLiteral("blankwrap"), dDelayedWrap);

            bool okSameSite = false;
            if (auto* ev = loadAndReady(essTab, ipBase + QStringLiteral("/blank-then-nav-same-site"))) {
                // With peek.new_tab_links = true (default), same-site blank-then-nav opens Mini Ravel.
                int const rowsBefore = tabMgr->rowCount();
                clickViewport(ev);
                bool const samePeek = waitUntil([&]() {
                    auto* pv = peekWebView();
                    return peekActive() && pv && pv->committedUrl().startsWith(ipBase + QStringLiteral("/same-dest")) && !pv->isLoading();
                }, 6000);
                pumpMs(200);
                bool const noFlash = tabMgr->rowCount() == rowsBefore;
                dismissPeek();

                // With peek.new_tab_links = false, same-site blank-then-nav opens a normal tab.
                config->setPeekNewTabLinks(false);
                config->flushPendingWrites();
                QSet<int> const idsBefore = currentTabIds();
                clickViewport(ev);
                int newId = -1;
                bool const promoted = waitUntil([&]() {
                    newId = findNewTabId(idsBefore);
                    auto* nv = newId >= 0 ? tabMgr->webViewForTab(newId) : nullptr;
                    return nv && nv->committedUrl().startsWith(ipBase + QStringLiteral("/same-dest")) && !nv->isLoading();
                }, 6000);
                pumpMs(200);
                okSameSite = samePeek && noFlash && promoted && !peekActive() && newId >= 0;
                dSameSite = QStringLiteral("samePeek=%1 noFlash=%2 promoted=%3 peek=%4 newId=%5")
                    .arg(samePeek).arg(noFlash).arg(promoted).arg(peekActive()).arg(newId);
                if (newId >= 0)
                    tabMgr->closeTab(newId);
                config->setPeekNewTabLinks(true);
                config->flushPendingWrites();
            } else {
                dSameSite = QStringLiteral("not-ready");
            }

            check(okSync && okDelayedWrap && okSameSite,
                QStringLiteral("37.about-blank-then-navigate-routes-once-no-flash"),
                QStringLiteral("sync(%1) delayedWrap(%2) sameSite(%3)").arg(dSync, dDelayedWrap, dSameSite));
        }

        // 38. RAV-113: OAuth-style pop-ups (both popup-featured and unnamed _blank to /oauth/authorize)
        // stay normal tabs and keep window.opener.postMessage working so sign-in completes.
        {
            config->setPeekEnabled(true);
            config->setPeekPinnedLinks(QStringLiteral("peek"));
            config->flushPendingWrites();
            tabMgr->switchWorkspace(QStringLiteral("default"));
            pumpMs(100);

            auto runOauthOpenerCheck = [&](QString const& route, QString& detailOut) -> bool {
                dismissPeek();
                auto* ev = loadAndReady(essTab, ipBase + route);
                if (!ev) {
                    detailOut = QStringLiteral("not-ready");
                    return false;
                }
                QSet<int> const idsBefore = currentTabIds();
                clickViewport(ev);
                int popId = -1;
                bool const completed = waitUntil([&]() {
                    popId = findNewTabId(idsBefore);
                    return ev->title() == QStringLiteral("OAUTH:DONE");
                }, 6000);
                pumpMs(200);
                auto* pv = popId >= 0 ? tabMgr->webViewForTab(popId) : nullptr;
                QString const popTitle = pv ? pv->title() : QString();
                bool const ok = completed && !peekActive() && popId >= 0 && popTitle == QStringLiteral("OPENER:OK");
                detailOut = QStringLiteral("completed=%1 peek=%2 popId=%3 srcTitle=%4 popTitle=%5")
                    .arg(completed).arg(peekActive()).arg(popId).arg(ev->title(), popTitle);
                if (popId >= 0)
                    tabMgr->closeTab(popId);
                dismissPeek();
                return ok;
            };

            QString dFeatures, dBlankAuth;
            bool const okFeatures = runOauthOpenerCheck(QStringLiteral("/oauth-popup-features-src"), dFeatures);
            bool const okBlankAuth = runOauthOpenerCheck(QStringLiteral("/oauth-popup-blank-src"), dBlankAuth);
            check(okFeatures && okBlankAuth,
                QStringLiteral("38.oauth-popups-keep-window-opener"),
                QStringLiteral("features(%1) blankAuth(%2)").arg(dFeatures, dBlankAuth));
        }

        // 39. RAV-113: Pop-up without a user gesture stays a normal tab (never Mini Ravel).
        {
            config->setPeekEnabled(true);
            config->setPeekPinnedLinks(QStringLiteral("peek"));
            config->flushPendingWrites();
            tabMgr->switchWorkspace(QStringLiteral("default"));
            pumpMs(100);
            dismissPeek();

            bool const prevBlockPopups = RavelWebApplication::the().blocks_pop_ups();
            RavelWebApplication::the().set_blocks_pop_ups(false);
            QSet<int> const idsBefore = currentTabIds();
            int popId = -1;
            bool openedTab = false;
            if (auto* ev = loadAndReady(essTab, ipBase + QStringLiteral("/no-gesture-popup"))) {
                openedTab = waitUntil([&]() {
                    popId = findNewTabId(idsBefore);
                    auto* nv = popId >= 0 ? tabMgr->webViewForTab(popId) : nullptr;
                    return nv && nv->url().startsWith(localBase + QStringLiteral("/dest"));
                }, 6000);
                pumpMs(200);
            }
            RavelWebApplication::the().set_blocks_pop_ups(prevBlockPopups);
            check(openedTab && !peekActive() && popId >= 0,
                QStringLiteral("39.no-gesture-popup-not-routed-to-mini-ravel"),
                QStringLiteral("openedTab=%1 peek=%2 popId=%3").arg(openedTab).arg(peekActive()).arg(popId));
            if (popId >= 0)
                tabMgr->closeTab(popId);
            dismissPeek();
        }

        // 40. RAV-113: Shift+click, new-tab switch off, per-site override "normal", and ordinary tab
        // defaults (target=_blank & window.open -> Mini Ravel by default; same-tab link -> stays in tab;
        // switch off -> normal tab; middle-click -> normal tab; per-site "normal" -> wins).
        {
            config->setPeekEnabled(true);
            config->setPeekNewTabLinks(true);
            config->setPeekPinnedLinks(QStringLiteral("peek"));
            config->setPeekTabLinks(QStringLiteral("normal"));
            config->flushPendingWrites();
            tabMgr->switchWorkspace(QStringLiteral("default"));
            pumpMs(100);

            // (a) Shift+click on target=_blank opens a normal tab.
            bool okShiftBlank = false;
            QString dShiftBlank;
            if (auto* ev = loadAndReady(essTab, ipBase + QStringLiteral("/cross-blank"))) {
                QSet<int> const idsBefore = currentTabIds();
                clickViewport(ev, Qt::LeftButton, Qt::ShiftModifier);
                int newId = -1;
                bool const opened = waitUntil([&]() {
                    newId = findNewTabId(idsBefore);
                    auto* nv = newId >= 0 ? tabMgr->webViewForTab(newId) : nullptr;
                    return nv && nv->url().startsWith(localBase + QStringLiteral("/dest"));
                }, 6000);
                pumpMs(200);
                okShiftBlank = opened && !peekActive() && newId >= 0;
                dShiftBlank = QStringLiteral("opened=%1 peek=%2 newId=%3").arg(opened).arg(peekActive()).arg(newId);
                if (newId >= 0)
                    tabMgr->closeTab(newId);
            } else {
                dShiftBlank = QStringLiteral("not-ready");
            }

            // (b) Switch off (peekNewTabLinks = false) keeps window.open and target=_blank in a normal tab.
            config->setPeekNewTabLinks(false);
            config->flushPendingWrites();
            bool okWinOpenOff = false;
            QString dWinOpenOff;
            if (auto* ev = loadAndReady(essTab, ipBase + QStringLiteral("/gmail-window-open-click"))) {
                QSet<int> const idsBefore = currentTabIds();
                clickViewport(ev);
                int newId = -1;
                bool const opened = waitUntil([&]() {
                    newId = findNewTabId(idsBefore);
                    auto* nv = newId >= 0 ? tabMgr->webViewForTab(newId) : nullptr;
                    return nv && nv->url().startsWith(localBase + QStringLiteral("/once-dest"));
                }, 6000);
                pumpMs(200);
                okWinOpenOff = opened && !peekActive() && newId >= 0;
                dWinOpenOff = QStringLiteral("opened=%1 peek=%2 newId=%3").arg(opened).arg(peekActive()).arg(newId);
                if (newId >= 0)
                    tabMgr->closeTab(newId);
            } else {
                dWinOpenOff = QStringLiteral("not-ready");
            }

            bool okOrdBlankOff = false;
            QString dOrdBlankOff;
            if (auto* ov = loadAndReady(ordTab, ipBase + QStringLiteral("/cross-blank"))) {
                QSet<int> const idsBefore = currentTabIds();
                clickViewport(ov);
                int newId = -1;
                bool const opened = waitUntil([&]() {
                    newId = findNewTabId(idsBefore);
                    auto* nv = newId >= 0 ? tabMgr->webViewForTab(newId) : nullptr;
                    return nv && nv->url().startsWith(localBase + QStringLiteral("/dest"));
                }, 6000);
                pumpMs(200);
                okOrdBlankOff = opened && !peekActive() && newId >= 0;
                dOrdBlankOff = QStringLiteral("opened=%1 peek=%2 newId=%3").arg(opened).arg(peekActive()).arg(newId);
                if (newId >= 0)
                    tabMgr->closeTab(newId);
            } else {
                dOrdBlankOff = QStringLiteral("not-ready");
            }
            config->setPeekNewTabLinks(true);

            // (c) Per-site override "normal" wins over peekNewTabLinks = true (gives normal tab).
            config->setPeekSiteOverrideForUrl(ipBase + QStringLiteral("/cross-blank"), QStringLiteral("normal"));
            config->flushPendingWrites();
            bool okSiteOverride = false;
            QString dSiteOverride;
            if (auto* ov = loadAndReady(ordTab, ipBase + QStringLiteral("/cross-blank"))) {
                QSet<int> const idsBefore = currentTabIds();
                clickViewport(ov);
                int newId = -1;
                bool const opened = waitUntil([&]() {
                    newId = findNewTabId(idsBefore);
                    auto* nv = newId >= 0 ? tabMgr->webViewForTab(newId) : nullptr;
                    return nv && nv->url().startsWith(localBase + QStringLiteral("/dest"));
                }, 6000);
                pumpMs(200);
                okSiteOverride = opened && !peekActive() && newId >= 0;
                dSiteOverride = QStringLiteral("opened=%1 peek=%2 newId=%3").arg(opened).arg(peekActive()).arg(newId);
                if (newId >= 0)
                    tabMgr->closeTab(newId);
            } else {
                dSiteOverride = QStringLiteral("not-ready");
            }
            config->setPeekSiteOverrideForUrl(ipBase + QStringLiteral("/cross-blank"), QStringLiteral("default"));
            config->flushPendingWrites();

            // (d) Ordinary tab default (peekNewTabLinks = true, peekTabLinks = "normal"):
            // target=_blank (cross-site AND same-site) and window.open open in Mini Ravel,
            // while normal same-tab links still stay in the tab.
            bool okOrdBlankDefault = false;
            QString dOrdBlankDefault;
            if (auto* ov = loadAndReady(ordTab, ipBase + QStringLiteral("/cross-blank"))) {
                int const rowsBefore = tabMgr->rowCount();
                clickViewport(ov);
                bool const opened = waitUntil([&]() {
                    auto* pv = peekWebView();
                    return peekActive() && pv && pv->url().startsWith(localBase + QStringLiteral("/dest"));
                }, 6000);
                pumpMs(200);
                okOrdBlankDefault = opened && tabMgr->rowCount() == rowsBefore;
                dOrdBlankDefault = QStringLiteral("opened=%1 rows=%2/%3 peekUrl=%4")
                    .arg(opened).arg(tabMgr->rowCount()).arg(rowsBefore).arg(peekUrl());
                dismissPeek();
            } else {
                dOrdBlankDefault = QStringLiteral("not-ready");
            }

            bool okOrdWinOpenDefault = false;
            QString dOrdWinOpenDefault;
            if (auto* ov = loadAndReady(ordTab, ipBase + QStringLiteral("/gmail-window-open-click"))) {
                int const rowsBefore = tabMgr->rowCount();
                clickViewport(ov);
                bool const opened = waitUntil([&]() {
                    auto* pv = peekWebView();
                    return peekActive() && pv && pv->url().startsWith(localBase + QStringLiteral("/once-dest"));
                }, 6000);
                pumpMs(200);
                okOrdWinOpenDefault = opened && tabMgr->rowCount() == rowsBefore;
                dOrdWinOpenDefault = QStringLiteral("opened=%1 rows=%2/%3 peekUrl=%4")
                    .arg(opened).arg(tabMgr->rowCount()).arg(rowsBefore).arg(peekUrl());
                dismissPeek();
            } else {
                dOrdWinOpenDefault = QStringLiteral("not-ready");
            }

            bool okOrdSameTabStays = false;
            QString dOrdSameTabStays;
            if (auto* ov = loadAndReady(ordTab, ipBase + QStringLiteral("/cross"))) {
                clickViewport(ov);
                bool const stayed = waitUntil([&]() { return ov->url().startsWith(localBase + QStringLiteral("/dest")); }, 5000);
                pumpMs(150);
                okOrdSameTabStays = stayed && !peekActive();
                dOrdSameTabStays = QStringLiteral("stayed=%1 peek=%2 url=%3").arg(stayed).arg(peekActive()).arg(ov->url());
            } else {
                dOrdSameTabStays = QStringLiteral("not-ready");
            }

            check(okShiftBlank && okWinOpenOff && okOrdBlankOff && okSiteOverride
                    && okOrdBlankDefault && okOrdWinOpenDefault && okOrdSameTabStays,
                QStringLiteral("40.shift-click-switch-off-site-override-and-ordinary-tab-defaults"),
                QStringLiteral("shift(%1) winOff(%2) ordOff(%3) site(%4) ordBlank(%5) ordWinOpen(%6) ordSameTab(%7)")
                    .arg(dShiftBlank, dWinOpenOff, dOrdBlankOff, dSiteOverride, dOrdBlankDefault, dOrdWinOpenDefault, dOrdSameTabStays));
        }

        // 41. RAV-189: a click that opens in Mini Ravel sends the referrer the page would have sent in a
        // tab, and none when the page asked for none or the address was unwrapped from a redirect link.
        // Image hosts such as Reddit's show a different page without it.
        {
            config->setPeekEnabled(true);
            config->setPeekNewTabLinks(true);
            config->setPeekPinnedLinks(QStringLiteral("peek"));
            config->flushPendingWrites();
            tabMgr->switchWorkspace(QStringLiteral("default"));
            pumpMs(100);
            dismissPeek();

            QString const sent = QStringLiteral("REFERRER:") + ipBase + QLatin1Char('/');
            QString const none = QStringLiteral("REFERRER:none");
            auto peekShows = [&](QString const& route, QString const& title) {
                return waitUntil([&]() {
                    auto* pv = latestView();
                    return peekActive() && pv && !pv->isLoading()
                        && pv->url() == localBase + QStringLiteral("/referrer-dest?from=") + route
                        && pv->title() == title;
                }, 5000);
            };
            QStringList details;
            bool allOk = true;
            auto runCase = [&](QString const& name, int tabId, QString const& route, QString const& title, bool keepPeek = false) {
                if (!keepPeek)
                    dismissPeek();
                int const rowsBefore = tabMgr->rowCount();
                auto* view = loadAndReady(tabId, ipBase + QLatin1Char('/') + route);
                clickViewport(view);
                bool const shown = view && peekShows(route, title);
                bool const ok = shown && tabMgr->rowCount() == rowsBefore + (keepPeek ? 1 : 0);
                allOk = allOk && ok;
                auto* pv = peekWebView();
                details.append(QStringLiteral("%1(ok=%2 title=%3 rows=%4/%5)")
                        .arg(name).arg(ok).arg(pv ? pv->title() : QString()).arg(tabMgr->rowCount()).arg(rowsBefore));
            };

            int const plainTab = tabMgr->createTab(ipBase + QStringLiteral("/referrer-blank"), true);
            runCase(QStringLiteral("blank"), plainTab, QStringLiteral("referrer-blank"), sent);
            // The first window stays open. The second carries the clicked link’s referrer too.
            runCase(QStringLiteral("windowOpenAlongside"), plainTab, QStringLiteral("referrer-window-open"), sent, true);
            runCase(QStringLiteral("noreferrer"), plainTab, QStringLiteral("referrer-blank-noreferrer"), none);
            runCase(QStringLiteral("wrapped"), plainTab, QStringLiteral("referrer-blank-wrapped"), none);
            runCase(QStringLiteral("essentialSameTab"), essTab, QStringLiteral("referrer-same-tab"), sent);

            tabMgr->switchWorkspace(sbWs);
            int const privateTab = tabMgr->createTabInWorkspace(sbWs, ipBase + QStringLiteral("/referrer-blank"), true);
            runCase(QStringLiteral("sandboxed"), privateTab, QStringLiteral("referrer-blank"), sent);
            auto* privatePeek = peekWebView();
            bool const stayedPrivate = privatePeek && privatePeek->isPageViewPrivate();
            allOk = allOk && stayedPrivate;
            details.append(QStringLiteral("private=%1").arg(stayedPrivate));

            // Opening the same address by hand afterwards carries nothing over from the click.
            dismissPeek();
            tabMgr->switchWorkspace(QStringLiteral("default"));
            tabMgr->requestOpenInPeekForSpace(
                localBase + QStringLiteral("/referrer-dest?from=typed"), false, QStringLiteral("default"), false);
            bool const typedOk = peekShows(QStringLiteral("typed"), none);
            allOk = allOk && typedOk;
            details.append(QStringLiteral("typed=%1").arg(typedOk));

            dismissPeek();
            tabMgr->closeTab(plainTab);
            tabMgr->closeTab(privateTab);
            check(allOk, QStringLiteral("41.mini-ravel-sends-the-clicked-links-referrer"), details.join(QLatin1Char(' ')));
        }

        // 42-45. RAV-189: how long Ravel keeps the page a Mini Ravel link came from. The links are on
        // http://127.0.0.2, so the tab they are clicked in is alone in its page process.
        {
            QString const aloneBase = QStringLiteral("http://127.0.0.2:%1").arg(server.port());
            QString const sent = QStringLiteral("REFERRER:") + aloneBase + QLatin1Char('/');
            QString const none = QStringLiteral("REFERRER:none");
            auto destUrl = [&](QString const& name) { return localBase + QStringLiteral("/referrer-dest?from=") + name; };
            auto linkPage = [&](QString const& target) {
                return aloneBase + QStringLiteral("/link-to?q=") + QString::fromLatin1(QUrl::toPercentEncoding(target));
            };
            auto peekShows = [&](QString const& name, QString const& title, int timeoutMs = 8000) {
                return waitUntil([&]() {
                    auto* pv = latestView();
                    return peekActive() && pv && !pv->isLoading() && pv->committedUrl() == destUrl(name) && pv->title() == title;
                }, timeoutMs);
            };
            auto live = []() { return RavelWebViewItem::liveLinkNavigationsForTesting(); };
            auto nothingHeld = [&]() { return waitUntil([&]() { return live() == 0; }, 6000); };
            // Mini Ravel's open page can't answer "may I leave?" while it is busy, so the next link stays between
            // the click and its first request for that long, on any machine.
            auto keepMiniRavelBusy = [&]() {
                if (auto* pv = peekWebView())
                    pv->evaluateJavaScript(QStringLiteral("(()=>{const t=performance.now();while(performance.now()-t<600);return 'ok'})()"), [](QString const&) {}, 5000);
            };
            auto openPlainMiniRavel = [&](QString const& name) {
                dismissPeek();
                tabMgr->requestOpenInPeekForSpace(destUrl(name), false, QStringLiteral("default"), false);
                return peekShows(name, none);
            };
            auto linkIsLoading = [&](QString const& url) {
                return waitUntil([&]() {
                    auto* pv = latestView();
                    return peekActive() && pv && pv->url() == url && pv->isLoading();
                }, 5000);
            };

            tabMgr->switchWorkspace(QStringLiteral("default"));
            dismissPeek();

            // 42. Mini Ravel open on its start page: a link loads once, with its referrer.
            {
                int const tab = tabMgr->createTab(linkPage(destUrl(QStringLiteral("start-page"))), true);
                auto* view = loadAndReady(tab, linkPage(destUrl(QStringLiteral("start-page"))));
                QMetaObject::invokeMethod(rootObj, "openPeekWindow", Q_ARG(QVariant, QString()), Q_ARG(QVariant, true));
                bool const onStartPage = waitUntil([&]() { return peekActive() && !peekWebView(); }, 3000);
                clickViewport(view);
                bool const shown = peekShows(QStringLiteral("start-page"), sent);
                pumpMs(500);
                int const hits = server.referrerDestHits(QStringLiteral("start-page"));
                auto* pv = peekWebView();
                check(onStartPage && shown && hits == 1, QStringLiteral("42.link-from-mini-ravel-start-page-loads-once"),
                    QStringLiteral("startPage=%1 shown=%2 hits=%3 title=%4").arg(onStartPage).arg(shown).arg(hits).arg(pv ? pv->title() : QString()));
                dismissPeek();
                tabMgr->closeTab(tab);
            }

            // 43. A link Mini Ravel never loaded isn't used by a later load of the same address.
            {
                bool const opened = openPlainMiniRavel(QStringLiteral("unused-first"));
                int const tab = tabMgr->createTab(linkPage(destUrl(QStringLiteral("unused"))), true);
                auto* view = loadAndReady(tab, linkPage(destUrl(QStringLiteral("unused"))));
                bool waiting = false;
                {
                    QSignalBlocker const miniRavelNotTold(tabMgr);
                    clickViewport(view);
                    waiting = waitUntil([&]() { return live() > 0; }, 5000);
                    pumpMs(300);
                    waiting = waiting && live() > 0;
                }
                QMetaObject::invokeMethod(peekWin, "navigateTo", Q_ARG(QVariant, destUrl(QStringLiteral("unused-other"))));
                bool const other = peekShows(QStringLiteral("unused-other"), none);
                int const liveAfterOther = live();
                QMetaObject::invokeMethod(peekWin, "navigateTo", Q_ARG(QVariant, destUrl(QStringLiteral("unused"))));
                bool const plain = peekShows(QStringLiteral("unused"), none, 4000);
                auto* pv = peekWebView();
                check(opened && waiting && other && liveAfterOther == 0 && plain, QStringLiteral("43.unused-mini-ravel-link-is-dropped-by-any-load"),
                    QStringLiteral("opened=%1 waiting=%2 other=%3 liveAfterOther=%4 plain=%5 title=%6").arg(opened).arg(waiting).arg(other).arg(liveAfterOther).arg(plain).arg(pv ? pv->title() : QString()));
                dismissPeek();
                tabMgr->closeTab(tab);
            }

            // 44. The held page is let go when the link's load fails, is stopped or replaced, or Mini Ravel closes.
            {
                QStringList details;
                bool allOk = nothingHeld();
                auto runCase = [&](QString const& name, QString const& target, std::function<bool()> const& act) {
                    bool const opened = openPlainMiniRavel(name + QStringLiteral("-first"));
                    int const tab = tabMgr->createTab(linkPage(target), true);
                    auto* view = loadAndReady(tab, linkPage(target));
                    keepMiniRavelBusy();
                    clickViewport(view);
                    bool const loading = linkIsLoading(target);
                    bool const held = live() > 0;
                    bool const acted = act();
                    bool const released = nothingHeld();
                    allOk = allOk && opened && loading && held && acted && released;
                    details.append(QStringLiteral("%1(opened=%2 loading=%3 held=%4 acted=%5 released=%6)").arg(name).arg(opened).arg(loading).arg(held).arg(acted).arg(released));
                    tabMgr->closeTab(tab);
                };
                runCase(QStringLiteral("fails"), QStringLiteral("http://localhost:1/nobody-listens"), [&]() {
                    return waitUntil([&]() { return latestView() && !latestView()->isLoading(); }, 5000);
                });
                runCase(QStringLiteral("stopped"), destUrl(QStringLiteral("stopped")), [&]() {
                    if (auto* page = latestView())
                        page->stopLoading();
                    return true;
                });
                runCase(QStringLiteral("replaced"), destUrl(QStringLiteral("replaced")), [&]() {
                    QMetaObject::invokeMethod(linkWindow(), "navigateTo", Q_ARG(QVariant, destUrl(QStringLiteral("replacement"))));
                    return peekShows(QStringLiteral("replacement"), none);
                });
                runCase(QStringLiteral("closed"), destUrl(QStringLiteral("closed")), [&]() {
                    dismissPeek();
                    return !peekActive();
                });
                dismissPeek();
                check(allOk, QStringLiteral("44.mini-ravel-lets-go-of-the-links-page"), details.join(QLatin1Char(' ')));
            }

            // 45. The tab the link is in closes, unloads, or loses its page process while Mini Ravel is still
            // loading. This used to abort the whole browser, so a failure here is a crash.
            {
                QStringList details;
                bool allOk = true;
                auto otherPids = [&](int exceptTab) {
                    QSet<qint64> pids;
                    for (int row = 0; row < tabMgr->rowCount(); ++row) {
                        auto const* tab = tabMgr->tabAt(row);
                        if (tab && tab->id != exceptTab && tab->webView) {
                            for (qint64 const pid : tab->webView->collectHostingPids())
                                pids.insert(pid);
                        }
                    }
                    if (auto* pv = peekWebView()) {
                        for (qint64 const pid : pv->collectHostingPids())
                            pids.insert(pid);
                    }
                    return pids;
                };
                int rounds = 0;
                for (int repeat = 0; repeat < 3; ++repeat) {
                    for (QString const& how : { QStringLiteral("close"), QStringLiteral("unload"), QStringLiteral("kill") }) {
                        for (bool const reuse : { false, true }) {
                            QString const name = QStringLiteral("gone-%1-%2-%3").arg(how, reuse ? QStringLiteral("open") : QStringLiteral("new")).arg(repeat);
                            bool const opened = !reuse || openPlainMiniRavel(name + QStringLiteral("-first"));
                            if (!reuse)
                                dismissPeek();
                            int const tab = tabMgr->createTab(linkPage(destUrl(name)), true);
                            auto* view = loadAndReady(tab, linkPage(destUrl(name)));
                            auto const pids = view ? view->collectHostingPids() : QList<qint64>();
                            auto const others = otherPids(tab);
                            bool const alone = !pids.isEmpty()
                                && std::none_of(pids.begin(), pids.end(), [&](qint64 pid) { return pid <= 1 || others.contains(pid); });
                            if (reuse)
                                keepMiniRavelBusy();
                            clickViewport(view);
                            bool const loading = linkIsLoading(destUrl(name));
                            int const hitsBefore = server.referrerDestHits(name);
                            if (how == QStringLiteral("close"))
                                tabMgr->closeTab(tab);
                            else if (how == QStringLiteral("unload") && view)
                                view->unloadPageView();
                            else if (alone)
                                std::for_each(pids.begin(), pids.end(), [](qint64 pid) { ::kill(static_cast<pid_t>(pid), SIGKILL); });
                            bool const shown = peekShows(name, sent);
                            // Let go once the link's page is showing, with Mini Ravel still open.
                            bool const released = nothingHeld();
                            int const hits = server.referrerDestHits(name);
                            if (how != QStringLiteral("close"))
                                tabMgr->closeTab(tab);
                            ++rounds;
                            bool const ok = opened && alone && loading && hitsBefore == 0 && shown && released && hits == 1;
                            allOk = allOk && ok;
                            if (!ok) {
                                auto* pv = peekWebView();
                                details.append(QStringLiteral("%1(opened=%2 alone=%3 loading=%4 hits=%5->%6 shown=%7 released=%8 title=%9)")
                                        .arg(name).arg(opened).arg(alone).arg(loading).arg(hitsBefore).arg(hits).arg(shown).arg(released).arg(pv ? pv->title() : QString()));
                            }
                        }
                    }
                }
                dismissPeek();
                bool const noneLeft = waitUntil([]() { return RavelWebViewItem::endedPageProcessesForTesting() == 0; }, 8000);
                details.append(QStringLiteral("rounds=%1 live=%2 endedStillKept=%3").arg(rounds).arg(live()).arg(RavelWebViewItem::endedPageProcessesForTesting()));
                check(allOk && noneLeft, QStringLiteral("45.link-survives-its-tab-going-away"), details.join(QLatin1Char(' ')));
            }
        }

        server.stop();
        if (failures > 0) {
            std::cerr << "ravel-shell: verify-link-routing FAILED (" << failures << " failure(s))\n";
            finish(1);
            return;
        }
        std::cout << "ravel-shell: verify-link-routing PASSED\n";
        finish(0);
    });
    return true;
}

} // namespace Ravel

#include "VerifyLinkRouting.moc"

#include "engine/LoginFrameVerify.h"

#include "config/RavelConfig.h"
#include "credentials/CredentialBackends.h"
#include "credentials/CredentialManager.h"
#include "engine/RavelWebViewItem.h"
#include "model/TabManager.h"

#include <LibRequests/CertificateError.h>
#include <LibWebView/Application.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/RequestServerManager.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QMouseEvent>
#include <QMutex>
#include <QMutexLocker>
#include <QQuickItem>
#include <QQuickWindow>
#include <QThread>
#include <QUrl>
#include <QUrlQuery>
#include <QVariant>

#include <atomic>
#include <initializer_list>
#include <memory>
#include <set>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <sys/socket.h>
#include <unistd.h>

namespace Ravel {

namespace {

QString const kUser = QStringLiteral("erin+bank@example.com");
QString const kPassword = QStringLiteral("Fr4me\"'\\$;bank");
QString const kOtherPassword = QStringLiteral("0ther;site#77");

constexpr char kWww[] = "www.bank.localhost";
constexpr char kSecure[] = "secure.bank.localhost";
constexpr char kOwn[] = "own.bank.localhost"; // each frame in a process of its own
constexpr char kOther[] = "www.other.localhost";

// What a login box wrote down when something was typed or filled in.
struct Typed {
    QString origin;
    QString user;
    QString password;
    QString seenByPage; // names in the page's own world that Ravel left behind
};

// A web server on this PC with a certificate made at the start, and one without. Every login box reports to it.
class LoginSites {
public:
    ~LoginSites() { stop(); }

    bool start()
    {
        if (!makeCertificate())
            return false;
        return listenOn(m_https) && listenOn(m_http);
    }

    void stop()
    {
        if (m_stop.exchange(true))
            return;
        for (Listener* l : { &m_https, &m_http }) {
            if (l->fd >= 0)
                ::shutdown(l->fd, SHUT_RDWR);
            if (l->thread.joinable())
                l->thread.join();
            if (l->fd >= 0)
                ::close(l->fd);
            l->fd = -1;
        }
        {
            QMutexLocker lock(&m_mutex);
            for (int fd : m_open)
                ::shutdown(fd, SHUT_RDWR);
        }
        for (std::thread& t : m_answering)
            t.join();
        SSL_CTX_free(m_ctx);
        X509_free(m_cert);
        EVP_PKEY_free(m_key);
    }

    QByteArray fingerprint() const { return m_fingerprint; }
    uint16_t httpsPort() const { return m_https.port; }
    QString https(char const* host, QString const& path) const
    {
        return QStringLiteral("https://%1:%2%3").arg(QString::fromLatin1(host)).arg(m_https.port).arg(path);
    }
    QString http(char const* host, QString const& path) const
    {
        return QStringLiteral("http://%1:%2%3").arg(QString::fromLatin1(host)).arg(m_http.port).arg(path);
    }

    int readyCount(QString const& id) const
    {
        QMutexLocker lock(&m_mutex);
        return m_ready.value(id);
    }
    bool wasTyped(QString const& id) const
    {
        QMutexLocker lock(&m_mutex);
        return m_typed.contains(id);
    }
    Typed typed(QString const& id) const
    {
        QMutexLocker lock(&m_mutex);
        return m_typed.value(id);
    }
    void forget(QString const& id)
    {
        QMutexLocker lock(&m_mutex);
        m_typed.remove(id);
    }

private:
    struct Listener {
        bool tls;
        int fd { -1 };
        uint16_t port { 0 };
        std::thread thread {};
    };

    bool makeCertificate()
    {
        m_key = EVP_EC_gen("P-256");
        m_cert = X509_new();
        m_ctx = SSL_CTX_new(TLS_server_method());
        if (!m_key || !m_cert || !m_ctx)
            return false;
        X509_set_version(m_cert, 2);
        ASN1_INTEGER_set(X509_get_serialNumber(m_cert), 316);
        X509_gmtime_adj(X509_getm_notBefore(m_cert), -3600);
        X509_gmtime_adj(X509_getm_notAfter(m_cert), 24 * 3600);
        X509_set_pubkey(m_cert, m_key);
        // A name of its own, copied into the certificate twice: since OpenSSL 4 the certificate's own name is read-only.
        X509_NAME* name = X509_NAME_new();
        bool const named = name
            && X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<unsigned char const*>("Ravel login test"), -1, -1, 0) == 1
            && X509_set_subject_name(m_cert, name) == 1 && X509_set_issuer_name(m_cert, name) == 1;
        X509_NAME_free(name);
        if (!named)
            return false;
        std::string const names = std::string("DNS:") + kWww + ",DNS:" + kSecure + ",DNS:" + kOwn + ",DNS:" + kOther;
        X509_EXTENSION* extension = X509V3_EXT_conf_nid(nullptr, nullptr, NID_subject_alt_name, names.c_str());
        if (!extension)
            return false;
        X509_add_ext(m_cert, extension, -1);
        X509_EXTENSION_free(extension);
        if (X509_sign(m_cert, m_key, EVP_sha256()) == 0)
            return false;
        unsigned char digest[EVP_MAX_MD_SIZE];
        unsigned int length = 0;
        if (X509_digest(m_cert, EVP_sha256(), digest, &length) != 1)
            return false;
        m_fingerprint = QByteArray(reinterpret_cast<char const*>(digest), static_cast<qsizetype>(length)).toHex();
        return SSL_CTX_use_certificate(m_ctx, m_cert) == 1 && SSL_CTX_use_PrivateKey(m_ctx, m_key) == 1;
    }

    bool listenOn(Listener& listener)
    {
        listener.fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_in addr {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t len = sizeof(addr);
        if (listener.fd < 0 || ::bind(listener.fd, reinterpret_cast<sockaddr*>(&addr), len) != 0
            || ::listen(listener.fd, 64) != 0
            || ::getsockname(listener.fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0)
            return false;
        listener.port = ntohs(addr.sin_port);
        listener.thread = std::thread([this, &listener] {
            while (!m_stop) {
                int const fd = ::accept4(listener.fd, nullptr, nullptr, SOCK_CLOEXEC);
                if (fd < 0)
                    continue;
                timeval const wait { 20, 0 };
                ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
                QMutexLocker lock(&m_mutex);
                m_open.insert(fd);
                // Only this thread adds, and stop() joins it first... both listeners do, so under the lock.
                m_answering.emplace_back([this, fd, tls = listener.tls] { answer(fd, tls); });
            }
        });
        return true;
    }

    void answer(int fd, bool tls)
    {
        SSL* ssl = nullptr;
        bool ok = true;
        if (tls) {
            ssl = SSL_new(m_ctx);
            SSL_set_fd(ssl, fd);
            ok = SSL_accept(ssl) == 1;
        }
        auto read = [&](char* to, int size) { return tls ? SSL_read(ssl, to, size) : static_cast<int>(::recv(fd, to, static_cast<size_t>(size), 0)); };
        QByteArray request;
        qsizetype bodyAt = -1;
        qsizetype bodySize = 0;
        while (ok && (bodyAt < 0 || request.size() < bodyAt + bodySize) && request.size() < 65536) {
            char buffer[4096];
            int const n = read(buffer, sizeof(buffer));
            if (n <= 0) {
                ok = false;
                break;
            }
            request.append(buffer, n);
            if (bodyAt < 0) {
                qsizetype const end = request.indexOf("\r\n\r\n");
                if (end < 0)
                    continue;
                bodyAt = end + 4;
                QByteArray const head = request.left(end).toLower();
                if (qsizetype const at = head.indexOf("\r\ncontent-length:"); at >= 0) {
                    qsizetype const from = at + 17;
                    bodySize = head.mid(from, head.indexOf("\r\n", from) < 0 ? -1 : head.indexOf("\r\n", from) - from).trimmed().toInt();
                }
            }
        }
        if (ok) {
            QList<QByteArray> const words = request.left(request.indexOf("\r\n")).split(' ');
            QByteArray const reply = respond(words.value(1), request.mid(bodyAt, bodySize));
            if (tls)
                SSL_write(ssl, reply.constData(), static_cast<int>(reply.size()));
            else
                (void)!::send(fd, reply.constData(), static_cast<size_t>(reply.size()), MSG_NOSIGNAL);
        }
        if (ssl) {
            SSL_shutdown(ssl);
            SSL_free(ssl);
        }
        QMutexLocker lock(&m_mutex);
        m_open.erase(fd);
        ::close(fd);
    }

    QByteArray respond(QByteArray const& target, QByteArray const& body)
    {
        QUrl const url(QString::fromUtf8(target));
        QUrlQuery const query(url);
        QString const id = query.queryItemValue(QStringLiteral("id"));
        QByteArray const common = "Connection: close\r\nCache-Control: no-store\r\nAccess-Control-Allow-Origin: *\r\n";
        if (url.path() == QStringLiteral("/ready") || url.path() == QStringLiteral("/typed")) {
            QMutexLocker lock(&m_mutex);
            if (url.path() == QStringLiteral("/ready")) {
                ++m_ready[id];
            } else {
                QJsonObject const said = QJsonDocument::fromJson(body).object();
                m_typed[id] = { said.value(QStringLiteral("origin")).toString(), said.value(QStringLiteral("u")).toString(),
                    said.value(QStringLiteral("p")).toString(), said.value(QStringLiteral("left")).toString() };
            }
            return "HTTP/1.1 204 No Content\r\n" + common + "\r\n";
        }
        if (url.path() == QStringLiteral("/logged-out"))
            return "HTTP/1.1 302 Found\r\nLocation: /page?reason=timeout&case=" + query.queryItemValue(QStringLiteral("to")).toLatin1()
                + "\r\nContent-Length: 0\r\n" + common + "\r\n";
        QByteArray html;
        if (url.path() == QStringLiteral("/box"))
            html = boxPage(id);
        else if (url.path() == QStringLiteral("/page"))
            html = casePage(query.queryItemValue(QStringLiteral("case")));
        else
            return "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n" + common + "\r\n";
        // Asks for a process of its own, where the engine works out the frame's place another way. It gets one only on
        // a host that this tab never showed without asking, so nothing else is on that host.
        return QByteArray("HTTP/1.1 200 OK\r\n") + ((id + query.queryItemValue(QStringLiteral("case"))).contains(QStringLiteral("own-process")) ? "Origin-Agent-Cluster: ?1\r\n" : "")
            + "Content-Type: text/html; charset=utf-8\r\nContent-Length: " + QByteArray::number(html.size()) + "\r\n" + common + "\r\n" + html;
    }

    static QByteArray fields(QByteArray const& extra = {})
    {
        return "<input id=\"u\" name=\"userId\" type=\"text\" aria-label=\"Username\" " + extra
            + "><input id=\"p\" name=\"password\" type=\"password\" aria-label=\"Password\" " + extra + ">";
    }

    // Says that the box is there, and everything that is ever typed into it.
    QByteArray watch(QString const& id) const
    {
        // The Sandboxed Space's own session knows nothing of the certificate, so a plain page reports plainly.
        QByteArray const to = "(location.protocol === 'http:' ? '" + http("127.0.0.1", QStringLiteral("/")).toLatin1() + "' : '"
            + https(kWww, QStringLiteral("/")).toLatin1() + "')";
        QByteArray const name = id.toLatin1();
        return "const say = (what, body) => fetch(" + to + " + what + '?id=" + name + "', { method: 'POST', mode: 'no-cors', body });"
               "const watchBox = (u, p) => {"
               "  const tell = () => say('typed', JSON.stringify({ origin: String(self.origin), u: u.value, p: p.value,"
               "    left: Object.getOwnPropertyNames(window).filter((n) => /ravel/i.test(n)).join(' ') }));"
               "  u.addEventListener('input', tell); p.addEventListener('input', tell);"
               "  requestAnimationFrame(() => setTimeout(() => say('ready', ''), 60));"
               "};";
    }

    QByteArray boxPage(QString const& id, QByteArray const& extra = {}) const
    {
        return "<!DOCTYPE html><meta charset=utf-8><title>Login box</title><style>body{margin:0;background:#fff}"
               "input{position:absolute;left:30px;width:240px;height:32px;box-sizing:border-box}#u{top:40px}#p{top:90px}</style>"
               "<form action=\"/signed-in\">" + fields(extra) + "</form><script>" + watch(id)
            + "watchBox(document.getElementById('u'), document.getElementById('p'));"
              "addEventListener('message', (e) => { if (e.data === 'hide') document.forms[0].style.opacity = 0; });</script>";
    }

    QByteArray casePage(QString const& name) const
    {
        auto box = [&](char const* host) { return https(host, QStringLiteral("/box?id=") + name).toLatin1(); };
        auto frame = [](QByteArray const& src, QByteArray const& more = {}) {
            return "<iframe id=\"f\" " + more + " src=\"" + src + "\"></iframe>";
        };
        auto escaped = [](QByteArray html) { return html.replace('&', "&amp;").replace('"', "&quot;"); };
        // A box in the page itself, that `when` shows.
        auto own = [&](QByteArray const& when) {
            return "<div id=\"box\"></div><script>" + watch(name) + "const show = () => { document.getElementById('box').innerHTML = '"
                + "<form action=\"" + https(kWww, QStringLiteral("/signed-in")).toLatin1() + "\">" + fields() + "</form>';"
                + "watchBox(document.getElementById('u'), document.getElementById('p')); };" + when + "</script>";
        };
        QByteArray body;
        if (name == QStringLiteral("direct"))
            body = own("show();");
        else if (name == QStringLiteral("late") || name == QStringLiteral("home-late"))
            body = own("setTimeout(show, 700);");
        else if (name == QStringLiteral("click-own-process") || name == QStringLiteral("in-click-own-process-nested"))
            body = frame(https(kOwn, QStringLiteral("/box?id=") + (name.startsWith(QStringLiteral("in-")) ? name.mid(3) : name)).toLatin1());
        else if (name == QStringLiteral("click-own-process-nested"))
            body = frame(https(kOwn, QStringLiteral("/page?case=in-") + name).toLatin1());
        else if (name == QStringLiteral("same-origin"))
            body = frame(box(kWww));
        else if (name == QStringLiteral("other-host") || name.startsWith(QStringLiteral("moves")) || name == QStringLiteral("slept") || name.startsWith(QStringLiteral("click")))
            body = frame(box(kSecure));
        else if (name == QStringLiteral("other-site"))
            body = frame(box(kOther));
        else if (name == QStringLiteral("nested") || name == QStringLiteral("inside-foreign"))
            body = frame(https(name == QStringLiteral("nested") ? kSecure : kOther, QStringLiteral("/page?case=in-") + name).toLatin1());
        else if (name == QStringLiteral("in-nested") || name == QStringLiteral("in-inside-foreign"))
            body = frame(https(kWww, QStringLiteral("/box?id=") + name.mid(3)).toLatin1());
        else if (name == QStringLiteral("sandboxed"))
            body = frame(box(kWww), "sandbox=\"allow-scripts allow-forms\"");
        else if (name == QStringLiteral("plain-http"))
            body = frame(http(kWww, QStringLiteral("/box?id=") + name).toLatin1());
        else if (name == QStringLiteral("srcdoc"))
            body = "<iframe id=\"f\" srcdoc=\"" + escaped(boxPage(name)) + "\"></iframe>";
        else if (name == QStringLiteral("data"))
            body = frame("data:text/html;base64," + boxPage(name).toBase64());
        else if (name == QStringLiteral("blob"))
            body = "<iframe id=\"f\"></iframe><script>document.getElementById('f').src = URL.createObjectURL(new Blob([atob('"
                + boxPage(name).toBase64() + "')], { type: 'text/html' }));</script>";
        else if (name == QStringLiteral("hidden-and-frame"))
            // The shape of a bank's home page: fields of its own that never show, and the real box in a late frame.
            body = "<div style=\"display:none\"><form><input id=\"hu\" name=\"userId\"><input id=\"hp\" type=\"password\"></form></div>"
                   "<script>setTimeout(() => { const f = document.createElement('iframe'); f.id = 'f'; f.src = '" + box(kSecure)
                + "'; document.body.append(f); }, 500);</script>";
        else if (name == QStringLiteral("newsletter-and-frame"))
            body = "<input type=\"email\" id=\"news\" placeholder=\"Email\">" + frame(box(kSecure));
        else if (name == QStringLiteral("own-hidden-and-frame"))
            body = "<form style=\"opacity:0\"><input name=\"username\" autocomplete=\"username\"></form>" + frame(box(kSecure));
        else if (name == QStringLiteral("two-step") || name == QStringLiteral("two-step-nested"))
            // A box in a frame, and the first step of a sign-in in the page itself, shown later.
            body = "<form id=\"step\" style=\"display:none\"><input id=\"first\" name=\"username\" autocomplete=\"username\""
                   " style=\"position:absolute;left:30px;top:20px;width:240px;height:32px\"><button>Next</button></form><div id=\"around\">"
                + frame(name == QStringLiteral("two-step") ? box(kSecure) : https(kWww, QStringLiteral("/page?case=in-") + name).toLatin1()) + "</div>";
        else if (name == QStringLiteral("in-two-step-nested"))
            body = frame(https(kSecure, QStringLiteral("/box?id=") + name.mid(3)).toLatin1());
        else if (name == QStringLiteral("one-place"))
            body = "<iframe src=\"/page?case=plain\"></iframe>" + frame(box(kSecure));
        else if (name == QStringLiteral("one-leaves"))
            body = frame(box(kWww)) + "<iframe id=\"slow\" style=\"top:400px;height:60px\" src=\""
                + https(kOwn, QStringLiteral("/page?case=slow-own-process")).toLatin1() + "\"></iframe>";
        else if (name == QStringLiteral("slow-own-process"))
            body = "<script>addEventListener('message', (e) => { const end = performance.now() + e.data; while (performance.now() < end) {} });</script>";
        else if (name == QStringLiteral("many")) {
            for (int i = 0; i < 40; ++i)
                body += "<iframe style=\"left:" + QByteArray::number(560 + i % 8 * 24) + "px;top:" + QByteArray::number(150 + i / 8 * 24)
                    + "px;width:20px;height:20px\" src=\"/page?case=plain\"></iframe>";
            body += frame(box(kSecure));
        }
        else if (name == QStringLiteral("foreign-newsletter"))
            body = frame(https(kOther, QStringLiteral("/page?case=newsletter")).toLatin1());
        else if (name == QStringLiteral("newsletter"))
            body = "<input type=\"email\" placeholder=\"Your email for our news\">";
        else if (name == QStringLiteral("shadow"))
            body = "<input id=\"q\" type=\"search\" placeholder=\"Search\"><bank-login></bank-login><script>" + watch(name)
                + "const field = (tag, type, label) => customElements.define(tag, class extends HTMLElement { connectedCallback() {"
                  "  this.attachShadow({ mode: 'open' }).innerHTML = `<input type=\"${type}\" aria-label=\"${label}\" style=\"width:240px;height:32px\">`; } });"
                  "field('bank-user', 'text', 'Username'); field('bank-pass', 'password', 'Password');"
                  "customElements.define('bank-login', class extends HTMLElement { connectedCallback() {"
                  "  const r = this.attachShadow({ mode: 'open' }); r.innerHTML = '<p><bank-user></bank-user></p><p><bank-pass></bank-pass></p>';"
                  "  const of = (t) => r.querySelector(t).shadowRoot.querySelector('input'); watchBox(of('bank-user'), of('bank-pass')); } });</script>";
        else if (name == QStringLiteral("locked"))
            return boxPage(name, "readonly onfocus=\"this.removeAttribute('readonly')\"");
        else if (name.startsWith(QStringLiteral("session-")))
            // Signed out by itself after a while: a script, then a redirect, then a page that shows its box later.
            body = "<p>Your accounts</p><script>setTimeout(() => location.replace('/logged-out?to=" + name.mid(8).toLatin1() + "'), 400);</script>";
        return "<!DOCTYPE html><meta charset=utf-8><title>Case " + name.toLatin1() + "</title><style>body{margin:0;background:#e8eef6}"
               "iframe{position:absolute;left:120px;top:150px;width:420px;height:300px;border:0}</style>"
               "<script>window.overheard = []; addEventListener('message', (e) => overheard.push(String(e.data)));"
               "document.addEventListener('input', (e) => overheard.push(String(e.target.value)), true);</script>" + body;
    }

    Listener m_https { true };
    Listener m_http { false };
    std::atomic<bool> m_stop { false };
    EVP_PKEY* m_key { nullptr };
    X509* m_cert { nullptr };
    SSL_CTX* m_ctx { nullptr };
    QByteArray m_fingerprint;
    mutable QMutex m_mutex;
    std::vector<std::thread> m_answering;
    std::set<int> m_open;
    QHash<QString, int> m_ready;
    QHash<QString, Typed> m_typed;
};

struct FakeLogins final : CredentialBackendInterface {
    mutable QMutex mutex;
    QStringList bankHosts;

    QString providerId() const override { return QStringLiteral("1password"); }
    QString providerName() const override { return QStringLiteral("1Password"); }
    bool listEntries(QVector<CredentialEntry>& out, QString&) override
    {
        QMutexLocker lock(&mutex);
        CredentialEntry bank;
        bank.providerId = providerId();
        bank.providerName = providerName();
        bank.itemId = QStringLiteral("frame-bank");
        bank.title = QStringLiteral("Bank");
        bank.username = kUser;
        bank.hosts = bankHosts;
        CredentialEntry other = bank;
        other.itemId = QStringLiteral("frame-other");
        other.title = QStringLiteral("Other");
        other.hosts = { QStringLiteral("other.localhost") };
        out = { bank, other };
        return true;
    }
    bool fetchSecret(QString const& itemId, bool, CredentialSecret& out, QString&) override
    {
        out.username = kUser;
        out.password = itemId == QStringLiteral("frame-bank") ? kPassword : kOtherPassword;
        return true;
    }
};

bool pumpUntil(std::function<bool()> const& pred, int timeoutMs)
{
    QElapsedTimer t;
    t.start();
    do {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
        if (pred())
            return true;
        QThread::msleep(5);
    } while (t.elapsed() < timeoutMs);
    return false;
}

void pumpMs(int ms)
{
    pumpUntil([] { return false; }, ms);
}

struct Checks {
    LoginFrameVerify& v;
    LoginSites sites;
    std::shared_ptr<FakeLogins> logins { std::make_shared<FakeLogins>() };
    int tab { -1 };

    RavelWebViewItem* view() const { return v.tabs.activeWebView(); }
    bool popupShown() const { return v.popup.property("visible").toBool(); }
    int entries() const { return v.popup.property("entryCount").toInt(); }
    QString popupText() const { return v.popup.property("statusMessage").toString(); }
    QString toastText() const { return v.toast.property("message").toString(); }

    void saveBankLoginFor(QStringList const& hosts)
    {
        {
            QMutexLocker lock(&logins->mutex);
            logins->bankHosts = hosts;
        }
        v.credentials.refreshIndex();
        pumpUntil([&] { return !v.credentials.indexing(); }, 3000);
    }

    void closePopup()
    {
        QMetaObject::invokeMethod(&v.popup, "closeInternally");
        v.toast.setProperty("message", QString());
        pumpMs(20);
    }

    // Opens the page of a case, and waits until its login box has said that it is there.
    bool open(QString const& name, QString box = {}, QString const& url = {})
    {
        closePopup();
        if (box.isNull())
            box = name;
        int const before = sites.readyCount(box);
        QString const title = QStringLiteral("Case ") + name;
        view()->loadUrl(url.isEmpty() ? sites.https(kWww, QStringLiteral("/page?case=") + name) : url);
        bool const there = box.isEmpty()
            ? pumpUntil([&] { return view()->title() == title && !view()->isLoading(); }, 10000)
            : pumpUntil([&] { return sites.readyCount(box) > before; }, 10000);
        pumpMs(120);
        return there;
    }

    // Asks by hand, and waits for the list, or for the reason why there is none.
    void ask()
    {
        view()->probeAutofillField(true);
        pumpUntil([&] { return (popupShown() && (entries() > 0 || !popupText().isEmpty())) || !toastText().isEmpty(); }, 6000);
    }

    void pickFirst()
    {
        pumpUntil([&] { return v.popup.property("ready").toBool(); }, 1500);
        QVariant picked;
        QMetaObject::invokeMethod(&v.popup, "activateEntry", Q_RETURN_ARG(QVariant, picked), Q_ARG(QVariant, 0), Q_ARG(QVariant, false));
    }

    // Whether the box got exactly the bank's login, on that host, and nothing of it is anywhere else.
    bool filled(QString const& box, char const* host, QString* why)
    {
        QString const origin = sites.https(host, QString());
        bool const arrived = pumpUntil([&] {
            Typed const t = sites.typed(box);
            return t.user == kUser && t.password == kPassword;
        }, 4000);
        QString const thanks = QStringLiteral("Filled login for ") + QString::fromLatin1(host);
        bool const said = pumpUntil([&] { return toastText() == thanks; }, 2000);
        Typed const t = sites.typed(box);
        *why = QStringLiteral("arrived=%1 origin=%2 left='%3' toast='%4'").arg(arrived).arg(t.origin, t.seenByPage, toastText());
        return arrived && said && t.origin == origin && t.seenByPage.isEmpty();
    }

    QString overheardByPage()
    {
        QString heard;
        bool done = false;
        view()->evaluateJavaScript(QStringLiteral("JSON.stringify(window.overheard)"), [&](QString const& r) {
            heard = r;
            done = true;
        });
        pumpUntil([&] { return done; }, 2000);
        return heard;
    }

    void fills(QString const& name, char const* host, QString const& openAs = {}, char const* inFrame = nullptr)
    {
        bool const there = open(openAs.isEmpty() ? name : openAs, name);
        ask();
        bool const listed = popupShown() && entries() == 1;
        QString const shownHost = v.popup.property("displayHost").toString();
        QString const said = toastText();
        QString why;
        bool ok = false;
        if (listed) {
            pickFirst();
            ok = filled(name, host, &why);
        }
        QString heard;
        if (inFrame) {
            heard = overheardByPage();
            ok = ok && heard == QStringLiteral("[]");
        }
        ok = ok && shownHost == sites.https(host, {});
        v.report(QStringLiteral("10.fills.") + (openAs.isEmpty() ? name : openAs), there && ok,
            QStringLiteral("box=%1 listed=%2 host=%3 said='%4' %5 page heard=%6").arg(there).arg(listed).arg(shownHost, said, why, heard));
    }

    void refuses(QString const& name, QString const& reason, bool boxLoads = true)
    {
        bool const there = open(name, boxLoads ? name : QStringLiteral(""));
        ask();
        bool const listed = popupShown();
        QString const said = toastText();
        // And whoever asks for the fill anyway, for the site of the page or of the frame.
        for (char const* host : { kWww, kSecure, kOther }) {
            QString const item = host == kOther ? QStringLiteral("frame-other") : QStringLiteral("frame-bank");
            v.credentials.fillCredential(tab, sites.https(host, QString()), QStringLiteral("1password"), item, false, QStringLiteral("username"));
        }
        pumpMs(300);
        bool const typed = sites.wasTyped(name);
        v.report(QStringLiteral("11.refuses.") + name, there && !listed && !typed && said.contains(reason),
            QStringLiteral("box=%1 listed=%2 typed=%3 said='%4'").arg(there).arg(listed).arg(typed).arg(said));
    }

    void click(QPointF at)
    {
        v.window.requestActivate();
        view()->forceActiveFocus();
        pumpMs(30);
        QPointF const scene = view()->mapToScene(at);
        QPointF const global = v.window.mapToGlobal(scene);
        QMouseEvent press(QEvent::MouseButtonPress, scene, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, scene, global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&v.window, &press);
        QCoreApplication::sendEvent(&v.window, &release);
    }

    // Clicking a field: the list opens right under it, in a frame too, zoomed in or not.
    void clickInFrame(QString const& name, char const* host, int framesDeep, std::initializer_list<double> zooms)
    {
        for (double zoom : zooms) {
            bool const there = open(name);
            view()->setZoomLevel(zoom);
            pumpMs(300);
            QRectF const field((120 * framesDeep + 30) * zoom, (150 * framesDeep + 40) * zoom, 240 * zoom, 32 * zoom);
            click(field.center());
            bool const listed = pumpUntil([&] { return popupShown() && entries() == 1; }, 4000);
            QPointF const wanted = view()->mapToScene(field.bottomLeft()) + QPointF(0, 4);
            QPointF const got(v.popup.property("x").toDouble(), v.popup.property("y").toDouble());
            bool const placed = (got - wanted).manhattanLength() <= 3.0;
            QString why;
            sites.forget(name);
            if (listed)
                pickFirst();
            bool const ok = listed && filled(name, host, &why);
            v.report(QStringLiteral("12.%1.zoom-%2").arg(name).arg(zoom), there && ok && placed,
                QStringLiteral("box=%1 listed=%2 list at %3,%4 wanted %5,%6 %7").arg(there).arg(listed).arg(got.x()).arg(got.y()).arg(wanted.x()).arg(wanted.y()).arg(why));
            view()->setZoomLevel(1.0);
        }
    }

    // The frame goes to another site while the list is open.
    void frameMovesAway(bool wait)
    {
        QString const name = wait ? QStringLiteral("moves") : QStringLiteral("moves-at-once");
        QString const elsewhere = name + QStringLiteral("-elsewhere");
        bool const there = open(name);
        ask();
        bool const listed = popupShown() && entries() == 1;
        view()->runJavaScript(QStringLiteral("document.getElementById('f').src = '%1';").arg(sites.https(kOther, QStringLiteral("/box?id=") + elsewhere)));
        if (wait)
            pumpUntil([&] { return sites.readyCount(elsewhere) > 0; }, 6000);
        if (listed)
            pickFirst();
        bool const moved = pumpUntil([&] { return sites.readyCount(elsewhere) > 0; }, 6000);
        pumpMs(400);
        QString const said = toastText();
        bool const typed = sites.wasTyped(elsewhere) || (wait && sites.wasTyped(name));
        v.report(QStringLiteral("13.frame-") + name, there && listed && moved && !typed && (!wait || said.contains(QStringLiteral("nothing was filled"))),
            QStringLiteral("box=%1 listed=%2 moved=%3 typed=%4 said='%5'").arg(there).arg(listed).arg(moved).arg(typed).arg(said));
    }

    void sleptTab(QString const& name, char const* host)
    {
        bool const there = open(name);
        int const before = sites.readyCount(name);
        sites.forget(name);
        int const meanwhile = v.tabs.createTab(sites.https(kWww, QStringLiteral("/page?case=newsletter")), true, -1, true);
        pumpUntil([&] { return v.tabs.activeTabId() == meanwhile && view() && view()->title() == QStringLiteral("Case newsletter"); }, 8000);
        bool const slept = v.tabs.unloadTab(tab) && pumpUntil([&] { return v.tabs.isTabUnloaded(tab); }, 5000);
        v.tabs.activateTab(tab);
        bool const back = pumpUntil([&] { return v.tabs.activeTabId() == tab && view() && sites.readyCount(name) > before; }, 10000);
        pumpMs(150);
        closePopup();
        ask();
        bool const listed = popupShown() && entries() == 1;
        QString const said = toastText();
        QString why;
        if (listed)
            pickFirst();
        bool const ok = listed && filled(name, host, &why);
        v.report(QStringLiteral("14.slept-tab.") + name, there && slept && back && ok,
            QStringLiteral("box=%1 slept=%2 back=%3 listed=%4 said='%5' %6").arg(there).arg(slept).arg(back).arg(listed).arg(said, why));
        v.tabs.closeTab(meanwhile);
        pumpUntil([&] { return v.tabs.activeTabId() == tab; }, 2000);
    }

    // What a search tells, without the list.
    QVariantMap look()
    {
        QVariantMap got;
        bool done = false;
        view()->probeAutofillField(true, [&](QVariantMap const& answer) { got = answer; done = true; }, 1500);
        pumpUntil([&] { return done; }, 4000);
        return got;
    }

    QString js(QString const& code)
    {
        QString out;
        bool done = false;
        view()->evaluateJavaScript(code, [&](QString const& r) { out = r; done = true; });
        pumpUntil([&] { return done; }, 3000);
        return out;
    }

    struct Fill {
        CredentialFillOutcome outcome { CredentialFillOutcome::Succeeded };
        QString said;
        int sent { 0 }; // logins that went to the page's process
    };

    // Asks the page to fill the bank's login into the box a search found; `meanwhile` happens right after that.
    Fill fill(QVariantMap const& found, QString const& origin, std::function<void()> const& meanwhile = {})
    {
        auto secret = std::make_shared<CredentialSecret>();
        secret->username = kUser;
        secret->password = kPassword;
        Fill result;
        bool done = false;
        int const before = view()->fillScriptsSentForTesting();
        view()->fillCredentials(origin, secret, false, QStringLiteral("username"), found.value(QStringLiteral("fieldToken")).toString(),
            [&](CredentialFillOutcome outcome, QString const& said) { result.outcome = outcome; result.said = said; done = true; });
        if (meanwhile)
            meanwhile();
        if (!pumpUntil([&] { return done; }, 6000))
            result.said = QStringLiteral("no answer");
        pumpMs(200);
        result.sent = view()->fillScriptsSentForTesting() - before;
        return result;
    }

    // A frame that stops being seen gets no login: not from a list that was open already, not from a new search,
    // and a box the person sees in the page itself is found instead.
    void hiddenFrame(QString const& name, QString const& how, QString const& hide)
    {
        QString const secure = sites.https(kSecure, QString());
        QString const step = QStringLiteral("19.hidden-frame.") + how;
        bool const there = open(name);
        sites.forget(name);
        QVariantMap const before = look();
        view()->runJavaScript(hide);
        pumpMs(250);
        Fill const late = fill(before, secure);
        v.report(step + QStringLiteral(".after-the-search"),
            there && before.value(QStringLiteral("origin")).toString() == secure && late.outcome == CredentialFillOutcome::Failed
                && late.said.contains(QStringLiteral("isn't in sight")) && late.sent == 0 && !sites.wasTyped(name),
            QStringLiteral("box=%1 found=%2 typed=%3 sent=%4 said='%5'").arg(there).arg(before.value(QStringLiteral("origin")).toString()).arg(sites.wasTyped(name)).arg(late.sent).arg(late.said));

        ask();
        QString const wanted = how == QStringLiteral("no-size") ? QStringLiteral("No login or password field found") : QStringLiteral("hidden, covered or scrolled away");
        v.report(step + QStringLiteral(".search"), there && !popupShown() && toastText().contains(wanted),
            QStringLiteral("listed=%1 said='%2'").arg(popupShown()).arg(toastText()));
        pageBoxFirst(step + QStringLiteral(".page-box"), name);
    }

    // The first step of a sign-in in the page itself, next to a frame with username and password.
    void pageBoxFirst(QString const& step, QString const& name)
    {
        closePopup();
        view()->runJavaScript(QStringLiteral("document.getElementById('step').style.display = 'block'; scrollTo(0, 0);"));
        pumpMs(150);
        ask();
        QString const host = v.popup.property("displayHost").toString();
        if (popupShown() && entries() == 1)
            pickFirst();
        QString value;
        pumpUntil([&] { value = js(QStringLiteral("document.getElementById('first').value")); return value.contains(kUser); }, 3000);
        v.report(step, host == sites.https(kWww, {}) && value.contains(kUser) && !sites.wasTyped(name),
            QStringLiteral("host=%1 value=%2 frame typed=%3 said='%4'").arg(host, value).arg(sites.wasTyped(name)).arg(toastText()));
    }

    void hiddenFrames()
    {
        QString const f = QStringLiteral("document.getElementById('f').style.");
        QString const around = QStringLiteral("document.getElementById('around').style.");
        QString const page = QStringLiteral("two-step");
        hiddenFrame(page, QStringLiteral("visibility"), f + QStringLiteral("visibility = 'hidden';"));
        hiddenFrame(page, QStringLiteral("see-through"), around + QStringLiteral("opacity = 0;"));
        hiddenFrame(page, QStringLiteral("off-the-page"), f + QStringLiteral("left = '-9000px';"));
        hiddenFrame(page, QStringLiteral("no-size"), f + QStringLiteral("width = 0; ") + f + QStringLiteral("height = 0;"));
        hiddenFrame(page, QStringLiteral("covered"), QStringLiteral("{ const d = document.createElement('div'); d.style = 'position:absolute;left:100px;top:130px;width:500px;height:300px;background:#fff'; document.body.append(d); }"));
        hiddenFrame(page, QStringLiteral("cut-off"), around + QStringLiteral("cssText = 'position:absolute;left:0;top:0;width:60px;height:60px;overflow:hidden';"));
        hiddenFrame(page, QStringLiteral("scrolled-away"), QStringLiteral("document.body.style.height = '6000px'; scrollTo(0, 3000);"));
        hiddenFrame(page, QStringLiteral("fields-in-it"), QStringLiteral("document.getElementById('f').contentWindow.postMessage('hide', '*');"));
        // Not displayed any more, with another frame shown in the very same place.
        hiddenFrame(page, QStringLiteral("swapped"), QStringLiteral("{ const g = document.createElement('iframe'); g.src = '/page?case=plain'; ") + f
                + QStringLiteral("display = 'none'; document.getElementById('around').append(g); }"));
        hiddenFrame(QStringLiteral("two-step-nested"), QStringLiteral("frame-around-it"), around + QStringLiteral("opacity = 0;"));

        open(page);
        sites.forget(page);
        pageBoxFirst(QStringLiteral("19.page-box-before-frame"), page);
        sites.forget(QStringLiteral("own-hidden-and-frame"));
        fills(QStringLiteral("own-hidden-and-frame"), kSecure);

        // Two frames in one place: Ravel can't tell which of them is in front until the person clicks.
        for (char const* name : { "one-place", "many" }) {
            QString const id = QString::fromLatin1(name);
            bool const there = open(id);
            pumpUntil([&] { return !view()->isLoading(); }, 10000);
            sites.forget(id);
            ask();
            QString const said = toastText();
            bool const listedAtOnce = popupShown();
            closePopup();
            click(QPointF(120 + 60, 150 + 56));
            bool const listed = pumpUntil([&] { return popupShown() && entries() == 1; }, 4000);
            closePopup();
            ask();
            bool const listedByHand = popupShown() && entries() == 1;
            QString why;
            if (listedByHand)
                pickFirst();
            bool const ok = listedByHand && filled(id, kSecure, &why);
            v.report(QStringLiteral("20.click-tells-which.") + id,
                there && !listedAtOnce && said.contains(QStringLiteral("then try again")) && listed && ok,
                QStringLiteral("box=%1 listed=%2 said='%3' listed after the click=%4 by hand=%5 %6").arg(there).arg(listedAtOnce).arg(said).arg(listed).arg(listedByHand).arg(why));
        }
    }

    // Things change between the search and the answer, or between picking a login and writing it.
    void changesMeanwhile()
    {
        QString const secure = sites.https(kSecure, QString());
        QString const other = sites.https(kOther, QStringLiteral("/page?case=newsletter"));
        QString const name = QStringLiteral("other-host");
        auto refused = [&](QString const& step, QString const& box, bool there, QVariantMap const& found, Fill const& got) {
            v.report(QStringLiteral("21.") + step,
                there && !found.value(QStringLiteral("fieldToken")).toString().isEmpty() && got.outcome == CredentialFillOutcome::AbortedOriginMismatch && got.sent == 0 && !sites.wasTyped(box),
                QStringLiteral("box=%1 found=%2 typed=%3 sent=%4 said='%5'").arg(there).arg(found.value(QStringLiteral("origin")).toString()).arg(sites.wasTyped(box)).arg(got.sent).arg(got.said));
        };

        // The same address again, and another page of the same origin: not the document the login was picked for.
        for (char const* more : { "", " + '&again=1'" }) {
            bool const there = open(name);
            QVariantMap const found = look();
            int const before = sites.readyCount(name);
            view()->runJavaScript(QStringLiteral("{ const f = document.getElementById('f'); f.src = f.src%1; }").arg(QString::fromLatin1(more)));
            bool const again = pumpUntil([&] { return sites.readyCount(name) > before; }, 6000);
            pumpMs(150);
            sites.forget(name);
            refused(*more ? QStringLiteral("frame-shows-another-page") : QStringLiteral("frame-loads-again"), name, there && again, found, fill(found, secure));
        }
        {
            bool const there = open(QStringLiteral("direct"));
            sites.forget(QStringLiteral("direct"));
            QVariantMap const found = look();
            refused(QStringLiteral("login-of-another-origin"), QStringLiteral("direct"), there, found, fill(found, secure));

            // The script by itself, in a page of another origin than it was made for.
            QString script = RavelWebViewItem::buildSafeFillScript(secure, kUser, kPassword, {}, false, {});
            script.chop(1);
            QString const said = js(QStringLiteral("JSON.stringify(") + script + QStringLiteral(")"));
            pumpMs(200);
            v.report(QStringLiteral("21.script-in-another-origin"), there && said.contains(QStringLiteral("origin")) && !sites.wasTyped(QStringLiteral("direct")), said);
        }
        // The address names another site, while the page and its frame are still there.
        for (bool atOnce : { false, true }) {
            bool const there = open(name);
            sites.forget(name);
            QString const address = view()->url();
            QVariantMap const found = look();
            auto leave = [&] { view()->setPendingUrlForNavigationRaceTesting(other); };
            if (!atOnce)
                leave();
            Fill const got = fill(found, secure, atOnce ? std::function<void()>(leave) : nullptr);
            refused(atOnce ? QStringLiteral("page-leaves-while-filling") : QStringLiteral("page-leaves-before-filling"), name, there, found, got);
            view()->setPendingUrlForNavigationRaceTesting(address);
        }
        {
            bool const there = open(name);
            QString const address = view()->url();
            QVariantMap got;
            bool done = false;
            view()->probeAutofillField(true, [&](QVariantMap const& answer) { got = answer; done = true; }, 1500);
            view()->setPendingUrlForNavigationRaceTesting(other);
            pumpUntil([&] { return done; }, 4000);
            view()->setPendingUrlForNavigationRaceTesting(address);
            v.report(QStringLiteral("21.page-leaves-while-searching"), there && done && !got.value(QStringLiteral("eligible")).toBool() && got.value(QStringLiteral("reason")).toString() == QStringLiteral("loading"),
                QStringLiteral("box=%1 answered=%2 origin=%3 reason=%4").arg(there).arg(done).arg(got.value(QStringLiteral("origin")).toString(), got.value(QStringLiteral("reason")).toString()));
        }
        {
            // The frame answers and goes to another site while the search still waits for a slow one.
            QString const elsewhere = QStringLiteral("one-leaves-elsewhere");
            bool const there = open(QStringLiteral("one-leaves"));
            pumpUntil([&] { return !view()->isLoading(); }, 5000);
            view()->runJavaScript(QStringLiteral("document.getElementById('slow').contentWindow.postMessage(1300, '*'); setTimeout(() => { document.getElementById('f').src = '%1'; }, 200);")
                                      .arg(sites.https(kOther, QStringLiteral("/box?id=") + elsewhere)));
            pumpMs(60);
            QVariantMap const got = look();
            bool const moved = sites.readyCount(elsewhere) > 0;
            v.report(QStringLiteral("21.frame-leaves-while-searching"), there && moved && !got.value(QStringLiteral("eligible")).toBool() && got.value(QStringLiteral("reason")).toString() == QStringLiteral("loading"),
                QStringLiteral("box=%1 moved=%2 origin=%3 reason=%4").arg(there).arg(moved).arg(got.value(QStringLiteral("origin")).toString(), got.value(QStringLiteral("reason")).toString()));
        }
    }

    // A home page with a box of its own, while the login is saved for the bank's sign-in page.
    void savedForSiblingHost()
    {
        saveBankLoginFor({ sites.https(kSecure, {}) });
        QString const name = QStringLiteral("direct");
        bool const there = open(name);
        sites.forget(name);
        ask();
        QString const said = popupText();
        bool const listed = entries() > 0;
        v.credentials.fillCredential(tab, sites.https(kWww, QString()), QStringLiteral("1password"), QStringLiteral("frame-bank"), false, QStringLiteral("username"));
        pumpMs(300);
        bool const typed = sites.wasTyped(name);
        v.report(QStringLiteral("15.saved-for-another-host-says-so"),
            there && !listed && !typed
                && said == QStringLiteral("Your saved login is for %1. This page is %2, so Ravel doesn't fill it here.").arg(QStringLiteral("another subdomain"), QString::fromLatin1(kWww)),
            QStringLiteral("box=%1 listed=%2 typed=%3 said='%4'").arg(there).arg(listed).arg(typed).arg(said));
        saveBankLoginFor({ sites.https("bank.localhost", {}), sites.http("127.0.0.1", {}) });
    }

    void lockedFields()
    {
        QString const name = QStringLiteral("locked");
        bool const there = open(name);
        ask();
        QString const said = toastText();
        closePopup();
        click(QPointF(150, 56));
        bool const listed = pumpUntil([&] { return popupShown() && entries() == 1; }, 4000);
        v.report(QStringLiteral("16.locked-until-clicked"), there && said.contains(QStringLiteral("Click it")) && listed,
            QStringLiteral("box=%1 said='%2' listed after the click=%3").arg(there).arg(said).arg(listed));
    }

    void busyPage()
    {
        bool const there = open(QStringLiteral("direct"));
        view()->runJavaScript(QStringLiteral("{ const end = performance.now() + 3000; while (performance.now() < end) {} }"));
        ask();
        QString const said = toastText();
        v.report(QStringLiteral("17.busy-page-says-so"), there && said.contains(QStringLiteral("isn't answering")),
            QStringLiteral("box=%1 said='%2'").arg(there).arg(said));
        pumpMs(3200);
    }

    void sandboxedSpace()
    {
        QString const home = v.tabs.currentWorkspaceId();
        QString const space = v.tabs.createWorkspace(QStringLiteral("Sandboxed logins"));
        v.config.setSpaceLoginsMode(space, QStringLiteral("sandboxed"));
        v.tabs.switchWorkspace(space);
        int const mine = v.tabs.createTab(sites.http("127.0.0.1", QStringLiteral("/box?id=private")), true, -1, true);
        bool const there = pumpUntil([&] { return v.tabs.activeTabId() == mine && view() && sites.readyCount(QStringLiteral("private")) > 0; }, 10000);
        closePopup();
        ask();
        QString const said = toastText();
        bool const listed = popupShown();
        v.credentials.fillCredential(mine, sites.http("127.0.0.1", QString()), QStringLiteral("1password"), QStringLiteral("frame-bank"), false, QStringLiteral("username"));
        pumpMs(300);
        bool const typed = sites.wasTyped(QStringLiteral("private"));
        v.report(QStringLiteral("18.sandboxed-space-stays-off"),
            there && v.tabs.isTabInSandboxedSpace(mine) && !listed && !typed && said.contains(QStringLiteral("off in this Space")),
            QStringLiteral("box=%1 listed=%2 typed=%3 said='%4'").arg(there).arg(listed).arg(typed).arg(said));
        v.tabs.closeTab(mine);
        v.tabs.switchWorkspace(home);
        v.tabs.activateTab(tab);
        pumpUntil([&] { return v.tabs.activeTabId() == tab && view(); }, 3000);
    }

    void run()
    {
        if (!sites.start()) {
            v.report(QStringLiteral("10.login-sites"), false, QStringLiteral("the test's web server did not start"));
            return;
        }
        for (char const* host : { kWww, kSecure, kOwn, kOther }) {
            WebView::Application::request_server_manager().trust_certificate(WebView::Application::default_session(),
                { .host = ByteString(host),
                    .port = sites.httpsPort(),
                    .fingerprint = ByteString(sites.fingerprint().constData()),
                    .errors = Requests::CertificateError::SelfSigned,
                    .error_details = {} });
        }
        logins->bankHosts = { sites.https("bank.localhost", {}), sites.http("127.0.0.1", {}) };
        v.credentials.setTestProviderForTesting(logins);
        saveBankLoginFor(logins->bankHosts);

        tab = v.tabs.createTab(sites.https(kWww, QStringLiteral("/page?case=newsletter")), true, -1, true);
        pumpUntil([&] { return v.tabs.activeTabId() == tab && view() && view()->title() == QStringLiteral("Case newsletter"); }, 10000);
        if (!view()) {
            v.report(QStringLiteral("10.login-sites"), false, QStringLiteral("no page"));
            return;
        }

        fills(QStringLiteral("direct"), kWww);
        fills(QStringLiteral("late"), kWww);
        fills(QStringLiteral("shadow"), kWww);
        fills(QStringLiteral("same-origin"), kWww);
        fills(QStringLiteral("other-host"), kSecure, {}, "f");
        fills(QStringLiteral("nested"), kWww);
        fills(QStringLiteral("hidden-and-frame"), kSecure, {}, "f");
        fills(QStringLiteral("newsletter-and-frame"), kSecure, {}, "f");
        fills(QStringLiteral("home-late"), kWww, QStringLiteral("session-home-late"));
        sites.forget(QStringLiteral("hidden-and-frame"));
        fills(QStringLiteral("hidden-and-frame"), kSecure, QStringLiteral("session-hidden-and-frame"), "f");

        QString const otherSite = QStringLiteral("belongs to another site (www.other.localhost)");
        QString const noSite = QStringLiteral("can't tell which site");
        refuses(QStringLiteral("other-site"), otherSite);
        refuses(QStringLiteral("inside-foreign"), otherSite);
        refuses(QStringLiteral("sandboxed"), noSite);
        refuses(QStringLiteral("srcdoc"), noSite);
        refuses(QStringLiteral("data"), noSite);
        refuses(QStringLiteral("blob"), noSite);
        refuses(QStringLiteral("plain-http"), QStringLiteral("isn't on a secure (HTTPS) connection"));
        refuses(QStringLiteral("foreign-newsletter"), QStringLiteral("No login or password field found on this page."), false);

        clickInFrame(QStringLiteral("click"), kSecure, 1, { 1.0, 1.5 });
        clickInFrame(QStringLiteral("click-own-process"), kOwn, 1, { 1.0, 1.5 });
        clickInFrame(QStringLiteral("click-own-process-nested"), kOwn, 2, { 1.25 });
        clickInFrame(QStringLiteral("nested"), kWww, 2, { 1.0 });
        frameMovesAway(true);
        frameMovesAway(false);
        sleptTab(QStringLiteral("direct"), kWww);
        sleptTab(QStringLiteral("slept"), kSecure);
        savedForSiblingHost();
        lockedFields();
        busyPage();
        sandboxedSpace();
        hiddenFrames();
        changesMeanwhile();
        closePopup();
        v.tabs.closeTab(tab);
        pumpMs(50);
    }
};

} // namespace

QStringList LoginFrameVerify::secrets()
{
    return { kPassword, kOtherPassword };
}

void LoginFrameVerify::run()
{
    Checks checks { *this, {}, std::make_shared<FakeLogins>(), -1 };
    checks.run();
}

} // namespace Ravel

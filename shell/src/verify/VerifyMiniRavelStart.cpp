// RAV-304: --verify-mini-ravel-start. With Ravel closed, a link from another app opens only Mini Ravel.
// Every start is a real shell on a throwaway profile, launched the way the desktop does it; the ones this
// gate watches also get --verify-mini-ravel-start-child, which only makes them say what they show and take
// orders (a window's close, Ctrl+O). The most important part: the saved session is the same file, byte for
// byte, however such a start ends.
#include "verify/VerifyGates.h"

#include "config/OnboardingManager.h"
#include "config/RavelConfig.h"
#include "model/SessionStore.h"
#include "model/TabManager.h"
#include "verify/VerifyContext.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSocketNotifier>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QVariant>
#include <QVector>

#include <arpa/inet.h>
#include <atomic>
#include <csignal>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace Ravel {

namespace {

constexpr char const* kSandboxVar = "RAVEL_VERIFY_MINI_RAVEL_START_SANDBOX";
constexpr char const* kStateMark = "MINI-START ";
constexpr int kLimitMs = 45000; // far beyond anything below: only ends a run that hangs

// Serves any path as a page with that name as its title, and remembers who asked for what.
class Pages final {
public:
    struct Request {
        QString path;
        QString cookies;
    };

    ~Pages()
    {
        m_stop = true;
        if (m_thread.joinable())
            m_thread.join();
        if (m_fd >= 0)
            ::close(m_fd);
    }

    bool start()
    {
        m_fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_in addr {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t len = sizeof(addr);
        if (m_fd < 0 || ::bind(m_fd, reinterpret_cast<sockaddr const*>(&addr), sizeof(addr)) != 0
            || ::getsockname(m_fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0 || ::listen(m_fd, 64) != 0)
            return false;
        m_port = ntohs(addr.sin_port);
        m_thread = std::thread([this]() { run(); });
        return true;
    }

    QString url(QString const& name) const { return QStringLiteral("http://127.0.0.1:%1/%2").arg(m_port).arg(name); }

    int count(QString const& name) const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        int n = 0;
        for (Request const& r : m_requests)
            n += r.path == name ? 1 : 0;
        return n;
    }
    // The pages asked for, without the ones in `except`.
    QStringList others(QStringList const& except) const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        QStringList out;
        for (Request const& r : m_requests) {
            if (!except.contains(r.path))
                out.append(r.path);
        }
        return out;
    }
    QString cookiesOfLast(QString const& name) const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        QString out = QStringLiteral("(not asked for)");
        for (Request const& r : m_requests) {
            if (r.path == name)
                out = r.cookies;
        }
        return out;
    }
    void forget()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_requests.clear();
    }

private:
    void run()
    {
        while (!m_stop) {
            pollfd p { m_fd, POLLIN, 0 };
            if (::poll(&p, 1, 50) <= 0)
                continue;
            int const c = ::accept4(m_fd, nullptr, nullptr, SOCK_CLOEXEC);
            if (c < 0)
                continue;
            serve(c);
            ::close(c);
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
        QString const name = QString::fromLatin1(req.left(req.indexOf('\n')).trimmed().split(' ').value(1).mid(1));
        QString cookies;
        for (QByteArray const& line : req.split('\n')) {
            if (line.toLower().startsWith("cookie:"))
                cookies += QString::fromLatin1(line.mid(7).trimmed());
        }
        QByteArray extra;
        if (name == QStringLiteral("saved-active"))
            extra = "Set-Cookie: stays=signed-in; Path=/; Max-Age=86400; SameSite=Lax\r\n"
                    "Set-Cookie: session=signed-in; Path=/; SameSite=Lax\r\n";
        bool const page = name != QStringLiteral("favicon.ico");
        if (page) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_requests.append({ name, cookies });
        }
        QByteArray const body = "<!DOCTYPE html><html><head><title>" + name.toLatin1() + "</title></head><body>" + name.toLatin1() + "</body></html>";
        QByteArray const out = QByteArray(page ? "HTTP/1.1 200 OK" : "HTTP/1.1 404 Not Found")
            + "\r\nContent-Type: text/html\r\nCache-Control: no-store\r\nConnection: close\r\n" + extra
            + "Content-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body;
        qsizetype sent = 0;
        while (sent < out.size()) {
            ssize_t const n = ::send(c, out.constData() + sent, static_cast<size_t>(out.size() - sent), MSG_NOSIGNAL);
            if (n <= 0)
                break;
            sent += n;
        }
    }

    int m_fd { -1 };
    uint16_t m_port { 0 };
    std::atomic<bool> m_stop { false };
    std::thread m_thread;
    mutable std::mutex m_mutex;
    QVector<Request> m_requests;
};

bool waitUntil(std::function<bool()> const& pred, int ms)
{
    QElapsedTimer t;
    t.start();
    while (!pred()) {
        if (t.elapsed() > ms)
            return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(5);
    }
    return true;
}

// One start of Ravel that this gate watches.
class Shell final {
public:
    Shell(QProcessEnvironment const& env, QStringList const& arguments)
    {
        m_process.setProcessEnvironment(env);
        m_process.setProcessChannelMode(QProcess::MergedChannels);
        m_process.start(QCoreApplication::applicationFilePath(),
            QStringList { QStringLiteral("--verify-mini-ravel-start-child") } + arguments);
        m_process.waitForStarted(10000);
    }
    ~Shell()
    {
        if (m_process.state() != QProcess::NotRunning) {
            m_process.kill();
            m_process.waitForFinished(5000);
        }
    }

    QJsonObject const& state()
    {
        m_output += m_process.readAll();
        qsizetype const at = m_output.lastIndexOf(kStateMark);
        qsizetype const end = at < 0 ? -1 : m_output.indexOf('\n', at);
        // The newest line may still be on its way: then the one before it counts.
        qsizetype const from = end >= 0 || at <= 0 ? at : m_output.lastIndexOf(kStateMark, at - 1);
        if (from >= 0 && m_output.indexOf('\n', from) > 0) {
            qsizetype const start = from + static_cast<qsizetype>(qstrlen(kStateMark));
            m_state = QJsonDocument::fromJson(m_output.mid(start, m_output.indexOf('\n', start) - start)).object();
        }
        return m_state;
    }
    bool until(std::function<bool(QJsonObject const&)> const& pred)
    {
        bool met = false;
        waitUntil([&]() {
            met = pred(state());
            return met || m_process.state() == QProcess::NotRunning;
        }, kLimitMs);
        return met;
    }
    void tell(char const* order)
    {
        m_process.write(QByteArray(order) + "\n");
        m_process.waitForBytesWritten(2000);
    }
    // The exit code, or -1 for a shell that crashed or doesn't end.
    int ended()
    {
        waitUntil([&]() {
            state();
            return m_process.state() == QProcess::NotRunning;
        }, kLimitMs);
        state();
        return m_process.state() == QProcess::NotRunning && m_process.exitStatus() == QProcess::NormalExit ? m_process.exitCode() : -1;
    }
    void killNow()
    {
        ::kill(static_cast<pid_t>(m_process.processId()), SIGKILL);
        m_process.waitForFinished(5000);
    }
    QByteArray tail()
    {
        state();
        return m_output.right(3000);
    }
    bool warned()
    {
        state();
        return m_output.contains("QML warning");
    }

private:
    QProcess m_process;
    QByteArray m_output;
    QJsonObject m_state;
};

bool onlyMini(QJsonObject const& s)
{
    return s.value(QStringLiteral("mini")).toBool() && !s.value(QStringLiteral("main")).toBool();
}

QJsonObject savedTab(int id, QString const& url, QString const& space)
{
    return { { QStringLiteral("id"), id }, { QStringLiteral("title"), QUrl(url).path().mid(1) }, { QStringLiteral("url"), url },
        { QStringLiteral("isPinned"), false }, { QStringLiteral("isEssential"), false }, { QStringLiteral("groupId"), QString() },
        { QStringLiteral("splitGroupId"), QString() }, { QStringLiteral("workspaceId"), space },
        { QStringLiteral("lastActiveMs"), 1766000000000.0 + id }, { QStringLiteral("lastUsedMs"), 1766000000000.0 + id } };
}

// What must survive of a saved session: every tab with its place, the Spaces, the folders and the archive.
QJsonObject placesOf(QByteArray const& bytes)
{
    QJsonObject const root = QJsonDocument::fromJson(bytes).object();
    QJsonObject out;
    auto keep = [&](QString const& list, QStringList const& fields) {
        QJsonArray kept;
        for (QJsonValue const v : root.value(list).toArray()) {
            QJsonObject o;
            for (QString const& f : fields)
                o.insert(f, v.toObject().value(f));
            kept.append(o);
        }
        out.insert(list, kept);
    };
    keep(QStringLiteral("tabs"), { QStringLiteral("id"), QStringLiteral("url"), QStringLiteral("title"), QStringLiteral("isPinned"),
        QStringLiteral("isEssential"), QStringLiteral("groupId"), QStringLiteral("splitGroupId"), QStringLiteral("workspaceId") });
    keep(QStringLiteral("workspaces"), { QStringLiteral("id"), QStringLiteral("name") });
    keep(QStringLiteral("groups"), { QStringLiteral("id"), QStringLiteral("name") });
    keep(QStringLiteral("archivedTabs"), { QStringLiteral("url") });
    return out;
}

struct Scenario {
    QString name;
    QTemporaryDir dir { QStringLiteral("/tmp/rav304-XXXXXX") };
    QProcessEnvironment env;
    Pages pages;
    int checks { 0 };
    int failures { 0 };
    static inline std::mutex s_print;

    explicit Scenario(QString const& scenarioName)
        : name(scenarioName)
    {
        QDir const root(dir.path());
        for (char const* sub : { "home", "config/ravel", "state/ravel", "data", "cache", "run" })
            root.mkpath(QString::fromLatin1(sub));
        for (char const* sub : { "run", "state/ravel" })
            QFile::setPermissions(root.filePath(QString::fromLatin1(sub)), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        env = QProcessEnvironment::systemEnvironment();
        for (char const* var : { "RAVEL_NO_SESSION", "RAVEL_TEST_SANDBOX", "WAYLAND_DISPLAY", "DISPLAY", "DBUS_SESSION_BUS_ADDRESS" })
            env.remove(QString::fromLatin1(var));
        env.insert(QString::fromLatin1(kSandboxVar), dir.path());
        env.insert(QStringLiteral("HOME"), root.filePath(QStringLiteral("home")));
        env.insert(QStringLiteral("XDG_CONFIG_HOME"), root.filePath(QStringLiteral("config")));
        env.insert(QStringLiteral("XDG_STATE_HOME"), root.filePath(QStringLiteral("state")));
        env.insert(QStringLiteral("XDG_DATA_HOME"), root.filePath(QStringLiteral("data")));
        env.insert(QStringLiteral("XDG_CACHE_HOME"), root.filePath(QStringLiteral("cache")));
        env.insert(QStringLiteral("XDG_RUNTIME_DIR"), root.filePath(QStringLiteral("run")));
        env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
        env.insert(QStringLiteral("RAVEL_DISABLE_MPRIS"), QStringLiteral("1"));
        report(QStringLiteral("setup"), dir.isValid() && pages.start());
    }

    void report(QString const& what, bool ok, QString const& detail = {})
    {
        std::lock_guard<std::mutex> lock(s_print);
        ++checks;
        failures += ok ? 0 : 1;
        std::cout << "ravel-shell: verify-mini-ravel-start [" << name.toStdString() << "." << what.toStdString() << "] "
                  << (ok ? "PASS" : "FAIL") << (detail.isEmpty() ? "" : " (" + detail.toStdString() + ")") << "\n" << std::flush;
    }
    // Reports, and shows the shell's last words when it went wrong.
    void report(QString const& what, bool ok, Shell& shell)
    {
        report(what, ok);
        if (!ok) {
            std::lock_guard<std::mutex> lock(s_print);
            std::cout << shell.tail().toStdString() << "\n" << std::flush;
        }
    }

    QString sessionPath() const { return dir.filePath(QStringLiteral("state/ravel/session.json")); }
    QByteArray session() const
    {
        QFile f(sessionPath());
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    }
    // The file itself, so a rewrite with the same content shows too: saving puts a new file in its place.
    QString sessionFile() const
    {
        struct stat st {};
        if (::stat(QFile::encodeName(sessionPath()).constData(), &st) != 0)
            return QStringLiteral("none");
        return QStringLiteral("%1 %2.%3").arg(st.st_ino).arg(st.st_mtim.tv_sec).arg(st.st_mtim.tv_nsec);
    }
    void write(QString const& path, QByteArray const& bytes)
    {
        QFile f(dir.filePath(path));
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(bytes) != bytes.size())
            report(QStringLiteral("wrote-") + path, false);
    }
    void config(QByteArray const& toml) { write(QStringLiteral("config/ravel/config.toml"), toml); }

    // Two Spaces, an Essential, a tab in a folder, two side by side (one of them the active tab), a plain
    // tab, one in the other Space and one in the archive.
    QByteArray saveTabs(bool otherSpaceActive = false)
    {
        QString const home = QStringLiteral("default");
        QString const work = QStringLiteral("space-1");
        QJsonObject essential = savedTab(1, pages.url(QStringLiteral("saved-essential")), home);
        essential.insert(QStringLiteral("isEssential"), true);
        QJsonObject folder = savedTab(2, pages.url(QStringLiteral("saved-folder")), home);
        folder.insert(QStringLiteral("isPinned"), true);
        folder.insert(QStringLiteral("groupId"), QStringLiteral("group-1"));
        QJsonObject active = savedTab(3, pages.url(QStringLiteral("saved-active")), home);
        QJsonObject beside = savedTab(4, pages.url(QStringLiteral("saved-beside")), home);
        active.insert(QStringLiteral("splitGroupId"), QStringLiteral("split-1"));
        beside.insert(QStringLiteral("splitGroupId"), QStringLiteral("split-1"));
        auto space = [](QString const& id, QString const& spaceName, int last) {
            return QJsonObject { { QStringLiteral("id"), id }, { QStringLiteral("name"), spaceName }, { QStringLiteral("icon"), QStringLiteral("circle") },
                { QStringLiteral("accent"), QStringLiteral("#7aa2f7") }, { QStringLiteral("lastActiveTabId"), last },
                { QStringLiteral("profileKey"), QStringLiteral("default") } };
        };
        QJsonObject const root {
            { QStringLiteral("version"), 1 },
            { QStringLiteral("activeWorkspaceId"), otherSpaceActive ? work : home },
            { QStringLiteral("workspaces"), QJsonArray { space(home, QStringLiteral("Home"), 3), space(work, QStringLiteral("Work"), 6) } },
            { QStringLiteral("nextWorkspaceId"), 2 },
            { QStringLiteral("groups"), QJsonArray { QJsonObject { { QStringLiteral("id"), QStringLiteral("group-1") },
                { QStringLiteral("name"), QStringLiteral("Folder") }, { QStringLiteral("isPinned"), true }, { QStringLiteral("isExpanded"), true },
                { QStringLiteral("workspaceId"), home } } } },
            { QStringLiteral("splitGroups"), QJsonArray { QJsonObject { { QStringLiteral("id"), QStringLiteral("split-1") },
                { QStringLiteral("paneTabIds"), QJsonArray { 3, 4 } }, { QStringLiteral("paneRatios"), QJsonArray { 0.5, 0.5 } },
                { QStringLiteral("workspaceId"), home } } } },
            { QStringLiteral("tabs"), QJsonArray { essential, folder, active, beside, savedTab(5, pages.url(QStringLiteral("saved-plain")), home),
                savedTab(6, pages.url(QStringLiteral("saved-work")), work) } },
            { QStringLiteral("activeTabId"), otherSpaceActive ? 6 : 3 },
            { QStringLiteral("archivedTabs"), QJsonArray { QJsonObject { { QStringLiteral("archiveId"), QStringLiteral("archive-1") },
                { QStringLiteral("title"), QStringLiteral("Archived") }, { QStringLiteral("url"), pages.url(QStringLiteral("saved-archived")) },
                { QStringLiteral("workspaceId"), home }, { QStringLiteral("archivedAtMs"), 1766000000000.0 } } } },
        };
        QByteArray const bytes = QJsonDocument(root).toJson();
        write(QStringLiteral("state/ravel/session.json"), bytes);
        QFile::setPermissions(sessionPath(), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        config("[tabs]\n");
        return bytes;
    }

    // A second launch, exactly as the desktop does it. Its exit code, or -1.
    int launch(QStringList const& arguments = {})
    {
        QProcess p;
        p.setProcessEnvironment(env);
        p.setProcessChannelMode(QProcess::MergedChannels);
        p.start(QCoreApplication::applicationFilePath(), arguments);
        waitUntil([&]() { return p.state() == QProcess::NotRunning; }, kLimitMs);
        if (p.state() != QProcess::NotRunning) {
            p.kill();
            p.waitForFinished(5000);
            return -1;
        }
        return p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -1;
    }

    // Processes on this profile: the shell and every helper it started inherit the sandbox variable.
    int processes() const
    {
        QByteArray const mark = QByteArray(kSandboxVar) + '=' + dir.path().toUtf8() + '\0';
        int n = 0;
        for (QString const& pid : QDir(QStringLiteral("/proc")).entryList({ QStringLiteral("[1-9]*") }, QDir::Dirs)) {
            QFile f(QStringLiteral("/proc/%1/environ").arg(pid));
            if (f.open(QIODevice::ReadOnly) && (f.readAll() + '\0').contains(mark))
                ++n;
        }
        return n;
    }
    void nothingRuns(QString const& what)
    {
        bool const gone = waitUntil([&]() { return processes() == 0; }, 10000);
        report(what, gone && !QFileInfo::exists(dir.filePath(QStringLiteral("run/ravel/shell-handoff.sock"))),
            QStringLiteral("processes left: %1").arg(processes()));
    }

    static QStringList tabNames(QJsonObject const& state, bool loadedOnly = false)
    {
        QStringList out;
        for (QJsonValue const v : state.value(QStringLiteral("tabs")).toArray()) {
            QJsonObject const t = v.toObject();
            if (!loadedOnly || t.value(QStringLiteral("loaded")).toBool())
                out.append(QUrl(t.value(QStringLiteral("url")).toString()).path().mid(1));
        }
        out.sort();
        return out;
    }
    static QStringList savedNames(QStringList const& extra = {})
    {
        QStringList out { QStringLiteral("saved-active"), QStringLiteral("saved-beside"), QStringLiteral("saved-essential"),
            QStringLiteral("saved-folder"), QStringLiteral("saved-plain"), QStringLiteral("saved-work") };
        out += extra;
        out.sort();
        return out;
    }
};

// GOAL 1 and 5: only Mini Ravel, nothing else loads, and the saved session is the same file afterwards.
void closedAgain(Scenario& s)
{
    QByteArray const saved = s.saveTabs();
    QString const file = s.sessionFile();
    auto untouched = [&]() { return s.session() == saved && s.sessionFile() == file; };
    {
        Shell shell(s.env, { s.pages.url(QStringLiteral("link")) });
        bool const shown = shell.until([](QJsonObject const& st) {
            return onlyMini(st) && st.value(QStringLiteral("title")).toString() == QStringLiteral("link");
        });
        s.report(QStringLiteral("link-opens-only-mini-ravel"), shown && shell.state().value(QStringLiteral("standalone")).toBool(), shell);
        waitUntil([]() { return false; }, 1500); // time enough for saved tabs to load, and for a save to be written
        QJsonObject const st = shell.state();
        s.report(QStringLiteral("main-window-stays-hidden"), onlyMini(st));
        s.report(QStringLiteral("saved-tabs-known-but-asleep"), Scenario::tabNames(st) == Scenario::savedNames() && Scenario::tabNames(st, true).isEmpty(),
            Scenario::tabNames(st, true).join(QLatin1Char(' ')));
        s.report(QStringLiteral("only-the-link-was-asked-for"), s.pages.count(QStringLiteral("link")) == 1
                && s.pages.others({ QStringLiteral("link") }).isEmpty(), s.pages.others({ QStringLiteral("link") }).join(QLatin1Char(' ')));
        shell.tell("dismiss");
        s.report(QStringLiteral("closing-it-ends-ravel"), shell.ended() == 0 && !shell.warned(), shell);
    }
    s.nothingRuns(QStringLiteral("nothing-keeps-running"));
    s.report(QStringLiteral("session-same-file-after-closing"), untouched());
    {
        Shell shell(s.env, { s.pages.url(QStringLiteral("link")) });
        shell.until(onlyMini);
        shell.tell("close-mini");
        s.report(QStringLiteral("closed-at-once-by-the-desktop"), shell.ended() == 0 && untouched(), shell);
    }
    {
        auto titled = [](char const* name) {
            return [name](QJsonObject const& st) { return onlyMini(st) && st.value(QStringLiteral("title")).toString() == QLatin1String(name); };
        };
        Shell shell(s.env, { s.pages.url(QStringLiteral("link")) });
        shell.until(titled("link"));
        s.launch({ s.pages.url(QStringLiteral("link-2")) });
        bool const both = shell.until(titled("link-2"));
        shell.tell("dismiss");
        bool const firstStays = shell.until(titled("link"));
        shell.tell("dismiss");
        s.report(QStringLiteral("ravel-ends-with-the-last-of-two"), both && firstStays && shell.ended() == 0 && untouched(), shell);
    }
    {
        Shell shell(s.env, {});
        bool const up = shell.until([](QJsonObject const& st) {
            return st.value(QStringLiteral("main")).toBool() && Scenario::tabNames(st, true).size() >= 2;
        });
        QJsonObject const st = shell.state();
        s.report(QStringLiteral("plain-start-has-everything"), up && !st.value(QStringLiteral("mini")).toBool()
                && Scenario::tabNames(st) == Scenario::savedNames()
                && Scenario::tabNames(st, true) == QStringList({ QStringLiteral("saved-active"), QStringLiteral("saved-beside") }), shell);
        shell.tell("close-main");
        s.report(QStringLiteral("and-saves-everything"), shell.ended() == 0 && placesOf(s.session()) == placesOf(saved), shell);
    }
}

// GOAL 5: killed at any moment of such a start.
void killed(Scenario& s)
{
    QByteArray const saved = s.saveTabs();
    QString const file = s.sessionFile();
    for (int const after : { 50, 200, 400, 800, 1600 }) {
        {
            Shell shell(s.env, { s.pages.url(QStringLiteral("link")) });
            QThread::msleep(static_cast<unsigned long>(after));
            shell.killNow();
        }
        waitUntil([&]() { return s.processes() == 0; }, 10000);
        s.report(QStringLiteral("session-same-file-killed-after-%1-ms").arg(after), s.session() == saved && s.sessionFile() == file);
    }
    {
        Shell shell(s.env, { s.pages.url(QStringLiteral("link")) });
        bool const shown = shell.until([](QJsonObject const& st) { return onlyMini(st) && st.value(QStringLiteral("title")).toString() == QStringLiteral("link"); });
        waitUntil([]() { return false; }, 700);
        shell.killNow();
        s.report(QStringLiteral("session-same-file-killed-with-the-page-open"), shown && s.session() == saved && s.sessionFile() == file, shell);
    }
    Shell shell(s.env, {});
    bool const up = shell.until([](QJsonObject const& st) { return st.value(QStringLiteral("main")).toBool(); });
    s.report(QStringLiteral("plain-start-has-everything"), up && Scenario::tabNames(shell.state()) == Scenario::savedNames(), shell);
}

// GOAL 4: a dock click while only Mini Ravel is open.
void dockClick(Scenario& s)
{
    QByteArray const saved = s.saveTabs();
    QString const file = s.sessionFile();
    Shell shell(s.env, { s.pages.url(QStringLiteral("link")) });
    shell.until([](QJsonObject const& st) { return onlyMini(st) && st.value(QStringLiteral("title")).toString() == QStringLiteral("link"); });
    int const second = s.launch({ s.pages.url(QStringLiteral("link-2")) });
    bool const replaced = shell.until([](QJsonObject const& st) { return st.value(QStringLiteral("title")).toString() == QStringLiteral("link-2"); });
    s.report(QStringLiteral("next-link-still-only-mini-ravel"), second == 0 && replaced && onlyMini(shell.state()) && s.sessionFile() == file, shell);

    int const dock = s.launch();
    bool const full = shell.until([](QJsonObject const& st) {
        return st.value(QStringLiteral("main")).toBool() && Scenario::tabNames(st, true).size() >= 2;
    });
    QJsonObject const st = shell.state();
    s.report(QStringLiteral("full-ravel-comes-up"), dock == 0 && full && st.value(QStringLiteral("mini")).toBool()
            && !st.value(QStringLiteral("standalone")).toBool(), shell);
    s.report(QStringLiteral("with-the-whole-session"), Scenario::tabNames(st) == Scenario::savedNames());
    bool const loaded = waitUntil([&]() {
        return s.pages.count(QStringLiteral("saved-active")) == 1 && s.pages.count(QStringLiteral("saved-beside")) == 1;
    }, 20000);
    waitUntil([]() { return false; }, 500);
    QStringList const others = s.pages.others({ QStringLiteral("link"), QStringLiteral("link-2"), QStringLiteral("saved-active"), QStringLiteral("saved-beside") });
    s.report(QStringLiteral("and-loads-what-a-full-start-loads"), loaded && others.isEmpty(), others.join(QLatin1Char(' ')));
    shell.tell("dismiss");
    shell.until([](QJsonObject const& now) { return now.value(QStringLiteral("title")).toString() == QStringLiteral("link"); });
    shell.tell("dismiss"); // each link has a window of its own
    s.report(QStringLiteral("closing-mini-ravel-keeps-ravel"), shell.until([](QJsonObject const& now) {
        return now.value(QStringLiteral("main")).toBool() && !now.value(QStringLiteral("mini")).toBool();
    }), shell);
    shell.tell("close-main");
    s.report(QStringLiteral("everything-saved"), shell.ended() == 0 && placesOf(s.session()) == placesOf(saved) && !shell.warned(), shell);
}

// GOAL 4: Ctrl+O while only Mini Ravel is open.
void openAsTab(Scenario& s)
{
    QByteArray const saved = s.saveTabs();
    {
        Shell shell(s.env, { s.pages.url(QStringLiteral("link")) });
        shell.until([](QJsonObject const& st) { return onlyMini(st) && st.value(QStringLiteral("title")).toString() == QStringLiteral("link"); });
        shell.tell("open-as-tab");
        bool const full = shell.until([](QJsonObject const& st) {
            return st.value(QStringLiteral("main")).toBool() && !st.value(QStringLiteral("mini")).toBool();
        });
        waitUntil([]() { return false; }, 700);
        QJsonObject const st = shell.state();
        s.report(QStringLiteral("page-moves-into-full-ravel"), full && Scenario::tabNames(st) == Scenario::savedNames({ QStringLiteral("link") })
                && st.value(QStringLiteral("active")).toString() == s.pages.url(QStringLiteral("link")), shell);
        s.report(QStringLiteral("nothing-loaded-twice-or-for-nothing"), s.pages.count(QStringLiteral("link")) == 1
                && s.pages.others({ QStringLiteral("link") }).isEmpty(), s.pages.others({}).join(QLatin1Char(' ')));
        shell.tell("close-main");
        s.report(QStringLiteral("quits"), shell.ended() == 0 && !shell.warned(), shell);
    }
    QJsonObject now = placesOf(s.session());
    QJsonArray tabs = now.value(QStringLiteral("tabs")).toArray();
    bool linkSaved = false;
    for (qsizetype i = tabs.size() - 1; i >= 0; --i) {
        if (tabs.at(i).toObject().value(QStringLiteral("url")).toString() == s.pages.url(QStringLiteral("link"))) {
            tabs.removeAt(i);
            linkSaved = true;
        }
    }
    now.insert(QStringLiteral("tabs"), tabs);
    s.report(QStringLiteral("session-has-the-old-tabs-and-the-page"), linkSaved && now == placesOf(saved));
}

// GOAL 1 and 3: who still gets the full browser.
void fullStarts(Scenario& s)
{
    QString const link = s.pages.url(QStringLiteral("link"));
    auto full = [&](QString const& what, QByteArray const& toml, QStringList const& arguments, bool linkInTab, bool savedKept = true) {
        s.saveTabs();
        s.config(toml);
        Shell shell(s.env, arguments);
        bool const up = shell.until([](QJsonObject const& st) { return st.value(QStringLiteral("main")).toBool(); });
        QJsonObject const st = shell.state();
        QStringList const wanted = savedKept ? Scenario::savedNames(linkInTab ? QStringList { QStringLiteral("link") } : QStringList {})
                                             : QStringList { QStringLiteral("link") };
        s.report(what, up && !st.value(QStringLiteral("mini")).toBool() && Scenario::tabNames(st) == wanted
                && (!linkInTab || st.value(QStringLiteral("active")).toString() == link), shell);
        shell.tell("close-main");
        shell.ended();
    };
    full(QStringLiteral("setting-off"), "[peek]\nopen_external_links_in_peek = false\n", { link }, true);
    full(QStringLiteral("mini-ravel-off"), "[peek]\nenabled = false\n", { link }, true);
    full(QStringLiteral("several-links"), "[tabs]\n", { link, s.pages.url(QStringLiteral("link-2")) }, true);
    full(QStringLiteral("no-link"), "[tabs]\n", {}, false);
    full(QStringLiteral("fresh-session-asked-for"), "[tabs]\n", { QStringLiteral("--reset-session"), link }, true, false);
}

void refusedAndPeek(Scenario& s)
{
    QByteArray const saved = s.saveTabs();
    QString const file = s.sessionFile();
    for (QString const& target : { QStringLiteral("ravel://settings"), QStringLiteral("file:///etc/hostname"), QStringLiteral("/etc/hostname") })
        s.report(QStringLiteral("refused-as-before ") + target, s.launch({ target }) == 1 && s.sessionFile() == file);
    s.config("[peek]\nopen_external_links_in_peek = false\n");
    {
        Shell shell(s.env, { QStringLiteral("--peek"), s.pages.url(QStringLiteral("link")) });
        s.report(QStringLiteral("asked-for-mini-ravel-by-name"), shell.until(onlyMini), shell);
        shell.tell("dismiss");
        s.report(QStringLiteral("and-the-session-stays-too"), shell.ended() == 0 && s.session() == saved && s.sessionFile() == file, shell);
    }
    // Something really changed the saved tabs while only Mini Ravel was open: that is kept.
    s.config("[tabs]\n");
    {
        Shell shell(s.env, { s.pages.url(QStringLiteral("link")) });
        shell.until(onlyMini);
        shell.tell("add-tab");
        shell.until([](QJsonObject const& st) { return Scenario::tabNames(st).size() == 7; });
        shell.tell("dismiss");
        s.report(QStringLiteral("a-real-change-is-saved"), shell.ended() == 0
                && placesOf(s.session()).value(QStringLiteral("tabs")).toArray().size() == 7 && s.session().contains("saved-work"), shell);
    }
}

// GOAL 7: the logins of the last active Space.
void logins(Scenario& s)
{
    s.saveTabs();
    {
        Shell shell(s.env, {}); // its active tab, saved-active, signs in
        shell.until([](QJsonObject const& st) { return st.value(QStringLiteral("activeTitle")).toString() == QStringLiteral("saved-active"); });
        waitUntil([]() { return false; }, 300);
        shell.tell("close-main");
        s.report(QStringLiteral("signed-in-with-the-full-ravel"), shell.ended() == 0 && s.pages.count(QStringLiteral("saved-active")) == 1, shell);
    }
    auto cookiesSent = [&](bool wantPrivate) {
        s.pages.forget();
        Shell shell(s.env, { s.pages.url(QStringLiteral("check")) });
        bool const shown = shell.until([](QJsonObject const& st) { return onlyMini(st) && st.value(QStringLiteral("title")).toString() == QStringLiteral("check"); });
        s.report(wantPrivate ? QStringLiteral("sandboxed-page-is-private") : QStringLiteral("shared-page-is-not-private"),
            shown && shell.state().value(QStringLiteral("private")).toBool() == wantPrivate, shell);
        shell.tell("dismiss");
        shell.ended();
        return s.pages.cookiesOfLast(QStringLiteral("check"));
    };
    QString const shared = cookiesSent(false);
    s.report(QStringLiteral("shared-space-is-signed-in"), shared.contains(QStringLiteral("stays=signed-in")) && shared.contains(QStringLiteral("session=signed-in")), shared);
    s.saveTabs(/*otherSpaceActive=*/true);
    s.config("[automation.spaces.space-1]\nlogins = \"sandboxed\"\n");
    QString const sandboxed = cookiesSent(true);
    s.report(QStringLiteral("sandboxed-space-stays-signed-out"), sandboxed.isEmpty(), sandboxed);
}

// GOAL 3: no profile at all.
void firstRun(Scenario& s)
{
    {
        Shell shell(s.env, { s.pages.url(QStringLiteral("link")) });
        bool const shown = shell.until([](QJsonObject const& st) { return onlyMini(st) && st.value(QStringLiteral("title")).toString() == QStringLiteral("link"); });
        s.report(QStringLiteral("only-mini-ravel-and-no-welcome"), shown && !shell.state().value(QStringLiteral("welcome")).toBool(), shell);
        shell.tell("change-a-setting"); // writes a config.toml, which alone would mean "has used Ravel before"
        waitUntil([]() { return false; }, 700);
        shell.tell("dismiss");
        s.report(QStringLiteral("closes"), shell.ended() == 0 && s.session().isEmpty(), shell);
    }
    s.report(QStringLiteral("the-setting-was-saved"), QFileInfo::exists(s.dir.filePath(QStringLiteral("config/ravel/config.toml"))));
    Shell shell(s.env, {});
    s.report(QStringLiteral("welcome-comes-with-the-next-plain-start"), shell.until([](QJsonObject const& st) {
        return st.value(QStringLiteral("main")).toBool() && st.value(QStringLiteral("welcome")).toBool();
    }), shell);
}

void firstRunThenDock(Scenario& s)
{
    Shell shell(s.env, { s.pages.url(QStringLiteral("link")) });
    shell.until(onlyMini);
    int const dock = s.launch();
    s.report(QStringLiteral("welcome-comes-with-the-main-window"), dock == 0 && shell.until([](QJsonObject const& st) {
        return st.value(QStringLiteral("main")).toBool() && st.value(QStringLiteral("welcome")).toBool()
            && st.value(QStringLiteral("startPage")).toString() == QStringLiteral("resting");
    }), shell);
}

// GOAL 5: a damaged session.json is still repaired from its backup, and the person still hears about it.
void damaged(Scenario& s)
{
    QByteArray const saved = s.saveTabs();
    QFile::copy(s.sessionPath(), SessionStore::lastGoodBackupPath(s.sessionPath()));
    s.write(QStringLiteral("state/ravel/session.json"), saved.left(saved.size() / 2));
    Shell shell(s.env, { s.pages.url(QStringLiteral("link")) });
    shell.until(onlyMini);
    waitUntil([]() { return false; }, 700);
    s.report(QStringLiteral("repaired-from-the-backup"), placesOf(s.session()) == placesOf(saved), shell);
    s.launch();
    s.report(QStringLiteral("said-once-the-main-window-is-there"), shell.until([](QJsonObject const& st) {
        return st.value(QStringLiteral("main")).toBool() && st.value(QStringLiteral("toast")).toString().contains(QStringLiteral("restored from a backup"));
    }) && Scenario::tabNames(shell.state()) == Scenario::savedNames(), shell);
}

} // namespace

bool miniRavelStartSandboxOk(QString* why)
{
    QFileInfo const info(qEnvironmentVariable(kSandboxVar).trimmed());
    QString const root = info.isDir() && info.isAbsolute() ? info.canonicalFilePath() + QLatin1Char('/') : QString();
    for (char const* var : { "XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR", "HOME" }) {
        QString const value = QFileInfo(qEnvironmentVariable(var)).canonicalFilePath();
        if (root.isEmpty() || value.isEmpty() || !(value + QLatin1Char('/')).startsWith(root)) {
            if (why)
                *why = QStringLiteral("%1 is not inside %2; this mode only runs as a child of --verify-mini-ravel-start")
                           .arg(QString::fromLatin1(var), QString::fromLatin1(kSandboxVar));
            return false;
        }
    }
    return true;
}

bool runVerifyMiniRavelStartChild(VerifyContext& ctx)
{
    auto* window = qobject_cast<QQuickWindow*>(ctx.engine->rootObjects().first());
    auto* first = window ? window->findChild<QQuickWindow*>(QStringLiteral("peekWindow")) : nullptr;
    auto* tabs = window ? window->findChild<TabManager*>(QStringLiteral("tabManager")) : nullptr;
    auto* toast = window ? window->findChild<QObject*>(QStringLiteral("actionToastBanner")) : nullptr;
    if (!first || !tabs || !toast)
        return false;
    // The Mini Ravel that opened last: a link has a window of its own (RAV-305).
    auto openMini = [window, first]() {
        auto* last = first;
        for (auto* w : window->findChildren<QQuickWindow*>(QStringLiteral("miniRavelWindow")))
            if (w->isVisible())
                last = w;
        return last;
    };

    auto* timer = new QTimer(window);
    QObject::connect(timer, &QTimer::timeout, window, [=, last = QByteArray()]() mutable {
        auto* const mini = openMini();
        QJsonArray list;
        for (int i = 0; i < tabs->rowCount(); ++i) {
            auto const* tab = tabs->tabAt(i);
            if (tab->miniRavelLink)
                continue;
            list.append(QJsonObject { { QStringLiteral("url"), tab->url }, { QStringLiteral("loaded"), tab->isLoaded || tab->webView } });
        }
        auto const* active = tabs->tabById(tabs->activeTabId());
        QJsonObject const state {
            { QStringLiteral("main"), window->isVisible() },
            { QStringLiteral("mini"), mini->isVisible() },
            { QStringLiteral("standalone"), mini->property("standaloneMode").toBool() },
            { QStringLiteral("title"), mini->property("currentTitle").toString() },
            { QStringLiteral("private"), mini->property("peekPrivateSession").toBool() },
            { QStringLiteral("tabs"), list },
            { QStringLiteral("active"), active ? active->url : QString() },
            { QStringLiteral("activeTitle"), active && active->webView ? active->title : QString() },
            { QStringLiteral("startPage"), tabs->property("startPageState").toString() },
            { QStringLiteral("welcome"), OnboardingManager::instance()->isOpen() },
            { QStringLiteral("toast"), toast->property("showing").toBool() ? toast->property("message").toString() : QString() },
        };
        QByteArray const line = QJsonDocument(state).toJson(QJsonDocument::Compact);
        if (line != last)
            std::cout << kStateMark << line.toStdString() << "\n" << std::flush;
        last = line;
    });
    timer->start(20);

    auto* orders = new QSocketNotifier(STDIN_FILENO, QSocketNotifier::Read, window);
    QObject::connect(orders, &QSocketNotifier::activated, window, [=]() {
        char buf[256];
        ssize_t const n = ::read(STDIN_FILENO, buf, sizeof(buf));
        if (n <= 0) {
            orders->setEnabled(false);
            return;
        }
        for (QByteArray const& order : QByteArray(buf, n).split('\n')) {
            auto* const mini = openMini();
            if (order == "dismiss") // Ctrl+W, Escape and the close button
                QMetaObject::invokeMethod(mini, "dismissPeek");
            else if (order == "close-mini") // the desktop closes the window
                mini->close();
            else if (order == "close-main")
                window->close();
            else if (order == "open-as-tab") // Ctrl+O
                QMetaObject::invokeMethod(mini, "promoteToSpace", Q_ARG(QVariant, mini->property("activeSpaceId")));
            else if (order == "add-tab")
                tabs->createTabInWorkspace(QStringLiteral("space-1"), QStringLiteral("http://127.0.0.1:9/added"), false);
            else if (order == "change-a-setting")
                RavelConfig::instance()->setPeekNewTabLinks(!RavelConfig::instance()->peekNewTabLinks());
        }
    });
    return true;
}

int runVerifyMiniRavelStart()
{
    struct Entry {
        QString name;
        void (*body)(Scenario&);
    };
    QVector<Entry> const entries {
        { QStringLiteral("closed-again"), closedAgain },
        { QStringLiteral("killed"), killed },
        { QStringLiteral("dock-click"), dockClick },
        { QStringLiteral("open-as-tab"), openAsTab },
        { QStringLiteral("full-starts"), fullStarts },
        { QStringLiteral("refused-and-peek"), refusedAndPeek },
        { QStringLiteral("logins"), logins },
        { QStringLiteral("first-run"), firstRun },
        { QStringLiteral("first-run-then-dock"), firstRunThenDock },
        { QStringLiteral("damaged"), damaged },
    };
    std::atomic<int> checks { 0 };
    std::atomic<int> failures { 0 };
    std::atomic<int> next { 0 };
    // A few at a time: every start brings its own engine helpers.
    std::vector<std::thread> threads;
    for (int i = 0; i < 4; ++i) {
        threads.emplace_back([&]() {
            QEventLoop loop; // gives this thread an event dispatcher, for its child processes
            for (int at = next++; at < entries.size(); at = next++) {
                Scenario scenario(entries.at(at).name);
                if (scenario.failures == 0)
                    entries.at(at).body(scenario);
                checks += scenario.checks;
                failures += scenario.failures;
            }
        });
    }
    for (std::thread& thread : threads)
        thread.join();
    if (failures > 0) {
        std::cerr << "ravel-shell: verify-mini-ravel-start FAILED (" << failures << " of " << checks << " check(s) failed)\n";
        return 1;
    }
    std::cout << "ravel-shell: verify-mini-ravel-start OK (" << checks << "/" << checks << " checks passed)\n";
    return 0;
}

} // namespace Ravel

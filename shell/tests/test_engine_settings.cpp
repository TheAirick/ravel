// RAV-383: Ravel's changes to Ladybird's settings, through engine/EngineSettings.h, on whichever engine this is built with.
//
// 1. The four calls on a settings file by themselves: what is saved, what isn't, and that nothing else changes.
// 2. A browser started on a profile whose saved settings allow everything Ravel turns off. Crash reports, update checks
//    and filter list downloads must be off before anything starts, and no name may be looked up. All lookups go to a
//    server in this test that knows no name, so nothing here can reach a real site; the last check turns the daily list
//    updates on, as a person can, to show that the server does see a download.

#include "engine/ContentBlockerBridge.h"
#include "engine/EngineSettings.h"
#include "engine/RavelWebApplication.h"

#include <AK/Vector.h>
#include <LibCore/EventLoop.h>
#include <LibMain/Main.h>
#include <LibWebView/Settings.h>

#include <QByteArray>
#include <QByteArrayList>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QThread>

#include <arpa/inet.h>
#include <atomic>
#include <cstring>
#include <functional>
#include <iostream>
#include <mutex>
#include <netinet/in.h>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void expect(bool ok, char const* what)
{
    ++g_checks;
    if (!ok)
        ++g_failures;
    std::cout << (ok ? "PASS: " : "FAIL: ") << what << '\n' << std::flush;
}

// Everything Ravel turns off is on here, next to choices that must survive.
QByteArray const kSavedSettings = R"({
    "restorePreviousSession": true,
    "crashReportSending": "ask",
    "backgroundNetworking": { "enabled": true, "features": { "contentBlockerSubscriptionUpdates": true, "updateChecks": true } },
    "contentBlockers": {
        "enabled": true,
        "disabledSites": ["old.example"],
        "builtInLists": { "easyList": true, "easyPrivacy": true, "easyListCookie": true, "fanboySocial": true },
        "customSubscriptions": [{ "identifier": "list-mine", "enabled": true, "url": "https://lists.example/mine.txt" }],
        "customFilters": "||mine.example^"
    },
    "content": { "defaultZoomLevelFactor": 1.1, "zoomPerHost": { "zoomed.example": 1.3333333333333333 } },
    "searchEngine": { "engine": "Mine", "custom": [{ "name": "Mine", "url": "https://search.example/?q=%s" }] },
    "tabs": { "discardHiddenTabsAfterMinutes": 45 }
})";

QByteArray contentsOf(QString const& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

void write(QString const& path, QByteArray const& bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        expect(false, "test setup: write a file");
}

ByteString akPath(QString const& path)
{
    QByteArray const bytes = QFile::encodeName(path);
    return ByteString(bytes.constData(), static_cast<size_t>(bytes.size()));
}

JsonObject parse(QByteArray const& bytes)
{
    auto json = JsonValue::from_string(AK::StringView(bytes.constData(), static_cast<size_t>(bytes.size())));
    return !json.is_error() && json.value().is_object() ? json.value().as_object() : JsonObject {};
}

// The object at a path of names, or an empty one.
JsonObject at(JsonObject json, std::initializer_list<AK::StringView> names)
{
    for (auto name : names) {
        auto const next = json.get_object(name);
        if (!next.has_value())
            return {};
        JsonObject copy = *next;
        json = move(copy);
    }
    return json;
}

bool keepsOwnChoices(JsonObject const& json)
{
    auto const text = json.serialized();
    auto const zoom = at(json, { "content"sv, "zoomPerHost"sv }).get_double_with_precision_loss("zoomed.example"sv);
    return zoom.has_value() && *zoom == 1.3333333333333333
        && at(json, { "searchEngine"sv }).get_string("engine"sv) == "Mine"sv
        && at(json, { "tabs"sv }).get_integer<u32>("discardHiddenTabsAfterMinutes"sv) == 45u
        && at(json, { "contentBlockers"sv }).get_string("customFilters"sv) == "||mine.example^"sv
        && text.bytes_as_string_view().contains("https://lists.example/mine.txt"sv);
}

bool isLocked(JsonObject const& json)
{
    auto const features = at(json, { "backgroundNetworking"sv, "features"sv });
    return json.get_string("crashReportSending"sv) == "never"sv
        && at(json, { "backgroundNetworking"sv }).get_bool("enabled"sv) == false
        && features.get_bool("contentBlockerSubscriptionUpdates"sv) == false
#if defined(LADYBIRD_HAS_UPDATE_CHECK)
        && features.get_bool("updateChecks"sv) == false
#endif
        ;
}

struct Heard final : public WebView::SettingsObserver {
    explicit Heard(WebView::Settings& settings)
        : WebView::SettingsObserver(settings)
    {
    }
    void crash_report_sending_changed() override { ++crash; }
    void background_networking_settings_changed() override { ++background; }
    void content_blocker_settings_changed() override { ++blockers; }
    void content_settings_changed() override { ++others; }
    void search_engine_settings_changed() override { ++others; }
    void tab_settings_changed() override { ++others; }
    void dns_settings_changed() override { ++dns; }

    int crash { 0 };
    int background { 0 };
    int blockers { 0 };
    int others { 0 };
    int dns { 0 };
};

void testSettingsFile(QString const& path)
{
    write(path, kSavedSettings);
    auto settings = WebView::Settings::create(akPath(path));
    Heard heard { settings };
    expect(keepsOwnChoices(Ravel::EngineSettings::read(settings)), "read: gives what the file has");
    expect(settings.crash_report_sending() == WebView::CrashReportSending::AskMe && settings.automatic_filter_list_updates_allowed(),
        "read: this file allows crash reports and list downloads, so the locks below do something");

    // Not saved: a whole new set of settings.
    JsonObject json = Ravel::EngineSettings::read(settings);
    JsonObject blockers = at(json, { "contentBlockers"sv });
    blockers.set("enabled"sv, false);
    json.set("contentBlockers"sv, move(blockers));
    Ravel::EngineSettings::replace_unsaved(settings, json);
    expect(!settings.content_blocker_enabled() && heard.blockers == 1, "replace_unsaved: is used at once and reported");
    expect(contentsOf(path) == kSavedSettings, "replace_unsaved: leaves the file alone");
    expect(keepsOwnChoices(Ravel::EngineSettings::read(settings)) && heard.others == 0 && heard.background == 0 && heard.dns == 0,
        "replace_unsaved: changes nothing else, not even the last digit of a zoom level");

    // Not saved: the lookup server of a test or of the command line.
    Ravel::EngineSettings::use_dns_server(settings, WebView::DNSOverUDP { .server_address = "127.0.0.1", .port = 5353, .validate_dnssec_locally = false });
    auto const* server = settings.dns_settings().get_pointer<WebView::DNSOverUDP>();
    expect(server && server->server_address == "127.0.0.1"sv && server->port == 5353 && heard.dns == 1, "use_dns_server: is used at once and reported");
    expect(contentsOf(path) == kSavedSettings, "use_dns_server: leaves the file alone");

    // Saved: single members, also within objects.
    JsonObject const locks = parse(R"({"crashReportSending":"never","backgroundNetworking":{"features":{"contentBlockerSubscriptionUpdates":false}}})");
    Ravel::EngineSettings::change(settings, locks);
    JsonObject const saved = parse(contentsOf(path));
    expect(settings.crash_report_sending() == WebView::CrashReportSending::NeverSend && !settings.automatic_filter_list_updates_allowed()
            && heard.crash == 1 && heard.background == 1,
        "change: is used at once and reported once");
    expect(saved.get_string("crashReportSending"sv) == "never"sv
            && at(saved, { "backgroundNetworking"sv, "features"sv }).get_bool("contentBlockerSubscriptionUpdates"sv) == false,
        "change: is saved");
    expect(settings.background_networking_enabled() && at(saved, { "backgroundNetworking"sv }).get_bool("enabled"sv) == true && keepsOwnChoices(saved)
            && heard.others == 0,
        "change: leaves the members it doesn't name as they are");

    QFile::remove(path);
    Ravel::EngineSettings::change(settings, locks);
    expect(!QFile::exists(path) && heard.crash == 1 && heard.background == 1, "change: does nothing when the settings are like that already");
}

// Answers every lookup with "no such name", and remembers the names.
class LookupServer {
public:
    bool start()
    {
        m_fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        sockaddr_in address {};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t length = sizeof(address);
        if (m_fd < 0 || ::bind(m_fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0
            || ::getsockname(m_fd, reinterpret_cast<sockaddr*>(&address), &length) != 0)
            return false;
        m_port = ntohs(address.sin_port);
        m_thread = std::thread([this] { loop(); });
        return true;
    }

    ~LookupServer()
    {
        m_stop = true;
        if (m_thread.joinable())
            m_thread.join();
        if (m_fd >= 0)
            ::close(m_fd);
    }

    uint16_t port() const { return m_port; }

    QByteArrayList names() const
    {
        std::lock_guard const lock(m_mutex);
        return m_names;
    }

private:
    void loop()
    {
        while (!m_stop) {
            pollfd pfd { m_fd, POLLIN, 0 };
            if (::poll(&pfd, 1, 100) <= 0)
                continue;
            char buffer[1500];
            sockaddr_in from {};
            socklen_t fromLength = sizeof(from);
            ssize_t const size = ::recvfrom(m_fd, buffer, sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&from), &fromLength);
            if (size < 17)
                continue;
            QByteArray const query(buffer, size);
            QByteArray name;
            qsizetype at = 12;
            while (at < query.size() && query[at] != 0) {
                auto const length = static_cast<quint8>(query[at]);
                name += (name.isEmpty() ? "" : ".") + query.mid(at + 1, length);
                at += 1 + length;
            }
            {
                std::lock_guard const lock(m_mutex);
                m_names.append(name.toLower());
            }
            QByteArray const reply = query.left(2) + QByteArray::fromHex("81830001000000000000") + query.mid(12, at + 5 - 12);
            ::sendto(m_fd, reply.constData(), static_cast<size_t>(reply.size()), 0, reinterpret_cast<sockaddr*>(&from), fromLength);
        }
    }

    int m_fd { -1 };
    uint16_t m_port { 0 };
    std::atomic<bool> m_stop { false };
    std::thread m_thread;
    mutable std::mutex m_mutex;
    QByteArrayList m_names;
};

bool pumpUntil(std::function<bool()> const& done, int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    while (!done() && timer.elapsed() < timeoutMs) {
        Core::EventLoop::current().pump(Core::EventLoop::WaitMode::PollForEvents);
        QThread::msleep(5);
    }
    return done();
}

void testBrowser(QString const& root)
{
    QString const settingsPath = root + QStringLiteral("/profile/config/Settings.json");
    QDir().mkpath(root + QStringLiteral("/profile/config"));
    write(settingsPath, kSavedSettings);

    // The lists Ravel comes with, much older than a day, so that a daily update would replace them at once.
    QString const lists = root + QStringLiteral("/lists");
    QDir().mkpath(lists);
    for (char const* name : { "easyList.txt", "easyPrivacy.txt", "easyListCookie.txt" })
        write(lists + QLatin1Char('/') + QLatin1String(name), "[Adblock Plus 2.0]\n||ads.example^\n");
    write(lists + QStringLiteral("/manifest.json"), R"({"rev":"test","commit_date":"2026-01-01T00:00:00Z"})");
    qputenv("RAVEL_CONTENT_BLOCKER_LISTS_DIR", QFile::encodeName(lists));

    LookupServer lookups;
    expect(lookups.start(), "test setup: a lookup server on this machine");

    auto libexec = Ravel::RavelWebApplication::resolve_ladybird_libexec_dir();
    if (libexec.is_error()) {
        expect(false, "test setup: find the engine's helpers");
        return;
    }
    std::vector<std::string> arguments { "ravel-engine-settings-tests", "--profile-path", (root + QStringLiteral("/profile")).toStdString(),
        "--dns-server", "127.0.0.1", "--dns-port", std::to_string(lookups.port()) };
    std::vector<char*> argv;
    Vector<AK::StringView> views;
    for (auto& argument : arguments) {
        argv.push_back(argument.data());
        views.append(AK::StringView(argument.data(), argument.size()));
    }
    auto app_or_error = Ravel::RavelWebApplication::create(
        Main::Arguments { .argc = static_cast<int>(argv.size()), .argv = argv.data(), .strings = views.span() },
        libexec.release_value(),
        Ravel::RavelWebApplication::EventLoopMode::NativeHeadless,
        Ravel::RavelWebApplication::ProcessCoordination::Isolated,
        Ravel::RavelWebApplication::RestoreSessionCookies::No);
    if (app_or_error.is_error()) {
        expect(false, "test setup: start the engine");
        return;
    }
    auto app = app_or_error.release_value();
    auto& settings = WebView::Application::settings();

    // ---- Startup ----
    JsonObject const atStart = parse(contentsOf(settingsPath));
    expect(isLocked(Ravel::EngineSettings::read(settings)) && settings.crash_report_sending() == WebView::CrashReportSending::NeverSend
            && !settings.automatic_filter_list_updates_allowed(),
        "startup: crash reports, update checks and list downloads are off, whatever was saved");
#if defined(LADYBIRD_HAS_UPDATE_CHECK)
    expect(!settings.automatic_update_checks_allowed(), "startup: the engine doesn't look for updates of itself");
#endif
    expect(isLocked(atStart), "startup: and saved as off");
    expect(!settings.restore_previous_session() && atStart.get_bool("restorePreviousSession"sv) == false,
        "startup: Ravel's own choice whether to restore the session is used and saved");
    expect(keepsOwnChoices(atStart) && keepsOwnChoices(Ravel::EngineSettings::read(settings)), "startup: everything else in the settings is kept");
    pumpUntil([] { return false; }, 1500);
    expect(lookups.names().isEmpty(), "startup: nothing is looked up, so nothing is downloaded or sent");

    // ---- Ravel's ad blocking: used, not saved ----
    QByteArray const savedBefore = contentsOf(settingsPath);
    {
        Heard heard { settings };
        Ravel::RavelConfig::PrivacySettings policy;
        policy.allowedSites = { QStringLiteral("allowed.example") };
        auto const isOn = [&](AK::StringView list) { return settings.content_blocker_list(list).has_value() && settings.content_blocker_list(list)->enabled; };

        Ravel::ContentBlockerBridge::applyPolicy(*app, policy);
        expect(settings.content_blocker_enabled() && isOn("easyList"sv) && isOn("easyPrivacy"sv) && isOn("easyListCookie"sv),
            "ad blocking: Ravel's three lists are on");
        expect(!isOn("fanboySocial"sv) && settings.content_blocker_list("fanboySocial"sv).has_value(), "ad blocking: Ladybird's other lists are off");
        expect(!settings.content_blocker_enabled_for_site("allowed.example"sv) && settings.content_blocker_enabled_for_site("old.example"sv),
            "ad blocking: only the sites the person allowed are left alone");
        // The new list files are only read when blocking goes off and on, so that happens in between.
        expect(heard.blockers == 2 && app->has_content_blocking_rules(), "ad blocking: new list files are loaded");

        policy.hideCookiePopups = false;
        Ravel::ContentBlockerBridge::applyPolicy(*app, policy);
        expect(isOn("easyList"sv) && !isOn("easyListCookie"sv) && heard.blockers == 3, "ad blocking: one list can be turned off");

        QFile::remove(root + QStringLiteral("/profile/data/ContentBlocking/Lists/easyList.txt"));
        Ravel::ContentBlockerBridge::applyPolicy(*app, policy);
        expect(settings.content_blocker_enabled() && isOn("easyList"sv) && heard.blockers == 5, "ad blocking: a list file that was missing is loaded again");
        expect(heard.others == 0 && heard.dns == 0 && heard.crash == 0 && heard.background == 0
                && isLocked(Ravel::EngineSettings::read(settings)) && keepsOwnChoices(Ravel::EngineSettings::read(settings)),
            "ad blocking: nothing else changes");
    }
    expect(contentsOf(settingsPath) == savedBefore, "ad blocking: none of this is saved in the engine's own settings, not even for a moment");

    // ---- Changes while the browser runs are undone, and saved as undone ----
    for (AK::StringView change : {
             R"({"crashReportSending":"ask"})"sv,
             R"({"backgroundNetworking":{"enabled":true}})"sv,
             R"({"backgroundNetworking":{"features":{"contentBlockerSubscriptionUpdates":true}}})"sv,
#if defined(LADYBIRD_HAS_UPDATE_CHECK)
             R"({"backgroundNetworking":{"features":{"updateChecks":true}}})"sv,
#endif
         }) {
        Heard heard { settings };
        Ravel::EngineSettings::change(settings, MUST(JsonValue::from_string(change)).as_object());
        std::cout << "      " << std::string(change.characters_without_null_termination(), change.length()) << '\n';
        expect(heard.crash + heard.background == 2, "while running: the engine took the change, and Ravel's undoing of it");
        expect(isLocked(Ravel::EngineSettings::read(settings)) && isLocked(parse(contentsOf(settingsPath))), "while running: it is off again, also in the file");
    }
    pumpUntil([] { return false; }, 1000);
    expect(lookups.names().isEmpty(), "while running: still nothing is looked up");

    // ---- The one exception: the person turns on daily list updates ----
    app->set_filter_list_updates_allowed(true);
    expect(settings.automatic_filter_list_updates_allowed(), "daily list updates: on when the person asks for them");
#if defined(LADYBIRD_HAS_UPDATE_CHECK)
    expect(!settings.automatic_update_checks_allowed(), "daily list updates: still no update checks of the engine");
#endif
    expect(pumpUntil([&] { return lookups.names().contains("easylist.to"); }, 15000), "daily list updates: the download is seen here, so the checks above would have seen one too");
    app->set_filter_list_updates_allowed(false);
    expect(isLocked(Ravel::EngineSettings::read(settings)) && isLocked(parse(contentsOf(settingsPath))), "daily list updates: off again, also in the file");
    pumpUntil([] { return false; }, 500);
    auto const seen = lookups.names();
    pumpUntil([] { return false; }, 1500);
    expect(lookups.names() == seen, "daily list updates: once off, no further list is looked up");
    expect(!seen.contains("download.ladybird.org"), "daily list updates: the engine never looked for updates of itself");
    for (auto const& name : seen)
        std::cout << "      looked up: " << name.toStdString() << '\n';
}

}

int main(int argc, char* argv[])
{
    QTemporaryDir root;
    if (!root.isValid())
        return 1;
    // Nothing here may touch the profile of whoever runs it.
    qputenv("HOME", QFile::encodeName(root.path()));
    for (char const* name : { "CONFIG", "DATA", "STATE", "CACHE" })
        qputenv((QByteArray("XDG_") + name + "_HOME").constData(), QFile::encodeName(root.path() + QLatin1Char('/') + QString::fromLatin1(name).toLower()));

    QCoreApplication qtApp(argc, argv);
    testSettingsFile(root.filePath(QStringLiteral("Settings.json")));
    testBrowser(root.path());

    if (g_failures > 0) {
        std::cerr << "ravel-engine-settings-tests FAILED (" << g_failures << "/" << g_checks << " failed)\n";
        return 1;
    }
    std::cout << "ravel-engine-settings-tests OK (" << g_checks << "/" << g_checks << " checks passed)\n";
    return 0;
}

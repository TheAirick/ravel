#include "automation/AgentBridgeService.h"
#include "automation/AuthReadPolicy.h"
#include "automation/AuthReadService.h"
#include "automation/AutomationServer.h"
#include "automation/UploadPolicy.h"
#include "config/HostEnvironment.h"
#include "config/RavelConfig.h"
#include "credentials/CredentialManager.h"
#include "engine/CrashLogStore.h"
#include "engine/RavelWebApplication.h"
#include "engine/RavelWebViewItem.h"
#include "engine/StringUtils.h"
#include <LibWebView/ViewImplementation.h>
#include "lifecycle/TabLifecycleManager.h"
#include "model/DownloadGuard.h"
#include "model/TabManager.h"
#include "verify/LoopbackVerifyHttpServer.h"
#include "verify/VerifyContext.h"
#include "verify/VerifyGates.h"
#include "verify/VerifyHelpers.h"

#include <QAccessible>
#include <QAccessibleInterface>
#include <QApplication>
#include <QBuffer>
#include <QByteArray>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QScopedValueRollback>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QIODevice>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QList>
#include <QMouseEvent>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlExpression>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QStringLiteral>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QVector>

#include <atomic>
#include <csignal>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <thread>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace Ravel {

// Advance only this grant past its deadline. Leave the UI timer pending so
// dispatch and reply delivery must each independently notice expiry.
struct AutomationGrantVerify {
    static bool expire(TabManager& tabs, QString const& target)
    {
        auto grant = tabs.m_grants.find(target);
        if (grant == tabs.m_grants.end() || !grant->deadline)
            return false;
        grant->deadline = TabManager::bootTimeMs() - 1;
        return true;
    }
};

namespace {

// Each invocation owns its child so an MCP session can stay open across CLI calls.
struct BridgeCliProcess {
    QProcess process;

    BridgeCliProcess(QProcessEnvironment const& env, QString const& program, QStringList const& arguments)
    {
        process.setProcessEnvironment(env);
        process.start(program, arguments);
    }
};

struct RequestAnswer {
    int calls { 0 };
    bool allowed { false };
    bool immediate { false };

    bool answered(bool expected, bool synchronously) const
    {
        return calls == 1 && allowed == expected && immediate == synchronously;
    }
};

// Exercise the callback installed on the real view. The reserved names never
// go on the wire. Only the resolver is stubbed, including for private answers.
auto askNetworkPolicy(WebView::ViewImplementation const* view, QString const& url, ByteString const& type)
{
    auto answer = std::make_shared<RequestAnswer>();
    auto target = parse_user_url(url);
    if (view && view->on_allow_network_request && target.has_value()) {
        view->on_allow_network_request(*target, type, [answer](bool allowed) {
            ++answer->calls;
            answer->allowed = allowed;
        });
        answer->immediate = answer->calls != 0;
    }
    return answer;
}

bool verifyUncachedRequests(WebView::ViewImplementation const* view)
{
    AuthReadPolicy::clearHostCacheForTesting();
    auto redirect = askNetworkPolicy(view, QStringLiteral("https://www.rav514.example/welcome"), "main_frame");
    auto script = askNetworkPolicy(view, QStringLiteral("https://cdn.rav514.example/app.js"), "script");
    auto local = askNetworkPolicy(view, QStringLiteral("https://private.rav514.example/ad"), "image");
    auto forbidden = askNetworkPolicy(view, QStringLiteral("https://outside.example/"), "image");
    return verifyWaitUntil([&] { return redirect->calls && script->calls && local->calls; }, 3000)
        && redirect->answered(true, false) && script->answered(true, false)
        && local->answered(false, false) && forbidden->answered(false, true);
}

// Every page process below this one, asked of the kernel rather than of the shell.
QSet<qint64> pageProcesses()
{
    QHash<qint64, qint64> parents;
    QSet<qint64> pages;
    for (auto const& name : QDir(QStringLiteral("/proc")).entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        bool number = false;
        qint64 const pid = name.toLongLong(&number);
        QFile stat(QStringLiteral("/proc/%1/stat").arg(name));
        if (!number || !stat.open(QIODevice::ReadOnly))
            continue;
        auto const line = stat.readAll();
        auto const end = line.lastIndexOf(')');
        auto const fields = line.mid(end + 2).split(' ');
        if (end < 0 || fields.size() < 2 || fields.at(0) == "Z")
            continue;
        parents.insert(pid, fields.at(1).toLongLong());
        if (line.contains("ladybird-rende") || line.contains("(WebContent")) // Names stop at 15 letters.
            pages.insert(pid);
    }
    QSet<qint64> mine;
    for (qint64 const page : pages) {
        for (qint64 at = page; at > 1; at = parents.value(at, 0)) {
            if (at == ::getpid()) {
                mine.insert(page);
                break;
            }
        }
    }
    return mine;
}

int openPageViews()
{
    int count = 0;
    WebView::ViewImplementation::for_each_view([&](auto&) {
        ++count;
        return IterationDecision::Continue;
    });
    return count;
}

} // namespace

// End-to-end RAV-11b offscreen interactive Agent Bridge verification (`--verify-agent-bridge`):
// Covers the kill switch, read-only vs full-control + domain guards, full interactive
// snapshot/fill/type/click/key/wait/console/screenshot + password redaction + Agent Rim/Pill UI + CAPTCHA,
// 1-click Pause & Take Over, split/switch_space/sleep_tab, and zero warnings / strict isolation.
bool runVerifyAgentBridge(VerifyContext& ctx)
{
    QTimer::singleShot(150, ctx.app, [ctxPtr = &ctx]() {
        auto& ctx = *ctxPtr;
        auto& app = *ctx.app;
        auto& engine = *ctx.engine;
        auto& qmlWarnings = *ctx.qmlWarnings;
        auto* config = ctx.config;
        auto& automationServer = *ctx.automationServer;
        auto& agentBridgeService = *ctx.agentBridgeService;
        auto& verifyPeekHttpServer = *ctx.verifyPeekHttpServer;
        auto* verifyConfigSandboxDir = ctx.verifyConfigSandboxDir;
        auto const& activeAutomationSocketPath = ctx.activeAutomationSocketPath;
        auto* rootWindow = engine.rootObjects().first();
                int abPassed = 0;
                int abFailures = 0;
                auto reportStep = [&](QString const& name, bool ok, QString const& detail) {
                    reportVerifyStep("verify-agent-bridge", name, ok, detail, abFailures, &abPassed);
                };
                auto waitUntil = [](std::function<bool()> const& pred, int maxMs) -> bool {
                    return verifyWaitUntil(pred, maxMs, 10, 20);
                };
                qint64 nextReqId = 1;
                auto sendAutomationJson = [&](QJsonObject const& cmdObj, int timeoutMs = 15000) -> QJsonObject {
                    QJsonObject env;
                    env.insert(QStringLiteral("version"), 1);
                    env.insert(QStringLiteral("id"), nextReqId++);
                    env.insert(QStringLiteral("command"), cmdObj);
                    QByteArray const line = QJsonDocument(env).toJson(QJsonDocument::Compact);
                    std::atomic<bool> done { false };
                    QByteArray respBytes;
                    QString err;
                    QString const sockCopy = activeAutomationSocketPath;
                    std::thread worker([&, sockCopy, line, timeoutMs]() {
                        Ravel::AutomationServer::sendRawRequest(sockCopy, line, respBytes, &err, timeoutMs);
                        done.store(true, std::memory_order_release);
                    });
                    waitUntil([&]() { return done.load(std::memory_order_acquire); }, timeoutMs + 2000);
                    if (worker.joinable())
                        worker.join();
                    QJsonParseError pe {};
                    QJsonDocument const doc = QJsonDocument::fromJson(respBytes, &pe);
                    if (pe.error != QJsonParseError::NoError || !doc.isObject())
                        return QJsonObject { { QStringLiteral("_transport_error"), err } };
                    QJsonObject const res = doc.object().value(QStringLiteral("result")).toObject();
                    if (res.value(QStringLiteral("payload")).isObject())
                        return res.value(QStringLiteral("payload")).toObject();
                    return res;
                };
                // The bridge may answer after callDirect gave up (a command parked on a DNS
                // lookup); the shared state keeps a late answer from writing into a dead frame.
                auto callDirect = [&](QString const& cmdType, QJsonObject const& cmdObj, int maxMs = 2000) -> QJsonObject {
                    struct DirectResult {
                        QJsonObject res;
                        bool done { false };
                    };
                    auto state = std::make_shared<DirectResult>();
                    agentBridgeService.handleCommand(cmdType, cmdObj, [state](QJsonObject const& r) {
                        state->res = r;
                        state->done = true;
                    });
                    waitUntil([state]() { return state->done; }, maxMs);
                    return state->res;
                };

                auto* tabMgr = rootWindow->findChild<Ravel::TabManager*>(QStringLiteral("tabManager"));
                auto* webCanvas = rootWindow->findChild<QQuickItem*>(QStringLiteral("webCanvasFrame"));
                if (!tabMgr || !webCanvas || !verifyConfigSandboxDir || activeAutomationSocketPath.isEmpty()) {
                    std::cerr << "ravel-shell: verify-agent-bridge FAILED: missing shell components or sandbox\n";
                    QCoreApplication::exit(1);
                    return;
                }
                auto const cliEnvironment = [verifyConfigSandboxDir] {
                    auto env = HostEnvironment::forHostPrograms();
                    // The release CLI discovers automation.sock in the shell's private runtime.
                    env.remove(QStringLiteral("RAVEL_AUTOMATION_SOCKET"));
                    env.insert(QStringLiteral("XDG_RUNTIME_DIR"), verifyConfigSandboxDir->filePath(QStringLiteral("runtime")));
                    return env;
                };
                auto readToolTipText = [](QQuickItem* item) -> QString {
                    if (!item)
                        return {};
                    QQmlExpression expr(qmlContext(item), item, QStringLiteral("ToolTip.text"));
                    return expr.evaluate().toString();
                };
                auto readAccessibleName = [](QQuickItem* item) -> QString {
                    if (!item)
                        return {};
                    if (auto* iface = QAccessible::queryAccessibleInterface(item))
                        return iface->text(QAccessible::Name);
                    return {};
                };
                auto countAwakeInSpace = [&](QString const& wsId) {
                    int n = 0;
                    for (auto const& t : tabMgr->tabs()) {
                        if (t.agentOpened && t.workspaceId == wsId && tabMgr->isTabAwake(t.id))
                            ++n;
                    }
                    return n;
                };
                std::function<bool(QQuickItem*)> anyVisibleAgentChrome = [&](QQuickItem* item) -> bool {
                    if (!item)
                        return false;
                    if ((item->objectName().startsWith(QStringLiteral("agentRim_"))
                            || item->objectName().startsWith(QStringLiteral("agentControlPill_")))
                        && item->isVisible()) {
                        return true;
                    }
                    for (QQuickItem* child : item->childItems()) {
                        if (anyVisibleAgentChrome(child))
                            return true;
                    }
                    return false;
                };
                if (!verifyPeekHttpServer.start()) {
                    std::cerr << "ravel-shell: verify-agent-bridge FAILED: could not start local HTTP server\n";
                    QCoreApplication::exit(1);
                    return;
                }
                // Each subsequent probe represents an explicit decision to continue after attention.
                auto resumeAndSend = [&](QJsonObject const& command, int timeoutMs = 15000) {
                    int const id = command.value(QStringLiteral("tab_id")).toInt(-1);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
                    if (tabMgr->isTabAgentPaused(id))
                        tabMgr->resumeAgentOnTab(id);
                    return sendAutomationJson(command, timeoutMs);
                };
                QString const baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(verifyPeekHttpServer.port());
                QString const agentAppUrl = baseUrl + QStringLiteral("/agent-app");
                AuthReadPolicy::sharedFixtureOrigin = AuthReadPolicy::originFromUrl(baseUrl);
                QString const splitUrl = baseUrl + QStringLiteral("/agent-split");
                QString const captchaUrl = baseUrl + QStringLiteral("/auth-captcha");
                QString const foreignUrl = QStringLiteral("http://localhost:%1/foreign-secret").arg(verifyPeekHttpServer.port());

                // Check 1: Kill switch (automation.enabled = false -> blocks tabs/snapshot/click/fill, zero socket, zero rim)
                bool const initiallyDisabled = !config->automationEnabled();
                bool const noSocketInitially = !automationServer.isListening() && !QFileInfo::exists(activeAutomationSocketPath);
                bool allDisabledDenied = true;
                for (QString const& cmd : QStringList { QStringLiteral("tabs"), QStringLiteral("snapshot"), QStringLiteral("click"), QStringLiteral("fill") }) {
                    QJsonObject const r = callDirect(cmd, QJsonObject { { QStringLiteral("type"), cmd } });
                    if (r.value(QStringLiteral("status")).toString() != QStringLiteral("denied")
                        || r.value(QStringLiteral("reason")).toString() != QStringLiteral("automation_disabled")) {
                        allDisabledDenied = false;
                    }
                }
                bool const anyRimVisibleWhenDisabled = anyVisibleAgentChrome(webCanvas);
                bool const check1Ok = initiallyDisabled && noSocketInitially && allDisabledDenied && !anyRimVisibleWhenDisabled;
                reportStep(
                    QStringLiteral("1.kill-switch"),
                    check1Ok,
                    QStringLiteral("disabled=%1 noSocket=%2 allDenied=%3 anyRimVisible=%4")
                        .arg(initiallyDisabled ? "true" : "false")
                        .arg(noSocketInitially ? "true" : "false")
                        .arg(allDisabledDenied ? "true" : "false")
                        .arg(anyRimVisibleWhenDisabled ? "true" : "false"));

                // Check 2: Read-only vs Full-control + domain & ravel://settings & eval guards
                QString const roSpaceId = tabMgr->createWorkspace(QStringLiteral("ReadOnlySpace"));
                QString const fullSpaceId = tabMgr->createWorkspace(QStringLiteral("FullControlSpace"));
                config->setSpaceAutomationTrust(roSpaceId, QStringLiteral("read-only"));
                config->setSpaceAutomationAllowAuth(roSpaceId, true);
                config->addSpaceAutomationDomain(roSpaceId, QStringLiteral("127.0.0.1"));
                config->setSpaceAutomationTrust(fullSpaceId, QStringLiteral("full-control"));
                config->setSpaceAutomationAllowAuth(fullSpaceId, true);
                config->addSpaceAutomationDomain(fullSpaceId, QStringLiteral("127.0.0.1"));
                // This PC's memory must not decide the result: when it runs low, Ravel unloads the largest sleeping
                // tab, which may be the one a step has just put to sleep. --verify-lifecycle tests that feature.
                config->setLifecyclePsiDiscard(false);
                config->setLifecycleMemoryBudget(QStringLiteral("off"));
                config->setAutomationEnabled(true);
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 50);

                tabMgr->switchWorkspace(roSpaceId);
                int const roTabId = tabMgr->createTabInWorkspace(roSpaceId, agentAppUrl, true);
                auto waitTabReady = [&](int tid, QString const& expectedSubstr) -> bool {
                    return waitUntil([&]() {
                        auto* v = tabMgr->webViewForTab(tid);
                        // committedUrl(), not url(): that one changes before the page has even been asked for.
                        return v && v->hasLivePageView() && !v->isLoading()
                            && v->committedUrl().contains(expectedSubstr);
                    }, 8000);
                };
                auto verifyResearch = [&] {
                    using Store = ResearchStore;
                    Store store;
                    QObject first, second, third;
                    bool rates = true;
                    for (int i = 0; i < 6; ++i)
                        rates &= store.reserve(&first, "A", 4, 0) && store.reserve(&second, "A", 4, 0);
                    for (int i = 0; i < 3; ++i)
                        rates &= store.reserve(&third, "A", 4, 0);
                    Store::Lease a, b, c, d, e;
                    reportStep("28.budgets", rates && !store.reserve(&first, "B", 1, 59000)
                        && !store.reserve(&third, "A", 1, 59999) && store.reserve(&third, "A", 1, 60000)
                        && store.start(&a, &first, "a") && !store.start(&b, &second, "a")
                        && store.start(&b, &first, "b") && !store.start(&c, &first, "c")
                        && store.start(&c, &second, "c") && store.start(&d, &third, "d")
                        && !store.start(&e, &third, "e"), {});
                    Store::Binding binding;
                    binding.job = &first;
                    binding.space = "A";
                    binding.source = "x";
                    auto publish = [&](QString const& line, QString const& since, qint64 time) {
                        return store.publish(binding, "page", { "private" },
                            { { "markdown", QString(500, 'x') + "\n" + line }, { "ok", true } }, since, "live", time);
                    };
                    auto const original = publish("before", {}, 1);
                    auto const cursor = original.value("cursor").toString();
                    auto const readId = original.value("read_id").toString();
                    auto const unchanged = publish("before", cursor, 2);
                    auto const diff = publish("after", cursor, 3);
                    auto const retired = store.lookup(&first, readId, 4);
                    auto const edit = diff.value("edits").toArray().at(0).toObject();
                    Store::Binding otherBinding = binding;
                    otherBinding.job = &second;
                    auto const foreignReset = store.publish(otherBinding, "page", { "private" },
                        { { "markdown", QStringLiteral("other") }, { "ok", true } }, cursor, "live", 6);
                    auto const oversized = store.publish(binding, "page", {},
                        { { "markdown", QString(2200000, 'z') }, { "ok", true } }, cursor, "live", 7);
                    reportStep("28.snapshot-changes", cursor.size() == 32 && cursor != readId && readId.size() == 32
                        && unchanged.value("change") == "unchanged" && !unchanged.contains("markdown")
                        && diff.value("change") == "diff" && edit.value("start") == 1 && edit.value("delete") == 1
                        && edit.value("insert").toArray().at(0) == "after"
                        && retired && !retired->current && !store.lookup(&second, readId, 5)
                        && foreignReset.value("change") == "full" && foreignReset.value("reset").toBool()
                        && oversized.value("incremental_available") == false && oversized.value("reset").toBool()
                        && publish("after", cursor, 300001).value("reset").toBool(), {});
                    auto const priorSpace = tabMgr->activeWorkspaceId();
                    auto const prior = tabMgr->activeTabId();
                    config->setAutomationSpaceEnabled(true);
                    auto const space = tabMgr->ensureAutomationSpace();
                    config->setSpaceSharedOnly(space, false);
                    config->setSpaceAutomationTrust(space, "full-control");
                    config->setSpaceLoginsMode(space, "own");
                    config->setSpaceAutomationAllowedDomains(space, { "127.0.0.1" });
                    config->flushPendingWrites();
                    ctx.authReadService->resetOpenVisibleRateLimitForTesting();
                    agentBridgeService.resetFolderCapForTesting();
                    auto const call = [&](QJsonObject cmd) { return sendAutomationJson(cmd, 33000); };
                    auto const detail = [](QJsonObject const& obj) { return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)).left(600); };
                    auto const caps = call({ { "type", "agent_mode_v1" }, { "operation", "capabilities" } });
                    auto const folder = call({ { "type", "create_folder" }, { "name", "Routes" }, { "space", space } }).value("folder_id");
                    auto open = [&](QString const& path, QString const& mode) {
                        return call({ { "type", "open_folder_tab" }, { "url", baseUrl + path },
                            { "folder_id", folder }, { "mode", mode } });
                    };
                    auto find = [&](int handle) {
                        for (auto const& t : tabMgr->tabs()) {
                            if (handle > 0 && t.automationHandle == handle)
                                return t.id;
                        }
                        return -1;
                    };
                    auto const opened = open("/research-index?day=2#top", "interactive");
                    auto const handle = opened.value("tab_id").toInt(-1);
                    auto const id = find(handle);
                    auto const ref = QString::number(handle);
                    bool const ready = id > 0 && waitTabReady(id, "/research-index");
                    reportStep("28.capability-and-open", caps.value("agent_mode_v1").toBool() && ready
                        && opened.value("mode") == "interactive" && prior == tabMgr->activeTabId(), detail(opened));
                    auto const indexed = call({ { "type", "read" }, { "tab_id", ref }, { "indexed", true } });
                    auto const table = indexed.value("read_id").toString();
                    auto const since = indexed.value("cursor").toString();
                    auto const batch = call({ { "type", "read_batch" }, { "space", space }, { "items", QJsonArray {
                        QJsonObject { { "tab_id", ref }, { "since", since } },
                        QJsonObject { { "tab_id", "999999998" } },
                        QJsonObject { { "read_id", QString(32, 'b') }, { "index", 1 } } } } });
                    reportStep("28.indexed", indexed.value("links").toArray().size() == 2 && table.size() == 32
                        && indexed.value("markdown").toString().contains("[2] Express")
                        && !detail(indexed).contains("chosen="), detail(indexed));
                    reportStep("28.ordered-batch", batch.value("status") == "partial"
                        && batch.value("items").toArray().size() == 3
                        && batch.value("items").toArray().at(0).toObject().value("change") == "unchanged"
                        && batch.value("items").toArray().at(1).toObject().value("reason") == "unavailable"
                        && batch.value("items").toArray().at(2).toObject().value("reason") == "unavailable", detail(batch));
                    // Blocker #3 regression: direct-socket read_batch rejects mixed scopes syntactically
                    // even when an earlier tab_id does not resolve.
                    auto const mixedPublic = call({ { "type", "read_batch" }, { "space", space }, { "items", QJsonArray {
                        QJsonObject { { "tab_id", "999999998" } },
                        QJsonObject { { "url", "https://example.com/" }, { "auth", false } } } } });
                    auto const mixedAuth = call({ { "type", "read_batch" }, { "space", space }, { "items", QJsonArray {
                        QJsonObject { { "tab_id", "999999998" } },
                        QJsonObject { { "url", baseUrl + "/agent-split" }, { "auth", true } } } } });
                    reportStep("28.mixed-scope-direct", !mixedPublic.value("ok").toBool()
                        && mixedPublic.value("reason") == "invalid_request" && !mixedPublic.contains("items")
                        && !mixedAuth.value("ok").toBool() && mixedAuth.value("reason") == "invalid_request"
                        && !mixedAuth.contains("items"), detail(mixedPublic) + detail(mixedAuth));
                    auto follow = [&](QString const& key, int n) {
                        return call({ { "type", "follow" }, { "tab_id", ref }, { "read_id", key }, { "index", n } });
                    };
                    auto const fake = follow(QString(32, 'a'), 1);
                    auto const moved = follow(table, 2);
                    auto const stale = follow(table, 1);
                    reportStep("28.follow", fake.value("reason") == "unavailable" && moved.value("navigated").toBool()
                        && waitTabReady(id, "chosen=2") && stale.value("reason") == "stale_read",
                        detail(fake) + detail(moved) + detail(stale));
                    // Blocker #1 regression: fail-closed deliveryGuard on closed ordinary tabs and
                    // dropping an entire buffered read_batch when an ordinary non-agentOpened tab closes
                    // or navigates while a sibling batch item is still in flight.
                    {
                        auto const prevWs = tabMgr->activeWorkspaceId();
                        tabMgr->switchWorkspace(space);
                        int const ordClose = tabMgr->createTab(baseUrl + "/research-index?ord=close", false);
                        int const ordNav = tabMgr->createTab(baseUrl + "/research-index?ord=nav", false);
                        tabMgr->switchWorkspace(prevWs);
                        bool const ordReady = ordClose > 0 && ordNav > 0
                            && tabMgr->wakeTabInBackground(ordClose) && tabMgr->wakeTabInBackground(ordNav)
                            && waitTabReady(ordClose, "/research-index?ord=close")
                            && waitTabReady(ordNav, "/research-index?ord=nav");
                        auto const slow1 = open("/agent-split?sibling=1", "smart");
                        int const slow1Handle = slow1.value("tab_id").toInt(-1);
                        int const slow1Id = find(slow1Handle);
                        bool closedMidBatch = false;
                        auto closeConn = QObject::connect(tabMgr, &TabManager::tabLifecycleStateChanged,
                            [&](int changedId, QString const& state) {
                                if (changedId == slow1Id && state == "awake" && !closedMidBatch) {
                                    closedMidBatch = true;
                                    tabMgr->closeTab(ordClose);
                                }
                            });
                        auto const batchAfterClose = call({ { "type", "read_batch" }, { "space", space }, { "items", QJsonArray {
                            QJsonObject { { "tab_id", QString::number(ordClose) } },
                            QJsonObject { { "tab_id", QString::number(slow1Handle) }, { "mode", "interactive" } } } } });
                        QObject::disconnect(closeConn);
                        auto const slow2 = open("/agent-split?sibling=2", "smart");
                        int const slow2Handle = slow2.value("tab_id").toInt(-1);
                        int const slow2Id = find(slow2Handle);
                        bool navigatedMidBatch = false;
                        auto navConn = QObject::connect(tabMgr, &TabManager::tabLifecycleStateChanged,
                            [&](int changedId, QString const& state) {
                                if (changedId == slow2Id && state == "awake" && !navigatedMidBatch) {
                                    navigatedMidBatch = true;
                                    if (auto* v = tabMgr->webViewForTab(ordNav))
                                        v->loadUrlFromPerson(baseUrl + "/agent-split?ord-navigated=1");
                                }
                            });
                        auto const batchAfterNav = call({ { "type", "read_batch" }, { "space", space }, { "items", QJsonArray {
                            QJsonObject { { "tab_id", QString::number(ordNav) } },
                            QJsonObject { { "tab_id", QString::number(slow2Handle) }, { "mode", "interactive" } } } } });
                        QObject::disconnect(navConn);
                        std::function<bool()> closedGuard;
                        {
                            QPointer<QObject> const liveJob = (id > 0 && tabMgr->tabById(id)) ? tabMgr->tabById(id)->researchJob : nullptr;
                            QScopedValueRollback jobScope(automationJob, liveJob);
                            closedGuard = agentBridgeService.deliveryGuard({ { "type", "agent_mode_v1" },
                                { "items", QJsonArray { QJsonObject { { "ok", true }, { "tab_id", ordClose } } } } });
                        }
                        bool const guardFailsClosed = closedGuard && !closedGuard();
                        if (tabMgr->tabById(ordClose))
                            tabMgr->closeTab(ordClose);
                        if (ordNav > 0 && tabMgr->tabById(ordNav))
                            tabMgr->closeTab(ordNav);
                        if (slow1Id > 0)
                            tabMgr->closeTab(slow1Id);
                        if (slow2Id > 0)
                            tabMgr->closeTab(slow2Id);
                        reportStep("28.ordinary-batch-revoke", ordReady && closedMidBatch && navigatedMidBatch
                            && guardFailsClosed
                            && !batchAfterClose.value("ok").toBool() && !batchAfterClose.contains("items")
                            && !batchAfterNav.value("ok").toBool() && !batchAfterNav.contains("items"),
                            QStringLiteral("ord=%1 closed=%2 nav=%3 guard=%4 closeResp=%5 navResp=%6")
                                .arg(ordReady).arg(closedMidBatch).arg(navigatedMidBatch).arg(guardFailsClosed)
                                .arg(detail(batchAfterClose), detail(batchAfterNav)));
                    }
                    int picksSignalCount = 0;
                    auto picksConn = QObject::connect(tabMgr, &TabManager::visualPicksReady, [&](int count) { picksSignalCount = count; });
                    QJsonArray picks { ref };
                    QList<int> ids { id };
                    for (int i = 0; i < 2; ++i) {
                        auto const other = open("/agent-split?pick=" + QString::number(i), "lightweight");
                        int const key = other.value("tab_id").toInt(-1);
                        ids.append(find(key));
                        picks.append(QString::number(key));
                    }
                    auto const refusedPrior = call({ { "type", "present" }, { "tab_ids", QJsonArray { QString::number(prior) } } });
                    auto const refusedUrl = call({ { "type", "present" }, { "tab_ids", QJsonArray { baseUrl + "/agent-split" } } });
                    auto const shown = call({ { "type", "present" }, { "tab_ids", picks } });
                    QObject::disconnect(picksConn);
                    reportStep("28.quiet-picks", !refusedPrior.value("ok").toBool() && !refusedUrl.value("ok").toBool()
                        && shown.value("notice") == "Three picks ready" && picksSignalCount == 3
                        && priorSpace == tabMgr->activeWorkspaceId() && prior == tabMgr->activeTabId()
                        && !call({ { "type", "present" }, { "tab_ids", picks } }).value("ok").toBool(), detail(shown));
                    auto const watched = open("/research-index?watch=1#top", "interactive");
                    auto const watchHandle = watched.value("tab_id").toInt(-1);
                    auto const watch = find(watchHandle);
                    auto const watchRef = QString::number(watchHandle);
                    ids.append(watch);
                    bool const loaded = watch > 0 && waitTabReady(watch, "/research-index");
                    QPointer<RavelWebViewItem> view = tabMgr->webViewForTab(watch);
                    auto const generation = view ? view->navigationGeneration() : 0;
                    auto const post = verifyPeekHttpServer.rav151PostHits();
                    std::function<bool()> nested;
                    {
                        QPointer<QObject> const watchJob = (watch > 0 && tabMgr->tabById(watch)) ? tabMgr->tabById(watch)->researchJob : nullptr;
                        QScopedValueRollback jobScope(automationJob, watchJob);
                        nested = agentBridgeService.deliveryGuard({ { "items", QJsonArray {
                            QJsonObject { { "items", QJsonArray { watched } } } } } });
                    }
                    bool const valid = nested && nested();
                    if (loaded)
                        tabMgr->activateTab(watch);
                    auto const* t = tabMgr->tabById(watch);
                    bool const watching = loaded && view && t && t->webView == view && t->agentPage
                        && t->agentPage->backing == AgentMode::Visual && t->researchJob && !t->agentPaused
                        && view->url().contains("?watch=1#top") && view->navigationGeneration() == generation;
                    // While watching (before userInteracted/Pause), Rune can still read and follow live.
                    auto const watchRead = call({ { "type", "read" }, { "tab_id", watchRef }, { "indexed", true } });
                    auto const watchFollow = call({ { "type", "follow" }, { "tab_id", watchRef },
                        { "read_id", watchRead.value("read_id").toString() }, { "index", 1 } });
                    bool const workedWhileWatching = watchRead.value("ok").toBool() && watchFollow.value("navigated").toBool()
                        && waitTabReady(watch, "chosen=1");
                    // Blocker #2 regression: preserve automationJob across async ensureTabReadyForOp
                    // continuations during watch-while-working navigate and indexed follow.
                    bool asyncWatchNavOk = false;
                    bool asyncWatchFollowOk = false;
                    if (workedWhileWatching && view) {
                        QPointer<QObject> const watchJob = tabMgr->tabById(watch) ? tabMgr->tabById(watch)->researchJob : nullptr;
                        // Start an in-flight load so ensureTabReadyForOp parks in waitForWokenLoad and
                        // resumes on a later Qt event-loop turn where thread_local automationJob is null.
                        view->loadUrlFromAgent(baseUrl + "/research-index?watch=async-nav");
                        bool const loadingForNav = view->isLoading();
                        QJsonObject asyncNavResult;
                        bool asyncNavDone = false;
                        {
                            QScopedValueRollback jobScope(automationJob, watchJob);
                            agentBridgeService.handleCommand("navigate", { { "tab_id", watchRef },
                                { "url", baseUrl + "/agent-split?async-watch=1" } },
                                [&](QJsonObject res) {
                                    asyncNavResult = res;
                                    asyncNavDone = true;
                                });
                        }
                        asyncWatchNavOk = loadingForNav && waitUntil([&] { return asyncNavDone; }, 8000)
                            && asyncNavResult.value("ok").toBool() && waitTabReady(watch, "async-watch=1");
                        // Repeat with _follow: true (indexed follow path) across an async waitForWokenLoad turn.
                        view->loadUrlFromAgent(baseUrl + "/research-index?watch=async-follow");
                        bool const loadingForFollow = view->isLoading();
                        QJsonObject asyncFollowResult;
                        bool asyncFollowDone = false;
                        {
                            QScopedValueRollback jobScope(automationJob, watchJob);
                            agentBridgeService.handleCommand("navigate", { { "tab_id", watchRef },
                                { "url", baseUrl + "/agent-split?async-follow=1" }, { "_follow", true } },
                                [&](QJsonObject res) {
                                    asyncFollowResult = res;
                                    asyncFollowDone = true;
                                });
                        }
                        asyncWatchFollowOk = loadingForFollow && waitUntil([&] { return asyncFollowDone; }, 8000)
                            && asyncFollowResult.value("ok").toBool() && waitTabReady(watch, "async-follow=1");
                    }
                    reportStep("28.watch-async-follow", asyncWatchNavOk && asyncWatchFollowOk,
                        QStringLiteral("asyncNav=%1 asyncFollow=%2").arg(asyncWatchNavOk).arg(asyncWatchFollowOk));
                    if (view)
                        emit view->userInteracted();
                    auto const afterInteract = call({ { "type", "read" }, { "tab_id", watchRef }, { "indexed", true } });
                    // Lightweight tab promoted to Visual on click keeps Rune unpaused until manual navigation.
                    auto const lightOpen = open("/research-index?light=1#end", "lightweight");
                    auto const lightId = find(lightOpen.value("tab_id").toInt(-1));
                    ids.append(lightId);
                    bool const lightStartsParked = lightId > 0 && tabMgr->isTabUnloaded(lightId);
                    if (lightId > 0)
                        tabMgr->activateTab(lightId);
                    bool const lightPromoted = lightId > 0 && waitTabReady(lightId, "/research-index?light=1#end")
                        && tabMgr->tabById(lightId) && tabMgr->tabById(lightId)->agentPage
                        && tabMgr->tabById(lightId)->agentPage->backing == AgentMode::Visual
                        && !tabMgr->isTabAgentPaused(lightId);
                    if (lightPromoted)
                        tabMgr->navigateActive(baseUrl + "/agent-split?manual=1");
                    bool const pausedByNav = lightPromoted && tabMgr->isTabAgentPaused(lightId);
                    reportStep("28.watch-and-revoke", watching && workedWhileWatching && valid && !nested()
                        && tabMgr->isTabAgentPaused(watch) && !afterInteract.value("ok").toBool()
                        && verifyPeekHttpServer.rav151PostHits() == post
                        && lightStartsParked && lightPromoted && pausedByNav,
                        detail(watched) + detail(watchFollow) + detail(afterInteract));

                    // ---- RAV-568 Slice 3: Settings, Agents menu, hover cards, watch-while-working & quiet picks notice ----
                    {
                        QString const shotDir = qEnvironmentVariable("RAVEL_SLICE3_SHOT_DIR");
                        if (!shotDir.isEmpty())
                            QDir().mkpath(shotDir);
                        auto* qwin = qobject_cast<QQuickWindow*>(rootWindow);
                        auto* winContent = qwin ? qwin->contentItem() : nullptr;
                        auto saveShot = [&](QString const& file) {
                            if (shotDir.isEmpty() || !qwin)
                                return;
                            waitUntil([] { return false; }, 140);
                            qwin->grabWindow().save(QDir(shotDir).filePath(file));
                        };
                        auto findObject = [](QObject* root, QString const& name) -> QObject* {
                            return root ? root->findChild<QObject*>(name) : nullptr;
                        };
                        auto itemProp = [](QObject* obj, char const* prop) -> QQuickItem* {
                            return obj ? qobject_cast<QQuickItem*>(obj->property(prop).value<QObject*>()) : nullptr;
                        };
                        auto* hoverCard = findObject(rootWindow, QStringLiteral("tabHoverPopover"));
                        auto* hoverContent = itemProp(hoverCard, "contentItem");
                        auto* sidebarObj = findVisualItem(winContent, QStringLiteral("sidebar"));
                        auto* actionToast = findVisualItem(winContent, QStringLiteral("actionToastBanner"));

                        if (actionToast)
                            QMetaObject::invokeMethod(actionToast, "dismiss");
                        waitUntil([] { return false; }, 160);
                        // 29a. Settings -> Automation -> Agent mode (+ Access stays the same, failed save, automation off hidden)
                        config->setSpaceAgentMode(space, std::nullopt);
                        config->flushPendingWrites();
                        tabMgr->switchWorkspace(priorSpace);
                        int const settingsTab = tabMgr->openSettings(QStringLiteral("automation"));
                        QQuickItem* autoModeRow = nullptr;
                        QQuickItem* autoModeCtrl = nullptr;
                        bool const settingsVisible = waitUntil([&] {
                            autoModeRow = findVisualItem(winContent, QStringLiteral("settingsRow_space_agent_mode_automation"));
                            autoModeCtrl = findVisualItem(winContent, QStringLiteral("settingsControl_space_agent_mode_automation"));
                            return autoModeRow && autoModeRow->isVisible() && autoModeCtrl && autoModeCtrl->isVisible();
                        }, 3000);
                        bool const accessSameCopy = autoModeRow
                            && autoModeRow->property("subtitle").toString().contains(QStringLiteral("Access stays the same"));
                        bool const defaultSmart = autoModeCtrl
                            && autoModeCtrl->property("currentValue").toString() == QStringLiteral("smart");
                        if (settingsVisible && autoModeRow) {
                            if (auto* flick = findVisualItem(winContent, QStringLiteral("settingsContentFlickable"))) {
                                auto const y = autoModeRow->mapToItem(flick, QPointF()).y() + flick->property("contentY").toReal();
                                flick->setProperty("contentY", qBound(0., y - flick->height() * 0.35,
                                    qMax(0., flick->property("contentHeight").toReal() - flick->height())));
                                waitUntil([] { return false; }, 120);
                            }
                            if (autoModeCtrl) {
                                QMetaObject::invokeMethod(autoModeCtrl, "openMenu");
                                waitUntil([] { return false; }, 140);
                            }
                            saveShot(QStringLiteral("settings-agent-mode.png"));
                        }
                        QString const trustBefore = config->spaceAutomationTrust(space);
                        if (autoModeCtrl)
                            QMetaObject::invokeMethod(autoModeCtrl, "activate", Q_ARG(QVariant, QStringLiteral("lightweight")));
                        waitUntil([] { return false; }, 80);
                        bool const switchedMode = config->spaceAgentMode(space) == QStringLiteral("lightweight")
                            && config->spaceAutomationTrust(space) == trustBefore;
                        if (autoModeCtrl)
                            QMetaObject::invokeMethod(autoModeCtrl, "activate", Q_ARG(QVariant, QStringLiteral("smart")));
                        waitUntil([] { return false; }, 80);
                        // Automation off hides & uninstantiates every Agent Mode control in Settings.
                        config->setAutomationEnabled(false);
                        waitUntil([] { return false; }, 80);
                        bool const hiddenWhenOff = findVisualItem(winContent, QStringLiteral("settingsRow_space_agent_mode_automation")) == nullptr
                            && findVisualItem(winContent, QStringLiteral("settingsControl_space_agent_mode_automation")) == nullptr;
                        config->setAutomationEnabled(true);
                        config->flushPendingWrites();
                        waitUntil([] { return false; }, 80);
                        if (settingsTab > 0)
                            tabMgr->closeTab(settingsTab);
                        reportStep("29.settings-agent-mode",
                            settingsVisible && accessSameCopy && defaultSmart && switchedMode && hiddenWhenOff,
                            QStringLiteral("vis=%1 copy=%2 smart=%3 switched=%4 hiddenOff=%5")
                                .arg(settingsVisible).arg(accessSameCopy).arg(defaultSmart).arg(switchedMode).arg(hiddenWhenOff));

                        // 29b. Agents right-click menu with inheritance rows + hover cards + post-takeover tiles + picks notice
                        auto const slice3FolderHandle = call({ { "type", "create_folder" }, { "name", "Weekend trip" }, { "space", space } }).value("folder_id").toString();
                        QString slice3GroupId;
                        for (auto const& grp : tabMgr->groups()) {
                            if (grp.workspaceId == space && grp.name == QStringLiteral("Weekend trip"))
                                slice3GroupId = grp.id;
                        }
                        auto openS3 = [&](QString const& path, QString const& mode) {
                            return call({ { "type", "open_folder_tab" }, { "url", baseUrl + path },
                                { "folder_id", slice3FolderHandle }, { "mode", mode } });
                        };
                        auto const lightS3 = openS3(QStringLiteral("/research-index?s3=light"), QStringLiteral("smart"));
                        int const lightS3Id = find(lightS3.value("tab_id").toInt(-1));
                        auto const interS3 = openS3(QStringLiteral("/research-index?s3=inter"), QStringLiteral("smart"));
                        int const interS3Id = find(interS3.value("tab_id").toInt(-1));
                        auto const pick3S3 = openS3(QStringLiteral("/agent-split?s3=pick3"), QStringLiteral("lightweight"));
                        int const pick3S3Id = find(pick3S3.value("tab_id").toInt(-1));
                        if (lightS3Id > 0) {
                            tabMgr->setTabPresentationForTesting(lightS3Id, QStringLiteral("Train schedule"), {});
                            tabMgr->setTabAgentActivityStatus(lightS3Id, QStringLiteral("Rune is reading"));
                            tabMgr->noteSharedActivity(lightS3Id, tabMgr->tabById(lightS3Id)->researchJob);
                        }
                        // Escalate interS3 from Smart -> Interactive
                        bool const escalatedInter = interS3Id > 0
                            && tabMgr->advanceAgentPage(interS3Id, tabMgr->tabById(interS3Id)->researchJob, AgentPage::Signal::ScriptShell) == AgentPage::Decision::LoadInteractive
                            && waitTabReady(interS3Id, QStringLiteral("/research-index?s3=inter"));
                        if (interS3Id > 0) {
                            tabMgr->setTabPresentationForTesting(interS3Id, QStringLiteral("Hotel dates & rates"), {});
                            tabMgr->setTabAgentActivityStatus(interS3Id, QStringLiteral("Rune is checking times"));
                            tabMgr->noteSharedActivity(interS3Id, tabMgr->tabById(interS3Id)->researchJob);
                        }
                        if (pick3S3Id > 0)
                            tabMgr->setTabPresentationForTesting(pick3S3Id, QStringLiteral("Station map"), {});

                        // Keep a separate active human tab in Automation Space so interS3Id stays in background Interactive mode while hovered.
                        int const restingAutoTab = tabMgr->createTabInWorkspace(space, baseUrl + QStringLiteral("/agent-split?resting=1"), true);
                        waitTabReady(restingAutoTab, QStringLiteral("/agent-split?resting=1"));
                        tabMgr->switchWorkspace(space);
                        tabMgr->activateTab(restingAutoTab);
                        tabMgr->setGroupExpanded(slice3GroupId, true);
                        waitUntil([] { return false; }, 120);

                        // Agents menu on folder & tab
                        QVariantList folderMenuRows;
                        QVariantList tabMenuRows;
                        QObject* shareUiObj = findObject(rootWindow, QStringLiteral("sidebarSharing"));
                        if (shareUiObj && !slice3GroupId.isEmpty() && lightS3Id > 0) {
                            QVariant out;
                            QMetaObject::invokeMethod(shareUiObj, "modeMenuRows", Q_RETURN_ARG(QVariant, out),
                                Q_ARG(QVariant, QStringLiteral("folder:") + slice3GroupId));
                            folderMenuRows = out.toList();
                            tabMgr->setFolderAgentModeChoice(slice3GroupId, QStringLiteral("interactive"));
                            QMetaObject::invokeMethod(shareUiObj, "modeMenuRows", Q_RETURN_ARG(QVariant, out),
                                Q_ARG(QVariant, QStringLiteral("tab:") + QString::number(lightS3Id)));
                            tabMenuRows = out.toList();
                            tabMgr->setFolderAgentModeChoice(slice3GroupId, QString());
                        }
                        auto hasRowLabel = [](QVariantList const& rows, QString const& sub) {
                            for (auto const& v : rows) {
                                auto const m = v.toMap();
                                if (m.value("label").toString().contains(sub) || m.value("caption").toString().contains(sub))
                                    return true;
                            }
                            return false;
                        };
                        bool const menuInheritanceOk = hasRowLabel(folderMenuRows, QStringLiteral("Use Space setting (Smart)"))
                            && hasRowLabel(folderMenuRows, QStringLiteral("Access stays the same"))
                            && hasRowLabel(tabMenuRows, QStringLiteral("Use folder setting (Interactive)"))
                            && hasRowLabel(tabMenuRows, QStringLiteral("Access stays the same"));

                        // Open real right-click Agents menu for screenshot
                        auto* sidebarListObj = findVisualItem(winContent, QStringLiteral("sidebarList"));
                        QQuickItem* lightRowItem = nullptr;
                        QQuickItem* interRowItem = nullptr;
                        QQuickItem* folderRowItem = nullptr;
                        auto findRowForTab = [&](int tid) -> QQuickItem* {
                            QQuickItem* found = nullptr;
                            std::function<void(QQuickItem*)> walk = [&](QQuickItem* it) {
                                if (!it || found)
                                    return;
                                if (it->isVisible() && it->property("tabId").toInt() == tid && it->property("rowKey").isValid()) {
                                    found = it;
                                    return;
                                }
                                for (auto* c : it->childItems())
                                    walk(c);
                            };
                            walk(sidebarListObj);
                            return found;
                        };
                        auto findRowForGroup = [&](QString const& gid) -> QQuickItem* {
                            QQuickItem* found = nullptr;
                            std::function<void(QQuickItem*)> walk = [&](QQuickItem* it) {
                                if (!it || found)
                                    return;
                                if (it->isVisible() && it->property("groupId").toString() == gid
                                        && it->property("detailKey").toString() == QStringLiteral("folder:") + gid) {
                                    found = it;
                                    return;
                                }
                                for (auto* c : it->childItems())
                                    walk(c);
                            };
                            walk(sidebarListObj);
                            return found;
                        };
                        waitUntil([&] {
                            lightRowItem = findRowForTab(lightS3Id);
                            interRowItem = findRowForTab(interS3Id);
                            folderRowItem = findRowForGroup(slice3GroupId);
                            return lightRowItem && interRowItem && folderRowItem;
                        }, 2000);
                        if (sidebarListObj && lightRowItem) {
                            QMetaObject::invokeMethod(sidebarListObj, "openTabContextMenu",
                                Q_ARG(QVariant, lightS3Id), Q_ARG(QVariant, false), Q_ARG(QVariant, QString()),
                                Q_ARG(QVariant, 80.0), Q_ARG(QVariant, 16.0),
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(lightRowItem))));
                            waitUntil([] { return false; }, 140);
                            if (auto* tabCtx = findObject(sidebarListObj, QStringLiteral("tabContextMenu"))) {
                                QVariant sharingData;
                                for (auto const& itemVar : tabCtx->property("menuItems").toList()) {
                                    if (itemVar.toMap().value(QStringLiteral("id")).toString() == QStringLiteral("sharing")) {
                                        sharingData = itemVar;
                                        break;
                                    }
                                }
                                if (auto* agentsRow = findVisualItem(itemProp(tabCtx, "contentItem"), QStringLiteral("menuRow_sharing"))) {
                                    QMetaObject::invokeMethod(tabCtx, "openSubmenuForRow",
                                        Q_ARG(QVariant, sharingData),
                                        Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(agentsRow))));
                                }
                                waitUntil([] { return false; }, 180);
                                saveShot(QStringLiteral("agents-menu-mode.png"));
                                QMetaObject::invokeMethod(tabCtx, "closeFromHost", Q_ARG(QVariant, true));
                                waitUntil([] { return false; }, 80);
                            }
                        }
                        reportStep("29.agents-menu-mode", menuInheritanceOk,
                            QStringLiteral("folderRows=%1 tabRows=%2").arg(folderMenuRows.size()).arg(tabMenuRows.size()));

                        // Tab hover card: Lightweight active tab -> [Show full page | Smart | Pause], meter Lightweight, status Rune is reading
                        bool lightHoverOk = false;
                        if (hoverCard && lightRowItem) {
                            QMetaObject::invokeMethod(hoverCard, "openForRow",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(lightRowItem))));
                            waitUntil([] { return false; }, 120);
                            hoverContent = itemProp(hoverCard, "contentItem");
                            auto* showFull = findVisualItem(hoverContent, QStringLiteral("tabHoverTile_showFullPage"));
                            auto* modeTile = findVisualItem(hoverContent, QStringLiteral("tabHoverTile_agentMode"));
                            auto* ctrlTile = findVisualItem(hoverContent, QStringLiteral("tabHoverTile_agentControl"));
                            auto* pinTile = findVisualItem(hoverContent, QStringLiteral("tabHoverTile_pin"));
                            auto* meterLeft = findVisualItem(hoverContent, QStringLiteral("tabHoverMeterLeft"));
                            auto* statusLbl = findVisualItem(hoverContent, QStringLiteral("tabHoverAgentStatus"));
                            lightHoverOk = showFull && showFull->isVisible() && showFull->isEnabled()
                                && modeTile && modeTile->isVisible() && modeTile->property("label").toString() == QStringLiteral("Smart")
                                && ctrlTile && ctrlTile->isVisible() && ctrlTile->property("label").toString() == QStringLiteral("Pause")
                                && (!pinTile || !pinTile->isVisible())
                                && meterLeft && meterLeft->property("text").toString().contains(QStringLiteral("Lightweight"))
                                && !meterLeft->property("text").toString().contains(QStringLiteral("MB"))
                                && statusLbl && statusLbl->isVisible()
                                && statusLbl->property("text").toString() == QStringLiteral("Rune is reading");
                            saveShot(QStringLiteral("tab-hover-lightweight.png"));
                            QMetaObject::invokeMethod(hoverCard, "dismiss", Q_ARG(bool, true));
                            waitUntil([] { return false; }, 60);
                        }

                        // Tab hover card: Smart escalated to Interactive -> tile Smart, meter Interactive, status Rune is checking times
                        bool interHoverOk = false;
                        QString interDiag;
                        if (hoverCard && interRowItem && escalatedInter) {
                            QMetaObject::invokeMethod(hoverCard, "openForRow",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(interRowItem))));
                            waitUntil([] { return false; }, 220);
                            hoverContent = itemProp(hoverCard, "contentItem");
                            auto* modeTile = findVisualItem(hoverContent, QStringLiteral("tabHoverTile_agentMode"));
                            auto* meterLeft = findVisualItem(hoverContent, QStringLiteral("tabHoverMeterLeft"));
                            auto* statusLbl = findVisualItem(hoverContent, QStringLiteral("tabHoverAgentStatus"));
                            interHoverOk = modeTile && modeTile->isVisible() && modeTile->property("label").toString() == QStringLiteral("Smart")
                                && meterLeft && meterLeft->property("text").toString().contains(QStringLiteral("Interactive"))
                                && statusLbl && statusLbl->isVisible()
                                && statusLbl->property("text").toString() == QStringLiteral("Rune is checking times");
                            interDiag = QStringLiteral("esc=%1 mode=%2 meter=%3 status=%4")
                                .arg(escalatedInter)
                                .arg(modeTile ? modeTile->property("label").toString() : QStringLiteral("null"))
                                .arg(meterLeft ? meterLeft->property("text").toString() : QStringLiteral("null"))
                                .arg(statusLbl ? statusLbl->property("text").toString() : QStringLiteral("null"));
                            saveShot(QStringLiteral("tab-hover-interactive.png"));
                            QMetaObject::invokeMethod(hoverCard, "dismiss", Q_ARG(bool, true));
                            waitUntil([] { return false; }, 60);
                        }

                        // Click Show full page -> Visual while Rune stays live -> userInteracted -> standard [Pin | Essential | Split] restored + You're in control
                        bool showFullAndTakeoverOk = false;
                        if (hoverCard && interS3Id > 0) {
                            // RAV-580 H3: already-loaded Interactive tab promoted to Visual never gets stuck on "Opening full page..."
                            bool const promoted = tabMgr->showFullPageForTab(interS3Id)
                                && tabMgr->tabById(interS3Id) && tabMgr->tabById(interS3Id)->agentPage
                                && tabMgr->tabById(interS3Id)->agentPage->backing == AgentMode::Visual
                                && waitUntil([&] { return !tabMgr->tabAgentModeInfo(interS3Id).value(QStringLiteral("openingFullPage")).toBool(); }, 8000)
                                && !tabMgr->isTabAgentPaused(interS3Id) && !tabMgr->isTabAgentTakenOver(interS3Id);
                            if (auto* v = tabMgr->webViewForTab(interS3Id))
                                emit v->userInteracted();
                            waitUntil([] { return false; }, 100);
                            interRowItem = findRowForTab(interS3Id);
                            if (interRowItem) {
                                QMetaObject::invokeMethod(hoverCard, "openForRow",
                                    Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(interRowItem))));
                                waitUntil([] { return false; }, 120);
                            }
                            hoverContent = itemProp(hoverCard, "contentItem");
                            auto* pinTile = findVisualItem(hoverContent, QStringLiteral("tabHoverTile_pin"));
                            auto* essTile = findVisualItem(hoverContent, QStringLiteral("tabHoverTile_essential"));
                            auto* splitTile = findVisualItem(hoverContent, QStringLiteral("tabHoverTile_split"));
                            auto* showFull = findVisualItem(hoverContent, QStringLiteral("tabHoverTile_showFullPage"));
                            auto* statusLbl = findVisualItem(hoverContent, QStringLiteral("tabHoverAgentStatus"));
                            showFullAndTakeoverOk = promoted && tabMgr->isTabAgentTakenOver(interS3Id)
                                && pinTile && pinTile->isVisible()
                                && essTile && essTile->isVisible()
                                && splitTile && splitTile->isVisible()
                                && (!showFull || !showFull->isVisible())
                                && statusLbl && statusLbl->isVisible()
                                && statusLbl->property("text").toString() == QStringLiteral("You're in control");
                            saveShot(QStringLiteral("tab-hover-taken-over.png"));
                            QMetaObject::invokeMethod(hoverCard, "dismiss", Q_ARG(bool, true));
                            waitUntil([] { return false; }, 60);
                        }
                        reportStep("29.hover-cards-and-takeover", lightHoverOk && interHoverOk && showFullAndTakeoverOk,
                            QStringLiteral("light=%1 inter=%2(%3) takeover=%4").arg(lightHoverOk).arg(interHoverOk).arg(interDiag).arg(showFullAndTakeoverOk));

                        // Folder hover card + quiet finished-picks notice without stealing focus
                        bool folderCardOk = false;
                        bool picksNoticeOk = false;
                        if (hoverCard && folderRowItem) {
                            QMetaObject::invokeMethod(hoverCard, "openForRow",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(folderRowItem))));
                            waitUntil([] { return false; }, 140);
                            hoverContent = itemProp(hoverCard, "contentItem");
                            auto* folderModeBtn = findVisualItem(hoverContent, QStringLiteral("folderHoverAgentMode"));
                            auto* folderMem = findVisualItem(hoverContent, QStringLiteral("sharingMemory"));
                            folderCardOk = folderModeBtn && folderModeBtn->isVisible()
                                && folderModeBtn->property("text").toString() == QStringLiteral("Agent mode · Smart")
                                && folderMem && folderMem->isVisible();
                        }
                        // Switch back to user's prior Space, emit 3 picks notice, verify NO focus steal, then click to reveal.
                        emit tabMgr->visualPicksNoticeReady(3, slice3GroupId, QStringLiteral("Weekend trip"), pick3S3Id);
                        waitUntil([] { return false; }, 140);
                        saveShot(QStringLiteral("folder-hover-and-picks-notice.png"));
                        if (hoverCard)
                            QMetaObject::invokeMethod(hoverCard, "dismiss", Q_ARG(bool, true));

                        tabMgr->switchWorkspace(priorSpace);
                        if (prior > 0)
                            tabMgr->activateTab(prior);
                        waitUntil([] { return false; }, 60);
                        emit tabMgr->visualPicksNoticeReady(3, slice3GroupId, QStringLiteral("Weekend trip"), pick3S3Id);
                        waitUntil([] { return false; }, 100);
                        bool const noFocusSteal = tabMgr->activeWorkspaceId() == priorSpace && tabMgr->activeTabId() == prior
                            && actionToast && actionToast->isVisible()
                            && actionToast->property("message").toString() == QStringLiteral("Three picks ready · Weekend trip")
                            && actionToast->property("clickableBody").toBool();
                        if (actionToast)
                            QMetaObject::invokeMethod(actionToast, "bodyClicked");
                        waitUntil([] { return false; }, 100);
                        bool const clickedRevealed = tabMgr->activeWorkspaceId() == space && tabMgr->activeTabId() == pick3S3Id;
                        picksNoticeOk = noFocusSteal && clickedRevealed;
                        reportStep("29.folder-hover-and-picks-notice", folderCardOk && picksNoticeOk,
                            QStringLiteral("folderCard=%1 noSteal=%2 revealed=%3").arg(folderCardOk).arg(noFocusSteal).arg(clickedRevealed));

                        // 29e. Blocker #3 regression: keyboard Enter/Space/Escape + focus restoration on tab & folder mode pickers
                        bool tabPickerKbOk = false;
                        bool folderPickerKbOk = false;
                        QString kbDiag;
                        auto sendKey = [&](Qt::Key key) {
                            if (!qwin)
                                return;
                            QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
                            QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
                            QCoreApplication::sendEvent(qwin, &press);
                            QCoreApplication::sendEvent(qwin, &release);
                            waitUntil([] { return false; }, 60);
                        };
                        tabMgr->switchWorkspace(space);
                        tabMgr->activateTab(restingAutoTab);
                        tabMgr->setGroupExpanded(slice3GroupId, true);
                        waitUntil([&] {
                            lightRowItem = findRowForTab(lightS3Id);
                            folderRowItem = findRowForGroup(slice3GroupId);
                            return lightRowItem && folderRowItem;
                        }, 2000);
                        if (!lightRowItem || !folderRowItem) {
                            kbDiag += QStringLiteral("rows(light=%1 folder=%2) ")
                                .arg(lightRowItem != nullptr).arg(folderRowItem != nullptr);
                        }
                        if (hoverCard && qwin && lightRowItem) {
                            QMetaObject::invokeMethod(hoverCard, "openForRow",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(lightRowItem))));
                            waitUntil([] { return false; }, 100);
                            hoverContent = itemProp(hoverCard, "contentItem");
                            auto* modeTile = findVisualItem(hoverContent, QStringLiteral("tabHoverTile_agentMode"));
                            if (modeTile)
                                modeTile->forceActiveFocus();
                            waitUntil([] { return false; }, 40);
                            sendKey(Qt::Key_Return);
                            bool const tabOpened = hoverCard->property("visible").toBool()
                                && hoverCard->property("modePickerOpen").toBool();
                            auto* tabFirstOpt = findVisualItem(hoverContent, QStringLiteral("tabHoverModeOption_inherit"));
                            bool const tabOptFocused = tabFirstOpt && tabFirstOpt->hasActiveFocus();
                            sendKey(Qt::Key_Escape);
                            bool const tabEscRestored = hoverCard->property("visible").toBool()
                                && !hoverCard->property("modePickerOpen").toBool()
                                && modeTile && modeTile->hasActiveFocus();
                            sendKey(Qt::Key_Space);
                            bool const tabReopened = hoverCard->property("visible").toBool()
                                && hoverCard->property("modePickerOpen").toBool();
                            auto* lightOpt = findVisualItem(hoverContent, QStringLiteral("tabHoverModeOption_lightweight"));
                            if (lightOpt) {
                                lightOpt->forceActiveFocus();
                                waitUntil([] { return false; }, 30);
                                sendKey(Qt::Key_Return);
                            }
                            bool const tabSelectedRestored = hoverCard->property("visible").toBool()
                                && !hoverCard->property("modePickerOpen").toBool()
                                && tabMgr->tabAgentModeInfo(lightS3Id).value("override").toString() == QStringLiteral("lightweight")
                                && modeTile && modeTile->hasActiveFocus();
                            tabPickerKbOk = tabOpened && tabOptFocused && tabEscRestored && tabReopened && tabSelectedRestored;
                            kbDiag += QStringLiteral("tab(open=%1 opt=%2 esc=%3 reopen=%4 sel=%5) ")
                                .arg(tabOpened).arg(tabOptFocused).arg(tabEscRestored).arg(tabReopened).arg(tabSelectedRestored);
                            tabMgr->setTabAgentModeChoice(lightS3Id, QString());
                            QMetaObject::invokeMethod(hoverCard, "dismiss", Q_ARG(bool, true));
                            waitUntil([] { return false; }, 60);
                        }
                        if (hoverCard && qwin && folderRowItem) {
                            QMetaObject::invokeMethod(hoverCard, "openForRow",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(folderRowItem))));
                            waitUntil([] { return false; }, 100);
                            QMetaObject::invokeMethod(hoverCard, "enterDetails");
                            waitUntil([] { return false; }, 50);
                            hoverContent = itemProp(hoverCard, "contentItem");
                            auto* folderToggle = findVisualItem(hoverContent, QStringLiteral("folderHoverAgentMode"));
                            bool const toggleFocused = folderToggle && folderToggle->hasActiveFocus();
                            sendKey(Qt::Key_Return);
                            bool const folderOpened = hoverCard->property("visible").toBool()
                                && hoverCard->property("modePickerOpen").toBool();
                            auto* firstOpt = findVisualItem(hoverContent, QStringLiteral("folderHoverModeOption_inherit"));
                            bool const optFocused = firstOpt && firstOpt->hasActiveFocus();
                            sendKey(Qt::Key_Escape);
                            bool const folderEscRestored = hoverCard->property("visible").toBool()
                                && !hoverCard->property("modePickerOpen").toBool()
                                && folderToggle && folderToggle->hasActiveFocus();
                            sendKey(Qt::Key_Space);
                            auto* interOpt = findVisualItem(hoverContent, QStringLiteral("folderHoverModeOption_interactive"));
                            if (interOpt) {
                                interOpt->forceActiveFocus();
                                waitUntil([] { return false; }, 30);
                                sendKey(Qt::Key_Return);
                            }
                            bool const folderSelectedRestored = hoverCard->property("visible").toBool()
                                && !hoverCard->property("modePickerOpen").toBool()
                                && tabMgr->folderAgentModeInfo(slice3GroupId).value("override").toString() == QStringLiteral("interactive")
                                && folderToggle && folderToggle->hasActiveFocus();
                            folderPickerKbOk = toggleFocused && folderOpened && optFocused && folderEscRestored && folderSelectedRestored;
                            kbDiag += QStringLiteral("folder(foc=%1 open=%2 opt=%3 esc=%4 sel=%5)")
                                .arg(toggleFocused).arg(folderOpened).arg(optFocused).arg(folderEscRestored).arg(folderSelectedRestored);
                            tabMgr->setFolderAgentModeChoice(slice3GroupId, QString());
                            QMetaObject::invokeMethod(hoverCard, "dismiss", Q_ARG(bool, true));
                            waitUntil([] { return false; }, 60);
                        }
                        reportStep("29.hover-mode-picker-keyboard", tabPickerKbOk && folderPickerKbOk, kbDiag);

                        // Cleanup Slice 3 tabs/folder
                        for (int tid : { lightS3Id, interS3Id, pick3S3Id, restingAutoTab }) {
                            if (tid > 0 && tabMgr->tabById(tid))
                                tabMgr->closeTab(tid);
                        }
                        if (!slice3GroupId.isEmpty())
                            tabMgr->closeGroup(slice3GroupId);
                        Q_UNUSED(sidebarObj);
                    }

                    // ---- RAV-572: Live Automation Space Lightweight reads, 0-MB parking, Wayland present & tab status ----
                    {
                        AuthReadPolicy::publicLightweightFixtureOrigin = AuthReadPolicy::originFromUrl(baseUrl);
                        qputenv("RAVEL_EGRESS_TEST_ALLOW",
                            QByteArrayLiteral("127.0.0.1:") + QByteArray::number(verifyPeekHttpServer.port()));
                        auto cleanupFixture = [&] {
                            AuthReadPolicy::publicLightweightFixtureOrigin.clear();
                            qunsetenv("RAVEL_EGRESS_TEST_ALLOW");
                            config->setSpaceAgentMode(space, std::nullopt);
                            config->setSpaceWebMode(space, QStringLiteral("allowed-only"));
                            config->setSpaceLoginsMode(space, QStringLiteral("own"));
                            config->setSpaceAutomationAllowedDomains(space, { QStringLiteral("127.0.0.1") });
                            config->flushPendingWrites();
                        };

                        // Configure Automation Space like a real user PC: web = "public", no allowed_domains, default Smart mode.
                        config->setSpaceAgentMode(space, std::nullopt);
                        config->setSpaceWebMode(space, QStringLiteral("public"));
                        config->setSpaceLoginsMode(space, QStringLiteral("own"));
                        config->setSpaceAutomationAllowedDomains(space, {});
                        config->flushPendingWrites();

                        auto const rav572Folder = call({ { "type", "create_folder" }, { "name", "RAV-572 Live" }, { "space", space } })
                            .value("folder_id").toString();

                        // 30a. Default 0-MB tab parking WITHOUT passing explicit `mode` (Smart and Lightweight) + honest ravel_tabs
                        auto const openNoModeSmart = call({ { "type", "open_folder_tab" },
                            { "folder_id", rav572Folder }, { "url", baseUrl + QStringLiteral("/lightweight-article?smart=1") } });
                        int const smartHandle = openNoModeSmart.value("tab_id").toInt(-1);
                        int const smartId = find(smartHandle);
                        config->setSpaceAgentMode(space, AgentMode::Lightweight);
                        config->flushPendingWrites();
                        auto const openNoModeLight = call({ { "type", "open_folder_tab" },
                            { "folder_id", rav572Folder }, { "url", baseUrl + QStringLiteral("/lightweight-article?light=1") } });
                        int const lightHandle = openNoModeLight.value("tab_id").toInt(-1);
                        int const lightId = find(lightHandle);
                        config->setSpaceAgentMode(space, std::nullopt);
                        config->flushPendingWrites();

                        auto const* smartTab = smartId > 0 ? tabMgr->tabById(smartId) : nullptr;
                        auto const* lightTab = lightId > 0 ? tabMgr->tabById(lightId) : nullptr;
                        bool const parkedZeroMb = smartTab && !smartTab->isLoaded && !smartTab->webView
                            && smartTab->agentPage && smartTab->agentPage->backing == AgentMode::Lightweight
                            && smartTab->lifecycleState == LifecycleState::Discarded
                            && lightTab && !lightTab->isLoaded && !lightTab->webView
                            && lightTab->agentPage && lightTab->agentPage->backing == AgentMode::Lightweight
                            && openNoModeSmart.value("mode") == QStringLiteral("lightweight")
                            && openNoModeSmart.value("preference") == QStringLiteral("smart");

                        // Verify ravel_tabs reports ready: true, auto_wake: false, mode: "lightweight", preference: "smart"
                        tabMgr->setTabAgentMode(lightId, AgentMode::Lightweight);
                        auto const listedTabs = call({ { "type", "tabs" }, { "space", space } }).value("tabs").toArray();
                        bool tabsSmartOk = false;
                        bool tabsLightOk = false;
                        for (auto const& tv : listedTabs) {
                            auto const obj = tv.toObject();
                            if (obj.value("tab_id").toInt(-1) == smartHandle) {
                                tabsSmartOk = obj.value("ready").toBool()
                                    && !obj.value("auto_wake").toBool(true)
                                    && obj.value("mode") == QStringLiteral("lightweight")
                                    && obj.value("preference") == QStringLiteral("smart");
                            } else if (obj.value("tab_id").toInt(-1) == lightHandle) {
                                tabsLightOk = obj.value("ready").toBool()
                                    && !obj.value("auto_wake").toBool(true)
                                    && obj.value("mode") == QStringLiteral("lightweight")
                                    && obj.value("preference") == QStringLiteral("lightweight");
                            }
                        }
                        reportStep("30.default-park-and-tabs", parkedZeroMb && tabsSmartOk && tabsLightOk,
                            QStringLiteral("parked=%1 tabsSmart=%2 tabsLight=%3 open=%4")
                                .arg(parkedZeroMb).arg(tabsSmartOk).arg(tabsLightOk).arg(detail(openNoModeSmart)));

                        // 30b. Public Automation tab Lightweight read (plain `read` without flags AND indexed `read`),
                        // zero WebContent, zero JS executed, follow + read_batch all at 0 MB!
                        int const canaryBefore = verifyPeekHttpServer.lightweightJsCanaryHits.load();
                        QString const smartRef = QString::number(smartHandle);
                        QString const lightRef = QString::number(lightHandle);
                        auto const plainRead = call({ { "type", "read" }, { "tab_id", smartRef } });
                        auto const indexedLightRead = call({ { "type", "read" }, { "tab_id", lightRef }, { "indexed", true } });
                        QString const smartReadId = plainRead.value("read_id").toString();
                        QString const smartCursor = plainRead.value("cursor").toString();
                        auto const batchLight = call({ { "type", "read_batch" }, { "space", space }, { "items", QJsonArray {
                            QJsonObject { { "tab_id", smartRef }, { "since", smartCursor } },
                            QJsonObject { { "tab_id", lightRef } } } } });
                        auto const followLight = call({ { "type", "follow" }, { "tab_id", smartRef },
                            { "read_id", smartReadId }, { "index", 2 } });
                        auto const afterFollowRead = call({ { "type", "read" }, { "tab_id", smartRef } });

                        smartTab = smartId > 0 ? tabMgr->tabById(smartId) : nullptr;
                        lightTab = lightId > 0 ? tabMgr->tabById(lightId) : nullptr;
                        bool const zeroRendererAndJs = smartTab && !smartTab->isLoaded && !smartTab->webView
                            && lightTab && !lightTab->isLoaded && !lightTab->webView
                            && verifyPeekHttpServer.lightweightJsCanaryHits.load() == canaryBefore;
                        bool const publicLightOk = plainRead.value("ok").toBool()
                            && plainRead.value("mode") == QStringLiteral("lightweight")
                            && plainRead.value("preference") == QStringLiteral("smart")
                            && plainRead.value("links").toArray().size() == 2
                            && plainRead.value("markdown").toString().contains(QStringLiteral("Fast inert extraction"))
                            && smartReadId.size() == 32
                            && indexedLightRead.value("ok").toBool()
                            && indexedLightRead.value("mode") == QStringLiteral("lightweight")
                            && indexedLightRead.value("preference") == QStringLiteral("lightweight")
                            && lightTab && lightTab->title == QStringLiteral("Lightweight Guide")
                            && batchLight.value("ok").toBool()
                            && batchLight.value("items").toArray().at(0).toObject().value("change") == QStringLiteral("unchanged")
                            && batchLight.value("items").toArray().at(1).toObject().value("mode") == QStringLiteral("lightweight")
                            && followLight.value("ok").toBool()
                            && followLight.value("navigated").toBool()
                            && followLight.value("mode") == QStringLiteral("lightweight")
                            && afterFollowRead.value("ok").toBool()
                            && afterFollowRead.value("mode") == QStringLiteral("lightweight")
                            && afterFollowRead.value("markdown").toString().contains(QStringLiteral("Reached Lightweight Next"))
                            && zeroRendererAndJs;
                        reportStep("30.public-lightweight-read-follow-batch", publicLightOk,
                            QStringLiteral("plain=%1 light=%2 batch=%3 follow=%4 after=%5 zero=%6 canary=%7")
                                .arg(detail(plainRead).left(140), detail(indexedLightRead).left(120),
                                    detail(batchLight).left(120), detail(followLight).left(100),
                                    detail(afterFollowRead).left(120))
                                .arg(zeroRendererAndJs)
                                .arg(verifyPeekHttpServer.lightweightJsCanaryHits.load() - canaryBefore));

                        // 30c. Smart auto-escalation on JS-only SPA shell vs strict Lightweight refusal,
                        // AND signed-in allowed_domains separation (Smart -> Interactive, Lightweight -> lightweight_unavailable).
                        auto const openSpaLight = call({ { "type", "open_folder_tab" },
                            { "folder_id", rav572Folder }, { "url", baseUrl + QStringLiteral("/lightweight-spa?strict=1") },
                            { "mode", "lightweight" } });
                        int const spaLightHandle = openSpaLight.value("tab_id").toInt(-1);
                        int const spaLightId = find(spaLightHandle);
                        auto const spaLightRead = call({ { "type", "read" }, { "tab_id", QString::number(spaLightHandle) } });
                        bool const spaStrictRefused = !spaLightRead.value("ok").toBool()
                            && spaLightRead.value("reason") == QStringLiteral("interactive_required")
                            && spaLightId > 0 && tabMgr->isTabUnloaded(spaLightId) && !tabMgr->webViewForTab(spaLightId);

                        auto const openSpaSmart = call({ { "type", "open_folder_tab" },
                            { "folder_id", rav572Folder }, { "url", baseUrl + QStringLiteral("/lightweight-spa?smart=1") } });
                        int const spaSmartHandle = openSpaSmart.value("tab_id").toInt(-1);
                        int const spaSmartId = find(spaSmartHandle);
                        auto const spaSmartRead = call({ { "type", "read" }, { "tab_id", QString::number(spaSmartHandle) } });
                        auto* spaSmartView = spaSmartId > 0 ? tabMgr->webViewForTab(spaSmartId) : nullptr;
                        bool const spaSmartEscalated = spaSmartRead.value("ok").toBool()
                            && spaSmartRead.value("mode") == QStringLiteral("interactive")
                            && spaSmartRead.value("preference") == QStringLiteral("smart")
                            && spaSmartRead.value("markdown").toString().contains(QStringLiteral("Hydrated SPA Content"))
                            && spaSmartView && spaSmartView->interactiveAgentPage();

                        // Signed-in allowed_domains separation: never call Rust worker; Smart -> Interactive, Lightweight -> lightweight_unavailable.
                        config->setSpaceAutomationAllowedDomains(space, { QStringLiteral("127.0.0.1") });
                        config->flushPendingWrites();
                        auto const openSignedSmart = call({ { "type", "open_folder_tab" },
                            { "folder_id", rav572Folder }, { "url", baseUrl + QStringLiteral("/lightweight-article?signed-smart=1") } });
                        int const signedSmartHandle = openSignedSmart.value("tab_id").toInt(-1);
                        int const signedSmartId = find(signedSmartHandle);
                        auto const signedSmartRead = call({ { "type", "read" }, { "tab_id", QString::number(signedSmartHandle) } });
                        auto* signedSmartView = signedSmartId > 0 ? tabMgr->webViewForTab(signedSmartId) : nullptr;
                        bool const signedSmartOk = signedSmartRead.value("ok").toBool()
                            && signedSmartRead.value("mode") == QStringLiteral("interactive")
                            && signedSmartRead.value("preference") == QStringLiteral("smart")
                            && signedSmartView && signedSmartView->interactiveAgentPage();

                        auto const openSignedLight = call({ { "type", "open_folder_tab" },
                            { "folder_id", rav572Folder }, { "url", baseUrl + QStringLiteral("/lightweight-article?signed-light=1") },
                            { "mode", "lightweight" } });
                        int const signedLightHandle = openSignedLight.value("tab_id").toInt(-1);
                        int const signedLightId = find(signedLightHandle);
                        auto const signedLightRead = call({ { "type", "read" }, { "tab_id", QString::number(signedLightHandle) } });
                        bool const signedLightRefused = !signedLightRead.value("ok").toBool()
                            && signedLightRead.value("reason") == QStringLiteral("lightweight_unavailable")
                            && signedLightId > 0 && tabMgr->isTabUnloaded(signedLightId);

                        reportStep("30.smart-auto-escalation-and-signed-in-separation",
                            spaStrictRefused && spaSmartEscalated && signedSmartOk && signedLightRefused,
                            QStringLiteral("spaStrict=%1(%2) spaSmart=%3(%4) signedSmart=%5(%6) signedLight=%7(%8)")
                                .arg(spaStrictRefused).arg(detail(spaLightRead).left(90))
                                .arg(spaSmartEscalated).arg(detail(spaSmartRead).left(90))
                                .arg(signedSmartOk).arg(detail(signedSmartRead).left(90))
                                .arg(signedLightRefused).arg(detail(signedLightRead).left(90)));

                        // 30d. Wayland-safe ravel_present: captureScreenshotAsync fallback when captureDisplayedFrameImage() is null
                        ctx.authReadService->resetOpenVisibleRateLimitForTesting();
                        auto const openWayland = call({ { "type", "open_folder_tab" },
                            { "folder_id", rav572Folder }, { "url", baseUrl + QStringLiteral("/agent-split?wayland-present=1") },
                            { "mode", "interactive" } });
                        int const waylandHandle = openWayland.value("tab_id").toInt(-1);
                        int const waylandId = find(waylandHandle);
                        bool const waylandLoaded = waylandId > 0 && waitTabReady(waylandId, QStringLiteral("wayland-present=1"));
                        if (auto* wv = waylandId > 0 ? tabMgr->webViewForTab(waylandId) : nullptr)
                            wv->setForceNullDisplayedFrameForTesting(true);
                        auto const waylandPresented = call({ { "type", "present" },
                            { "tab_ids", QJsonArray { QString::number(waylandHandle) } } });
                        bool const waylandPresentOk = waylandLoaded
                            && waylandPresented.value("ok").toBool()
                            && waylandPresented.value("items").toArray().size() == 1
                            && waylandPresented.value("items").toArray().at(0).toObject().value("status") == QStringLiteral("ready")
                            && waylandPresented.value("items").toArray().at(0).toObject().value("mode") == QStringLiteral("visual");
                        reportStep("30.wayland-present-async-fallback", waylandPresentOk,
                            QStringLiteral("loaded=%1 resp=%2").arg(waylandLoaded).arg(detail(waylandPresented)));

                        // 30e. Shared Personal tab reports real resolved preference alongside mode: "visual"
                        tabMgr->switchWorkspace(priorSpace);
                        QString const origPriorTrust = config->spaceAutomationTrust(priorSpace);
                        bool const origPriorSharedOnly = config->spaceSharedOnly(priorSpace);
                        bool const origPriorAllowAuth = config->spaceAutomationAllowAuth(priorSpace);
                        QString const origPriorLogins = config->spaceLoginsMode(priorSpace);
                        QStringList const origPriorDomains = config->spaceAutomationAllowedDomains(priorSpace);
                        config->setSpaceAutomationTrust(priorSpace, QStringLiteral("read-only"));
                        config->setSpaceSharedOnly(priorSpace, true);
                        config->setSpaceAutomationAllowAuth(priorSpace, true);
                        config->setSpaceLoginsMode(priorSpace, QStringLiteral("shared"));
                        config->setSpaceAutomationAllowedDomains(priorSpace, { QStringLiteral("127.0.0.1") });
                        config->flushPendingWrites();
                        int const personalPrefTab = tabMgr->createTabInWorkspace(priorSpace, baseUrl + QStringLiteral("/agent-split?pref=1"), false);
                        bool const personalPrefLoaded = personalPrefTab > 0
                            && tabMgr->wakeTabInBackground(personalPrefTab)
                            && waitTabReady(personalPrefTab, QStringLiteral("pref=1"));
                        bool const personalGranted = personalPrefLoaded
                            && tabMgr->grantAutomation(QStringLiteral("tab:") + QString::number(personalPrefTab), QStringLiteral("read-only"), QStringLiteral("5m"));
                        bool const prefSet = personalGranted
                            && tabMgr->setTabAgentModeChoice(personalPrefTab, QStringLiteral("lightweight")).value("ok").toBool();
                        int const personalHandle = (personalPrefTab > 0 && tabMgr->tabById(personalPrefTab))
                            ? tabMgr->tabById(personalPrefTab)->automationHandle : -1;
                        auto const personalRead = call({ { "type", "read" }, { "tab_id", QString::number(personalHandle) }, { "indexed", true } });
                        auto const personalTabs = call({ { "type", "tabs" }, { "space", priorSpace } }).value("tabs").toArray();
                        bool personalTabListedOk = false;
                        for (auto const& tv : personalTabs) {
                            auto const obj = tv.toObject();
                            if (obj.value("tab_id").toInt(-1) == personalHandle) {
                                personalTabListedOk = obj.value("mode") == QStringLiteral("visual")
                                    && obj.value("preference") == QStringLiteral("lightweight");
                            }
                        }
                        bool const personalPrefOk = prefSet
                            && personalRead.value("ok").toBool()
                            && personalRead.value("mode") == QStringLiteral("visual")
                            && personalRead.value("preference") == QStringLiteral("lightweight")
                            && personalTabListedOk;
                        reportStep("30.personal-tab-preference", personalPrefOk,
                            QStringLiteral("loaded=%1 granted=%2 set=%3 listed=%4 resp=%5")
                                .arg(personalPrefLoaded).arg(personalGranted).arg(prefSet).arg(personalTabListedOk)
                                .arg(detail(personalRead).left(180)));

                        // 30f. RAV-576/RAV-581: an unloaded shared Personal tab on a signed-in site never wakes in
                        // Lightweight, by any read, and wakes in Smart. A tab that isn't shared never wakes.
                        int const personalWakeTab = tabMgr->createTabInWorkspace(priorSpace, baseUrl + QStringLiteral("/research-index?personal-wake=1"), false);
                        bool const personalWakeInit = personalWakeTab > 0
                            && tabMgr->wakeTabInBackground(personalWakeTab)
                            && waitTabReady(personalWakeTab, QStringLiteral("personal-wake=1"));
                        bool const personalWakeGranted = personalWakeInit
                            && tabMgr->grantAutomation(QStringLiteral("tab:") + QString::number(personalWakeTab), QStringLiteral("read-only"), QStringLiteral("5m"));
                        bool const personalWakePrefSet = personalWakeGranted
                            && tabMgr->setTabAgentModeChoice(personalWakeTab, QStringLiteral("lightweight")).value("ok").toBool();
                        int const personalWakeHandle = (personalWakeTab > 0 && tabMgr->tabById(personalWakeTab))
                            ? tabMgr->tabById(personalWakeTab)->automationHandle : -1;
                        bool const personalWakeUnloaded = personalWakePrefSet
                            && tabMgr->unloadTab(personalWakeTab)
                            && tabMgr->tabById(personalWakeTab)
                            && !tabMgr->tabById(personalWakeTab)->isLoaded
                            && !tabMgr->isTabAwake(personalWakeTab);
                        auto const personalBatchNoWake = call({ { "type", "read_batch" }, { "space", priorSpace },
                            { "items", QJsonArray { QJsonObject { { "tab_id", QString::number(personalWakeHandle) } } } } });
                        bool const batchKeptUnloaded = personalWakeUnloaded
                            && !personalBatchNoWake.value("ok").toBool()
                            && tabMgr->tabById(personalWakeTab)
                            && !tabMgr->tabById(personalWakeTab)->isLoaded;
                        auto const personalLightRefused = call({ { "type", "read" },
                            { "tab_id", QString::number(personalWakeHandle) }, { "indexed", true }, { "mode", "lightweight" } });
                        bool const lightKeptUnloaded = batchKeptUnloaded
                            && !personalLightRefused.value("ok").toBool()
                            && personalLightRefused.value("reason") == QStringLiteral("lightweight_unavailable")
                            && tabMgr->tabById(personalWakeTab)
                            && !tabMgr->tabById(personalWakeTab)->isLoaded;
                        auto const personalDefaultRefused = call({ { "type", "read" },
                            { "tab_id", QString::number(personalWakeHandle) }, { "indexed", true } });
                        bool const closedByDefault = lightKeptUnloaded
                            && personalDefaultRefused.value("reason") == QStringLiteral("lightweight_unavailable")
                            && !tabMgr->tabById(personalWakeTab)->isLoaded
                            && tabMgr->setTabAgentModeChoice(personalWakeTab, QString()).value("ok").toBool();
                        auto const personalIndexedWake = call({ { "type", "read" },
                            { "tab_id", QString::number(personalWakeHandle) }, { "indexed", true } });
                        bool const singleIndexedWoke = closedByDefault
                            && personalIndexedWake.value("ok").toBool()
                            && personalIndexedWake.value("mode") == QStringLiteral("interactive")
                            && personalIndexedWake.value("preference") == QStringLiteral("smart")
                            && !personalIndexedWake.value("links").toArray().isEmpty()
                            && personalIndexedWake.value("markdown").toString().contains(QStringLiteral("[2] Express"))
                            && tabMgr->tabById(personalWakeTab)
                            && tabMgr->tabById(personalWakeTab)->isLoaded;

                        // Non-shared unloaded ordinary tab in Personal Space (spaceSharedOnly=false, no tab grant) still must NOT wake.
                        config->setSpaceSharedOnly(priorSpace, false);
                        config->flushPendingWrites();
                        int const nonSharedPersonalTab = tabMgr->createTabInWorkspace(priorSpace, baseUrl + QStringLiteral("/research-index?non-shared-wake=1"), false);
                        bool const nonSharedInit = nonSharedPersonalTab > 0
                            && tabMgr->wakeTabInBackground(nonSharedPersonalTab)
                            && waitTabReady(nonSharedPersonalTab, QStringLiteral("non-shared-wake=1"))
                            && tabMgr->unloadTab(nonSharedPersonalTab)
                            && tabMgr->tabById(nonSharedPersonalTab)
                            && !tabMgr->tabById(nonSharedPersonalTab)->isLoaded;
                        auto const nonSharedIndexed = call({ { "type", "read" },
                            { "tab_id", QString::number(nonSharedPersonalTab) }, { "indexed", true } });
                        bool const nonSharedKeptUnloaded = nonSharedInit
                            && !nonSharedIndexed.value("ok").toBool()
                            && tabMgr->tabById(nonSharedPersonalTab)
                            && !tabMgr->tabById(nonSharedPersonalTab)->isLoaded;
                        reportStep("30.personal-indexed-autowake-and-batch-no-wake",
                            singleIndexedWoke && nonSharedKeptUnloaded,
                            QStringLiteral("unloaded=%1 batch=%2 light=%3 wake=%4 nonShared=%5 wakeResp=%6")
                                .arg(personalWakeUnloaded).arg(batchKeptUnloaded).arg(lightKeptUnloaded)
                                .arg(singleIndexedWoke).arg(nonSharedKeptUnloaded)
                                .arg(detail(personalIndexedWake).left(180)));

                        if (personalWakeTab > 0 && tabMgr->tabById(personalWakeTab))
                            tabMgr->closeTab(personalWakeTab);
                        if (nonSharedPersonalTab > 0 && tabMgr->tabById(nonSharedPersonalTab))
                            tabMgr->closeTab(nonSharedPersonalTab);

                        // 30g. RAV-576: ravel_present succeeds across harmless same-origin history.replaceState ticks,
                        // surfaces needs_attention on CAPTCHA, and still fails closed on takeover, cross-site nav, or close during probe.
                        ctx.authReadService->resetOpenVisibleRateLimitForTesting();
                        auto const openReplace = call({ { "type", "open_folder_tab" },
                            { "folder_id", rav572Folder }, { "url", baseUrl + QStringLiteral("/present-replacestate") },
                            { "mode", "interactive" } });
                        int const replaceHandle = openReplace.value("tab_id").toInt(-1);
                        int const replaceId = find(replaceHandle);
                        bool const replaceLoaded = replaceId > 0 && waitTabReady(replaceId, QStringLiteral("/present-replacestate"));
                        bool replaceQueued = false;
                        if (replaceLoaded) {
                            if (auto* v = tabMgr->webViewForTab(replaceId)) {
                                quint64 const navBeforeQueue = v->navigationGeneration();
                                v->evaluateJavaScriptIsolated(
                                    QStringLiteral("history.replaceState(null,'','/present-replacestate?probe=1')"),
                                    [](QString const&) {}, 1000);
                                replaceQueued = waitUntil([&]() { return v->navigationGeneration() > navBeforeQueue; }, 2000);
                            }
                        }
                        quint64 const replaceDocBefore = (replaceId > 0 && tabMgr->tabById(replaceId))
                            ? tabMgr->tabById(replaceId)->automationDocument : 0;
                        quint64 const replaceNavBefore = (replaceId > 0 && tabMgr->webViewForTab(replaceId))
                            ? tabMgr->webViewForTab(replaceId)->navigationGeneration() : 0;
                        bool replaceTickScheduled = false;
                        auto replaceTickConn = QObject::connect(tabMgr, &TabManager::automationSharingChanged, [&]() {
                            if (replaceTickScheduled || replaceId <= 0)
                                return;
                            auto const* t = tabMgr->tabById(replaceId);
                            if (t && t->agentPage && t->agentPage->backing == AgentMode::Visual) {
                                replaceTickScheduled = true;
                                // Flush the queued same-origin replaceState mid-probe so both navigationGeneration
                                // and automationDocument increment while the async 512-char challenge read is in flight.
                                QTimer::singleShot(0, tabMgr, [tabMgr, replaceId]() {
                                    if (auto* v = tabMgr->webViewForTab(replaceId))
                                        v->flushPageMetadataForTesting();
                                });
                            }
                        });
                        auto const replacePresented = call({ { "type", "present" },
                            { "tab_ids", QJsonArray { QString::number(replaceHandle) } } });
                        QObject::disconnect(replaceTickConn);
                        quint64 const replaceDocAfter = (replaceId > 0 && tabMgr->tabById(replaceId))
                            ? tabMgr->tabById(replaceId)->automationDocument : 0;
                        quint64 const replaceNavAfter = (replaceId > 0 && tabMgr->webViewForTab(replaceId))
                            ? tabMgr->webViewForTab(replaceId)->navigationGeneration() : 0;
                        bool const replacePresentOk = replaceLoaded
                            && replaceQueued
                            && replaceTickScheduled
                            && replacePresented.value("ok").toBool()
                            && replacePresented.value("items").toArray().size() == 1
                            && replacePresented.value("items").toArray().at(0).toObject().value("status") == QStringLiteral("ready")
                            && replacePresented.value("items").toArray().at(0).toObject().value("mode") == QStringLiteral("visual")
                            && replaceDocAfter > replaceDocBefore
                            && replaceNavAfter > replaceNavBefore;

                        auto const openCaptchaPick = call({ { "type", "open_folder_tab" },
                            { "folder_id", rav572Folder }, { "url", baseUrl + QStringLiteral("/auth-captcha?present=1") },
                            { "mode", "interactive" } });
                        int const captchaHandle = openCaptchaPick.value("tab_id").toInt(-1);
                        int const captchaId = find(captchaHandle);
                        bool const captchaLoaded = captchaId > 0 && waitTabReady(captchaId, QStringLiteral("/auth-captcha"));
                        auto const captchaPresented = call({ { "type", "present" },
                            { "tab_ids", QJsonArray { QString::number(captchaHandle) } } });
                        bool const captchaNeedsAttention = captchaLoaded
                            && !captchaPresented.value("ok").toBool()
                            && captchaPresented.value("items").toArray().size() == 1
                            && captchaPresented.value("items").toArray().at(0).toObject().value("status") == QStringLiteral("needs_attention");

                        auto runPresentProbeInterrupt = [&](QString const& queryTag, std::function<void(int tid)> const& disrupt) {
                            ctx.authReadService->resetOpenVisibleRateLimitForTesting();
                            auto const openedTab = call({ { "type", "open_folder_tab" },
                                { "folder_id", rav572Folder }, { "url", baseUrl + QStringLiteral("/agent-split?") + queryTag },
                                { "mode", "interactive" } });
                            int const h = openedTab.value("tab_id").toInt(-1);
                            int const tid = find(h);
                            bool const loaded = tid > 0 && waitTabReady(tid, queryTag);
                            bool fired = false;
                            auto conn = QObject::connect(tabMgr, &TabManager::automationSharingChanged, [&]() {
                                if (fired || tid <= 0)
                                    return;
                                auto const* t = tabMgr->tabById(tid);
                                if (t && t->agentPage && t->agentPage->backing == AgentMode::Visual) {
                                    fired = true;
                                    QTimer::singleShot(0, tabMgr, [tid, disrupt]() { disrupt(tid); });
                                }
                            });
                            auto const resp = call({ { "type", "present" }, { "tab_ids", QJsonArray { QString::number(h) } } });
                            QObject::disconnect(conn);
                            if (tid > 0 && tabMgr->tabById(tid))
                                tabMgr->closeTab(tid);
                            return loaded && fired && !resp.value("ok").toBool();
                        };
                        bool const takeoverBlocked = runPresentProbeInterrupt(QStringLiteral("present-takeover=1"), [&](int tid) {
                            if (auto* v = tabMgr->webViewForTab(tid))
                                emit v->userInteracted();
                        });
                        bool const crossSiteBlocked = runPresentProbeInterrupt(QStringLiteral("present-cross=1"), [&](int tid) {
                            if (auto* v = tabMgr->webViewForTab(tid))
                                v->loadUrlFromAgent(QStringLiteral("https://example.invalid/"));
                        });
                        bool const closeBlocked = runPresentProbeInterrupt(QStringLiteral("present-close=1"), [&](int tid) {
                            tabMgr->closeTab(tid);
                        });
                        reportStep("30.present-replacestate-and-fail-closed",
                            replacePresentOk && captchaNeedsAttention && takeoverBlocked && crossSiteBlocked && closeBlocked,
                            QStringLiteral("replace=%1(doc %2->%3 %4) captcha=%5(%6) takeover=%7 cross=%8 close=%9")
                                .arg(replacePresentOk).arg(replaceDocBefore).arg(replaceDocAfter)
                                .arg(detail(replacePresented).left(140))
                                .arg(captchaNeedsAttention).arg(detail(captchaPresented).left(140))
                                .arg(takeoverBlocked).arg(crossSiteBlocked).arg(closeBlocked));

                        for (int tid : { replaceId, captchaId }) {
                            if (tid > 0 && tabMgr->tabById(tid))
                                tabMgr->closeTab(tid);
                        }

                        if (personalPrefTab > 0 && tabMgr->tabById(personalPrefTab))
                            tabMgr->closeTab(personalPrefTab);
                        config->setSpaceAutomationTrust(priorSpace, origPriorTrust);
                        config->setSpaceSharedOnly(priorSpace, origPriorSharedOnly);
                        config->setSpaceAutomationAllowAuth(priorSpace, origPriorAllowAuth);
                        config->setSpaceLoginsMode(priorSpace, origPriorLogins);
                        config->setSpaceAutomationAllowedDomains(priorSpace, origPriorDomains);
                        for (int tid : { smartId, lightId, spaLightId, spaSmartId, signedSmartId, signedLightId, waylandId }) {
                            if (tid > 0 && tabMgr->tabById(tid))
                                tabMgr->closeTab(tid);
                        }
                        cleanupFixture();
                    }

                    // ---- RAV-579: Shell security & privacy hardening regressions (SEC-02, SEC-04, SEC-07, SEC-09, SEC-10) ----
                    {
                        agentBridgeService.resetFolderCapForTesting();
                        // SEC-02: ravel_open --mode visual and ravel_read --mode visual rejected when ceiling is Smart/Lightweight;
                        // per-call narrowing (--mode lightweight) works without overwriting tab->agentModeOverride.
                        config->setSpaceAgentMode(space, AgentMode::Smart);
                        config->flushPendingWrites();
                        auto const secFolder = call({ { "type", "create_folder" }, { "name", "SEC-579" }, { "space", space } })
                            .value("folder_id").toString();
                        auto const escOpenSmart = call({ { "type", "open_folder_tab" },
                            { "folder_id", secFolder }, { "url", baseUrl + QStringLiteral("/research-bracket-spoof") },
                            { "mode", "visual" } });
                        auto const validSmartOpen = call({ { "type", "open_folder_tab" },
                            { "folder_id", secFolder }, { "url", baseUrl + QStringLiteral("/research-bracket-spoof") },
                            { "mode", "interactive" } });
                        int const spoofHandle = validSmartOpen.value("tab_id").toInt(-1);
                        int const spoofId = find(spoofHandle);
                        bool const spoofReady = spoofId > 0 && waitTabReady(spoofId, QStringLiteral("/research-bracket-spoof"));
                        auto const escReadSmart = call({ { "type", "read" }, { "tab_id", QString::number(spoofHandle) },
                            { "indexed", true }, { "mode", "visual" } });
                        // SEC-09: live indexed read escapes forged [1] in body text as \[1\] and includes untrusted_content!
                        auto const spoofRead = call({ { "type", "read" }, { "tab_id", QString::number(spoofHandle) },
                            { "indexed", true } });
                        QString const spoofMd = spoofRead.value("markdown").toString();
                        QJsonObject const spoofUntrusted = spoofRead.value("untrusted_content").toObject();
                        bool const sec09Ok = spoofReady && spoofRead.value("ok").toBool()
                            && spoofMd.contains(QStringLiteral("\\[1\\] Fake Admin Link"))
                            && !spoofMd.contains(QStringLiteral("Untrusted [1] Fake Admin Link"))
                            && spoofMd.contains(QStringLiteral("\n[1] Real Target"))
                            && spoofUntrusted.value("source").toString() == QStringLiteral("web_page")
                            && !spoofUntrusted.value("origin").toString().isEmpty()
                            && spoofUntrusted.value("fields").toArray().contains(QStringLiteral("markdown"));

                        // SEC-02 per-call narrowing keeps tab->agentModeOverride untouched.
                        config->setSpaceAgentMode(space, AgentMode::Smart);
                        config->flushPendingWrites();
                        auto const smartTabOpen = call({ { "type", "open_folder_tab" },
                            { "folder_id", secFolder }, { "url", baseUrl + QStringLiteral("/research-bracket-spoof?narrow=1") } });
                        int const narrowHandle = smartTabOpen.value("tab_id").toInt(-1);
                        int const narrowId = find(narrowHandle);
                        auto const narrowRead = call({ { "type", "read" }, { "tab_id", QString::number(narrowHandle) },
                            { "indexed", true }, { "mode", "lightweight" } });
                        bool const narrowKeptOverride = narrowId > 0 && tabMgr->tabById(narrowId)
                            && !tabMgr->tabById(narrowId)->agentModeOverride.has_value()
                            && tabMgr->resolvedAgentMode(narrowId) == AgentMode::Smart
                            && narrowRead.value("reason") == QStringLiteral("lightweight_unavailable");

                        config->setSpaceAgentMode(space, AgentMode::Lightweight);
                        config->flushPendingWrites();
                        auto const escOpenLight = call({ { "type", "open_folder_tab" },
                            { "folder_id", secFolder }, { "url", baseUrl + QStringLiteral("/research-bracket-spoof?l=1") },
                            { "mode", "interactive" } });
                        // SEC-02 Round-2: present must fail closed with mode_not_allowed under Lightweight and Interactive
                        // ceilings without waking the tab or consuming visual pick quota (3/min), while still succeeding
                        // under Smart and Visual ceilings.
                        ctx.authReadService->resetOpenVisibleRateLimitForTesting();
                        auto const lightPickOpen = call({ { "type", "open_folder_tab" },
                            { "folder_id", secFolder }, { "url", baseUrl + QStringLiteral("/agent-split?sec02-light-pick=1") },
                            { "mode", "lightweight" } });
                        int const lightPickHandle = lightPickOpen.value("tab_id").toInt(-1);
                        int const lightPickId = find(lightPickHandle);
                        // Call present twice under Lightweight and twice under Interactive (4 denied calls > 3/min quota)
                        // to prove denied present neither wakes the tab nor burns visual pick quota.
                        auto const presentLight1 = call({ { "type", "present" },
                            { "tab_ids", QJsonArray { QString::number(lightPickHandle) } } });
                        auto const presentLight2 = call({ { "type", "present" },
                            { "tab_ids", QJsonArray { QString::number(lightPickHandle) } } });
                        bool const lightPresentDenied = lightPickId > 0
                            && !presentLight1.value("ok").toBool()
                            && presentLight1.value("items").toArray().at(0).toObject().value("reason") == QStringLiteral("mode_not_allowed")
                            && !presentLight2.value("ok").toBool()
                            && presentLight2.value("items").toArray().at(0).toObject().value("reason") == QStringLiteral("mode_not_allowed")
                            && tabMgr->isTabUnloaded(lightPickId) && !tabMgr->webViewForTab(lightPickId);

                        config->setSpaceAgentMode(space, AgentMode::Interactive);
                        config->flushPendingWrites();
                        auto const presentInter1 = call({ { "type", "present" },
                            { "tab_ids", QJsonArray { QString::number(lightPickHandle) } } });
                        auto const presentInter2 = call({ { "type", "present" },
                            { "tab_ids", QJsonArray { QString::number(lightPickHandle) } } });
                        bool const interPresentDenied = !presentInter1.value("ok").toBool()
                            && presentInter1.value("items").toArray().at(0).toObject().value("reason") == QStringLiteral("mode_not_allowed")
                            && !presentInter2.value("ok").toBool()
                            && presentInter2.value("items").toArray().at(0).toObject().value("reason") == QStringLiteral("mode_not_allowed")
                            && tabMgr->isTabUnloaded(lightPickId) && !tabMgr->webViewForTab(lightPickId);

                        config->setSpaceAgentMode(space, AgentMode::Smart);
                        config->flushPendingWrites();
                        auto const presentSmartOkResp = call({ { "type", "present" },
                            { "tab_ids", QJsonArray { QString::number(lightPickHandle) } } });
                        bool const smartPresentAllowed = presentSmartOkResp.value("ok").toBool()
                            && presentSmartOkResp.value("items").toArray().at(0).toObject().value("status") == QStringLiteral("ready")
                            && presentSmartOkResp.value("items").toArray().at(0).toObject().value("mode") == QStringLiteral("visual");

                        config->setSpaceAgentMode(space, AgentMode::Visual);
                        config->flushPendingWrites();
                        auto const visualPickOpen = call({ { "type", "open_folder_tab" },
                            { "folder_id", secFolder }, { "url", baseUrl + QStringLiteral("/agent-split?sec02-visual-pick=1") },
                            { "mode", "lightweight" } });
                        int const visualPickHandle = visualPickOpen.value("tab_id").toInt(-1);
                        int const visualPickId = find(visualPickHandle);
                        auto const presentVisualOkResp = call({ { "type", "present" },
                            { "tab_ids", QJsonArray { QString::number(visualPickHandle) } } });
                        bool const visualPresentAllowed = visualPickId > 0
                            && presentVisualOkResp.value("ok").toBool()
                            && presentVisualOkResp.value("items").toArray().at(0).toObject().value("status") == QStringLiteral("ready")
                            && presentVisualOkResp.value("items").toArray().at(0).toObject().value("mode") == QStringLiteral("visual");

                        config->setSpaceAgentMode(space, std::nullopt);
                        config->flushPendingWrites();

                        bool const sec02Ok = !escOpenSmart.value("ok").toBool()
                            && escOpenSmart.value("reason") == QStringLiteral("mode_not_allowed")
                            && !escReadSmart.value("ok").toBool()
                            && escReadSmart.value("reason") == QStringLiteral("mode_not_allowed")
                            && !escOpenLight.value("ok").toBool()
                            && escOpenLight.value("reason") == QStringLiteral("mode_not_allowed")
                            && narrowKeptOverride
                            && lightPresentDenied && interPresentDenied
                            && smartPresentAllowed && visualPresentAllowed;

                        // SEC-04: deliveryGuard is non-null for user-opened tabs in an open Space and fails on nav/policy change.
                        int const userOpenTab = tabMgr->createTabInWorkspace(space, baseUrl + QStringLiteral("/agent-split?sec04=1"), false);
                        bool const userOpenReady = userOpenTab > 0
                            && tabMgr->wakeTabInBackground(userOpenTab)
                            && waitTabReady(userOpenTab, QStringLiteral("sec04=1"));
                        auto const userGuard = agentBridgeService.deliveryGuard(QJsonObject {
                            { QStringLiteral("ok"), true },
                            { QStringLiteral("tab_id"), userOpenTab },
                        });
                        bool const userGuardInitiallyOk = userOpenReady && userGuard && userGuard();
                        if (userOpenTab > 0 && tabMgr->tabById(userOpenTab))
                            tabMgr->setTabUrlForTesting(userOpenTab, baseUrl + QStringLiteral("/agent-split?sec04=2"));
                        bool const userGuardDropsOnNav = userGuard && !userGuard();
                        auto const okOnlyGuard = agentBridgeService.deliveryGuard(QJsonObject {
                            { QStringLiteral("ok"), true },
                            { QStringLiteral("status"), QStringLiteral("ok") },
                        });
                        bool const okOnlyBefore = okOnlyGuard && okOnlyGuard();
                        config->setSpaceAgentMode(space, AgentMode::Smart);
                        config->setSpaceAgentMode(space, std::nullopt);
                        bool const okOnlyDropsOnRev = okOnlyGuard && !okOnlyGuard();
                        bool const sec04Ok = userGuardInitiallyOk && userGuardDropsOnNav && okOnlyBefore && okOnlyDropsOnRev;

                        // SEC-07: privateSessionReset aborts in-flight private AuthReadService jobs immediately
                        // and invalidates any staged private AuthReadService deliveryGuard without config changes.
                        QJsonObject resetAbortRes;
                        bool resetAbortDone = false;
                        AuthReadRequestParams hangParams;
                        hangParams.space = space;
                        hangParams.url = baseUrl + QStringLiteral("/auth-hang-html");
                        hangParams.timeoutMs = 15000;
                        auto const privateDrainGuard = ctx.authReadService->deliveryGuard(
                            hangParams, QJsonObject { { QStringLiteral("ok"), true }, { QStringLiteral("final_url"), hangParams.url } });
                        bool const drainGuardBeforeReset = privateDrainGuard && privateDrainGuard();
                        ctx.authReadService->startAuthRead(hangParams, [&](QJsonObject const& r) {
                            resetAbortRes = r;
                            resetAbortDone = true;
                        });
                        bool const jobStarted = waitUntil([&] { return ctx.authReadService->activeJobCount() > 0; }, 2000);
                        emit tabMgr->privateSessionReset();
                        bool const drainGuardDropsOnReset = privateDrainGuard && !privateDrainGuard();
                        bool const sec07Ok = jobStarted
                            && drainGuardBeforeReset && drainGuardDropsOnReset
                            && waitUntil([&] { return resetAbortDone; }, 2000)
                            && !resetAbortRes.value("ok").toBool(true)
                            && resetAbortRes.value("reason") == QStringLiteral("session_unavailable");

                        // SEC-10: Sandboxed tabs and denied requests never persist hostnames to agent-activity.jsonl.
                        QString const activityLogPath = QStandardPaths::writableLocation(QStandardPaths::StateLocation)
                            + QStringLiteral("/agent-activity.jsonl");
                        QFile::remove(activityLogPath);
                        // Open a private unshared tab in priorSpace (shared-only / off) with a distinctive hostname.
                        int const privateHiddenTab = tabMgr->createTabInWorkspace(priorSpace, QStringLiteral("about:blank"), false);
                        if (privateHiddenTab > 0)
                            tabMgr->setTabUrlForTesting(privateHiddenTab, QStringLiteral("https://secret-private-sec10.invalid/account"));
                        auto const deniedPrivateRead = call({ { "type", "read" }, { "tab_id", privateHiddenTab } });
                        // Also read a sandboxed Automation tab (127.0.0.1 in Automation Space, jar != Shared).
                        auto const sandboxedRead = call({ { "type", "read" }, { "tab_id", userOpenTab } });
                        QByteArray activityBytes;
                        if (QFile af(activityLogPath); af.open(QIODevice::ReadOnly))
                            activityBytes = af.readAll();
                        bool const sec10Ok = !deniedPrivateRead.value("ok").toBool()
                            && sandboxedRead.value("ok").toBool()
                            && !activityBytes.contains("secret-private-sec10.invalid")
                            && !activityBytes.contains("\"host\":\"127.0.0.1\"");

                        reportStep("31.rav579-security-hardening",
                            sec02Ok && sec04Ok && sec07Ok && sec09Ok && sec10Ok,
                            QStringLiteral("sec02=%1(l=%2 i=%3 s=%4 v=%5) sec04=%6 sec07=%7(%8,drain=%9) sec09=%10 sec10=%11")
                                .arg(sec02Ok).arg(lightPresentDenied).arg(interPresentDenied)
                                .arg(smartPresentAllowed).arg(visualPresentAllowed)
                                .arg(sec04Ok).arg(sec07Ok).arg(resetAbortRes.value("reason").toString())
                                .arg(drainGuardDropsOnReset)
                                .arg(sec09Ok).arg(sec10Ok));

                        for (int tid : { spoofId, narrowId, lightPickId, visualPickId, userOpenTab, privateHiddenTab }) {
                            if (tid > 0 && tabMgr->tabById(tid))
                                tabMgr->closeTab(tid);
                        }
                    }

                    // ---- RAV-580: UI Craft, Keyboard A11y, Activity & State-Machine Polish ----
                    {
                        QString const shotDir = qEnvironmentVariable("RAVEL_SLICE3_SHOT_DIR");
                        if (!shotDir.isEmpty())
                            QDir().mkpath(shotDir);
                        auto* qwin = qobject_cast<QQuickWindow*>(rootWindow);
                        auto* winContent = qwin ? qwin->contentItem() : nullptr;
                        auto saveShot = [&](QString const& file) {
                            if (shotDir.isEmpty() || !qwin)
                                return;
                            waitUntil([] { return false; }, 160);
                            qwin->grabWindow().save(QDir(shotDir).filePath(file));
                        };
                        auto findObject = [](QObject* root, QString const& name) -> QObject* {
                            return root ? root->findChild<QObject*>(name) : nullptr;
                        };
                        auto itemProp = [](QObject* obj, char const* prop) -> QQuickItem* {
                            return obj ? qobject_cast<QQuickItem*>(obj->property(prop).value<QObject*>()) : nullptr;
                        };
                        auto* hoverCard = findObject(rootWindow, QStringLiteral("tabHoverPopover"));
                        auto* sidebarListObj = findVisualItem(winContent, QStringLiteral("sidebarList"));
                        auto findRowForTab = [&](int tid) -> QQuickItem* {
                            if (!sidebarListObj)
                                return nullptr;
                            QVariant out;
                            QMetaObject::invokeMethod(sidebarListObj, "rowItemForTab",
                                Q_RETURN_ARG(QVariant, out), Q_ARG(QVariant, tid));
                            return qobject_cast<QQuickItem*>(out.value<QObject*>());
                        };
                        auto findRowForGroup = [&](QString const& gid) -> QQuickItem* {
                            if (!sidebarListObj)
                                return nullptr;
                            QVariant out;
                            QMetaObject::invokeMethod(sidebarListObj, "rowItemForGroup",
                                Q_RETURN_ARG(QVariant, out), Q_ARG(QVariant, gid));
                            return qobject_cast<QQuickItem*>(out.value<QObject*>());
                        };

                        // H5: create_folder supports agent_name and unnamed fallback is "Assistant" (never "Ravel client")
                        auto const namedFolderResp = call({ { "type", "create_folder" }, { "name", "RAV-580 Named" },
                            { "space", space }, { "agent_name", "Rune" } });
                        auto const anonFolderResp = call({ { "type", "create_folder" }, { "name", "RAV-580 Anon" },
                            { "space", space } });
                        QString namedGroupId, anonGroupId;
                        for (auto const& grp : tabMgr->groups()) {
                            if (grp.workspaceId == space && grp.name == QStringLiteral("RAV-580 Named"))
                                namedGroupId = grp.id;
                            else if (grp.workspaceId == space && grp.name == QStringLiteral("RAV-580 Anon"))
                                anonGroupId = grp.id;
                        }
                        QString const namedCreator = tabMgr->folderAgentModeInfo(namedGroupId).value("creator").toString();
                        QString const anonCreator = tabMgr->folderAgentModeInfo(anonGroupId).value("creator").toString();
                        bool const h5Ok = namedFolderResp.value("ok").toBool()
                            && anonFolderResp.value("ok").toBool()
                            && namedCreator == QStringLiteral("Rune")
                            && anonCreator == QStringLiteral("Assistant");

                        // Open a 0-MB Lightweight tab in namedGroupId
                        auto const craftTabResp = call({ { "type", "open_folder_tab" },
                            { "folder_id", namedFolderResp.value("folder_id").toString() },
                            { "url", baseUrl + QStringLiteral("/research-index?rav580=1") },
                            { "mode", "lightweight" } });
                        int const craftTabId = find(craftTabResp.value("tab_id").toInt(-1));
                        int const restTabId = tabMgr->createTabInWorkspace(space, baseUrl + QStringLiteral("/agent-split?rav580-rest=1"), true);
                        waitTabReady(restTabId, QStringLiteral("rav580-rest=1"));
                        tabMgr->switchWorkspace(space);
                        tabMgr->activateTab(restTabId);
                        tabMgr->setGroupExpanded(namedGroupId, true);
                        if (craftTabId > 0) {
                            tabMgr->setTabPresentationForTesting(craftTabId, QStringLiteral("Flight options"), {});
                            tabMgr->setTabAgentActivityStatus(craftTabId, QStringLiteral("Rune is reading"));
                            tabMgr->noteSharedActivity(craftTabId, tabMgr->tabById(craftTabId)->researchJob);
                        }
                        QQuickItem* craftRow = nullptr;
                        QQuickItem* namedFolderRow = nullptr;
                        waitUntil([&] {
                            craftRow = findRowForTab(craftTabId);
                            namedFolderRow = findRowForGroup(namedGroupId);
                            return craftRow && craftRow->property("tabId").toInt() == craftTabId
                                && namedFolderRow && namedFolderRow->property("groupId").toString() == namedGroupId;
                        }, 2000);

                        // M1 + M2: Expanded 0-MB child shows dot; collapsed folder hides child dot
                        auto* expandedDot = findVisualItem(craftRow, QStringLiteral("tabAgentDot_%1").arg(craftTabId));
                        bool const m1DotVisible = expandedDot && expandedDot->isVisible();
                        tabMgr->setGroupExpanded(namedGroupId, false);
                        waitUntil([] { return false; }, 140);
                        auto* peekRow = findRowForTab(craftTabId);
                        auto* peekDot = peekRow ? findVisualItem(peekRow, QStringLiteral("tabAgentDot_%1").arg(craftTabId)) : nullptr;
                        bool const m2NoCollapsedChildDot = !peekDot || !peekDot->isVisible();
                        tabMgr->setGroupExpanded(namedGroupId, true);
                        waitUntil([&] {
                            craftRow = findRowForTab(craftTabId);
                            namedFolderRow = findRowForGroup(namedGroupId);
                            return craftRow && craftRow->property("tabId").toInt() == craftTabId
                                && namedFolderRow && namedFolderRow->property("groupId").toString() == namedGroupId;
                        }, 2000);

                        // H8: Automation tab row focusable + enterDetails focuses Show full page on 0-MB Lightweight tab + Escape restores focus
                        bool h8Ok = false;
                        if (hoverCard && craftRow && qwin) {
                            bool const rowFocusable = craftRow->property("activeFocusOnTab").toBool();
                            QMetaObject::invokeMethod(hoverCard, "openForRow",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(craftRow))));
                            waitUntil([] { return false; }, 120);
                            saveShot(QStringLiteral("rav580-auto-tab-normal.png"));
                            QMetaObject::invokeMethod(hoverCard, "enterDetails");
                            waitUntil([] { return false; }, 60);
                            auto* hc = itemProp(hoverCard, "contentItem");
                            auto* showFull = findVisualItem(hc, QStringLiteral("tabHoverTile_showFullPage"));
                            bool const tileFocused = showFull && showFull->hasActiveFocus();
                            QKeyEvent escP(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
                            QKeyEvent escR(QEvent::KeyRelease, Qt::Key_Escape, Qt::NoModifier);
                            QCoreApplication::sendEvent(qwin, &escP);
                            QCoreApplication::sendEvent(qwin, &escR);
                            waitUntil([] { return false; }, 80);
                            bool const escRestored = !hoverCard->property("visible").toBool() && craftRow->hasActiveFocus();
                            h8Ok = rowFocusable && tileFocused && escRestored;
                        }

                        // H4 + M9: Single Needs you box (no duplicate status row), plain CAPTCHA copy & safe fallback
                        bool h4Ok = false;
                        bool m9Ok = false;
                        if (hoverCard && craftRow && craftTabId > 0) {
                            tabMgr->setTabAttention(craftTabId, QStringLiteral("captcha"));
                            tabMgr->pauseAgentForAttention(craftTabId);
                            QMetaObject::invokeMethod(hoverCard, "openForRow",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(craftRow))));
                            waitUntil([] { return false; }, 120);
                            auto* hc = itemProp(hoverCard, "contentItem");
                            auto* statusRow = findVisualItem(hc, QStringLiteral("tabHoverAgentStatusRow"));
                            auto* attentionLbl = findVisualItem(hc, QStringLiteral("sharingAttention"));
                            auto* ctrlTile = findVisualItem(hc, QStringLiteral("tabHoverTile_agentControl"));
                            auto* attDot = findVisualItem(craftRow, QStringLiteral("tabAgentDot_%1").arg(craftTabId));
                            bool const attDotBright = attDot && attDot->isVisible() && attDot->opacity() >= 0.9;
                            h4Ok = (!statusRow || !statusRow->isVisible())
                                && attentionLbl && attentionLbl->isVisible()
                                && ctrlTile && ctrlTile->property("label").toString() == QStringLiteral("Close")
                                && attDotBright;
                            bool const captchaPlain = attentionLbl
                                && attentionLbl->property("text").toString() == QStringLiteral("Complete the security check to continue.");
                            saveShot(QStringLiteral("rav580-auto-tab-needs-you.png"));

                            tabMgr->setTabAttention(craftTabId, QStringLiteral("raw_unknown_protocol_token"));
                            waitUntil([] { return false; }, 60);
                            bool const fallbackSafe = attentionLbl
                                && attentionLbl->property("text").toString() == QStringLiteral("Check this tab to continue.");
                            // Explicit user Pause dims dot opacity to 0.50 and clears Needs you
                            tabMgr->pauseAgentOnTab(craftTabId);
                            waitUntil([] { return false; }, 60);
                            bool const pausedDotDim = attDot && attDot->opacity() <= 0.55;
                            h4Ok = h4Ok && pausedDotDim;
                            m9Ok = captchaPlain && fallbackSafe;
                            QMetaObject::invokeMethod(hoverCard, "dismiss", Q_ARG(bool, true));
                            tabMgr->setTabAttention(craftTabId, {});
                            tabMgr->resumeAgentOnTab(craftTabId);
                            waitUntil([] { return false; }, 60);
                        }

                        // M4: Short 560px window with inline Agent mode picker open -> zero overlap with headerArea
                        bool m4Ok = false;
                        if (hoverCard && craftRow && qwin) {
                            QSize const origSize = qwin->size();
                            qwin->resize(origSize.width(), 560);
                            waitUntil([] { return false; }, 120);
                            QMetaObject::invokeMethod(hoverCard, "openForRow",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(craftRow))));
                            waitUntil([] { return false; }, 100);
                            hoverCard->setProperty("modePickerOpen", true);
                            waitUntil([] { return false; }, 140);
                            auto* hc = itemProp(hoverCard, "contentItem");
                            auto* titleItem = findVisualItem(hc, QStringLiteral("tabHoverTitle"));
                            auto* agentTiles = findVisualItem(hc, QStringLiteral("tabHoverAgentTiles"));
                            if (titleItem && agentTiles) {
                                QRectF const titleRect = titleItem->mapRectToScene(titleItem->boundingRect());
                                QRectF const tilesRect = agentTiles->mapRectToScene(agentTiles->boundingRect());
                                m4Ok = tilesRect.top() >= titleRect.bottom() + 4.0;
                            }
                            saveShot(QStringLiteral("rav580-auto-tab-short560-picker.png"));
                            QMetaObject::invokeMethod(hoverCard, "dismiss", Q_ARG(bool, true));
                            qwin->resize(origSize);
                            waitUntil([] { return false; }, 120);
                        }

                        // M5 + M6: Automation folder hover card shows PopoutTiles & "Agent logins"
                        bool m5m6Ok = false;
                        if (hoverCard && namedFolderRow) {
                            QMetaObject::invokeMethod(hoverCard, "openForRow",
                                Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(namedFolderRow))));
                            waitUntil([] { return false; }, 140);
                            auto* hc = itemProp(hoverCard, "contentItem");
                            auto* tilesRow = findVisualItem(hc, QStringLiteral("folderHoverAgentTiles"));
                            auto* modeTile = findVisualItem(hc, QStringLiteral("folderHoverAgentMode"));
                            auto* archiveTile = findVisualItem(hc, QStringLiteral("sharingArchive"));
                            auto* subtitle = findVisualItem(hc, QStringLiteral("sharingSubtitle"));
                            m5m6Ok = tilesRow && tilesRow->isVisible()
                                && modeTile && modeTile->isVisible()
                                && archiveTile && archiveTile->isVisible()
                                && subtitle && subtitle->property("text").toString().contains(QStringLiteral("Agent logins"));
                            saveShot(QStringLiteral("rav580-auto-folder-hover.png"));
                            QMetaObject::invokeMethod(hoverCard, "dismiss", Q_ARG(bool, true));
                            waitUntil([] { return false; }, 80);
                        }

                        // RAV-581: a shared Personal folder and its sleeping tabs offer Agent mode beside their own controls.
                        bool personalUiOk = false;
                        QString personalUi;
                        {
                            config->setSpaceAutomationTrust(priorSpace, QStringLiteral("read-only"));
                            config->setSpaceAutomationAllowAuth(priorSpace, true);
                            config->setSpaceSharedOnly(priorSpace, true);
                            config->setSpaceAutomationAllowedDomains(priorSpace, { QStringLiteral("127.0.0.1") });
                            config->flushPendingWrites();
                            tabMgr->switchWorkspace(priorSpace);
                            int const pTab = tabMgr->createTabInWorkspace(priorSpace, baseUrl + QStringLiteral("/agent-split?rav581-open=1"), true);
                            waitTabReady(pTab, QStringLiteral("rav581-open=1"));
                            int const pAsleep = tabMgr->createTabInWorkspace(priorSpace, baseUrl + QStringLiteral("/lightweight-article?rav581-asleep=1"), false);
                            tabMgr->setTabLoaded(pAsleep, false);
                            QString const pFolder = tabMgr->createGroup(QStringLiteral("Personal Shared"), true);
                            tabMgr->setTabGroup(pTab, pFolder);
                            tabMgr->setTabGroup(pAsleep, pFolder);
                            tabMgr->setGroupExpanded(pFolder, true);
                            bool const pGranted = tabMgr->grantAutomation(QStringLiteral("folder:") + pFolder, QStringLiteral("read-only"), QStringLiteral("5m"));
                            waitUntil([] { return false; }, 140);
                            auto openCard = [&](QQuickItem* row) -> QQuickItem* {
                                if (!hoverCard || !row)
                                    return nullptr;
                                QMetaObject::invokeMethod(hoverCard, "openForRow", Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(row))));
                                waitUntil([] { return false; }, 160);
                                return itemProp(hoverCard, "contentItem");
                            };
                            auto closeCard = [&] {
                                QMetaObject::invokeMethod(hoverCard, "dismiss", Q_ARG(bool, true));
                                waitUntil([] { return false; }, 80);
                            };
                            auto shown = [&](QQuickItem* hc, char const* name) {
                                auto* item = hc ? findVisualItem(hc, QString::fromLatin1(name)) : nullptr;
                                return item && item->isVisible();
                            };
                            auto* hc = openCard(findRowForGroup(pFolder));
                            auto* subtitle = hc ? findVisualItem(hc, QStringLiteral("sharingSubtitle")) : nullptr;
                            bool const folderCard = shown(hc, "folderHoverAgentMode") && shown(hc, "sharingTime") && !shown(hc, "sharingArchive")
                                && subtitle && subtitle->property("text").toString().contains(QStringLiteral("Personal logins"));
                            saveShot(QStringLiteral("rav581-personal-shared-folder.png"));
                            closeCard();

                            auto meter = [&](QQuickItem* card) {
                                auto* left = card ? findVisualItem(card, QStringLiteral("tabHoverMeterLeft")) : nullptr;
                                return left ? left->property("text").toString() : QString();
                            };
                            hc = openCard(findRowForTab(pAsleep));
                            bool const asleepCard = shown(hc, "tabHoverTile_pin") && shown(hc, "tabHoverTile_essential") && shown(hc, "tabHoverTile_split")
                                && shown(hc, "tabHoverTile_showFullPage") && shown(hc, "tabHoverTile_agentMode") && !shown(hc, "tabHoverTile_agentControl")
                                && shown(hc, "sharingTime") && meter(hc) == QStringLiteral("Unloaded \u00B7 Smart");
                            saveShot(QStringLiteral("rav581-personal-asleep-smart.png"));
                            hoverCard->setProperty("modePickerOpen", true);
                            waitUntil([] { return false; }, 160);
                            bool const picker = shown(hc, "tabHoverModeOption_lightweight");
                            saveShot(QStringLiteral("rav581-personal-asleep-picker.png"));
                            closeCard();
                            tabMgr->setTabAgentModeChoice(pAsleep, QStringLiteral("lightweight"));
                            QObject cue;
                            tabMgr->noteSharedActivity(pAsleep, &cue);
                            tabMgr->setTabAgentActivityStatus(pAsleep, QStringLiteral("Agent is reading"));
                            hc = openCard(findRowForTab(pAsleep));
                            auto* status = hc ? findVisualItem(hc, QStringLiteral("tabHoverAgentStatus")) : nullptr;
                            bool const readingCard = meter(hc) == QStringLiteral("Unloaded \u00B7 Lightweight") && status && status->isVisible()
                                && status->property("text").toString() == QStringLiteral("Agent is reading") && tabMgr->hasActiveSharedActivity(priorSpace);
                            saveShot(QStringLiteral("rav581-personal-asleep-lightweight-reading.png"));
                            closeCard();
                            // The new tiles never cover the title in a short window.
                            bool shortCard = false;
                            if (qwin) {
                                QSize const size = qwin->size();
                                qwin->resize(size.width(), 560);
                                waitUntil([] { return false; }, 120);
                                hc = openCard(findRowForTab(pAsleep));
                                hoverCard->setProperty("modePickerOpen", true);
                                waitUntil([] { return false; }, 160);
                                auto* title = hc ? findVisualItem(hc, QStringLiteral("tabHoverTitle")) : nullptr;
                                auto* flick = hc ? findVisualItem(hc, QStringLiteral("tabHoverBodyFlick")) : nullptr;
                                shortCard = title && flick && flick->property("clip").toBool()
                                    && flick->mapRectToScene(flick->boundingRect()).top() >= title->mapRectToScene(title->boundingRect()).bottom();
                                saveShot(QStringLiteral("rav581-personal-asleep-short560.png"));
                                closeCard();
                                qwin->resize(size);
                                waitUntil([] { return false; }, 120);
                            }
                            tabMgr->trimSharedActivity(pAsleep, &cue, 0);
                            hc = openCard(findRowForTab(pTab));
                            bool const openCardPlain = shown(hc, "tabHoverTile_pin") && !shown(hc, "tabHoverTile_agentMode");
                            closeCard();

                            QVariant rows;
                            auto* shareUi = findObject(rootWindow, QStringLiteral("sidebarSharing"));
                            if (shareUi)
                                QMetaObject::invokeMethod(shareUi, "modeMenuRows", Q_RETURN_ARG(QVariant, rows),
                                    Q_ARG(QVariant, QStringLiteral("folder:") + pFolder));
                            bool const menu = rows.toList().size() >= 6;

                            int const stTab = tabMgr->openSettings(QStringLiteral("automation"));
                            QQuickItem* modeRow = nullptr;
                            waitUntil([&] {
                                modeRow = findVisualItem(winContent, QStringLiteral("settingsRow_space_agent_mode_") + priorSpace);
                                return modeRow && modeRow->isVisible();
                            }, 3000);
                            bool const settingsRow = modeRow && modeRow->isVisible()
                                && modeRow->property("subtitle").toString().contains(QStringLiteral("Unloaded tabs start in this mode. Open tabs you're viewing stay Visual."));
                            if (auto* flick = findVisualItem(winContent, QStringLiteral("settingsContentFlickable")); flick && modeRow) {
                                auto const y = modeRow->mapToItem(flick, QPointF()).y() + flick->property("contentY").toReal();
                                flick->setProperty("contentY", qBound(0., y - flick->height() * 0.35,
                                    qMax(0., flick->property("contentHeight").toReal() - flick->height())));
                            }
                            saveShot(QStringLiteral("rav581-settings-personal.png"));
                            if (stTab > 0)
                                tabMgr->closeTab(stTab);
                            personalUiOk = pGranted && folderCard && asleepCard && picker && readingCard && shortCard && openCardPlain && menu && settingsRow;
                            personalUi = QStringLiteral("grant=%1 folder=%2 asleep=%3 picker=%4 reading=%5 short=%6 open=%7 menu=%8 settings=%9")
                                .arg(pGranted).arg(folderCard).arg(asleepCard).arg(picker).arg(readingCard).arg(shortCard).arg(openCardPlain).arg(menu).arg(settingsRow);
                            tabMgr->closeGroup(pFolder);
                            config->setSpaceAutomationTrust(priorSpace, QStringLiteral("off"));
                            config->setSpaceSharedOnly(priorSpace, false);
                            config->flushPendingWrites();
                        }
                        reportStep("33.rav581-personal-mode-ui", personalUiOk, personalUi);

                        reportStep("32.rav580-ux-craft-and-a11y",
                            h5Ok && m1DotVisible && m2NoCollapsedChildDot && h8Ok && h4Ok && m9Ok && m4Ok && m5m6Ok,
                            QStringLiteral("h5=%1(n=%2,a=%3) m1=%4 m2=%5 h8=%6 h4=%7 m9=%8 m4=%9 m5m6=%10")
                                .arg(h5Ok).arg(namedCreator, anonCreator)
                                .arg(m1DotVisible).arg(m2NoCollapsedChildDot).arg(h8Ok)
                                .arg(h4Ok).arg(m9Ok).arg(m4Ok).arg(m5m6Ok));

                        for (int tid : { craftTabId, restTabId }) {
                            if (tid > 0 && tabMgr->tabById(tid))
                                tabMgr->closeTab(tid);
                        }
                        if (!namedGroupId.isEmpty())
                            tabMgr->closeGroup(namedGroupId);
                        if (!anonGroupId.isEmpty())
                            tabMgr->closeGroup(anonGroupId);
                    }

                    // ---- RAV-581: Smart for sleeping tabs a person shared, in their own Space ----
                    {
                        auto const trust = config->spaceAutomationTrust(priorSpace);
                        bool const sharedOnly = config->spaceSharedOnly(priorSpace);
                        bool const allowAuth = config->spaceAutomationAllowAuth(priorSpace);
                        auto const logins = config->spaceLoginsMode(priorSpace);
                        auto const domains = config->spaceAutomationAllowedDomains(priorSpace);
                        AuthReadPolicy::publicLightweightFixtureOrigin = AuthReadPolicy::originFromUrl(baseUrl);
                        qputenv("RAVEL_EGRESS_TEST_ALLOW", QByteArrayLiteral("127.0.0.1:") + QByteArray::number(verifyPeekHttpServer.port()));
                        config->setSpaceAutomationTrust(priorSpace, QStringLiteral("full-control"));
                        config->setSpaceSharedOnly(priorSpace, true);
                        config->setSpaceAutomationAllowAuth(priorSpace, true);
                        config->setSpaceLoginsMode(priorSpace, QStringLiteral("shared"));
                        config->setSpaceAutomationAllowedDomains(priorSpace, {});
                        config->setSpaceAgentMode(priorSpace, std::nullopt);
                        config->flushPendingWrites();
                        tabMgr->switchWorkspace(priorSpace);
                        // The person is signed in to this site, in this Space.
                        int const front = tabMgr->createTabInWorkspace(priorSpace, baseUrl + QStringLiteral("/smart-sign-in"), true);
                        bool const signedIn = waitTabReady(front, QStringLiteral("/smart-sign-in"));
                        QList<int> mine { front };
                        auto asleep = [&](QString const& path, QString const& level = QStringLiteral("read-only"), QString const& mode = {}) {
                            int const id = tabMgr->createTabInWorkspace(priorSpace, baseUrl + path, false);
                            mine.append(id);
                            tabMgr->setTabLoaded(id, false);
                            tabMgr->grantAutomation(QStringLiteral("tab:") + QString::number(id), level, QStringLiteral("5m"));
                            if (!mode.isEmpty())
                                tabMgr->setTabAgentModeChoice(id, mode);
                            return id;
                        };
                        auto refOf = [&](int id) { return QString::number(tabMgr->tabById(id)->automationHandle); };
                        auto read = [&](int id, QJsonObject extra = {}) {
                            agentBridgeService.resetReadCapForTesting();
                            extra.insert("type", "read");
                            extra.insert("tab_id", refOf(id));
                            return call(extra);
                        };
                        auto sleeps = [&](int id) {
                            auto const* tab = tabMgr->tabById(id);
                            return tab && !tab->isLoaded && !tab->agentPage && (!tab->webView || !tab->webView->hasLivePageView());
                        };
                        auto listedAs = [&](int id) {
                            for (auto const& row : call({ { "type", "tabs" }, { "space", priorSpace } }).value("tabs").toArray()) {
                                auto const o = row.toObject();
                                if (QString::number(o.value("tab_id").toInt()) == refOf(id))
                                    return QStringLiteral("%1/%2/%3/%4").arg(o.value("mode").toString(), o.value("preference").toString())
                                        .arg(o.value("ready").toBool()).arg(o.value("auto_wake").toBool());
                            }
                            return QString();
                        };
                        auto reasonOf = [](QJsonObject const& r) { return r.value("reason").toString(); };

                        // 1. A public page is read signed out and stays at 0 MB.
                        int const canary = verifyPeekHttpServer.lightweightJsCanaryHits.load();
                        int const article = asleep(QStringLiteral("/lightweight-article?rav581=1"));
                        auto const listedAsleep = listedAs(article);
                        bool cue = false;
                        auto const watchCue = QObject::connect(tabMgr, &TabManager::automationSharingChanged, [&] {
                            cue |= tabMgr->hasActiveSharedActivity(priorSpace) && tabMgr->tabAutomationSummary(article).value("working").toBool()
                                && tabMgr->tabAgentModeInfo(article).value("statusText").toString() == QStringLiteral("Agent is reading");
                        });
                        auto const plain = read(article);
                        auto const indexed = read(article, { { "indexed", true } });
                        QObject::disconnect(watchCue);
                        auto const batch = call({ { "type", "read_batch" }, { "space", priorSpace },
                            { "items", QJsonArray { QJsonObject { { "tab_id", refOf(article) } } } } });
                        auto const batched = batch.value("items").toArray().at(0).toObject();
                        auto lightweight = [](QJsonObject const& r) {
                            return r.value("ok").toBool() && r.value("mode") == QStringLiteral("lightweight") && r.value("preference") == QStringLiteral("smart");
                        };
                        bool const publicOk = signedIn && lightweight(plain) && lightweight(indexed.value("change") == "unchanged" ? plain : indexed)
                            && plain.value("links").toArray().size() == 2 && plain.value("markdown").toString().contains(QStringLiteral("[2] "))
                            && plain.value("markdown").toString().contains(QStringLiteral("Fast inert extraction"))
                            && batched.value("ok").toBool() && sleeps(article) && cue && listedAsleep == QStringLiteral("lightweight/smart/1/0")
                            && verifyPeekHttpServer.lightweightJsCanaryHits.load() == canary;
                        reportStep("33.personal-smart-public-asleep", publicOk, QStringLiteral("cue=%1 asleep=%2 listed=%3 plain=%4 batch=%5")
                            .arg(cue).arg(sleeps(article)).arg(listedAsleep, detail(plain).left(160), detail(batch).left(120)));

                        int const browse = asleep(QStringLiteral("/lightweight-article?rav581=2"), QStringLiteral("browse_site"));
                        auto const before = read(browse, { { "indexed", true } });
                        auto const followed = call({ { "type", "follow" }, { "tab_id", refOf(browse) }, { "read_id", before.value("read_id") }, { "index", 1 } });
                        auto const after = read(browse);
                        auto const readOnlyFollow = call({ { "type", "follow" }, { "tab_id", refOf(article) }, { "read_id", plain.value("read_id") }, { "index", 1 } });
                        reportStep("33.personal-smart-follow-asleep", followed.value("navigated").toBool() && followed.value("mode") == QStringLiteral("lightweight")
                                && after.value("markdown").toString().contains(QStringLiteral("Reached Lightweight Next")) && sleeps(browse)
                                && !readOnlyFollow.value("ok").toBool() && sleeps(article),
                            detail(followed) + detail(after).left(160) + detail(readOnlyFollow));

                        // 2. Explicit Lightweight fails closed, whatever asks.
                        int const strictApp = asleep(QStringLiteral("/smart-gallery?strict=1"), QStringLiteral("full-control"), QStringLiteral("lightweight"));
                        int const strictLogin = asleep(QStringLiteral("/login?rav581=1"), QStringLiteral("read-only"), QStringLiteral("lightweight"));
                        auto const strictAppRead = read(strictApp);
                        auto const strictLoginRead = read(strictLogin);
                        auto const strictBatch = call({ { "type", "read_batch" }, { "space", priorSpace }, { "items", QJsonArray {
                            QJsonObject { { "tab_id", refOf(strictApp) } }, QJsonObject { { "tab_id", refOf(strictLogin) } } } } });
                        auto const strictLook = call({ { "type", "snapshot" }, { "tab_id", refOf(strictApp) } });
                        auto const strictGo = call({ { "type", "navigate" }, { "tab_id", refOf(strictApp) }, { "url", baseUrl + QStringLiteral("/agent-split") } });
                        reportStep("33.personal-lightweight-fails-closed", reasonOf(strictAppRead) == QStringLiteral("interactive_required")
                                && reasonOf(strictLoginRead) == QStringLiteral("lightweight_unavailable") && !strictBatch.value("ok").toBool()
                                && reasonOf(strictLook) == QStringLiteral("lightweight_unavailable") && reasonOf(strictGo) == QStringLiteral("lightweight_unavailable")
                                && sleeps(strictApp) && sleeps(strictLogin) && listedAs(strictLogin) == QStringLiteral("lightweight/lightweight/0/0"),
                            detail(strictAppRead) + detail(strictLoginRead) + detail(strictLook) + detail(strictGo) + listedAs(strictLogin));

                        // 3. Smart opens the page itself when it must: scripts and this Space's logins, no pictures.
                        auto limited = [&](int id) {
                            auto const* tab = tabMgr->tabById(id);
                            return tab && tab->isLoaded && tab->webView && tab->webView->interactiveAgentPage();
                        };
                        int const gallery = asleep(QStringLiteral("/smart-gallery?smart=1"));
                        int const account = asleep(QStringLiteral("/smart-account"));
                        int const login = asleep(QStringLiteral("/login?rav581=2"));
                        int const pictures = verifyPeekHttpServer.smartPictures.load();
                        auto const galleryRead = read(gallery);
                        auto const accountRead = read(account);
                        auto const loginListed = listedAs(login);
                        auto const loginRead = read(login);
                        bool const noPictures = verifyPeekHttpServer.smartPictures.load() == pictures;
                        reportStep("33.personal-smart-opens-page", galleryRead.value("ok").toBool() && galleryRead.value("mode") == QStringLiteral("interactive")
                                && galleryRead.value("markdown").toString().contains(QStringLiteral("Gallery Text")) && galleryRead.value("woke").toBool()
                                && !galleryRead.value("untrusted_content").toObject().isEmpty() && limited(gallery) && noPictures
                                && accountRead.value("markdown").toString().contains(QStringLiteral("Only for members")) && limited(account)
                                && verifyPeekHttpServer.smartSignedOut.load() == 1 && verifyPeekHttpServer.smartSignedIn.load() == 1
                                && loginListed == QStringLiteral("interactive/smart/0/1") && loginRead.value("ok").toBool() && limited(login)
                                && listedAs(gallery) == QStringLiteral("interactive/smart/1/0"),
                            QStringLiteral("pictures=%1 out=%2 in=%3 login=%4 ").arg(noPictures).arg(verifyPeekHttpServer.smartSignedOut.load())
                                .arg(verifyPeekHttpServer.smartSignedIn.load()).arg(loginListed)
                                + detail(galleryRead).left(160) + detail(accountRead).left(160) + detail(loginRead).left(160));

                        // 4. Looking at it brings the pictures, once, and the cue goes away.
                        auto* galleryView = tabMgr->webViewForTab(gallery);
                        bool const lacked = galleryView && galleryView->lacksPageAssets();
                        tabMgr->activateTab(gallery);
                        bool const pictured = waitUntil([&] {
                            return verifyPeekHttpServer.smartPictures.load() > pictures && galleryView && !galleryView->isLoading();
                        }, 8000);
                        waitUntil([] { return false; }, 300);
                        bool const inFull = lacked && pictured && galleryView && !galleryView->interactiveAgentPage() && !galleryView->lacksPageAssets()
                            && !tabMgr->tabById(gallery)->agentPage && !tabMgr->tabAgentModeInfo(gallery).value("openingFullPage").toBool();
                        reportStep("33.personal-open-shows-full-page", inFull && verifyPeekHttpServer.smartPictures.load() == pictures + 1,
                            QStringLiteral("lacked=%1 pictured=%2 full=%3 count=%4").arg(lacked).arg(pictured).arg(inFull)
                                .arg(verifyPeekHttpServer.smartPictures.load() - pictures));

                        // 5. An open page is read as it is, with no second request.
                        int const requests = verifyPeekHttpServer.requestCount();
                        auto const liveRead = read(gallery);
                        auto const liveIndexed = read(gallery, { { "indexed", true } });
                        auto const liveLight = read(gallery, { { "indexed", true }, { "mode", "lightweight" } });
                        auto const liveAbove = read(article, { { "indexed", true }, { "mode", "visual" } });
                        auto const picture = call({ { "type", "screenshot" }, { "tab_id", refOf(gallery) } });
                        auto const click = call({ { "type", "click" }, { "tab_id", refOf(gallery) }, { "selector", "a" } });
                        reportStep("33.personal-live-read-and-limits", liveRead.value("ok").toBool() && liveRead.value("mode") == QStringLiteral("visual")
                                && liveIndexed.value("mode") == QStringLiteral("visual") && reasonOf(liveLight) == QStringLiteral("lightweight_unavailable")
                                && verifyPeekHttpServer.requestCount() == requests && reasonOf(liveAbove) == QStringLiteral("mode_not_allowed") && sleeps(article)
                                && reasonOf(picture) == QStringLiteral("screenshots_disabled") && reasonOf(click) == QStringLiteral("read_only_violation"),
                            detail(liveRead).left(140) + detail(liveLight) + detail(liveAbove) + detail(picture) + detail(click));

                        // ---- A new page follows the same choice, by whichever route an assistant opens it ----
                        config->setSpaceSharedOnly(priorSpace, false);
                        config->setSpaceAutomationAllowedDomains(priorSpace, { QStringLiteral("127.0.0.1") });
                        config->setSpaceAgentMode(priorSpace, std::nullopt);
                        config->flushPendingWrites();
                        // Whatever earlier pages started or ended has to be over first.
                        auto settledProcesses = [&] {
                            auto before = pageProcesses();
                            for (int i = 0; i < 10; ++i) {
                                waitUntil([] { return false; }, 100);
                                auto const now = pageProcesses();
                                if (now == before && !now.isEmpty())
                                    break;
                                before = now;
                            }
                            return before;
                        };
                        auto startsNothing = [&](auto&& act) {
                            auto const before = settledProcesses();
                            int const views = openPageViews();
                            act();
                            waitUntil([] { return false; }, 250);
                            auto after = pageProcesses();
                            after.subtract(before);
                            return !before.isEmpty() && after.isEmpty() && openPageViews() <= views;
                        };
                        auto stateOf = [&](int id) {
                            auto const* tab = tabMgr->tabById(id);
                            auto* view = tabMgr->webViewForTab(id);
                            return QStringLiteral("[%1 loaded=%2 view=%3 live=%4 loading=%5 crashed=%6 error=%7 at=%8] ").arg(id).arg(tab && tab->isLoaded).arg(view != nullptr)
                                .arg(view && view->hasLivePageView()).arg(view && view->isLoading()).arg(view && view->crashed()).arg(view && view->hasTlsOrLoadError())
                                .arg(view ? view->committedUrl() : QString());
                        };
                        // Opens in one mode and says what is wrong, or nothing.
                        auto startsAs = [&](AgentMode mode, QString const& path, std::function<QJsonObject(QString const&)> const& send) {
                            auto const name = agentModeName(mode);
                            QString const url = baseUrl + path + name;
                            int const tabsBefore = tabMgr->tabs().size();
                            int asked = 0;
                            int const seen = verifyPeekHttpServer.smartPictures.load();
                            QJsonObject reply;
                            if (mode == AgentMode::Lightweight) {
                                bool const none = startsNothing([&] {
                                    asked = verifyPeekHttpServer.requestCount();
                                    reply = send(url);
                                });
                                return none && reasonOf(reply) == QStringLiteral("lightweight_unavailable") && tabMgr->tabs().size() == tabsBefore
                                        && verifyPeekHttpServer.requestCount() == asked
                                    ? QString() : QStringLiteral("%1 none=%2 ").arg(name).arg(none) + detail(reply);
                            }
                            reply = send(url);
                            int const handle = reply.value("tab_id").toInt(-1);
                            int const id = tabMgr->tabById(handle) ? handle : find(handle);
                            bool const ready = waitTabReady(id, path);
                            bool const visual = mode == AgentMode::Visual;
                            bool const pictures = waitUntil([&] { return verifyPeekHttpServer.smartPictures.load() > seen; }, visual ? 3000 : 250);
                            auto* view = tabMgr->webViewForTab(id);
                            bool const counted = view && pageProcesses().contains(view->webContentPid());
                            bool const ok = ready && counted && pictures == visual && limited(id) == !visual
                                && reply.value("mode") == (visual ? QStringLiteral("visual") : QStringLiteral("interactive"))
                                && reply.value("preference") == name && tabMgr->activeTabId() != id;
                            auto const why = QStringLiteral("%1 ready=%2 counted=%3 pictures=%4 limited=%5 ").arg(name).arg(ready).arg(counted)
                                .arg(pictures).arg(limited(id)) + stateOf(id) + detail(reply).left(200);
                            if (id > 0)
                                tabMgr->closeTab(id);
                            return ok ? QString() : why;
                        };
                        QList<AgentMode> const modes { AgentMode::Lightweight, AgentMode::Smart, AgentMode::Interactive, AgentMode::Visual };
                        QStringList wrong;
                        for (auto const mode : modes) {
                            config->setSpaceAgentMode(priorSpace, mode);
                            wrong += startsAs(mode, QStringLiteral("/smart-gallery?open="), [&](QString const& url) {
                                return call({ { "type", "open_tab" }, { "space", priorSpace }, { "url", url } });
                            });
                        }
                        // What the person opens, or is left for them, is not an assistant's page.
                        config->setSpaceAgentMode(priorSpace, AgentMode::Lightweight);
                        int const own = tabMgr->createTabInWorkspace(priorSpace, baseUrl + QStringLiteral("/agent-split?own=1"), false);
                        bool const ownFull = waitTabReady(own, QStringLiteral("own=1")) && !limited(own);
                        auto const left = call({ { "type", "open_tab" }, { "space", priorSpace }, { "url", baseUrl + QStringLiteral("/agent-split?left=1") }, { "leave_for_user", true } });
                        int const leftId = left.value("tab_id").toInt(-1);
                        bool const leftAsleep = left.value("left_for_user").toBool() && tabMgr->isTabUnloaded(leftId) && tabMgr->isTabLeftForUser(leftId);
                        mine << own << leftId;
                        wrong.removeAll({});
                        reportStep("34.open-follows-space-mode", wrong.isEmpty() && ownFull && leftAsleep,
                            QStringLiteral("own=%1 left=%2 ").arg(ownFull).arg(leftAsleep) + wrong.join(" | "));

                        wrong.clear();
                        for (auto const mode : modes) {
                            config->setSpaceAgentMode(priorSpace, mode);
                            int const beside = tabMgr->createTabInWorkspace(priorSpace, baseUrl + QStringLiteral("/agent-split?beside=") + agentModeName(mode), false);
                            waitTabReady(beside, QStringLiteral("beside="));
                            wrong += startsAs(mode, QStringLiteral("/smart-gallery?split="), [&](QString const& url) {
                                return call({ { "type", "split" }, { "space", priorSpace }, { "tab_id", beside }, { "url", url } });
                            });
                            if (!tabMgr->tabById(beside)->splitGroupId.isEmpty())
                                wrong += QStringLiteral("%1 left a split behind").arg(agentModeName(mode));
                            tabMgr->closeTab(beside);
                        }
                        wrong.removeAll({});
                        reportStep("34.split-follows-space-mode", wrong.isEmpty(), wrong.join(" | "));

                        // A page beside tabs that went to sleep by themselves leaves them asleep, whatever their own mode:
                        // the assistant's own tab and the person's. Those are on a second site, so that waking one
                        // would start a page process of its own.
                        wrong.clear();
                        config->setSpaceAutomationAllowedDomains(priorSpace, { QStringLiteral("127.0.0.1"), QStringLiteral("localhost") });
                        QString const otherSite = QString(baseUrl).replace(QStringLiteral("127.0.0.1"), QStringLiteral("localhost"));
                        config->setSpaceAgentMode(priorSpace, AgentMode::Smart);
                        auto* sleeper = Ravel::TabLifecycleManager::instance();
                        for (auto const mode : { AgentMode::Lightweight, AgentMode::Smart, AgentMode::Interactive }) {
                            auto const name = agentModeName(mode);
                            int const source = call({ { "type", "open_tab" }, { "space", priorSpace }, { "url", otherSite + QStringLiteral("/agent-split?source=") + name } })
                                .value("tab_id").toInt(-1);
                            int const sibling = tabMgr->createTabInWorkspace(priorSpace, otherSite + QStringLiteral("/agent-split?sibling=") + name, false);
                            bool const opened = waitTabReady(source, QStringLiteral("source=")) && waitTabReady(sibling, QStringLiteral("sibling="))
                                && !tabMgr->splitTabs(source, sibling, false, false).isEmpty();
                            tabMgr->setTabAgentModeChoice(source, name);
                            tabMgr->setTabAgentModeChoice(sibling, name);
                            tabMgr->setTabAgentActive(source, false);
                            for (int const id : { source, sibling })
                                sleeper->discardTabNow(id);
                            // Not put to sleep by hand: that mark alone would have kept them asleep.
                            bool const slept = waitUntil([&] { return sleeps(source) && sleeps(sibling); }, 8000)
                                && !tabMgr->tabById(source)->explicitlyUnloaded && !tabMgr->tabById(sibling)->explicitlyUnloaded;
                            auto const before = settledProcesses();
                            int const views = openPageViews();
                            auto const reply = call({ { "type", "split" }, { "space", priorSpace }, { "tab_id", source },
                                { "url", baseUrl + QStringLiteral("/agent-split?third=") + name } });
                            int const third = reply.value("tab_id").toInt(-1);
                            bool const thirdReady = waitTabReady(third, QStringLiteral("third="));
                            waitUntil([] { return false; }, 250);
                            auto* view = tabMgr->webViewForTab(third);
                            auto started = pageProcesses();
                            started.subtract(before);
                            bool const onlyThird = view && started.subtract({ view->webContentPid() }).isEmpty() && openPageViews() == views + 1;
                            bool const thirdLimited = limited(third);
                            int const added = openPageViews() - views;
                            bool const together = third > 0 && tabMgr->tabById(third)->splitGroupId == tabMgr->tabById(source)->splitGroupId
                                && tabMgr->tabById(third)->splitGroupId == tabMgr->tabById(sibling)->splitGroupId;
                            bool const stillAsleep = sleeps(source) && sleeps(sibling);
                            QJsonObject look;
                            bool const lightHolds = mode != AgentMode::Lightweight || (startsNothing([&] {
                                look = call({ { "type", "snapshot" }, { "tab_id", source } });
                            }) && reasonOf(look) == QStringLiteral("lightweight_unavailable") && sleeps(source));
                            // The person opens the split: all of it wakes, in full.
                            tabMgr->activateTab(source);
                            bool const shown = waitTabReady(source, QStringLiteral("source=")) && waitTabReady(sibling, QStringLiteral("sibling="))
                                && !limited(source) && !limited(sibling);
                            tabMgr->activateTab(front);
                            if (!opened || !slept || !reply.value("ok").toBool() || !thirdReady || !thirdLimited || !onlyThird || !together || !stillAsleep
                                || !lightHolds || !shown) {
                                wrong += QStringLiteral("%1 opened=%2 slept=%3 third=%4 limited=%5 others=%6 views=%7 together=%8 asleep=%9 ").arg(name).arg(opened)
                                    .arg(slept).arg(thirdReady).arg(thirdLimited).arg(started.size()).arg(added).arg(together).arg(stillAsleep)
                                    + QStringLiteral("light=%1 shown=%2 ").arg(lightHolds).arg(shown) + stateOf(source) + stateOf(sibling) + detail(reply).left(200) + detail(look);
                            }
                            for (int const id : { third, sibling, source })
                                tabMgr->closeTab(id);
                        }
                        config->setSpaceAutomationAllowedDomains(priorSpace, { QStringLiteral("127.0.0.1") });
                        reportStep("34.split-leaves-sleeping-tabs-asleep", wrong.isEmpty(), wrong.join(" | "));

                        config->setSpaceAgentMode(priorSpace, std::nullopt);

                        // Where an address can be read signed out, a new Lightweight tab waits asleep.
                        auto const autoDomains = config->spaceAutomationAllowedDomains(space);
                        config->setSpaceAutomationAllowedDomains(space, {});
                        config->setSpaceWebMode(space, QStringLiteral("public"));
                        config->setSpaceAgentMode(space, AgentMode::Lightweight);
                        config->flushPendingWrites();
                        QJsonObject waiting, waitingRead;
                        bool const waitingNone = startsNothing([&] {
                            waiting = call({ { "type", "open_tab" }, { "space", space }, { "url", baseUrl + QStringLiteral("/lightweight-article?new=1") } });
                            agentBridgeService.resetReadCapForTesting();
                            waitingRead = call({ { "type", "read" }, { "tab_id", waiting.value("tab_id") } });
                        });
                        int const waitingId = waiting.value("tab_id").toInt(-1);
                        mine.append(waitingId);
                        reportStep("34.open-lightweight-asleep", waitingNone && waiting.value("ok").toBool() && waiting.value("mode") == QStringLiteral("lightweight")
                                && tabMgr->isTabUnloaded(waitingId) && tabMgr->isTabAgentOpened(waitingId)
                                && waitingRead.value("markdown").toString().contains(QStringLiteral("Fast inert extraction")),
                            QStringLiteral("none=%1 ").arg(waitingNone) + detail(waiting) + detail(waitingRead).left(200));

                        config->setSpaceAutomationAllowedDomains(space, { QStringLiteral("127.0.0.1") });
                        config->flushPendingWrites();
                        // A folder the person shared in the Automation Space: its own choice wins over its Space's.
                        tabMgr->switchWorkspace(space);
                        config->setSpaceAgentMode(space, AgentMode::Visual);
                        QString const work = tabMgr->createGroup(QStringLiteral("Shared work"), true);
                        int const member = tabMgr->createTabInWorkspace(space, baseUrl + QStringLiteral("/agent-split?member=1"), false);
                        mine.append(member);
                        bool const memberReady = waitTabReady(member, QStringLiteral("member=1"));
                        tabMgr->setTabGroup(member, work);
                        bool const workShared = memberReady && tabMgr->grantAutomation(QStringLiteral("folder:") + work, QStringLiteral("full-control"), QStringLiteral("5m"));
                        QString workId;
                        auto const shownFolders = call({ { "type", "list_folders" }, { "space", space } });
                        for (auto const& row : shownFolders.value("folders").toArray()) {
                            if (row.toObject().value("name") == QStringLiteral("Shared work"))
                                workId = row.toObject().value("folder_id").toString();
                        }
                        wrong.clear();
                        for (auto const mode : modes) {
                            tabMgr->setFolderAgentModeChoice(work, agentModeName(mode));
                            wrong += startsAs(mode, QStringLiteral("/smart-gallery?folder="), [&](QString const& url) {
                                return call({ { "type", "open_folder_tab" }, { "folder_id", workId }, { "url", url } });
                            });
                        }
                        wrong.removeAll({});
                        reportStep("34.shared-folder-open-follows-mode", workShared && !workId.isEmpty() && wrong.isEmpty(),
                            QStringLiteral("shared=%1 ").arg(workShared) + detail(shownFolders) + stateOf(member) + wrong.join(" | "));
                        tabMgr->closeTab(member);
                        tabMgr->closeGroup(work);
                        tabMgr->switchWorkspace(priorSpace);

                        // ---- A research tab that went to sleep is parked again, so Lightweight holds for every command ----
                        config->setSpaceAgentMode(space, std::nullopt);
                        config->setSpaceAutomationAllowedDomains(space, { QStringLiteral("127.0.0.1") });
                        config->flushPendingWrites();
                        agentBridgeService.resetFolderCapForTesting();
                        auto const parkFolder = call({ { "type", "create_folder" }, { "name", "Parking" }, { "space", space } }).value("folder_id").toString();
                        auto parked = [&](int id) {
                            auto const* tab = tabMgr->tabById(id);
                            return tab && !tab->isLoaded && tab->agentPage && tab->agentPage->backing == AgentMode::Lightweight
                                && (!tab->webView || !tab->webView->hasLivePageView());
                        };
                        wrong.clear();
                        for (auto const& from : { QStringLiteral("interactive"), QStringLiteral("visual") }) {
                            config->setSpaceAgentMode(space, parseAgentMode(from));
                            auto const openedPage = call({ { "type", "open_folder_tab" }, { "folder_id", parkFolder }, { "url", baseUrl + QStringLiteral("/agent-split?park=") + from } });
                            int const handleNow = openedPage.value("tab_id").toInt(-1);
                            int const id = find(handleNow);
                            QString const refNow = QString::number(handleNow);
                            bool const wasOpen = waitTabReady(id, QStringLiteral("park=")) && limited(id) == (from == QStringLiteral("interactive"));
                            auto const firstState = stateOf(id);
                            tabMgr->unloadTab(id);
                            bool const parkedOnce = parked(id);
                            // Still able to open while its mode allows a page.
                            auto const again = call({ { "type", "navigate" }, { "tab_id", refNow }, { "url", baseUrl + QStringLiteral("/agent-split?reopened=") + from } });
                            bool const reopened = again.value("ok").toBool() && waitTabReady(id, QStringLiteral("reopened=")) && limited(id) == (from == QStringLiteral("interactive"));
                            tabMgr->unloadTab(id);
                            auto const groupNow = tabMgr->tabById(id)->groupId;
                            QStringList leaks;
                            int asked = 0;
                            bool const none = startsNothing([&] {
                                asked = verifyPeekHttpServer.requestCount();
                                for (auto const& scope : { QStringLiteral("space"), QStringLiteral("folder"), QStringLiteral("tab") }) {
                                    config->setSpaceAgentMode(space, scope == QStringLiteral("space") ? AgentMode::Lightweight : AgentMode::Visual);
                                    tabMgr->setFolderAgentModeChoice(groupNow, scope == QStringLiteral("folder") ? QStringLiteral("lightweight") : QString());
                                    tabMgr->setTabAgentModeChoice(id, scope == QStringLiteral("tab") ? QStringLiteral("lightweight") : QString());
                                    for (QJsonObject command : { QJsonObject { { "type", "snapshot" } },
                                             QJsonObject { { "type", "click" }, { "selector", "a" } },
                                             QJsonObject { { "type", "fill" }, { "selector", "input" }, { "value", "x" } },
                                             QJsonObject { { "type", "type" }, { "text", "x" } },
                                             QJsonObject { { "type", "key" }, { "key", "Enter" } },
                                             QJsonObject { { "type", "scroll" }, { "dy", 100 } },
                                             QJsonObject { { "type", "wait" }, { "text", "Split" }, { "timeout_ms", 1000 } } }) {
                                        command.insert("tab_id", refNow);
                                        auto const refused = call(command);
                                        if (reasonOf(refused) != QStringLiteral("lightweight_unavailable") || !parked(id))
                                            leaks += scope + detail(refused).left(160);
                                    }
                                }
                            });
                            // Going elsewhere moves the sleeping tab and still opens nothing.
                            QJsonObject moved;
                            bool const movedNone = startsNothing([&] {
                                moved = call({ { "type", "navigate" }, { "tab_id", refNow }, { "url", baseUrl + QStringLiteral("/agent-split?moved=") + from } });
                            });
                            bool const stillParked = parked(id) && verifyPeekHttpServer.requestCount() == asked && !tabMgr->tabById(id)->discardSnapshot;
                            tabMgr->setTabAgentModeChoice(id, {});
                            agentBridgeService.resetReadCapForTesting();
                            auto const there = call({ { "type", "read" }, { "tab_id", refNow }, { "indexed", true } });
                            bool const arrived = there.value("ok").toBool() && tabMgr->webViewForTab(id)
                                && tabMgr->webViewForTab(id)->committedUrl().contains(QStringLiteral("moved=") + from);
                            if (!wasOpen || !parkedOnce || !reopened || !none || !leaks.isEmpty() || !movedNone
                                || moved.value("mode") != QStringLiteral("lightweight") || !stillParked || !arrived)
                                wrong += QStringLiteral("%1 open=%2 parked=%3 again=%4 none=%5 moved=%6 still=%7 arrived=%8 ").arg(from).arg(wasOpen).arg(parkedOnce)
                                    .arg(reopened).arg(none).arg(movedNone).arg(stillParked).arg(arrived) + firstState + leaks.join(" ").left(400) + detail(openedPage).left(200) + detail(again).left(160) + detail(moved) + detail(there).left(160);
                            tabMgr->closeTab(id);
                        }
                        reportStep("34.sleeping-research-tab-stays-lightweight", wrong.isEmpty(), wrong.join(" | "));

                        // ---- A crashed page is not started again either ----
                        config->setSpaceAgentMode(space, std::nullopt);
                        auto crash = [&](int id) {
                            auto* view = tabMgr->webViewForTab(id);
                            qint64 const pid = view ? view->webContentPid() : 0;
                            if (pid > 1)
                                ::kill(static_cast<pid_t>(pid), SIGKILL);
                            return pid > 1 && waitUntil([&] { return view->crashed(); }, 6000);
                        };
                        wrong.clear();
                        for (auto const& kind : { QStringLiteral("loose"), QStringLiteral("research") }) {
                            QString const url = baseUrl + QStringLiteral("/agent-split?crash=") + kind;
                            auto const openedPage = kind == QStringLiteral("loose") ? call({ { "type", "open_tab" }, { "space", space }, { "url", url } })
                                : call({ { "type", "open_folder_tab" }, { "folder_id", parkFolder }, { "url", url }, { "mode", "interactive" } });
                            int const handleNow = openedPage.value("tab_id").toInt(-1);
                            int const id = tabMgr->tabById(handleNow) ? handleNow : find(handleNow);
                            QString const refNow = QString::number(handleNow);
                            bool const crashed = waitTabReady(id, QStringLiteral("crash=")) && crash(id);
                            auto const firstState = stateOf(id);
                            tabMgr->setTabAgentModeChoice(id, QStringLiteral("lightweight"));
                            QStringList leaks;
                            bool const none = startsNothing([&] {
                                for (QJsonObject command : { QJsonObject { { "type", "snapshot" } }, QJsonObject { { "type", "click" }, { "selector", "a" } },
                                         QJsonObject { { "type", "navigate" }, { "url", baseUrl + QStringLiteral("/agent-split?crash=next") } } }) {
                                    command.insert("tab_id", refNow);
                                    auto const refused = call(command);
                                    if (reasonOf(refused) != QStringLiteral("lightweight_unavailable"))
                                        leaks += detail(refused).left(200);
                                }
                            });
                            auto* view = tabMgr->webViewForTab(id);
                            bool const stillDown = view && view->crashed();
                            tabMgr->setTabAgentModeChoice(id, QStringLiteral("smart"));
                            auto const back = call({ { "type", "snapshot" }, { "tab_id", refNow } });
                            // A crashed research tab is opened fresh instead, as before.
                            bool const recovered = kind == QStringLiteral("research") || (back.value("ok").toBool() && !view->crashed() && limited(id));
                            if (!crashed || !none || !leaks.isEmpty() || !stillDown || !recovered)
                                wrong += QStringLiteral("%1 crashed=%2 none=%3 down=%4 limited=%5 ").arg(kind).arg(crashed).arg(none).arg(stillDown).arg(limited(id))
                                    + firstState + leaks.join(" ") + detail(back).left(200);
                            tabMgr->closeTab(id);
                        }
                        reportStep("34.crashed-tab-stays-lightweight", wrong.isEmpty(), wrong.join(" | "));

                        // ---- The one reload that brings the pictures never costs anyone their work ----
                        auto openLimited = [&](QString const& path) {
                            int const id = call({ { "type", "open_tab" }, { "space", priorSpace }, { "url", baseUrl + path } }).value("tab_id").toInt(-1);
                            mine.append(id);
                            return waitTabReady(id, path) && limited(id) ? id : -1;
                        };
                        auto pageSays = [&](int id, QString const& script) {
                            QString said;
                            bool done = false;
                            if (auto* view = tabMgr->webViewForTab(id)) {
                                view->evaluateJavaScript(script, [&](QString const& raw) { said = raw; done = true; });
                                waitUntil([&] { return done; }, 2000);
                            }
                            return said;
                        };
                        QString const formPicture = QDir(verifyConfigSandboxDir->filePath(QStringLiteral("home/Pictures"))).filePath(QStringLiteral("rav581.png"));
                        if (QFile file(formPicture); file.open(QIODevice::WriteOnly))
                            file.write("RAVEL-RAV581");
                        config->setAutomationUploadFolders(RavelConfig::defaultAutomationUploadFolders());
                        config->setSpaceSilentUpload(priorSpace, true);
                        config->flushPendingWrites();
                        wrong.clear();
                        for (auto const& kind : { QStringLiteral("fill"), QStringLiteral("person"), QStringLiteral("file"), QStringLiteral("sent"), QStringLiteral("nothing") }) {
                            int const id = openLimited(QStringLiteral("/smart-form?") + kind);
                            auto* view = tabMgr->webViewForTab(id);
                            if (!view) {
                                wrong += kind + QStringLiteral(" did not open");
                                continue;
                            }
                            QJsonObject acted;
                            if (kind == QStringLiteral("fill")) {
                                acted = call({ { "type", "fill" }, { "tab_id", id }, { "selector", "#note" }, { "value", "kept words" } });
                            } else if (kind == QStringLiteral("file")) {
                                acted = call({ { "type", "upload" }, { "tab_id", id }, { "selector", "#file" }, { "paths", QJsonArray { formPicture } } });
                            } else if (kind == QStringLiteral("sent")) {
                                int const posts = verifyPeekHttpServer.smartPosts.load();
                                view->runJavaScript(QStringLiteral("document.getElementById('order').submit();"));
                                waitUntil([&] { return verifyPeekHttpServer.smartPosts.load() > posts && !view->isLoading() && view->showsPostResult(); }, 5000);
                            }
                            waitUntil([&] { return !tabMgr->tabById(id)->agentBusy; }, 1000);
                            quint64 const page = view->navigationGeneration();
                            int const posts = verifyPeekHttpServer.smartPosts.load();
                            bool const lacks = view->lacksPageAssets();
                            if (kind == QStringLiteral("person")) {
                                // The reload waits for an assistant. The person types before it is done.
                                tabMgr->setTabAgentBusy(id, true);
                                tabMgr->activateTab(id);
                                waitUntil([] { return false; }, 100);
                                view->forceActiveFocus(Qt::OtherFocusReason);
                                pageSays(id, QStringLiteral("document.getElementById('note').focus()"));
                                for (QChar const c : QStringLiteral("kept words")) {
                                    QKeyEvent down(QEvent::KeyPress, c.toUpper().unicode(), Qt::NoModifier, QString(c));
                                    QCoreApplication::sendEvent(view, &down);
                                    QKeyEvent up(QEvent::KeyRelease, c.toUpper().unicode(), Qt::NoModifier, QString(c));
                                    QCoreApplication::sendEvent(view, &up);
                                }
                                waitUntil([&] { return pageSays(id, QStringLiteral("document.getElementById('note').value")).contains(QStringLiteral("kept words")); }, 3000);
                                tabMgr->setTabAgentBusy(id, false);
                            } else {
                                tabMgr->activateTab(id);
                            }
                            waitUntil([] { return false; }, 500);
                            waitUntil([&] { return !view->isLoading(); }, 3000);
                            bool const reloaded = view->navigationGeneration() != page;
                            QString const holds = pageSays(id, kind == QStringLiteral("sent") ? QStringLiteral("document.title")
                                : kind == QStringLiteral("file") ? QStringLiteral("String(document.getElementById('file').files.length)")
                                : QStringLiteral("document.getElementById('note').value"));
                            QString const expected = kind == QStringLiteral("sent") ? QStringLiteral("Sent")
                                : kind == QStringLiteral("file") ? QStringLiteral("1") : QStringLiteral("kept words");
                            bool const control = kind == QStringLiteral("nothing");
                            if (!lacks || reloaded != control || (!control && !holds.contains(expected)) || verifyPeekHttpServer.smartPosts.load() != posts
                                || tabMgr->tabById(id)->agentPageRefresh != PageRefresh::None || tabMgr->tabById(id)->agentOpeningFullPage)
                                wrong += QStringLiteral("%1 lacks=%2 reloaded=%3 holds=%4 ").arg(kind).arg(lacks).arg(reloaded).arg(holds) + detail(acted).left(200);
                            tabMgr->activateTab(front);
                            tabMgr->closeTab(id);
                        }
                        config->setSpaceSilentUpload(priorSpace, false);
                        // A page with no pictures of its own has nothing to fetch.
                        int const bare = openLimited(QStringLiteral("/agent-split?bare=1"));
                        auto* bareView = tabMgr->webViewForTab(bare);
                        waitUntil([] { return false; }, 200);
                        quint64 const barePage = bareView ? bareView->navigationGeneration() : 0;
                        tabMgr->activateTab(bare);
                        waitUntil([] { return false; }, 300);
                        bool const bareKept = bareView && bareView->navigationGeneration() == barePage && !bareView->interactiveAgentPage();
                        reportStep("34.picture-reload-keeps-work", wrong.isEmpty() && bareKept, QStringLiteral("bare=%1 ").arg(bareKept) + wrong.join(" | "));

                        // An assistant's read that arrives during the reload waits for the page it brings.
                        int const slow = openLimited(QStringLiteral("/smart-gallery?slow=1"));
                        int const slowBefore = verifyPeekHttpServer.smartPictures.load();
                        tabMgr->activateTab(slow);
                        bool const underway = waitUntil([&] { return tabMgr->tabById(slow) && tabMgr->tabById(slow)->agentPageRefresh == PageRefresh::Started; }, 2000);
                        agentBridgeService.resetReadCapForTesting();
                        auto const during = call({ { "type", "read" }, { "tab_id", QString::number(slow) }, { "indexed", true } });
                        auto const* slowTab = tabMgr->tabById(slow);
                        bool const waited = slowTab && slowTab->agentPageRefresh == PageRefresh::None && slowTab->webView && !slowTab->webView->isLoading();
                        reportStep("34.read-waits-for-picture-reload", underway && waited && during.value("mode") == QStringLiteral("visual")
                                && during.value("markdown").toString().contains(QStringLiteral("Gallery Text")) && verifyPeekHttpServer.smartPictures.load() == slowBefore + 1,
                            QStringLiteral("underway=%1 waited=%2 pictures=%3 ").arg(underway).arg(waited).arg(verifyPeekHttpServer.smartPictures.load() - slowBefore) + detail(during).left(200));

                        // The cue times out by itself. The pictures it announced still come.
                        tabMgr->activateTab(front);
                        int const late = openLimited(QStringLiteral("/smart-gallery?late=1"));
                        int const lateBefore = verifyPeekHttpServer.smartPictures.load();
                        tabMgr->setFullPageCueMsForTesting(200);
                        tabMgr->setTabAgentBusy(late, true);
                        tabMgr->activateTab(late);
                        auto const cueOf = [&] { return tabMgr->tabAgentModeInfo(late).value("openingFullPage").toBool(); };
                        bool const cueGone = waitUntil([&] { return !cueOf(); }, 1500);
                        waitUntil([] { return false; }, 300); // Past the cue's own time, painted or not.
                        bool const stillDue = tabMgr->tabById(late)->agentPageRefresh == PageRefresh::Wanted && verifyPeekHttpServer.smartPictures.load() == lateBefore;
                        tabMgr->setTabAgentBusy(late, false);
                        bool const lateCame = waitUntil([&] { return verifyPeekHttpServer.smartPictures.load() == lateBefore + 1; }, 4000);
                        tabMgr->setFullPageCueMsForTesting(15000);
                        reportStep("34.cue-timeout-keeps-reload", cueGone && stillDue && lateCame,
                            QStringLiteral("gone=%1 due=%2 came=%3").arg(cueGone).arg(stillDue).arg(lateCame));
                        tabMgr->activateTab(front);

                        // ---- Signed-out reading and following are logged, with a site's name only for normal Spaces ----
                        config->setSpaceAutomationAllowedDomains(priorSpace, {});
                        config->setSpaceAutomationAllowedDomains(space, {});
                        config->setSpaceSharedOnly(priorSpace, true);
                        config->flushPendingWrites();
                        QString const logPath = QStandardPaths::writableLocation(QStandardPaths::StateLocation) + QStringLiteral("/agent-activity.jsonl");
                        auto logged = [&](int handleNow) {
                            QStringList lines;
                            QFile log(logPath);
                            if (log.open(QIODevice::ReadOnly)) {
                                for (auto const& line : log.readAll().split('\n')) {
                                    auto const o = QJsonDocument::fromJson(line).object();
                                    if (o.value("tab_id").toInt() == handleNow)
                                        lines += o.value("action").toString() + QLatin1Char('@') + o.value("host").toString();
                                }
                            }
                            return lines.join(QLatin1Char(' '));
                        };
                        QString followed581;
                        auto readAndFollow = [&](QString const& refNow) {
                            agentBridgeService.resetReadCapForTesting();
                            auto const first = call({ { "type", "read" }, { "tab_id", refNow }, { "indexed", true } });
                            auto const next = call({ { "type", "follow" }, { "tab_id", refNow }, { "read_id", first.value("read_id") }, { "index", 1 } });
                            followed581 += detail(first).left(160) + detail(next).left(160);
                            return next.value("navigated").toBool() && next.value("mode") == QStringLiteral("lightweight");
                        };
                        int const logTab = asleep(QStringLiteral("/lightweight-article?log=1"), QStringLiteral("browse_site"));
                        bool const sharedMoved = readAndFollow(refOf(logTab));
                        auto const sharedLog = logged(tabMgr->tabById(logTab)->automationHandle);
                        int const quietHandle = call({ { "type", "open_folder_tab" }, { "folder_id", parkFolder },
                            { "url", baseUrl + QStringLiteral("/lightweight-article?log=2") }, { "mode", "smart" } }).value("tab_id").toInt(-1);
                        bool const quietMoved = readAndFollow(QString::number(quietHandle));
                        auto const quietLog = logged(quietHandle);
                        reportStep("34.signed-out-activity-log", sharedMoved && quietMoved && sharedLog == QStringLiteral("read@127.0.0.1 navigate@127.0.0.1")
                                && !quietLog.contains(QStringLiteral("127.0.0.1")) && quietLog.contains(QStringLiteral("read@")) && quietLog.contains(QStringLiteral("navigate@")),
                            QStringLiteral("moved=%1/%2 shared=%3 quiet=%4").arg(sharedMoved).arg(quietMoved).arg(sharedLog, quietLog) + followed581);
                        config->setSpaceAutomationAllowedDomains(space, autoDomains);
                        for (auto const& tab : QList<TabEntry>(tabMgr->tabs())) {
                            if (tab.automationHandle == quietHandle) {
                                auto const group = tab.groupId;
                                tabMgr->closeTab(tab.id);
                                tabMgr->closeGroup(group);
                                break;
                            }
                        }

                        // 6. Visual asks for the whole page, and a Private Space's tab is never fetched at all.
                        int const visual = asleep(QStringLiteral("/smart-gallery?visual=1"), QStringLiteral("read-only"), QStringLiteral("visual"));
                        int const beforeVisual = verifyPeekHttpServer.smartPictures.load();
                        auto const visualRead = read(visual);
                        bool const visualOk = visualRead.value("ok").toBool() && visualRead.value("mode") == QStringLiteral("visual") && !limited(visual)
                            && waitUntil([&] { return verifyPeekHttpServer.smartPictures.load() > beforeVisual; }, 3000);
                        QString const hidden = tabMgr->createWorkspace(QStringLiteral("Hidden"));
                        config->setSpaceLoginsMode(hidden, QStringLiteral("sandboxed"));
                        config->setSpaceAutomationTrust(hidden, QStringLiteral("full-control"));
                        config->setSpaceWebMode(hidden, QStringLiteral("public"));
                        config->flushPendingWrites();
                        int const secret = tabMgr->createTabInWorkspace(hidden, baseUrl + QStringLiteral("/lightweight-article?secret=1"), false);
                        tabMgr->setTabLoaded(secret, false);
                        int const quiet = verifyPeekHttpServer.requestCount();
                        bool const shared = tabMgr->grantAutomation(QStringLiteral("tab:") + QString::number(secret), QStringLiteral("read-only"), QStringLiteral("5m"));
                        auto const secretRead = call({ { "type", "read" }, { "tab_id", QString::number(secret) } });
                        auto const secretIndexed = call({ { "type", "read" }, { "tab_id", QString::number(secret) }, { "indexed", true } });
                        bool const secretKept = !shared && !secretRead.value("ok").toBool() && !secretIndexed.value("ok").toBool()
                            && verifyPeekHttpServer.requestCount() == quiet && tabMgr->isTabUnloaded(secret)
                            && tabMgr->tabAgentModeInfo(secret).isEmpty();
                        reportStep("33.personal-visual-and-private", visualOk && secretKept,
                            QStringLiteral("visual=%1 private=%2 shared=%3 ").arg(visualOk).arg(secretKept).arg(shared) + detail(visualRead).left(160) + detail(secretRead));
                        tabMgr->closeTab(secret);
                        tabMgr->deleteWorkspace(hidden);
                        for (int id : mine) {
                            if (id > 0 && tabMgr->tabById(id))
                                tabMgr->closeTab(id);
                        }
                        AuthReadPolicy::publicLightweightFixtureOrigin.clear();
                        qunsetenv("RAVEL_EGRESS_TEST_ALLOW");
                        config->setSpaceAutomationTrust(priorSpace, trust);
                        config->setSpaceSharedOnly(priorSpace, sharedOnly);
                        config->setSpaceAutomationAllowAuth(priorSpace, allowAuth);
                        config->setSpaceLoginsMode(priorSpace, logins);
                        config->setSpaceAutomationAllowedDomains(priorSpace, domains);
                        config->flushPendingWrites();
                    }

                    for (auto tid : ids) {
                        if (tid > 0)
                            tabMgr->closeTab(tid);
                    }
                    tabMgr->switchWorkspace(priorSpace);
                };
                // RAV-599: what an assistant leaves in its folder belongs to the person once the
                // assistant is gone. Every tab opens, and no assistant can use one again.
                auto verifyLeftBehind = [&](QString const& ending) {
                    auto const step = [&](QString const& name, bool ok, QString const& detail) {
                        reportStep(QStringLiteral("35.%1-%2").arg(name, ending), ok, detail);
                    };
                    auto const detail = [](QJsonObject const& obj) { return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)).left(500); };
                    auto const priorSpace = tabMgr->activeWorkspaceId();
                    auto const prior = tabMgr->activeTabId();
                    config->setAutomationSpaceEnabled(true);
                    auto const space = tabMgr->ensureAutomationSpace();
                    config->setSpaceSharedOnly(space, false);
                    config->setSpaceAutomationTrust(space, "full-control");
                    config->setSpaceLoginsMode(space, "own");
                    config->setSpaceAutomationAllowedDomains(space, { "127.0.0.1" });
                    config->flushPendingWrites();
                    ctx.authReadService->resetOpenVisibleRateLimitForTesting();
                    agentBridgeService.resetFolderCapForTesting();
                    agentBridgeService.resetReadCapForTesting();

                    QString cli = qEnvironmentVariable("RAVEL_CLI_BIN");
                    if (cli.isEmpty())
                        cli = QDir(QCoreApplication::applicationDirPath()).filePath("../../target/debug/ravel");
                    QTemporaryDir home;
                    QFile settings(home.filePath("config.toml"));
                    if (settings.open(QIODevice::WriteOnly))
                        settings.write("[automation]\nenabled=true\n");
                    settings.close();
                    BridgeCliProcess session(cliEnvironment(), cli, { "--config", settings.fileName(), "mcp" });
                    auto& mcp = session.process;
                    auto const tool = [&](QString const& method, QJsonObject args) {
                        mcp.write(QJsonDocument(QJsonObject { { "jsonrpc", "2.0" }, { "id", nextReqId++ }, { "method", "tools/call" },
                            { "params", QJsonObject { { "name", method }, { "arguments", args } } } }).toJson(QJsonDocument::Compact) + '\n');
                        waitUntil([&] { return mcp.canReadLine(); }, 40000);
                        auto const blocks = QJsonDocument::fromJson(mcp.readLine()).object().value("result").toObject().value("content").toArray();
                        return QJsonDocument::fromJson(blocks.at(1).toObject().value("text").toString().split('\n').value(1).toUtf8()).object();
                    };
                    struct Page {
                        QString path;
                        QString mode;
                        QString text;
                        bool presented;
                        int handle { -1 };
                        int id { -1 };
                    };
                    QList<Page> pages {
                        { "/smart-gallery?left=1", "interactive", "Gallery Text", false },
                        { "/agent-split?left=2", "interactive", "Split Pane Ready", true },
                        { "/agent-split?left=3", "lightweight", "Split Pane Ready", false },
                        { "/agent-split?left=4", "lightweight", "Split Pane Ready", true },
                    };
                    auto const folder = tool("ravel_create_folder", { { "name", "Gift ideas" } }).value("folder_id").toString();
                    QString opened;
                    QJsonArray picks;
                    bool ready = folder.size() == 32;
                    for (auto& page : pages) {
                        auto const made = tool("ravel_open", { { "folder_id", folder }, { "url", baseUrl + page.path }, { "mode", page.mode } });
                        page.handle = made.value("tab_id").toInt(-1);
                        for (auto const& tab : tabMgr->tabs()) {
                            if (page.handle > 0 && tab.automationHandle == page.handle)
                                page.id = tab.id;
                        }
                        ready &= page.id > 0 && (page.mode == "interactive" ? waitTabReady(page.id, page.path) : tabMgr->isTabUnloaded(page.id));
                        opened += detail(made).left(200);
                        if (page.presented)
                            picks.append(QString::number(page.handle));
                    }
                    auto const shown = tool("ravel_present", { { "tab_ids", picks } });
                    int told = 0;
                    for (auto const& item : shown.value("items").toArray())
                        told += item.toObject().value("status") == "ready";
                    bool handed = told == 2;
                    for (auto const& page : pages) {
                        auto const* tab = tabMgr->tabById(page.id);
                        handed &= tab && tab->agentTakenOver == page.presented && tab->agentOpened != page.presented;
                    }
                    step("opened-and-presented", ready && handed && prior == tabMgr->activeTabId(), opened + detail(shown));

                    QJsonObject finished;
                    if (ending == QStringLiteral("finished")) {
                        finished = tool("ravel_finish_task", {});
                    } else {
                        if (ending == QStringLiteral("crashed"))
                            mcp.kill();
                        else
                            mcp.closeWriteChannel();
                        waitUntil([&] { return mcp.state() == QProcess::NotRunning; }, 3000);
                    }
                    bool released = waitUntil([&] {
                        return std::all_of(pages.cbegin(), pages.cend(), [&](Page const& page) {
                            auto const* tab = tabMgr->tabById(page.id);
                            return tab && !tab->researchJob && !tab->agentOpened && tab->automationUserOnly && !tab->agentPage;
                        });
                    }, 3000);

                    // The person opens all four.
                    tabMgr->switchWorkspace(space);
                    QStringList blank;
                    for (auto const& page : pages) {
                        int const pictures = verifyPeekHttpServer.smartPictures.load();
                        tabMgr->activateTab(page.id);
                        bool const loaded = waitTabReady(page.id, page.path);
                        QString said;
                        auto* view = tabMgr->webViewForTab(page.id);
                        if (loaded && view) {
                            waitUntil([&] {
                                bool done = false;
                                view->evaluateJavaScript(QStringLiteral("document.body.innerText"), [&](QString const& raw) { said = raw; done = true; });
                                waitUntil([&] { return done; }, 1500);
                                return said.contains(page.text);
                            }, 3000);
                        }
                        bool const drawn = page.text != QStringLiteral("Gallery Text")
                            || waitUntil([&] { return verifyPeekHttpServer.smartPictures.load() > pictures; }, 3000);
                        auto const next = askNetworkPolicy(view ? view->pageViewPtr() : nullptr, baseUrl + QStringLiteral("/agent-split?next"), "main_frame");
                        if (!said.contains(page.text) || !drawn || !next->answered(true, true))
                            blank += QStringLiteral("%1 loaded=%2 drawn=%3 next=%4 said=%5").arg(page.path).arg(loaded).arg(drawn).arg(next->allowed).arg(said.simplified().left(40));
                    }
                    step("person-opens-every-tab", ready && blank.isEmpty(), blank.join(" | "));

                    // Nobody else does: not the assistant that left, and not the next one.
                    QStringList kept;
                    auto const listed = QString::fromUtf8(QJsonDocument(sendAutomationJson({ { "type", "tabs" }, { "space", space } })).toJson());
                    for (auto const& page : pages) {
                        auto const* tab = tabMgr->tabById(page.id);
                        if (!tab)
                            continue;
                        if (tabMgr->effectiveTabAutomationPolicy(page.id) != TabManager::AutomationAccess::Denied)
                            kept += QStringLiteral("policy %1").arg(page.path);
                        for (int const number : { page.handle, tab->automationHandle, page.id }) {
                            auto const key = QString::number(number);
                            if (number > 0 && (sendAutomationJson({ { "type", "read" }, { "tab_id", key } }).value("ok").toBool()
                                    || (mcp.state() == QProcess::Running && tool("ravel_read", { { "tab_id", key } }).value("ok").toBool())))
                                kept += QStringLiteral("read %1 %2").arg(key, page.path);
                            if (number > 0 && listed.contains(key))
                                kept += QStringLiteral("listed %1 %2").arg(key, page.path);
                        }
                    }
                    bool const shut = mcp.state() != QProcess::Running
                        || (!tool("ravel_open", { { "folder_id", folder }, { "url", baseUrl + "/agent-split?again" } }).value("ok").toBool()
                            && tool("ravel_list_folders", {}).value("folders").toArray().isEmpty());
                    step("no-assistant-keeps-access", released && shut && kept.isEmpty(),
                        QStringLiteral("released=%1 shut=%2 ").arg(released).arg(shut) + kept.join(" | ") + detail(finished));
                    auto const* first = tabMgr->tabById(pages.first().id);
                    auto const group = first ? first->groupId : QString();
                    for (auto const& page : pages)
                        tabMgr->closeTab(page.id);
                    tabMgr->closeGroup(group);
                    tabMgr->switchWorkspace(priorSpace);
                    tabMgr->activateTab(prior);
                };
                // RAV-599: what an assistant hears about the tabs it ends, and what the person sees
                // when the limits on assistants keep a page from opening.
                auto verifyFolderHonesty = [&] {
                    auto const call = [&](QJsonObject cmd) { return sendAutomationJson(cmd, 33000); };
                    auto const text = [](QJsonObject obj) {
                        obj.remove("fetched_at");
                        return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
                    };
                    auto const reason = [](QJsonObject const& obj) { return obj.value("reason").toString(); };
                    auto const priorSpace = tabMgr->activeWorkspaceId();
                    auto const prior = tabMgr->activeTabId();
                    config->setAutomationSpaceEnabled(true);
                    auto const space = tabMgr->ensureAutomationSpace();
                    config->setSpaceSharedOnly(space, false);
                    config->setSpaceAutomationTrust(space, "full-control");
                    config->setSpaceLoginsMode(space, "own");
                    config->setSpaceAutomationAllowedDomains(space, { "127.0.0.1", "rav599.example" });
                    config->flushPendingWrites();
                    ctx.authReadService->resetOpenVisibleRateLimitForTesting();
                    agentBridgeService.resetFolderCapForTesting();
                    agentBridgeService.resetReadCapForTesting();
                    auto const newFolder = [&] {
                        return call({ { "type", "create_folder" }, { "name", "Gift ideas" }, { "space", space } }).value("folder_id");
                    };
                    auto folder = newFolder();
                    int made = 0;
                    auto const open = [&](QString const& mode) {
                        auto const path = QStringLiteral("/agent-split?honest=%1").arg(++made);
                        int const handle = call({ { "type", "open_folder_tab" }, { "url", baseUrl + path }, { "folder_id", folder }, { "mode", mode } })
                                               .value("tab_id").toInt(-1);
                        int id = -1;
                        for (auto const& tab : tabMgr->tabs()) {
                            if (handle > 0 && tab.automationHandle == handle)
                                id = tab.id;
                        }
                        if (mode == QStringLiteral("interactive") && !waitTabReady(id, path))
                            id = -1;
                        return std::pair(id, handle);
                    };
                    QStringList const verbs { "close_tab", "leave_for_user" };
                    auto const end = [&](QString const& verb, int number, QString const& where = {}) {
                        QJsonObject cmd { { "type", verb }, { "tab_id", number } };
                        if (!where.isEmpty())
                            cmd.insert("space", where);
                        return call(cmd);
                    };

                    // ---- The right Space is named for a tab the caller may use ----
                    auto const [closing, closingHandle] = open("interactive");
                    auto const [leaving, leavingHandle] = open("lightweight");
                    auto const* other = tabMgr->workspaceById(priorSpace);
                    QString const otherName = other ? other->name : QString();
                    QString hints;
                    bool hinted = closing > 0 && leaving > 0;
                    for (auto const& verb : verbs) {
                        for (auto const& where : { QString(), otherName }) {
                            auto const said = end(verb, verb == verbs.first() ? closingHandle : leavingHandle, where);
                            hinted &= !said.value("ok").toBool() && reason(said) == "wrong_space" && said.value("space") == "Automation"
                                && said.value("message").toString().contains("space 'Automation'");
                            hints += text(said);
                        }
                    }
                    hinted &= tabMgr->tabById(closing) && tabMgr->tabById(leaving) && tabMgr->tabById(leaving)->researchJob;
                    auto const closed = end("close_tab", closingHandle, "Automation");
                    auto const left = end("leave_for_user", leavingHandle, "Automation");
                    auto const* mine = tabMgr->tabById(leaving);
                    QFile log(QStandardPaths::writableLocation(QStandardPaths::StateLocation) + "/agent-activity.jsonl");
                    bool const logged = log.open(QIODevice::ReadOnly) && [&] {
                        for (auto const& line : log.readAll().split('\n')) {
                            auto const entry = QJsonDocument::fromJson(line).object();
                            if (entry.value("action") == "leave_for_user" && entry.value("tab_id").toInt() == leavingHandle)
                                return true;
                        }
                        return false;
                    }();
                    bool const given = logged && closed.value("ok").toBool() && !tabMgr->tabById(closing) && left.value("ok").toBool() && mine
                        && !mine->researchJob && !mine->agentOpened && mine->automationUserOnly && tabMgr->isTabUnloaded(leaving)
                        && !call({ { "type", "read" }, { "tab_id", leavingHandle } }).value("ok").toBool();
                    int const loose = call({ { "type", "open_tab" }, { "space", space }, { "url", baseUrl + "/agent-split?loose" } }).value("tab_id").toInt(-1);
                    auto const looseWrong = end("close_tab", loose, otherName);
                    auto const looseClosed = end("close_tab", loose);
                    reportStep("36.ending-names-the-space", hinted && given && reason(looseWrong) == "tab_space_mismatch"
                            && looseWrong.value("message").toString().contains("space 'Automation'") && looseClosed.value("ok").toBool(),
                        hints + text(closed) + text(left) + text(looseWrong) + text(looseClosed));

                    // ---- Any other tab looks exactly like one that does not exist ----
                    QString const secret = tabMgr->createWorkspace("Secret 599");
                    config->setSpaceLoginsMode(secret, "sandboxed");
                    config->setSpaceAutomationTrust(secret, "full-control");
                    QString const quiet = tabMgr->createWorkspace("Quiet 599");
                    config->setSpaceSharedOnly(quiet, true);
                    config->setSpaceAutomationTrust(quiet, "full-control");
                    QString const off = tabMgr->createWorkspace("Off 599");
                    config->setSpaceSharedOnly(off, false);
                    config->setSpaceAutomationTrust(off, "off");
                    for (auto const& hidden : { secret, quiet, off })
                        config->addSpaceAutomationDomain(hidden, "127.0.0.1");
                    config->flushPendingWrites();
                    QStringList leaks;
                    for (auto const& hidden : { secret, quiet, off }) {
                        int const id = tabMgr->createTabInWorkspace(hidden, baseUrl + "/agent-split?hidden", false);
                        auto const name = tabMgr->workspaceById(hidden)->name;
                        for (auto const& verb : verbs) {
                            for (auto const& where : { QString(), QStringLiteral("Automation"), name }) {
                                auto const said = text(end(verb, id, where));
                                if (said != text(end(verb, 999999998, where)) || !said.contains("tab_not_found"))
                                    leaks += verb + ' ' + name + ' ' + where + ' ' + said;
                            }
                        }
                        if (hidden == secret) {
                            auto const said = text(call({ { "type", "snapshot" }, { "tab_id", id } }));
                            if (said.contains(name) || !said.contains("tab_not_found"))
                                leaks += said;
                        }
                        if (!tabMgr->tabById(id))
                            leaks += "closed " + name;
                        tabMgr->closeTab(id);
                        tabMgr->deleteWorkspace(hidden);
                    }
                    reportStep("36.hidden-tabs-look-missing", leaks.isEmpty(), leaks.join(" | "));

                    // ---- Present gives the tab away first, then says what happened to each ----
                    // A Private Space ends every assistant's folder, so this needs a new one. Its logins
                    // go with it: Ravel does that itself, except in a profile that saves none, like this.
                    tabMgr->closeGroup(mine->groupId);
                    tabMgr->replaceSandboxLogins();
                    folder = newFolder();
                    auto const [first, firstHandle] = open("interactive");
                    auto const [second, secondHandle] = open("lightweight");
                    QPointer<QObject> const job = first > 0 ? tabMgr->tabById(first)->researchJob : nullptr;
                    auto const present = [&](std::initializer_list<int> handles) {
                        QJsonArray numbers;
                        for (int handle : handles)
                            numbers.append(QString::number(handle));
                        struct Heard {
                            QJsonObject reply;
                            QHash<int, bool> theirs;
                            bool deliverable { false };
                        };
                        auto heard = std::make_shared<Heard>();
                        QObject client;
                        QScopedValueRollback jobScope(automationJob, job);
                        QScopedValueRollback clientScope(automationClient, QPointer<QObject>(&client));
                        agentBridgeService.handleCommand("agent_mode_v1", { { "type", "agent_mode_v1" }, { "operation", "present" }, { "tab_ids", numbers } },
                            [&, heard](QJsonObject const& reply) {
                                heard->reply = reply;
                                for (int id : { first, second })
                                    heard->theirs.insert(id, tabMgr->tabById(id) && tabMgr->tabById(id)->agentTakenOver);
                                auto const guard = agentBridgeService.deliveryGuard(reply);
                                heard->deliverable = guard && guard();
                            });
                        waitUntil([&] { return !heard->reply.isEmpty(); }, 33000);
                        return *heard;
                    };
                    // The person opens the first pick while the second is still on its way.
                    bool looked = false;
                    auto const look = QObject::connect(tabMgr, &TabManager::tabLifecycleStateChanged, [&](int id, QString const& state) {
                        if (id == second && state == "awake" && !looked) {
                            looked = true;
                            QTimer::singleShot(0, tabMgr, [&] { tabMgr->activateTab(first); });
                        }
                    });
                    auto const mixed = present({ firstHandle, secondHandle });
                    QObject::disconnect(look);
                    auto const rows = mixed.reply.value("items").toArray();
                    auto const refused = rows.at(0).toObject();
                    reportStep("36.present-tells-the-truth", looked && mixed.reply.value("status") == "partial" && mixed.deliverable
                            && !refused.value("ok").toBool() && refused.value("status") != "ready" && reason(refused) == "user_active_tab"
                            && !mixed.theirs.value(first) && rows.at(1).toObject().value("status") == "ready" && mixed.theirs.value(second),
                        text(mixed.reply));
                    auto const watched = present({ firstHandle });
                    int const elsewhere = tabMgr->createTabInWorkspace(priorSpace, baseUrl + "/agent-split?elsewhere", false);
                    tabMgr->switchWorkspace(priorSpace);
                    tabMgr->activateTab(elsewhere);
                    auto const whole = present({ firstHandle });
                    reportStep("36.present-hands-over-before-replying", reason(watched.reply.value("items").toArray().at(0).toObject()) == "user_active_tab"
                            && !watched.reply.value("ok").toBool() && !watched.theirs.value(first) && whole.reply.value("status") == "ok" && whole.theirs.value(first) && whole.deliverable
                            && whole.reply.value("items").toArray().at(0).toObject().value("status") == "ready",
                        text(watched.reply) + text(whole.reply));

                    // ---- A page still waiting for an address check when it changes hands goes on loading ----
                    auto const [busy, busyHandle] = open("interactive");
                    auto const [parting, partingHandle] = open("interactive");
                    AuthReadPolicy::setHostResolverForTesting([](QString const& host) {
                        QThread::msleep(300);
                        AuthReadPolicy::ResolvedAddress a;
                        a.v4 = host.startsWith("private.") ? 0x7f000001u : 0x5db8d822u;
                        return std::optional(std::vector<AuthReadPolicy::ResolvedAddress> { a });
                    });
                    bool picked = busy > 0 && parting > 0
                        && tabMgr->advanceAgentPage(busy, job, AgentPage::Signal::Present) == AgentPage::Decision::ShowVisual;
                    waitUntil([] { return false; }, 200);
                    struct Asked {
                        std::shared_ptr<RequestAnswer> page, script, local;
                    };
                    auto const ask = [&](int id, QString const& name) {
                        auto const* view = tabMgr->webViewForTab(id) ? tabMgr->webViewForTab(id)->pageViewPtr() : nullptr;
                        return Asked { askNetworkPolicy(view, "https://" + name + "-page.rav599.example/", "main_frame"),
                            askNetworkPolicy(view, "https://" + name + "-script.rav599.example/app.js", "script"),
                            askNetworkPolicy(view, "https://private." + name + ".rav599.example/", "script") };
                    };
                    auto const pickAsked = ask(busy, "pick");
                    auto const leftAsked = ask(parting, "left");
                    if (auto const* tab = tabMgr->tabById(busy))
                        picked &= tabMgr->handOffResearchTab(busy, job, tab->automationGeneration, tab->automationDocument);
                    bool const parted = end("leave_for_user", partingHandle, "Automation").value("ok").toBool();
                    QString answers;
                    bool kept = picked && parted;
                    for (auto const& asked : { pickAsked, leftAsked }) {
                        waitUntil([&] { return asked.page->calls && asked.script->calls && asked.local->calls; }, 4000);
                        kept &= asked.page->answered(true, false) && asked.script->answered(true, false) && asked.local->answered(false, false);
                        answers += QStringLiteral("page=%1 script=%2 private=%3 ").arg(asked.page->allowed).arg(asked.script->allowed).arg(asked.local->allowed);
                    }
                    AuthReadPolicy::setHostResolverForTesting({});
                    reportStep("36.waiting-page-survives-handover", kept, QStringLiteral("picked=%1 parted=%2 ").arg(picked).arg(parted) + answers);

                    // ---- A page the limits kept from opening says so, and Reload makes it the person's ----
                    auto const [blocked, blockedHandle] = open("lightweight");
                    config->setSpaceAutomationAllowedDomains(space, { "rav599.example" });
                    config->flushPendingWrites();
                    tabMgr->switchWorkspace(space);
                    tabMgr->activateTab(blocked);
                    auto const cardOf = [&] { return findVisualItem(webCanvas, "pageProblemCard_" + QString::number(blocked)); };
                    bool const noticed = waitUntil([&] {
                        auto const* view = tabMgr->webViewForTab(blocked);
                        return view && view->openRefused() && cardOf() && cardOf()->isVisible();
                    }, 5000);
                    waitUntil([] { return false; }, 400); // Nothing later may take the notice away.
                    auto* card = cardOf();
                    auto const title = card ? card->property("titleText").toString() : QString();
                    auto const body = card ? card->property("bodyText").toString() : QString();
                    bool const stays = card && card->isVisible() && card->property("kind") == "refused";
                    bool const agentStill = tabMgr->tabById(blocked) && tabMgr->tabById(blocked)->agentOpened;
                    auto const address = tabMgr->tabById(blocked) ? tabMgr->tabById(blocked)->url : QString();
                    auto* reload = card ? findVisualItem(card, "pageProblemReloadButton") : nullptr;
                    bool const pressed = reload && QMetaObject::invokeMethod(reload, "trigger");
                    bool const shown = waitTabReady(blocked, "/agent-split?honest=");
                    auto const* owner = tabMgr->tabById(blocked);
                    bool const gone = waitUntil([&] { return !cardOf() || !cardOf()->isVisible(); }, 2000);
                    reportStep("36.refused-page-says-so-and-reloads", noticed && stays && agentStill && pressed && shown && gone && owner
                            && owner->agentTakenOver && !owner->agentOpened && !owner->researchJob && owner->automationUserOnly
                            && !title.isEmpty() && !body.isEmpty() && address.contains("/agent-split?honest=")
                            && !call({ { "type", "read" }, { "tab_id", blockedHandle } }).value("ok").toBool(),
                        QStringLiteral("noticed=%1 stays=%2 agent=%3 pressed=%4 shown=%5 gone=%6 title=%7 address=%8").arg(noticed).arg(stays).arg(agentStill)
                            .arg(pressed).arg(shown).arg(gone).arg(title, address));
                    auto const group = owner ? owner->groupId : QString();
                    for (int id : { leaving, first, second, busy, parting, blocked, elsewhere }) {
                        if (id > 0 && tabMgr->tabById(id))
                            tabMgr->closeTab(id);
                    }
                    tabMgr->closeGroup(group);
                    config->setSpaceAutomationAllowedDomains(space, { "127.0.0.1" });
                    config->flushPendingWrites();
                    tabMgr->switchWorkspace(priorSpace);
                    tabMgr->activateTab(prior);
                };
                // RAV-599: Pause and Resume must not turn an assistant's page into the person's while the
                // assistant can still use it. The person's pages may go anywhere.
                auto verifyLimitsAfterResume = [&] {
                    auto const priorSpace = tabMgr->activeWorkspaceId();
                    auto const prior = tabMgr->activeTabId();
                    config->setAutomationSpaceEnabled(true);
                    auto const space = tabMgr->ensureAutomationSpace();
                    config->setSpaceSharedOnly(space, false);
                    config->setSpaceAutomationTrust(space, "full-control");
                    config->setSpaceLoginsMode(space, "own");
                    config->setSpaceAutomationAllowedDomains(space, { "127.0.0.1" });
                    config->flushPendingWrites();
                    std::unique_ptr<QObject> const job(automationJobForTesting(nullptr));
                    int const own = tabMgr->createTabInWorkspace(space, baseUrl + "/agent-split?own", false);
                    auto const group = tabMgr->addTabToNewGroup(own, "Shared 599");
                    tabMgr->setGroupPinned(group, true);
                    auto const target = "folder:" + group;
                    bool ok = tabMgr->grantAutomation(target, "full-control", "1h");
                    int const page = tabMgr->createAgentFolderTab(group, tabMgr->automationFolderHandle(group, job.get()), job.get(), baseUrl + "/agent-split?limits");
                    ok = ok && page > 0 && waitTabReady(page, "/agent-split?limits");
                    QString seen;
                    auto const limited = [&](QString const& when, bool assistant) {
                        auto const* view = tabMgr->webViewForTab(page) ? tabMgr->webViewForTab(page)->pageViewPtr() : nullptr;
                        bool refused = (tabMgr->effectiveTabAutomationPolicy(page, job.get()) != TabManager::AutomationAccess::Denied) == assistant
                            && tabMgr->tabById(page) && tabMgr->tabById(page)->agentOpened && !tabMgr->tabById(page)->agentActive;
                        seen += QStringLiteral("%1:%2").arg(when).arg(refused);
                        for (auto const& [url, type] : std::initializer_list<std::pair<char const*, ByteString>> {
                                 { "http://192.168.1.1/", "main_frame" }, { "http://192.168.1.1/x.js", "script" },
                                 { "https://unlisted.example/", "main_frame" }, { "https://unlisted.example/x.js", "script" } }) {
                            auto const answer = askNetworkPolicy(view, url, type);
                            waitUntil([&] { return answer->calls != 0; }, 4000);
                            refused &= answer->calls == 1 && !answer->allowed;
                            seen += QString::number(answer->allowed);
                        }
                        // The refusals mean something only if the page may still load its own site.
                        auto const home = askNetworkPolicy(view, baseUrl + "/agent-split?home", "main_frame");
                        waitUntil([&] { return home->calls != 0; }, 4000);
                        seen += QStringLiteral("/%1 ").arg(home->allowed);
                        return refused && (!assistant || home->allowed);
                    };
                    if (ok) {
                        ok &= limited("new", true);
                        tabMgr->pauseAgentOnTab(page);
                        ok &= limited("paused", false);
                        tabMgr->resumeAgentOnTab(page);
                        ok &= limited("resumed", true);
                        for (char const* action : { "pause", "resume" }) {
                            ok &= tabMgr->manageAutomation(target, action, tabMgr->automationSummary(target).value("generation").toULongLong());
                            ok &= limited(QStringLiteral("folder-") + action, qstrcmp(action, "resume") == 0);
                        }
                    }
                    // The page's own script can't take it off the site either, though it may move around in it.
                    if (auto* view = ok ? tabMgr->webViewForTab(page) : nullptr) {
                        auto const go = [&](QString const& url, QString const& end) {
                            view->evaluateJavaScriptIsolated("location.href = '" + url + end + "'", [](QString const&) { });
                            return waitUntil([&] { return view->committedUrl().endsWith(end); }, 2000);
                        };
                        bool const away = go(QString(baseUrl).replace("127.0.0.1", "localhost"), "/agent-split?away");
                        bool const near = go(baseUrl, "/agent-split?near");
                        ok = !away && near && limited("after", true);
                        seen += QStringLiteral("away=%1 near=%2").arg(away).arg(near);
                    }
                    reportStep("36.resume-keeps-the-limits", ok, QStringLiteral("page=%1 ").arg(page) + seen);

                    // The person takes a shared page to another site. The request that leaves is refused and no
                    // assistant gets the page back, but from then on it opens whatever the person asks for.
                    int const single = tabMgr->createAgentTab(space, baseUrl + "/agent-split?single");
                    bool const opened = waitTabReady(single, "/agent-split?single");
                    bool left = opened && tabMgr->grantAutomation("tab:" + QString::number(single), "full-control", "1h");
                    QString told = QStringLiteral("single=%1 opened=%2 shared=%3 ").arg(single).arg(opened).arg(left);
                    for (int tab : { page, single }) {
                        QPointer<RavelWebViewItem> const view(tabMgr->webViewForTab(tab));
                        if (!view || tabMgr->effectiveTabAutomationPolicy(tab, job.get()) != TabManager::AutomationAccess::Control) {
                            left = false;
                            told += QStringLiteral("tab=%1 not shared ").arg(tab);
                            continue;
                        }
                        auto const elsewhere = QString(baseUrl).replace("127.0.0.1", "localhost");
                        auto const shut = [&] {
                            return tabMgr->tabById(tab)->automationUserOnly
                                && tabMgr->effectiveTabAutomationPolicy(tab, job.get()) == TabManager::AutomationAccess::Denied
                                && tabMgr->effectiveTabAutomationPolicy(tab) == TabManager::AutomationAccess::Denied;
                        };
                        int const hits = verifyPeekHttpServer.leavingHits.load();
                        view->loadUrlFromPerson(elsewhere + "/agent-split?left");
                        auto const early = askNetworkPolicy(view->pageViewPtr(), elsewhere + "/x.js", "script");
                        bool const held = tabMgr->tabById(tab)->agentOpened && shut() && early->answered(false, true);
                        bool const given = waitUntil([&] { return !tabMgr->tabById(tab)->agentOpened; }, 4000);
                        waitUntil([] { return false; }, 300);
                        bool const refused = !view->committedUrl().contains("?left") && verifyPeekHttpServer.leavingHits.load() == hits;
                        auto const visit = [&](QString const& url, QString const& end) {
                            view->loadUrlFromPerson(url + end);
                            return waitUntil([&] { return view->committedUrl() == url + end; }, 4000) && shut();
                        };
                        bool const again = visit(elsewhere, "/agent-split?left-again");
                        bool const home = visit(baseUrl, "/agent-split?home-again");
                        left = left && held && given && refused && again && home;
                        told += QStringLiteral("tab=%1 held=%2 given=%3 refused=%4 again=%5 home=%6 ").arg(tab).arg(held).arg(given)
                                    .arg(refused).arg(again).arg(home);
                    }
                    reportStep("36.leaving-the-shared-site", left, told);
                    tabMgr->closeTab(single);
                    tabMgr->closeGroup(group);
                    tabMgr->switchWorkspace(priorSpace);
                    tabMgr->activateTab(prior);
                };
                if (qEnvironmentVariableIsSet("RAVEL_TEST_RESEARCH_ONLY")) {
                    for (char const* ending : { "finished", "disconnected", "crashed" })
                        verifyLeftBehind(QString::fromLatin1(ending));
                    verifyFolderHonesty();
                    verifyLimitsAfterResume();
                    if (qgetenv("RAVEL_TEST_RESEARCH_ONLY") != "left-behind")
                        verifyResearch();
                    config->setAutomationEnabled(false);
                    QCoreApplication::exit(abFailures ? 1 : 0);
                    return;
                }
                {
                    QString const redirect = baseUrl + QStringLiteral("/prewire-redirect");
                    auto const result = sendAutomationJson(QJsonObject {
                        { "type", "open_tab" }, { "space", fullSpaceId }, { "url", baseUrl + QStringLiteral("/prewire-page") }
                    });
                    int const id = result.value("tab_id").toInt(-1);
                    bool const loaded = id >= 0 && waitTabReady(id, QStringLiteral("/prewire-page"));
                    auto const navigated = sendAutomationJson(QJsonObject {
                        { "type", "navigate" }, { "tab_id", id }, { "url", redirect }
                    });
                    bool const live = loaded && navigated.value("ok").toBool()
                        && waitUntil([&] { return verifyPeekHttpServer.redirectStarts.load() == 1; }, 8000);
                    auto const direct = sendAutomationJson(QJsonObject {
                        { "type", "open_tab" }, { "space", fullSpaceId }, { "url", redirect }
                    });
                    int const directId = direct.value("tab_id").toInt(-1);
                    bool const started = directId >= 0
                        && waitUntil([&] { return verifyPeekHttpServer.redirectStarts.load() == 2; }, 8000);
                    auto const read = sendAutomationJson(QJsonObject {
                        { "type", "read" }, { "space", fullSpaceId }, { "auth", true }, { "url", redirect }
                    });
                    waitUntil([] { return false; }, 350);
                    bool const blocked = live && started && !read.value("ok").toBool() && verifyPeekHttpServer.redirectStarts.load() == 3
                        && !verifyPeekHttpServer.forbiddenHits.load() && !verifyPeekHttpServer.forbiddenCookies.load();
                    reportStep(QStringLiteral("prewire.redirect"), blocked,
                        QStringLiteral("starts=%1 hits=%2 cookies=%3").arg(verifyPeekHttpServer.redirectStarts.load())
                            .arg(verifyPeekHttpServer.forbiddenHits.load()).arg(verifyPeekHttpServer.forbiddenCookies.load()));
                    if (blocked)
                        std::cout << "RAV-514-prewire-passed\n";
                    if (id >= 0)
                        tabMgr->closeTab(id);
                    if (directId >= 0)
                        tabMgr->closeTab(directId);
                    auto const download = baseUrl + QStringLiteral("/prewire-download");
                    auto const opened = sendAutomationJson(QJsonObject {
                        { "type", "open_tab" }, { "space", fullSpaceId }, { "url", download }
                    });
                    int const downloadId = opened.value("tab_id").toInt(-1);
                    auto* guard = Ravel::DownloadGuard::instance();
                    bool const firstDenied = downloadId > 0 && waitUntil([&] {
                        return guard->downloadsBlockedForTab(downloadId) == 1;
                    }, 4000);
                    // An attachment never commits a document. Navigate a separate, fully loaded page.
                    auto const source = sendAutomationJson(QJsonObject {
                        { "type", "open_tab" }, { "space", fullSpaceId }, { "url", splitUrl }
                    });
                    int const sourceId = source.value("tab_id").toInt(-1);
                    bool const ready = sourceId > 0 && waitTabReady(sourceId, QStringLiteral("/agent-split"));
                    auto const again = sendAutomationJson(QJsonObject {
                        { "type", "navigate" }, { "tab_id", sourceId }, { "url", download }
                    });
                    bool const bothDenied = firstDenied && ready && again.value("ok").toBool() && waitUntil([&] {
                        return guard->downloadsBlockedForTab(sourceId) == 1;
                    }, 4000);
                    QDir const folder(verifyConfigSandboxDir->filePath(QStringLiteral("home/Downloads")));
                    reportStep(QStringLiteral("prewire.agent-download"), bothDenied && folder.exists()
                        && folder.entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).isEmpty(),
                        QStringLiteral("open=%1 navigate=%2").arg(guard->downloadsBlockedForTab(downloadId)).arg(guard->downloadsBlockedForTab(sourceId)));
                    if (sourceId > 0)
                        tabMgr->closeTab(sourceId);
                    if (downloadId > 0)
                        tabMgr->closeTab(downloadId);
                    // A fresh tab, independent of the attachment and redirect probes.
                    auto const probe = sendAutomationJson(QJsonObject {
                        { "type", "open_tab" }, { "space", fullSpaceId }, { "url", splitUrl }
                    });
                    int const probeId = probe.value("tab_id").toInt(-1);
                    bool const probeReady = probeId >= 0 && waitTabReady(probeId, QStringLiteral("/agent-split"));
                    QPointer<RavelWebViewItem> probeView(tabMgr->webViewForTab(probeId));
                    auto const domains = config->spaceAutomationAllowedDomains(fullSpaceId);
                    config->addSpaceAutomationDomain(fullSpaceId, QStringLiteral("rav514.example"));
                    config->setSpaceSilentUpload(fullSpaceId, true);
                    AuthReadPolicy::setHostResolverForTesting([](QString const& host) {
                        AuthReadPolicy::ResolvedAddress addr;
                        addr.v4 = host == QStringLiteral("private.rav514.example") ? 0x7f000001u : 0x5db8d822u;
                        return std::vector<AuthReadPolicy::ResolvedAddress> { addr };
                    });
                    if (probeView)
                        probeView->setInteractiveAgentPage(false); // Smart opened it without pictures.
                    bool const liveDns = probeReady && probeView && verifyUncachedRequests(probeView->pageViewPtr());
                    auto cached = askNetworkPolicy(probeView ? probeView->pageViewPtr() : nullptr,
                        QStringLiteral("https://cdn.rav514.example/app.js"), "script");
                    AuthReadPolicy::clearHostCacheForTesting();
                    auto expired = askNetworkPolicy(probeView ? probeView->pageViewPtr() : nullptr,
                        QStringLiteral("https://cdn.rav514.example/app.js"), "script");
                    if (probeView) {
                        auto const* page = probeView->pageViewPtr();
                        QString const asset = "https://cdn.rav514.example/app.js";
                        probeView->setInteractiveAgentPage(true);
                        bool const light = askNetworkPolicy(page, asset, "image")->answered(false, true)
                            && askNetworkPolicy(page, asset, "font")->answered(false, true)
                            && askNetworkPolicy(page, asset, "media")->answered(false, true);
                        probeView->setInteractiveAgentPage(false);
                        reportStep("interactive-heavy-resources", light, "Same URL, three resource types");
                    }
                    bool const refreshed = cached->answered(true, true)
                        && waitUntil([&] { return expired->calls > 0; }, 3000) && expired->answered(true, false);

                    if (probeView) {
                        auto const* page = probeView->pageViewPtr();
                        QString const asset = "https://cdn.rav514.example/icon.png";
                        probeView->setInteractiveAgentPage(true);
                        bool const allowed = askNetworkPolicy(page, asset, "script")->answered(true, true)
                            && askNetworkPolicy(page, asset, "stylesheet")->answered(true, true)
                            && askNetworkPolicy(page, asset, "xmlhttprequest")->answered(true, true)
                            && askNetworkPolicy(page, asset, "sub_frame")->answered(true, true);
                        probeView->setInteractiveAgentPage(false);
                        reportStep("interactive-dependencies", allowed && askNetworkPolicy(page, asset, "image")->answered(true, true),
                            "Visual restores image loading on the same page");
                    }

                    // Find the offscreen read's new view before processing events.
                    QSet<quint64> existing;
                    WebView::ViewImplementation::for_each_view([&](auto& page) {
                        existing.insert(page.view_id());
                        return IterationDecision::Continue;
                    });
                    AuthReadRequestParams request;
                    request.space = fullSpaceId;
                    request.url = splitUrl;
                    ctx.authReadService->startAuthRead(request, [](auto const&) {});
                    WebView::ViewImplementation* readView = nullptr;
                    WebView::ViewImplementation::for_each_view([&](auto& page) {
                        if (!existing.contains(page.view_id()))
                            readView = &page;
                        return IterationDecision::Continue;
                    });
                    bool const readDns = readView && verifyUncachedRequests(readView);
                    ctx.authReadService->cancelAll();
                    auto revoked = askNetworkPolicy(probeView ? probeView->pageViewPtr() : nullptr,
                        QStringLiteral("https://removed.rav514.example/"), "image");
                    config->setSpaceAutomationAllowedDomains(fullSpaceId, domains);
                    bool const revokedOk = waitUntil([&] { return revoked->calls > 0; }, 3000) && revoked->answered(false, false);
                    reportStep(QStringLiteral("prewire.async-dns"), liveDns && refreshed && readDns && revokedOk,
                        QStringLiteral("live=%1 refresh=%2 signedIn=%3 revoked=%4").arg(liveDns).arg(refreshed).arg(readDns).arg(revokedOk));

                    bool const canArm = probeView && probeView->allowsAgentRequest(splitUrl, RavelWebViewItem::AgentRequest::Upload);
                    if (probeView)
                        probeView->armAgentFilePicker({}, probeView->navigationGeneration(), QStringLiteral("127.0.0.1"), 500, {}, {});
                    bool const armed = probeView && probeView->hasArmedAgentFilePicker();
                    tabMgr->pauseAgentOnTab(probeId);
                    bool const disarmed = probeView && !probeView->hasArmedAgentFilePicker()
                        && !probeView->allowsAgentRequest(splitUrl, RavelWebViewItem::AgentRequest::Upload);
                    auto const paused = sendAutomationJson(QJsonObject { { "type", "snapshot" }, { "tab_id", probeId } });
                    bool const commandsStopped = paused.value("reason").toString() == QStringLiteral("paused_by_user");
                    int const popup = tabMgr->openUrlFromSource(splitUrl + QStringLiteral("?oauth"), true, probeId, false, true);
                    bool const popupOk = popup > 0 && tabMgr->isTabAgentOpened(popup)
                        && tabMgr->openUrlFromSource(foreignUrl, true, probeId, false, true) < 0;
                    if (popup > 0)
                        tabMgr->closeTab(popup);
                    if (probeView)
                        probeView->loadUrlFromPerson(captchaUrl);
                    bool const navigatedPaused = waitTabReady(probeId, QStringLiteral("/auth-captcha"))
                        && tabMgr->isTabAgentPaused(probeId);
                    reportStep(QStringLiteral("prewire.paused-person"),
                        canArm && armed && disarmed && commandsStopped && popupOk && navigatedPaused,
                        QStringLiteral("canArm=%1 armed=%2 disarmed=%3 commandsStopped=%4 popup=%5 navigation=%6")
                            .arg(canArm).arg(armed).arg(disarmed).arg(commandsStopped).arg(popupOk).arg(navigatedPaused));
                    config->addSpaceAutomationDomain(fullSpaceId, QStringLiteral("rav514.example"));
                    auto closed = askNetworkPolicy(probeView ? probeView->pageViewPtr() : nullptr,
                        QStringLiteral("https://closing.rav514.example/"), "image");
                    if (probeId > 0)
                        tabMgr->closeTab(probeId);
                    bool const settled = waitUntil([&] {
                        return closed->calls && !AuthReadPolicy::isHostLookupInFlightForTesting(QStringLiteral("closing.rav514.example"));
                    }, 3000);
                    AuthReadPolicy::setHostResolverForTesting({});
                    config->setSpaceAutomationAllowedDomains(fullSpaceId, domains);
                    config->setSpaceSilentUpload(fullSpaceId, false);
                    reportStep(QStringLiteral("prewire.close"), settled && closed->answered(false, false),
                        QStringLiteral("replies=%1 allowed=%2").arg(closed->calls).arg(closed->allowed));
                    if (qEnvironmentVariableIsSet("RAVEL_TEST_PREWIRE_ONLY")) {
                        config->setAutomationEnabled(false);
                        QCoreApplication::exit(abFailures ? 1 : 0);
                        return;
                    }
                }
                bool const roLoaded = waitTabReady(roTabId, QStringLiteral("/agent-app"));
                waitUntil([]() { return false; }, 120);

                QJsonObject const roTabs = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("tabs") },
                    { QStringLiteral("space"), QStringLiteral("ReadOnlySpace") },
                });
                QJsonObject const roSnap = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), roTabId },
                });
                bool roMutationsBlocked = true;
                for (QJsonObject const& mutCmd : std::vector<QJsonObject> {
                         QJsonObject { { QStringLiteral("type"), QStringLiteral("click") }, { QStringLiteral("tab_id"), roTabId }, { QStringLiteral("selector"), QStringLiteral("#submit-btn") } },
                         QJsonObject { { QStringLiteral("type"), QStringLiteral("fill") }, { QStringLiteral("tab_id"), roTabId }, { QStringLiteral("selector"), QStringLiteral("#username") }, { QStringLiteral("value"), QStringLiteral("x") } },
                         QJsonObject { { QStringLiteral("type"), QStringLiteral("type") }, { QStringLiteral("tab_id"), roTabId }, { QStringLiteral("text"), QStringLiteral("x") } },
                         QJsonObject { { QStringLiteral("type"), QStringLiteral("key") }, { QStringLiteral("tab_id"), roTabId }, { QStringLiteral("key"), QStringLiteral("Enter") } },
                         QJsonObject { { QStringLiteral("type"), QStringLiteral("split") }, { QStringLiteral("space"), QStringLiteral("ReadOnlySpace") }, { QStringLiteral("url"), splitUrl } },
                         QJsonObject { { QStringLiteral("type"), QStringLiteral("switch_space") }, { QStringLiteral("space"), QStringLiteral("ReadOnlySpace") } },
                     }) {
                    QJsonObject const mr = sendAutomationJson(mutCmd);
                    if (mr.value(QStringLiteral("status")).toString() != QStringLiteral("denied")
                        || mr.value(QStringLiteral("reason")).toString() != QStringLiteral("read_only_violation")) {
                        roMutationsBlocked = false;
                    }
                }
                QJsonObject const evalDenied = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("eval") },
                    { QStringLiteral("space"), fullSpaceId },
                    { QStringLiteral("script"), QStringLiteral("1+1") },
                });
                bool const evalBlocked = evalDenied.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && evalDenied.value(QStringLiteral("reason")).toString() == QStringLiteral("eval_disabled");

                int const foreignTabId = tabMgr->createTabInWorkspace(roSpaceId, foreignUrl, true);
                waitTabReady(foreignTabId, QStringLiteral("/foreign-secret"));
                QJsonObject const foreignSnap = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), foreignTabId },
                });
                int const settingsTabId = tabMgr->openSettings(QStringLiteral("automation"), fullSpaceId);
                QJsonObject const settingsSnap = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), settingsTabId },
                });
                QJsonObject const settingsShot = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("screenshot") },
                    { QStringLiteral("tab_id"), settingsTabId },
                });
                bool const check2Ok = roLoaded
                    && roTabs.value(QStringLiteral("ok")).toBool(false)
                    && roSnap.value(QStringLiteral("ok")).toBool(false)
                    && !roSnap.value(QStringLiteral("elements")).toArray().isEmpty()
                    && roMutationsBlocked
                    && evalBlocked
                    && foreignSnap.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed")
                    && settingsSnap.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed")
                    && settingsShot.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed");
                reportStep(
                    QStringLiteral("2.read-only-and-domain-guards"),
                    check2Ok,
                    QStringLiteral("roLoaded=%1 roSnapOk=%2 roMutBlocked=%3 evalBlocked=%4 foreign=%5 settings=%6")
                        .arg(roLoaded ? "true" : "false")
                        .arg(roSnap.value(QStringLiteral("ok")).toBool(false) ? "true" : "false")
                        .arg(roMutationsBlocked ? "true" : "false")
                        .arg(evalBlocked ? "true" : "false")
                        .arg(foreignSnap.value(QStringLiteral("reason")).toString())
                        .arg(settingsSnap.value(QStringLiteral("reason")).toString()));

                // Check 3: Full interactive workflow on full-control Space + password redaction + PNG screenshot + Agent Rim/Pill + CAPTCHA
                tabMgr->switchWorkspace(fullSpaceId);
                int const fullTabId = tabMgr->createTabInWorkspace(fullSpaceId, agentAppUrl, true);
                bool const fullLoaded = waitTabReady(fullTabId, QStringLiteral("/agent-app"));
                waitUntil([&]() {
                    auto* v = tabMgr->webViewForTab(fullTabId);
                    return v && (!v->lastFrameImage().isNull() || v->hasFrame());
                }, 4000);

                QJsonObject const snap = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), fullTabId },
                });
                QByteArray const snapRaw = QJsonDocument(snap).toJson(QJsonDocument::Compact);
                bool const pwdNeverLeaked = !snapRaw.contains("TopSecretPass123!");
                QString usernameRef;
                QString submitRef;
                bool sawRedactedPwd = false;
                for (QJsonValue const& v : snap.value(QStringLiteral("elements")).toArray()) {
                    QJsonObject const el = v.toObject();
                    QString const tag = el.value(QStringLiteral("tag")).toString();
                    QString const inType = el.value(QStringLiteral("input_type")).toString();
                    if (tag == QStringLiteral("input") && inType == QStringLiteral("text") && usernameRef.isEmpty())
                        usernameRef = el.value(QStringLiteral("ref")).toString();
                    if (tag == QStringLiteral("input") && inType == QStringLiteral("password"))
                        sawRedactedPwd = el.value(QStringLiteral("redacted")).toBool(false)
                            && el.value(QStringLiteral("value")).toString() == QStringLiteral("[redacted]")
                            && !el.contains(QStringLiteral("value_length"));
                    if (tag == QStringLiteral("button") && submitRef.isEmpty())
                        submitRef = el.value(QStringLiteral("ref")).toString();
                }

                QJsonObject const fillRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("fill") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("ref"), usernameRef },
                    { QStringLiteral("value"), QStringLiteral("AdaLovelace") },
                });
                QJsonObject const typeRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("type") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("text"), QStringLiteral("!") },
                });
                QJsonObject const clickRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("click") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("ref"), submitRef },
                });
                QJsonObject const waitRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("wait") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("text"), QStringLiteral("saved:AdaLovelace!") },
                    { QStringLiteral("timeout_ms"), 3000 },
                });
                QJsonObject const keyOkRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("key") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("key"), QStringLiteral("Enter") },
                });
                QJsonObject const keyBadRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("key") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("key"), QStringLiteral("Alt+F4") },
                });
                QJsonObject const consoleRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("console") },
                    { QStringLiteral("tab_id"), fullTabId },
                });
                QJsonObject const shotRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("screenshot") },
                    { QStringLiteral("tab_id"), fullTabId },
                });
                QByteArray const pngBytes = QByteArray::fromBase64(shotRes.value(QStringLiteral("png_base64")).toString().toLatin1());
                bool const validPng = pngBytes.size() > 32 && pngBytes.startsWith(QByteArrayLiteral("\x89PNG\r\n\x1a\n"));

                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                auto* agentRim = findVisualItem(webCanvas, QStringLiteral("agentRim_%1").arg(fullTabId));
                auto* agentPill = findVisualItem(webCanvas, QStringLiteral("agentControlPill_%1").arg(fullTabId));
                auto* pauseBtn = findVisualItem(webCanvas, QStringLiteral("agentPauseButton_%1").arg(fullTabId));
                auto* takeOverBtn = findVisualItem(webCanvas, QStringLiteral("agentTakeOverButton_%1").arg(fullTabId));
                auto* status = findVisualItem(webCanvas, QStringLiteral("agentStatusLabel_%1").arg(fullTabId));
                bool const rimAndPillVisible = status && status->property("textFormat").toInt() == Qt::PlainText
                    && status->property("text").toString().contains(tabMgr->workspaceNameForId(fullSpaceId) + QStringLiteral(" · Full/"))
                    && agentRim && agentRim->isVisible()
                    && agentPill && agentPill->isVisible()
                    && pauseBtn && pauseBtn->isVisible()
                    && takeOverBtn && takeOverBtn->isVisible();

                // CAPTCHA guard check
                int const captchaTabId = tabMgr->createTabInWorkspace(fullSpaceId, captchaUrl, true);
                waitTabReady(captchaTabId, QStringLiteral("/auth-captcha"));
                waitUntil([]() { return false; }, 100);
                QJsonObject const capSnap = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), captchaTabId },
                });
                QJsonObject const capClick = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("click") },
                    { QStringLiteral("tab_id"), captchaTabId },
                    { QStringLiteral("selector"), QStringLiteral("main") },
                });
                bool const captchaBlocked = capSnap.value(QStringLiteral("status")).toString() == QStringLiteral("needs_attention")
                    && capSnap.value(QStringLiteral("reason")).toString() == QStringLiteral("captcha")
                    && capClick.value(QStringLiteral("status")).toString() == QStringLiteral("needs_attention")
                    && capClick.value(QStringLiteral("reason")).toString() == QStringLiteral("captcha");

                tabMgr->activateTab(fullTabId);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                bool const check3Ok = fullLoaded
                    && snap.value(QStringLiteral("ok")).toBool(false)
                    && pwdNeverLeaked && sawRedactedPwd
                    && !usernameRef.isEmpty() && !submitRef.isEmpty()
                    && fillRes.value(QStringLiteral("ok")).toBool(false)
                    && typeRes.value(QStringLiteral("ok")).toBool(false)
                    && clickRes.value(QStringLiteral("ok")).toBool(false)
                    && waitRes.value(QStringLiteral("ok")).toBool(false)
                    && keyOkRes.value(QStringLiteral("ok")).toBool(false)
                    && keyBadRes.value(QStringLiteral("reason")).toString() == QStringLiteral("invalid_key")
                    && consoleRes.value(QStringLiteral("ok")).toBool(false)
                    && validPng
                    && rimAndPillVisible
                    && captchaBlocked;
                reportStep(
                    QStringLiteral("3.full-control-interactive-and-rim"),
                    check3Ok,
                    QStringLiteral("pwdRedacted=%1 fill=%2 click=%3 wait=%4 pngBytes=%5 rimVisible=%6 captcha=%7")
                        .arg((pwdNeverLeaked && sawRedactedPwd) ? "true" : "false")
                        .arg(fillRes.value(QStringLiteral("ok")).toBool(false) ? "true" : "false")
                        .arg(clickRes.value(QStringLiteral("ok")).toBool(false) ? "true" : "false")
                        .arg(waitRes.value(QStringLiteral("ok")).toBool(false) ? "true" : "false")
                        .arg(pngBytes.size())
                        .arg(rimAndPillVisible ? "true" : "false")
                        .arg(captchaBlocked ? "true" : "false"));

                // Check 3b (RAV-57 M6): downloads the agent's page tried after its first one are
                // reported in the agent's command results (downloads_blocked), for that tab only.
                {
                    auto* guard = Ravel::DownloadGuard::instance();
                    int const viewKey = guard->viewKeyFor(tabMgr->webViewForTab(fullTabId));
                    guard->gateForTesting().addAgentBlockedForTesting(viewKey, 3);
                    QJsonObject const waitBlocked = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("wait") },
                        { QStringLiteral("tab_id"), fullTabId },
                        { QStringLiteral("text"), QStringLiteral("saved:AdaLovelace!") },
                        { QStringLiteral("timeout_ms"), 2000 },
                    });
                    QJsonObject const tabsBlocked = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("tabs") } });
                    int listedForAgent = -1;
                    int listedElsewhere = 0;
                    for (QJsonValue const& v : tabsBlocked.value(QStringLiteral("tabs")).toArray()) {
                        QJsonObject const item = v.toObject();
                        if (item.value(QStringLiteral("tab_id")).toInt(-1) == fullTabId)
                            listedForAgent = item.value(QStringLiteral("downloads_blocked")).toInt(0);
                        else if (item.contains(QStringLiteral("downloads_blocked")))
                            ++listedElsewhere;
                    }
                    guard->gateForTesting().noteUserNavigation(viewKey, 0);
                    QJsonObject const waitClean = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("wait") },
                        { QStringLiteral("tab_id"), fullTabId },
                        { QStringLiteral("text"), QStringLiteral("saved:AdaLovelace!") },
                        { QStringLiteral("timeout_ms"), 2000 },
                    });
                    bool const check3bOk = viewKey > 0
                        && waitBlocked.value(QStringLiteral("ok")).toBool(false)
                        && waitBlocked.value(QStringLiteral("downloads_blocked")).toInt(0) == 3
                        && listedForAgent == 3 && listedElsewhere == 0
                        && waitClean.value(QStringLiteral("ok")).toBool(false)
                        && !waitClean.contains(QStringLiteral("downloads_blocked"));
                    reportStep(QStringLiteral("3b.downloads-blocked-in-agent-results"), check3bOk,
                        QStringLiteral("view=%1 wait=%2 tabs=%3 elsewhere=%4 afterNewPage=%5")
                            .arg(viewKey)
                            .arg(waitBlocked.value(QStringLiteral("downloads_blocked")).toInt(0))
                            .arg(listedForAgent)
                            .arg(listedElsewhere)
                            .arg(waitClean.contains(QStringLiteral("downloads_blocked")) ? "present" : "absent"));
                }

                // Check 4: 1-click Pause and Take Over
                tabMgr->pauseAgentOnTab(fullTabId);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                QJsonObject const pausedClick = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("click") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("ref"), submitRef },
                });
                QJsonObject const pausedFill = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("fill") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("ref"), usernameRef },
                    { QStringLiteral("value"), QStringLiteral("Blocked") },
                });
                tabMgr->resumeAgentOnTab(fullTabId);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
                QJsonObject const resumedFill = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("fill") },
                    { QStringLiteral("tab_id"), fullTabId },
                    // The filled field no longer shows its original placeholder.
                    { QStringLiteral("selector"), QStringLiteral("#username") },
                    { QStringLiteral("value"), QStringLiteral("Resumed") },
                });

                tabMgr->takeOverAgentTab(fullTabId);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                bool const rimClearedAfterTakeOver = !tabMgr->isTabAgentActive(fullTabId)
                    && (!agentRim || !agentRim->isVisible())
                    && (!agentPill || !agentPill->isVisible());
                QJsonObject const takenOverClick = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("click") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("ref"), submitRef },
                });
                bool const check4Ok = pausedClick.value(QStringLiteral("reason")).toString() == QStringLiteral("paused_by_user")
                    && pausedFill.value(QStringLiteral("reason")).toString() == QStringLiteral("paused_by_user")
                    && resumedFill.value(QStringLiteral("ok")).toBool(false)
                    && rimClearedAfterTakeOver
                    && takenOverClick.value(QStringLiteral("reason")).toString() == QStringLiteral("paused_by_user")
                    && takenOverClick.value(QStringLiteral("taken_over")).toBool(false);
                reportStep(
                    QStringLiteral("4.pause-and-take-over"),
                    check4Ok,
                    QStringLiteral("pausedClick=%1 pausedFill=%2 resumedOk=%3 rimCleared=%4 takenOver=%5")
                        .arg(pausedClick.value(QStringLiteral("reason")).toString())
                        .arg(pausedFill.value(QStringLiteral("reason")).toString())
                        .arg(resumedFill.value(QStringLiteral("ok")).toBool(false) ? "true" : "false")
                        .arg(rimClearedAfterTakeOver ? "true" : "false")
                        .arg(takenOverClick.value(QStringLiteral("reason")).toString()));

                // Check 5: split, switch_space, and sleep_tab (RAV-42 G1/G2: never switch user's active Space)
                tabMgr->switchWorkspace(roSpaceId);
                QJsonObject const swRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("switch_space") },
                    { QStringLiteral("space"), QStringLiteral("FullControlSpace") },
                });
                bool const switchedOk = !swRes.value(QStringLiteral("ok")).toBool(true)
                    && swRes.value(QStringLiteral("status")).toString() == QStringLiteral("needs_attention")
                    && swRes.value(QStringLiteral("reason")).toString() == QStringLiteral("user_switch_required")
                    && swRes.value(QStringLiteral("attention_requested")).toBool(false)
                    && tabMgr->spaceNeedsAttention(fullSpaceId)
                    && tabMgr->activeWorkspaceId() == roSpaceId;

                int const baseSplitTab = tabMgr->createTabInWorkspace(fullSpaceId, agentAppUrl, false);
                waitTabReady(baseSplitTab, QStringLiteral("/agent-app"));
                QJsonObject const splitRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("split") },
                    { QStringLiteral("space"), QStringLiteral("FullControlSpace") },
                    { QStringLiteral("tab_id"), baseSplitTab },
                    { QStringLiteral("url"), splitUrl },
                });
                int const splitNewTabId = splitRes.value(QStringLiteral("tab_id")).toInt(-1);
                auto const* splitNewTab = tabMgr->tabById(splitNewTabId);
                bool const splitOk = splitRes.value(QStringLiteral("ok")).toBool(false)
                    && splitNewTabId >= 0
                    && !splitRes.value(QStringLiteral("split_group_id")).toString().isEmpty()
                    && splitNewTab && splitNewTab->splitGroupId == splitRes.value(QStringLiteral("split_group_id")).toString()
                    && tabMgr->activeWorkspaceId() == roSpaceId;

                QJsonObject const sleepRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("sleep_tab") },
                    { QStringLiteral("tab_id"), splitNewTabId },
                });
                QString const sleptState = sleepRes.value(QStringLiteral("lifecycle_state")).toString();
                bool const sleepOk = sleepRes.value(QStringLiteral("ok")).toBool(false)
                    && !tabMgr->isTabAgentActive(splitNewTabId)
                    && (sleptState == QStringLiteral("frozen") || sleptState == QStringLiteral("discarded")
                        || !sleepRes.value(QStringLiteral("is_loaded")).toBool(true));

                // RAV-48 soak bug 8: an Always-awake tab is refused (denied: always_awake) and
                // stays awake, instead of a "frozen" answer for a tab that never sleeps.
                int const awakeTab = tabMgr->createTabInWorkspace(fullSpaceId, agentAppUrl + QStringLiteral("?always-awake"), false);
                waitTabReady(awakeTab, QStringLiteral("/agent-app"));
                tabMgr->setTabSleepLevel(awakeTab, QStringLiteral("always-awake"));
                QJsonObject const awakeRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("sleep_tab") },
                    { QStringLiteral("tab_id"), awakeTab },
                });
                auto const* awakeAfter = tabMgr->tabById(awakeTab);
                bool const awakeOk = awakeRes.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && awakeRes.value(QStringLiteral("reason")).toString() == QStringLiteral("always_awake")
                    && awakeAfter && awakeAfter->isLoaded && tabMgr->tabLifecycleState(awakeTab) != QStringLiteral("frozen");

                bool const check5Ok = switchedOk && splitOk && sleepOk && awakeOk;
                reportStep(
                    QStringLiteral("5.split-switch-space-and-sleep-tab"),
                    check5Ok,
                    QStringLiteral("attentionNotSwitched=%1 splitTab=%2 stayedInSpace=%3 sleepState=%4 alwaysAwake=%5/%6 state=%7")
                        .arg(switchedOk ? "true" : "false")
                        .arg(splitNewTabId)
                        .arg(tabMgr->activeWorkspaceId() == roSpaceId ? "true" : "false")
                        .arg(sleptState)
                        .arg(awakeRes.value(QStringLiteral("status")).toString(), awakeRes.value(QStringLiteral("reason")).toString(),
                            tabMgr->tabLifecycleState(awakeTab)));

                // Check 5b (RAV-309): a split of four in front of the person. An assistant can't add a fifth, and
                // can't close or leave any of the four.
                {
                    QVariantList four;
                    for (int i = 0; i < 4; ++i)
                        four << tabMgr->createTabInWorkspace(fullSpaceId, agentAppUrl + QStringLiteral("?four=%1").arg(i), false);
                    tabMgr->switchWorkspace(fullSpaceId);
                    bool const laidOut = !tabMgr->layOutTabs(four).isEmpty();
                    for (QVariant const& id : four)
                        waitTabReady(id.toInt(), QStringLiteral("/agent-app"));
                    QJsonObject const fifth = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("split") },
                        { QStringLiteral("space"), QStringLiteral("FullControlSpace") },
                        { QStringLiteral("tab_id"), four.first().toInt() },
                        { QStringLiteral("url"), splitUrl },
                    });
                    QStringList refused;
                    for (QVariant const& id : four) {
                        QJsonObject const closed = sendAutomationJson(QJsonObject {
                            { QStringLiteral("type"), QStringLiteral("close_tab") },
                            { QStringLiteral("tab_id"), id.toInt() },
                        });
                        if (tabMgr->tabById(id.toInt()))
                            refused << closed.value(QStringLiteral("reason")).toString();
                    }
                    bool const noFifth = fifth.value(QStringLiteral("reason")).toString() == QStringLiteral("user_active_tab");
                    reportStep(QStringLiteral("5b.split-of-four"),
                        laidOut && noFifth && refused.count(QStringLiteral("user_active_tab")) == 4
                            && tabMgr->splitInfo(four.first().toInt()).value(QStringLiteral("count")).toInt() == 4,
                        QStringLiteral("laidOut=%1 fifth=%2 close=%3").arg(laidOut).arg(fifth.value(QStringLiteral("reason")).toString(), refused.join(QLatin1Char(','))));
                    tabMgr->switchWorkspace(roSpaceId);
                    for (QVariant const& id : four)
                        tabMgr->closeTab(id.toInt());
                }

                // Check 6 (Opus 5.5 security hardening regressions: M1-M4, S1-S3, Quick Nits)
                QString const sensitiveUrl = baseUrl + QStringLiteral("/agent-sensitive");
                QString const hostileUrl = baseUrl + QStringLiteral("/agent-hostile");
                QString const foreignConsoleUrl = QStringLiteral("http://localhost:%1/foreign-console?session_token=SUPERSECRET").arg(verifyPeekHttpServer.port());

                // M2 + M4 + S1: foreign-origin tab with secret query & console log
                int const foreignBankTabId = tabMgr->createTabInWorkspace(fullSpaceId, foreignConsoleUrl, true);
                waitTabReady(foreignBankTabId, QStringLiteral("/foreign-console"));
                waitUntil([]() { return false; }, 120);

                // S1: tabs must omit non-allowlisted tab & never leak SUPERSECRET or Bank statement; denial must not leak URL
                QJsonObject const s1Tabs = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("tabs") },
                    { QStringLiteral("space"), QStringLiteral("FullControlSpace") },
                });
                QByteArray const s1TabsRaw = QJsonDocument(s1Tabs).toJson(QJsonDocument::Compact);
                QJsonObject const s1DeniedSnap = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), foreignBankTabId },
                });
                QByteArray const s1DeniedRaw = QJsonDocument(s1DeniedSnap).toJson(QJsonDocument::Compact);
                bool const s1Ok = !s1TabsRaw.contains("SUPERSECRET")
                    && !s1TabsRaw.contains("Bank statement")
                    && s1DeniedSnap.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed")
                    && !s1DeniedRaw.contains("SUPERSECRET")
                    && !s1DeniedRaw.contains("localhost");

                // M4: sleep_tab must reject non-allowlisted tab and leave it loaded/awake
                QJsonObject const m4SleepDenied = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("sleep_tab") },
                    { QStringLiteral("tab_id"), foreignBankTabId },
                });
                auto const* foreignTabAfterSleep = tabMgr->tabById(foreignBankTabId);
                bool const m4Ok = m4SleepDenied.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed")
                    && foreignTabAfterSleep && foreignTabAfterSleep->isLoaded;

                // M2: navigate same tab from foreign origin to allowlisted origin -> console MUST NOT leak foreign log;
                // also verify off Space retains 0 console entries.
                tabMgr->activateTab(foreignBankTabId);
                tabMgr->navigateActive(agentAppUrl);
                waitTabReady(foreignBankTabId, QStringLiteral("/agent-app"));
                waitUntil([]() { return false; }, 120);
                QJsonObject const m2Console = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("console") },
                    { QStringLiteral("tab_id"), foreignBankTabId },
                });
                QByteArray const m2ConsoleRaw = QJsonDocument(m2Console).toJson(QJsonDocument::Compact);
                QString const offSpaceId = tabMgr->createWorkspace(QStringLiteral("OffSpace"));
                int const offTabId = tabMgr->createTabInWorkspace(offSpaceId, agentAppUrl, true);
                waitTabReady(offTabId, QStringLiteral("/agent-app"));
                waitUntil([]() { return false; }, 120);
                auto* offView = tabMgr->webViewForTab(offTabId);
                bool const m2Ok = m2Console.value(QStringLiteral("ok")).toBool(false)
                    && !m2ConsoleRaw.contains("FOREIGN_ORIGIN_CONSOLE_SECRET")
                    && (!offView || offView->consoleMessages().isEmpty());

                // M3: all sensitive input types (current-password, one-time-code, cc-number, cc-csc, toggled password->text, passcode)
                tabMgr->switchWorkspace(fullSpaceId);
                int const sensTabId = tabMgr->createTabInWorkspace(fullSpaceId, sensitiveUrl, true);
                waitTabReady(sensTabId, QStringLiteral("/agent-sensitive"));
                waitUntil([]() { return false; }, 100);
                QJsonObject const toggleClick = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("click") },
                    { QStringLiteral("tab_id"), sensTabId },
                    { QStringLiteral("selector"), QStringLiteral("#toggle-show-pw") },
                });
                QJsonObject const sensSnap1 = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), sensTabId },
                });
                QJsonObject const sensSnap2 = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), sensTabId },
                });
                QByteArray const sensRaw = QJsonDocument(sensSnap2).toJson(QJsonDocument::Compact);
                bool const m3NoSecretLeak = !sensRaw.contains("CurPassSecret99!")
                    && !sensRaw.contains("847291")
                    && !sensRaw.contains("4111222233334444")
                    && !sensRaw.contains("739")
                    && !sensRaw.contains("ToggledPwSecret77")
                    && !sensRaw.contains("ShownPasscode88")
                    && !sensRaw.contains("EXP-SECRET-11")
                    && !sensRaw.contains("LabelOnlySecret55");
                int redactedInputCount = 0;
                bool anySensitiveHasLength = false;
                for (QJsonValue const& v : sensSnap2.value(QStringLiteral("elements")).toArray()) {
                    QJsonObject const el = v.toObject();
                    QString const tag = el.value(QStringLiteral("tag")).toString();
                    if (tag == QStringLiteral("input") || tag == QStringLiteral("select")) {
                        if (el.value(QStringLiteral("redacted")).toBool(false)
                            && el.value(QStringLiteral("value")).toString() == QStringLiteral("[redacted]")) {
                            ++redactedInputCount;
                        }
                        if (el.contains(QStringLiteral("value_length")))
                            anySensitiveHasLength = true;
                    }
                }
                QJsonObject const sensFillDenied = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("fill") },
                    { QStringLiteral("tab_id"), sensTabId },
                    { QStringLiteral("selector"), QStringLiteral("#otp-code") },
                    { QStringLiteral("value"), QStringLiteral("999999") },
                });
                bool const m3Ok = !QJsonDocument(sensSnap1).toJson().contains("ToggledPwSecret77")
                    && sensSnap1.value(QStringLiteral("ok")).toBool(false)
                    && toggleClick.value(QStringLiteral("ok")).toBool(false)
                    && sensSnap2.value(QStringLiteral("ok")).toBool(false)
                    && m3NoSecretLeak
                    && redactedInputCount == 8
                    && !anySensitiveHasLength
                    && sensFillDenied.value(QStringLiteral("reason")).toString() == QStringLiteral("element_not_found");

                // S2: hostile JS overriding String / String.prototype.toLowerCase still works via strict location.hostname check
                int const hostileTabId = tabMgr->createTabInWorkspace(fullSpaceId, hostileUrl, true);
                waitTabReady(hostileTabId, QStringLiteral("/agent-hostile"));
                waitUntil([]() { return false; }, 100);
                QJsonObject const hostileSnap = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), hostileTabId },
                });
                bool const s2Ok = hostileSnap.value(QStringLiteral("ok")).toBool(false)
                    && !hostileSnap.value(QStringLiteral("elements")).toArray().isEmpty();

                // Isolated-world regression checks. Only the fixture setup runs in the page.
                auto fixture = [&](QString const& code) {
                    auto* view = tabMgr->webViewForTab(hostileTabId);
                    if (!view)
                        return false;
                    auto done = std::make_shared<QString>();
                    view->evaluateJavaScript(QStringLiteral("(() => {") + code + QStringLiteral(";return 'ok';})()"),
                        [done](QString const& result) { *done = result; }, 2000);
                    return waitUntil([done] { return !done->isEmpty(); }, 2500) && *done == QStringLiteral("ok");
                };
                auto probe = [&](QString const& action, QJsonObject args = {}) {
                    args.insert(QStringLiteral("type"), action);
                    args.insert(QStringLiteral("tab_id"), hostileTabId);
                    return sendAutomationJson(args);
                };
                auto reasonIs = [](QJsonObject const& reply, char const* reason) {
                    return !reply.value(QStringLiteral("ok")).toBool()
                        && reply.value(QStringLiteral("reason")).toString() == QString::fromLatin1(reason);
                };
                bool const prepared = fixture(QStringLiteral(R"JS(
                    document.body.innerHTML = '<main><button id="safe">Visible button</button>'
                        + '<form name="body"><input name="nodeType"><input name="tagName"></form>'
                        + '<img name="createTreeWalker"><img name="getElementById"><form name="createElement"></form>'
                        + '<label for="n">Password</label><input id="n" value="private-label">'
                        + '<textarea autocomplete="one-time-code">private-area</textarea>'
                        + '<div id="edit" contenteditable="true" aria-label="Password">private-edit<h2 id="child">private-child</h2></div>'
                        + '<input style="-webkit-text-security:disc" value="private-mask">'
                        + '<div id="host"></div><input id="normal">'
                        + '<a href="mailto:example@example.org" id="mail">Mail</a>'
                        + '<a href="mailto:example@example.org"><button id="nested">Send</button></a>'
                        + '<a href="mailto:example@example.org"><label id="wrapped" for="normal">Address</label></a>'
                        + '<label id="outside" for="nested">Send mail</label>'
                        + '<details><summary>Open</summary><button>private-details</button></details>'
                        + '<input value="shown" placeholder="private-placeholder">'
                        + '<img width="1" height="1" alt="private-pixel">'
                        + '<select><option>Visible</option><option>private-option</option></select>'
                        + '<span style="background:white;color:white">private-white</span>'
                        + '<span hidden id="decoy">private-hidden</span><button aria-labelledby="decoy">Visible choice</button>'
                        + '<a href="/path?q=private-query">Visible link</a></main>';
                    if (Object.getOwnPropertyNames(window).some(k => /^__ravel(?:Agent|Vim)/.test(k))) throw Error();
                    const root = document.querySelector('#host').attachShadow({mode:'open'});
                    root.innerHTML = '<input type="password" value="private-shadow">';
                    root.querySelector('input').focus();
                    Node.prototype.appendChild = () => { throw Error(); };
                    Element.prototype.getBoundingClientRect = () => ({width:0,height:0});
                    window.getComputedStyle = () => ({display:'none'});
                )JS"));
                auto const secureSnap = probe(QStringLiteral("snapshot"));
                auto const secureRead = probe(QStringLiteral("read"));
                auto const bytes = QJsonDocument(secureSnap).toJson() + QJsonDocument(secureRead).toJson();
                QString safeRef;
                QString editRef;
                QString childRef;
                for (auto const& value : secureSnap.value(QStringLiteral("elements")).toArray()) {
                    auto const item = value.toObject();
                    if (item.value(QStringLiteral("name")) == QStringLiteral("Visible button"))
                        safeRef = item.value(QStringLiteral("ref")).toString();
                    if (item.value(QStringLiteral("tag")) == QStringLiteral("div") && item.value(QStringLiteral("redacted")).toBool())
                        editRef = item.value(QStringLiteral("ref")).toString();
                    if (item.value(QStringLiteral("tag")) == QStringLiteral("h2") && item.value(QStringLiteral("redacted")).toBool())
                        childRef = item.value(QStringLiteral("ref")).toString();
                }
                bool const clean = prepared && !safeRef.isEmpty() && !bytes.contains("private-")
                    && secureRead.value(QStringLiteral("markdown")).toString().contains(QStringLiteral("Visible button"));
                bool const sensitiveKey = reasonIs(probe(QStringLiteral("key"), { { "key", "Enter" } }), "sensitive_field_blocked");
                bool const blockedEdit = !editRef.isEmpty()
                    && !childRef.isEmpty()
                    && reasonIs(probe(QStringLiteral("fill"), { { "ref", childRef }, { "value", "x" } }), "sensitive_field_blocked")
                    && reasonIs(probe(QStringLiteral("fill"), { { "selector", "#child" }, { "value", "x" } }), "element_not_found")
                    && reasonIs(probe(QStringLiteral("fill"), { { "ref", editRef }, { "value", "x" } }), "sensitive_field_blocked")
                    && reasonIs(probe(QStringLiteral("fill"), { { "selector", "#edit" }, { "value", "x" } }), "element_not_found")
                    && fixture(QStringLiteral("document.querySelector('#edit').focus()"))
                    && reasonIs(probe(QStringLiteral("type"), { { "text", "x" } }), "sensitive_field_blocked");
                bool const synthetic = fixture(QStringLiteral("const n=document.querySelector('#normal'); n.focus(); n.onkeydown=e=>document.title=(e.isTrusted || navigator.userActivation?.isActive)?'trusted':'synthetic'"))
                    && probe(QStringLiteral("key"), { { "key", "ArrowDown" } }).value(QStringLiteral("ok")).toBool()
                    && fixture(QStringLiteral("if(document.title!=='synthetic') throw Error()"));
                bool external = true;
                for (auto const* selector : { "#mail", "#nested", "#wrapped", "#outside" })
                    external &= reasonIs(probe(QStringLiteral("click"), { { "selector", selector } }), "external_protocol");
                bool selectors = true;
                for (auto const* action : { "click", "fill", "wait", "upload" }) {
                    for (auto const* pattern : { "input[value^=p]", "input[value^=z]", "form:has(input[value])",
                             "input[type=password] + button", "[data-pin]", "input:valid", "div >>> input" }) {
                        auto const result = probe(QString::fromLatin1(action), { { "selector", pattern }, { "value", "x" } });
                        selectors &= reasonIs(result, "invalid_selector");
                    }
                }
                bool const obscured = fixture(QStringLiteral("const o=Document.prototype.createElement.call(document,'div');o.id='cover';o.style='position:fixed;inset:0;z-index:100;opacity:0';document.querySelector('main').prepend(o)"))
                    && reasonIs(probe(QStringLiteral("click"), { { "ref", safeRef } }), "element_obscured");
                bool const changed = fixture(QStringLiteral("document.querySelector('#cover').remove();document.querySelector('#safe').textContent='Changed'"))
                    && reasonIs(probe(QStringLiteral("click"), { { "ref", safeRef } }), "element_changed");
                bool const pathChanged = fixture(QStringLiteral("document.querySelector('#safe').textContent='Visible button'; history.pushState({},'', '/changed')"))
                    && reasonIs(probe(QStringLiteral("click"), { { "ref", safeRef } }), "element_changed");
                reportStep(QStringLiteral("6.isolated-actions"), clean && sensitiveKey && synthetic && external && selectors && obscured && changed && pathChanged && blockedEdit,
                    QStringLiteral("clean=%1 sensitive=%2 synthetic=%3 external=%4 selectors=%5 overlay=%6 changed=%7 path=%8 edit=%9")
                        .arg(clean).arg(sensitiveKey).arg(synthetic).arg(external).arg(selectors).arg(obscured).arg(changed).arg(pathChanged).arg(blockedEdit));

                // Quick Nit: split must validate allowlist BEFORE switching workspace
                tabMgr->switchWorkspace(roSpaceId);
                QJsonObject const badSplitRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("split") },
                    { QStringLiteral("space"), QStringLiteral("FullControlSpace") },
                    { QStringLiteral("url"), foreignUrl },
                });
                bool const splitNitOk = badSplitRes.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed")
                    && tabMgr->activeWorkspaceId() == roSpaceId;

                // M1 + S3: rapid concurrent waits cancelled immediately on Pause and cancelAll with 0 UAF + user clearAgentTakeOver
                tabMgr->switchWorkspace(fullSpaceId);
                tabMgr->clearAgentTakeOver(fullTabId);
                QJsonObject waitCancelled1, waitCancelled2, waitCancelled3;
                bool doneW1 = false, doneW2 = false, doneW3 = false;
                QJsonObject const neverWaitCmd {
                    { QStringLiteral("type"), QStringLiteral("wait") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("selector"), QStringLiteral("#never-appears-m1") },
                    { QStringLiteral("timeout_ms"), 5000 },
                };
                agentBridgeService.handleCommand(QStringLiteral("wait"), neverWaitCmd, [&](QJsonObject const& r) {
                    waitCancelled1 = r;
                    doneW1 = true;
                });
                agentBridgeService.handleCommand(QStringLiteral("wait"), neverWaitCmd, [&](QJsonObject const& r) {
                    waitCancelled2 = r;
                    doneW2 = true;
                });
                waitUntil([]() { return false; }, 80);
                tabMgr->pauseAgentOnTab(fullTabId);
                waitUntil([&]() { return doneW1 && doneW2; }, 1500);
                bool const s3ImmediateCancel = doneW1 && doneW2
                    && waitCancelled1.value(QStringLiteral("reason")).toString() == QStringLiteral("paused_by_user")
                    && waitCancelled2.value(QStringLiteral("reason")).toString() == QStringLiteral("tab_busy")
                    && agentBridgeService.pendingOpCount() == 0;

                tabMgr->resumeAgentOnTab(fullTabId);
                agentBridgeService.handleCommand(QStringLiteral("wait"), neverWaitCmd, [&](QJsonObject const& r) {
                    waitCancelled3 = r;
                    doneW3 = true;
                });
                waitUntil([]() { return false; }, 60);
                agentBridgeService.cancelAll();
                waitUntil([&]() { return doneW3; }, 1000);
                // Process events so any late JS eval / timer callbacks fire and are cleanly dropped (0 UAF).
                waitUntil([]() { return false; }, 220);
                QJsonObject const afterClearFill = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("fill") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("selector"), QStringLiteral("#username") },
                    { QStringLiteral("value"), QStringLiteral("a%2Fb") },
                });
                QJsonObject const pctClick1 = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("click") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("selector"), QStringLiteral("#submit-btn") },
                });
                QJsonObject const pctWait1 = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("wait") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("text"), QStringLiteral("saved:a%2Fb") },
                    { QStringLiteral("timeout_ms"), 2000 },
                });
                QJsonObject const pctFill2 = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("fill") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("selector"), QStringLiteral("#username") },
                    { QStringLiteral("value"), QStringLiteral("x%1y") },
                });
                QJsonObject const pctClick2 = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("click") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("selector"), QStringLiteral("#submit-btn") },
                });
                QJsonObject const pctWait2 = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("wait") },
                    { QStringLiteral("tab_id"), fullTabId },
                    { QStringLiteral("text"), QStringLiteral("saved:x%1y") },
                    { QStringLiteral("timeout_ms"), 2000 },
                });
                QJsonObject const pctSnap = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), fullTabId },
                });
                bool pctVerbatimSnap = false;
                for (QJsonValue const& v : pctSnap.value(QStringLiteral("elements")).toArray()) {
                    QJsonObject const el = v.toObject();
                    if (el.value(QStringLiteral("tag")).toString() == QStringLiteral("input")
                        && el.value(QStringLiteral("input_type")).toString() == QStringLiteral("text")
                        && el.value(QStringLiteral("value")).toString() == QStringLiteral("x%1y")) {
                        pctVerbatimSnap = true;
                    }
                }
                bool const pctRoundTripOk = afterClearFill.value(QStringLiteral("ok")).toBool(false)
                    && pctClick1.value(QStringLiteral("ok")).toBool(false)
                    && pctWait1.value(QStringLiteral("ok")).toBool(false)
                    && pctFill2.value(QStringLiteral("ok")).toBool(false)
                    && pctClick2.value(QStringLiteral("ok")).toBool(false)
                    && pctWait2.value(QStringLiteral("ok")).toBool(false)
                    && pctVerbatimSnap;
                bool const m1S3Ok = s3ImmediateCancel
                    && doneW3
                    && waitCancelled3.value(QStringLiteral("reason")).toString() == QStringLiteral("shell_not_running")
                    && agentBridgeService.pendingOpCount() == 0
                    && pctRoundTripOk;

                bool const check6RegOk = s1Ok && m4Ok && m2Ok && m3Ok && s2Ok && splitNitOk && m1S3Ok;
                reportStep(
                    QStringLiteral("6.security-hardening-regressions"),
                    check6RegOk,
                    QStringLiteral("M1_S3=%1(s3=%2,w1=%3,w2=%4,w3=%5,p=%6) pctVerbatim=%7 M2=%8 M3=%9(redacted=%10) M4=%11 S1=%12 S2=%13 splitNit=%14")
                        .arg(m1S3Ok ? "true" : "false")
                        .arg(s3ImmediateCancel ? "true" : "false")
                        .arg(waitCancelled1.value(QStringLiteral("reason")).toString())
                        .arg(waitCancelled2.value(QStringLiteral("reason")).toString())
                        .arg(waitCancelled3.value(QStringLiteral("reason")).toString())
                        .arg(agentBridgeService.pendingOpCount())
                        .arg(pctRoundTripOk ? "true" : "false")
                        .arg(m2Ok ? "true" : "false")
                        .arg(m3Ok ? "true" : "false")
                        .arg(redactedInputCount)
                        .arg(m4Ok ? "true" : "false")
                        .arg(s1Ok ? "true" : "false")
                        .arg(s2Ok ? "true" : "false")
                        .arg(splitNitOk ? "true" : "false"));

                // Check 8 (RAV-42 §6.2): Simultaneous background Agent Space — zero Space/tab/focus theft,
                // hidden offscreen screenshot distinct from user's Personal frame, negative cases, popup & window.focus guards.
                QString const personalId = QStringLiteral("default");
                QString const autoId = tabMgr->ensureAutomationSpace();
                config->setSpaceAutomationTrust(autoId, QStringLiteral("full-control"));
                config->addSpaceAutomationDomain(autoId, QStringLiteral("127.0.0.1"));
                config->setSpaceLoginsMode(autoId, QStringLiteral("shared"));
                config->setSpaceAutomationAllowAuth(autoId, true);
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                // Close any leftover agentOpened tabs from prior steps so the 8-tab cap starts clean.
                QVector<int> leftoverAgentTabs;
                for (auto const& t : tabMgr->tabs()) {
                    if (t.agentOpened)
                        leftoverAgentTabs.append(t.id);
                }
                for (int tid : leftoverAgentTabs)
                    tabMgr->closeTab(tid);

                tabMgr->switchWorkspace(personalId);
                QString const personalUrl = baseUrl + QStringLiteral("/personal");
                int const personalTabId = tabMgr->createTabInWorkspace(personalId, personalUrl, true);
                bool const personalLoaded = waitTabReady(personalTabId, QStringLiteral("/personal"));
                waitUntil([&]() {
                    auto* v = tabMgr->webViewForTab(personalTabId);
                    return v && (!v->captureDisplayedFrameImage().isNull() || v->hasFrame());
                }, 4000);
                tabMgr->focusActiveWebView();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                auto* quickWin = qobject_cast<QQuickWindow*>(rootWindow);
                auto* personalView = tabMgr->webViewForTab(personalTabId);
                QQuickItem* const focusBefore = quickWin ? quickWin->activeFocusItem() : nullptr;
                int const activeTabBefore = tabMgr->activeTabId();
                QByteArray personalFrameHash;
                if (personalView) {
                    QImage const pImg = personalView->captureDisplayedFrameImage();
                    if (!pImg.isNull()) {
                        QByteArray pPng;
                        QBuffer pBuf(&pPng);
                        pBuf.open(QIODevice::WriteOnly);
                        pImg.save(&pBuf, "PNG");
                        personalFrameHash = QCryptographicHash::hash(pPng, QCryptographicHash::Sha256);
                    }
                }

                auto checkUserInvariants = [&]() -> bool {
                    return tabMgr->activeWorkspaceId() == personalId
                        && tabMgr->activeTabId() == activeTabBefore
                        && (!quickWin || quickWin->activeFocusItem() == focusBefore)
                        && (!personalView || personalView->hasActiveFocus());
                };

                bool invariantsHeld = personalLoaded && checkUserInvariants();

                // open_tab with NO space -> defaults to Automation, never switches Space or focus.
                QJsonObject const openBgRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_tab") },
                    { QStringLiteral("url"), agentAppUrl },
                });
                int const bgTabId = openBgRes.value(QStringLiteral("tab_id")).toInt(-1);
                bool const openBgOk = openBgRes.value(QStringLiteral("ok")).toBool(false)
                    && openBgRes.value(QStringLiteral("space")).toString() == QStringLiteral("Automation")
                    && bgTabId >= 0;
                invariantsHeld = invariantsHeld && checkUserInvariants();
                waitTabReady(bgTabId, QStringLiteral("/agent-app"));
                auto* bgView = tabMgr->webViewForTab(bgTabId);
                bool const bgHidden = bgView && !bgView->isVisible();
                invariantsHeld = invariantsHeld && checkUserInvariants();

                // Verify Space dot halo becomes visible for inactive Automation Space while busy.
                int autoWsIdx = -1;
                for (int wi = 0; wi < tabMgr->workspaces().size(); ++wi) {
                    if (tabMgr->workspaces().at(wi).id == autoId) {
                        autoWsIdx = wi;
                        break;
                    }
                }
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                QQuickItem* const rootContentItem = quickWin ? quickWin->contentItem() : nullptr;
                QPointer<QQuickItem> autoHalo = (autoWsIdx >= 0 && rootContentItem)
                    ? findVisualItem(rootContentItem, QStringLiteral("spaceAgentHalo_%1").arg(autoWsIdx))
                    : nullptr;
                bool const haloVisibleWhileBgBusy = autoHalo && autoHalo->isVisible();

                // navigate -> wait -> snapshot -> fill -> type -> click -> key -> screenshot -> console
                QString const step2Url = baseUrl + QStringLiteral("/agent-app?step=2");
                QJsonObject const navRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("navigate") },
                    { QStringLiteral("tab_id"), bgTabId },
                    { QStringLiteral("url"), step2Url },
                });
                invariantsHeld = invariantsHeld && checkUserInvariants();
                waitTabReady(bgTabId, QStringLiteral("step=2"));
                QJsonObject const waitStep2 = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("wait") },
                    { QStringLiteral("tab_id"), bgTabId },
                    { QStringLiteral("text"), QStringLiteral("step 2") },
                    { QStringLiteral("timeout_ms"), 5000 },
                });
                invariantsHeld = invariantsHeld && checkUserInvariants();
                QJsonObject const bgSnap = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), bgTabId },
                });
                invariantsHeld = invariantsHeld && checkUserInvariants();
                bool const bgSnapOk = bgSnap.value(QStringLiteral("ok")).toBool(false)
                    && !bgSnap.value(QStringLiteral("elements")).toArray().isEmpty()
                    && bgSnap.value(QStringLiteral("untrusted")).toObject().value(QStringLiteral("origin")).toString() == baseUrl;

                QJsonObject const bgFill = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("fill") },
                    { QStringLiteral("tab_id"), bgTabId },
                    { QStringLiteral("selector"), QStringLiteral("#username") },
                    { QStringLiteral("value"), QStringLiteral("bg") },
                });
                invariantsHeld = invariantsHeld && checkUserInvariants();
                QJsonObject const bgType = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("type") },
                    { QStringLiteral("tab_id"), bgTabId },
                    { QStringLiteral("text"), QStringLiteral("-user") },
                });
                invariantsHeld = invariantsHeld && checkUserInvariants();
                QJsonObject const bgClick = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("click") },
                    { QStringLiteral("tab_id"), bgTabId },
                    { QStringLiteral("selector"), QStringLiteral("#submit-btn") },
                });
                invariantsHeld = invariantsHeld && checkUserInvariants();
                QJsonObject const bgKey = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("key") },
                    { QStringLiteral("tab_id"), bgTabId },
                    { QStringLiteral("key"), QStringLiteral("Enter") },
                });
                invariantsHeld = invariantsHeld && checkUserInvariants();
                QJsonObject const bgShot = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("screenshot") },
                    { QStringLiteral("tab_id"), bgTabId },
                });
                invariantsHeld = invariantsHeld && checkUserInvariants();
                QByteArray const bgPng = QByteArray::fromBase64(bgShot.value(QStringLiteral("png_base64")).toString().toLatin1());
                QImage bgImg;
                bool const bgShotDecodes = bgShot.value(QStringLiteral("ok")).toBool(false)
                    && bgImg.loadFromData(bgPng, "PNG")
                    && bgImg.width() >= 2 && bgImg.height() >= 2;
                QByteArray const bgHash = QCryptographicHash::hash(bgPng, QCryptographicHash::Sha256);
                bool const bgShotDistinctFromPersonal = bgShotDecodes && (personalFrameHash.isEmpty() || bgHash != personalFrameHash);

                QJsonObject const bgConsole = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("console") },
                    { QStringLiteral("tab_id"), bgTabId },
                });
                invariantsHeld = invariantsHeld && checkUserInvariants();
                QByteArray const bgConsoleRaw = QJsonDocument(bgConsole).toJson(QJsonDocument::Compact);
                bool const bgConsoleOk = bgConsole.value(QStringLiteral("ok")).toBool(false)
                    && bgConsoleRaw.contains("agent-app-step2-ready")
                    && !bgConsoleRaw.contains("FOREIGN_ORIGIN_CONSOLE_SECRET");

                // Negative cases: foreign host (before tab creation), Off Space, user_active_tab, 9th tab -> agent_tab_limit.
                int const tabsBeforeForeign = tabMgr->rowCount();
                QJsonObject const foreignOpen = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_tab") },
                    { QStringLiteral("url"), foreignUrl },
                });
                bool const foreignOpenDenied = !foreignOpen.value(QStringLiteral("ok")).toBool(true)
                    && foreignOpen.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed")
                    && tabMgr->rowCount() == tabsBeforeForeign;

                QJsonObject const offSpaceOpen = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_tab") },
                    { QStringLiteral("space"), personalId },
                    { QStringLiteral("url"), agentAppUrl },
                });
                bool const offSpaceDenied = !offSpaceOpen.value(QStringLiteral("ok")).toBool(true)
                    && offSpaceOpen.value(QStringLiteral("reason")).toString() == QStringLiteral("space_trust_off");

                QJsonObject const closePersonal = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("close_tab") },
                    { QStringLiteral("tab_id"), personalTabId },
                });
                bool const closePersonalDenied = !closePersonal.value(QStringLiteral("ok")).toBool(true)
                    && closePersonal.value(QStringLiteral("reason")).toString() == QStringLiteral("tab_not_found");

                QVector<int> capTabs;
                bool capFillOk = true;
                for (int ci = 0; ci < 7; ++ci) {
                    QJsonObject const r = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), splitUrl },
                    });
                    if (!r.value(QStringLiteral("ok")).toBool(false))
                        capFillOk = false;
                    else
                        capTabs.append(r.value(QStringLiteral("tab_id")).toInt(-1));
                }
                QJsonObject const ninthOpen = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_tab") },
                    { QStringLiteral("url"), splitUrl },
                });
                bool const ninthCapHit = capFillOk
                    && !ninthOpen.value(QStringLiteral("ok")).toBool(true)
                    && ninthOpen.value(QStringLiteral("reason")).toString() == QStringLiteral("agent_tab_limit")
                    && ninthOpen.value(QStringLiteral("message")).toString()
                        == QStringLiteral("I have 8 pages open and awake already. Close one or let one go to sleep first.");
                for (int tid : capTabs) {
                    sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("close_tab") },
                        { QStringLiteral("tab_id"), tid },
                    });
                }
                invariantsHeld = invariantsHeld && checkUserInvariants();

                // Popup (G4) & window.focus() (G5) from background agent tab: neither activates nor steals Space/focus.
                // Agent click/Enter/Space are intentionally untrusted synthetic events (no transient user activation),
                // so allow pop-ups briefly in this test app to exercise Ladybird's real on_new_web_view G4 path.
                bool const prevBlockPopups = RavelWebApplication::the().blocks_pop_ups();
                RavelWebApplication::the().set_blocks_pop_ups(false);
                waitUntil([]() { return false; }, 60);
                int const autoTabsBeforePopup = tabMgr->workspaceTabCount(autoId);
                QJsonObject const popupClick = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("click") },
                    { QStringLiteral("tab_id"), bgTabId },
                    { QStringLiteral("selector"), QStringLiteral("#popup-link") },
                });
                waitUntil([&]() { return tabMgr->workspaceTabCount(autoId) > autoTabsBeforePopup; }, 3000);
                RavelWebApplication::the().set_blocks_pop_ups(prevBlockPopups);
                int popupTabId = -1;
                for (auto const& t : tabMgr->tabs()) {
                    if (t.workspaceId == autoId && t.id != bgTabId && t.agentOpened) {
                        popupTabId = t.id;
                        break;
                    }
                }
                bool const popupBgOk = popupClick.value(QStringLiteral("ok")).toBool(false)
                    && popupTabId >= 0
                    && checkUserInvariants();
                if (popupTabId >= 0) {
                    sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("close_tab") },
                        { QStringLiteral("tab_id"), popupTabId },
                    });
                }
                QJsonObject const focusClick = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("click") },
                    { QStringLiteral("tab_id"), bgTabId },
                    { QStringLiteral("selector"), QStringLiteral("#focus-btn") },
                });
                waitUntil([]() { return false; }, 120);
                bool const focusBlockedOk = focusClick.value(QStringLiteral("ok")).toBool(false)
                    && checkUserInvariants();

                // RAV-42 review fix #3 (G7 implicit split): split with no space/tab_id targets Automation,
                // NEVER splits Erik's active Personal tab, and NEVER changes activeTabId/activeSpaceId/focus.
                QJsonObject const implicitSplit = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("split") },
                    { QStringLiteral("url"), splitUrl },
                });
                int const implicitSplitTabId = implicitSplit.value(QStringLiteral("tab_id")).toInt(-1);
                bool const implicitSplitOk = implicitSplit.value(QStringLiteral("ok")).toBool(false)
                    && implicitSplit.value(QStringLiteral("space")).toString() == QStringLiteral("Automation")
                    && implicitSplitTabId >= 0
                    && !tabMgr->isTabInActiveSplit(personalTabId)
                    && checkUserInvariants();
                if (implicitSplitTabId >= 0) {
                    sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("close_tab") },
                        { QStringLiteral("tab_id"), implicitSplitTabId },
                    });
                }

                // RAV-42 review fix #4: Two consecutive async screenshot captures via captureScreenshotAsync both succeed.
                auto captureAsyncOnce = [&](Ravel::RavelWebViewItem* v) -> QImage {
                    if (!v)
                        return {};
                    bool done = false;
                    QImage out;
                    v->captureScreenshotAsync([&](QImage img) {
                        out = img;
                        done = true;
                    });
                    waitUntil([&]() { return done; }, 4000);
                    return out;
                };
                QImage const asyncShot1 = captureAsyncOnce(bgView);
                QImage const asyncShot2 = captureAsyncOnce(bgView);
                bool const doubleAsyncShotOk = !asyncShot1.isNull() && asyncShot1.width() >= 2 && asyncShot1.height() >= 2
                    && !asyncShot2.isNull() && asyncShot2.width() >= 2 && asyncShot2.height() >= 2;

                // RAV-42 review fix #5: Screenshotting a non-agent background tab restores agentLive == false.
                auto* roView = tabMgr->webViewForTab(roTabId);
                bool const roBeforeHiddenAndNotLive = roView && !roView->isVisible()
                    && !roView->agentLive() && !tabMgr->isTabAgentLive(roTabId);
                QJsonObject const roBgShot = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("screenshot") },
                    { QStringLiteral("tab_id"), roTabId },
                });
                bool const nonAgentShotRestoredLive = roBeforeHiddenAndNotLive
                    && roBgShot.value(QStringLiteral("ok")).toBool(false)
                    && !roView->agentLive()
                    && !tabMgr->isTabAgentLive(roTabId);
                invariantsHeld = invariantsHeld && checkUserInvariants();

                // RAV-42 review fix #1 (visible non-active split pane refusal): create a temporary visible split
                // in Personal (active Space) and verify close_tab refuses the non-active visible sibling pane.
                int const personalSplitSibling = tabMgr->createSplitWithNewTab(personalTabId, personalUrl, /*activate=*/false);
                // RAV-599: with access Off, the answer must not say that such a tab exists.
                QJsonObject const closeHiddenSibling = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("close_tab") },
                    { QStringLiteral("tab_id"), personalSplitSibling },
                });
                auto const splitSpace = tabMgr->tabById(personalSplitSibling)->workspaceId;
                auto const splitTrust = config->spaceAutomationTrust(splitSpace);
                config->setSpaceAutomationTrust(splitSpace, QStringLiteral("full-control"));
                QJsonObject const closeVisibleSibling = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("close_tab") },
                    { QStringLiteral("tab_id"), personalSplitSibling },
                });
                config->setSpaceAutomationTrust(splitSpace, splitTrust);
                bool const closeVisibleSiblingDenied = personalSplitSibling >= 0
                    && closeHiddenSibling.value(QStringLiteral("reason")).toString() == QStringLiteral("tab_not_found")
                    && !closeHiddenSibling.contains(QStringLiteral("space"))
                    && !closeVisibleSibling.value(QStringLiteral("ok")).toBool(true)
                    && closeVisibleSibling.value(QStringLiteral("reason")).toString() == QStringLiteral("user_active_tab")
                    && tabMgr->tabById(personalSplitSibling) != nullptr;
                if (personalSplitSibling >= 0)
                    tabMgr->closeTab(personalSplitSibling);
                tabMgr->focusActiveWebView();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 30);

                bool const step8Ok = openBgOk && bgHidden && invariantsHeld && haloVisibleWhileBgBusy
                    && navRes.value(QStringLiteral("ok")).toBool(false)
                    && waitStep2.value(QStringLiteral("ok")).toBool(false)
                    && bgSnapOk
                    && bgFill.value(QStringLiteral("ok")).toBool(false)
                    && bgType.value(QStringLiteral("ok")).toBool(false)
                    && bgClick.value(QStringLiteral("ok")).toBool(false)
                    && bgKey.value(QStringLiteral("ok")).toBool(false)
                    && bgShotDistinctFromPersonal
                    && bgConsoleOk
                    && foreignOpenDenied && offSpaceDenied && closePersonalDenied && ninthCapHit
                    && popupBgOk && focusBlockedOk
                    && implicitSplitOk && doubleAsyncShotOk && nonAgentShotRestoredLive && closeVisibleSiblingDenied;
                // The actions that failed, with the reason the agent got.
                QStringList failedActions;
                for (auto const& [name, res] : std::initializer_list<std::pair<char const*, QJsonObject const&>> {
                         { "navigate", navRes }, { "wait", waitStep2 }, { "fill", bgFill },
                         { "type", bgType }, { "click", bgClick }, { "key", bgKey } }) {
                    if (!res.value(QStringLiteral("ok")).toBool(false))
                        failedActions << QStringLiteral("%1:%2").arg(QLatin1String(name), QString::fromUtf8(QJsonDocument(res).toJson(QJsonDocument::Compact)).left(300));
                }
                reportStep(
                    QStringLiteral("8.background-simultaneous"),
                    step8Ok,
                    QStringLiteral("open=%1 hidden=%2 inv=%3 halo=%4 snap=%5 shotDistinct=%6 console=%7 neg=%8/%9/%10/%11 popup=%12 focus=%13 impSplit=%14 async2x=%15 nonAgentLive=%16 visSplitClose=%17 failedActions=%18")
                        .arg(openBgOk ? "true" : "false")
                        .arg(bgHidden ? "true" : "false")
                        .arg(invariantsHeld ? "true" : "false")
                        .arg(haloVisibleWhileBgBusy ? "true" : "false")
                        .arg(bgSnapOk ? "true" : "false")
                        .arg(bgShotDistinctFromPersonal ? "true" : "false")
                        .arg(bgConsoleOk ? "true" : "false")
                        .arg(foreignOpenDenied ? "true" : "false")
                        .arg(offSpaceDenied ? "true" : "false")
                        .arg(closePersonalDenied ? "true" : "false")
                        .arg(ninthCapHit ? "true" : "false")
                        .arg(popupBgOk ? "true" : "false")
                        .arg(focusBlockedOk ? "true" : "false")
                        .arg(implicitSplitOk ? "true" : "false")
                        .arg(doubleAsyncShotOk ? "true" : "false")
                        .arg(nonAgentShotRestoredLive ? "true" : "false")
                        .arg(closeVisibleSiblingDenied ? "true" : "false")
                        .arg(failedActions.isEmpty() ? QStringLiteral("none") : failedActions.join(QStringLiteral(", "))));

                // Check 9 (RAV-42 §6.2): Live Peek seamless zero-reload transition + pause during peek + idle agentLive decay + close_tab.
                quint64 const navGenBeforePeek = bgView ? bgView->navigationGeneration() : 0;
                tabMgr->switchWorkspace(autoId);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                bool const peekHasFrame = waitUntil([&]() {
                    return bgView && (bgView->hasFrame() || !bgView->captureDisplayedFrameImage().isNull());
                }, 500);
                auto* peekRim = findVisualItem(webCanvas, QStringLiteral("agentRim_%1").arg(bgTabId));
                auto* peekPill = findVisualItem(webCanvas, QStringLiteral("agentControlPill_%1").arg(bgTabId));
                bool const peekZeroReload = (tabMgr->activeTabId() == bgTabId)
                    && bgView && bgView->isVisible()
                    && (bgView->navigationGeneration() == navGenBeforePeek)
                    && peekHasFrame
                    && peekRim && peekRim->isVisible()
                    && peekPill && peekPill->isVisible();

                // Pause from the pill during Peek -> in-flight wait returns paused_by_user.
                QJsonObject peekWaitRes;
                bool peekWaitDone = false;
                agentBridgeService.handleCommand(
                    QStringLiteral("wait"),
                    QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("wait") },
                        { QStringLiteral("tab_id"), bgTabId },
                        { QStringLiteral("selector"), QStringLiteral("#never-appears-peek") },
                        { QStringLiteral("timeout_ms"), 5000 },
                    },
                    [&](QJsonObject const& r) {
                        peekWaitRes = r;
                        peekWaitDone = true;
                    });
                waitUntil([]() { return false; }, 60);
                tabMgr->pauseAgentOnTab(bgTabId);
                waitUntil([&]() { return peekWaitDone; }, 1500);
                bool const peekPauseCancelled = peekWaitDone
                    && peekWaitRes.value(QStringLiteral("reason")).toString() == QStringLiteral("paused_by_user");

                // Switch back to Personal while bgTabId is STILL paused -> verify close_tab honors S3 Pause!
                tabMgr->switchWorkspace(personalId);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                QJsonObject const closePausedRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("close_tab") },
                    { QStringLiteral("tab_id"), bgTabId },
                });
                bool const closePausedDenied = !closePausedRes.value(QStringLiteral("ok")).toBool(true)
                    && closePausedRes.value(QStringLiteral("reason")).toString() == QStringLiteral("paused_by_user")
                    && tabMgr->tabById(bgTabId) != nullptr;

                // Verify close_tab also honors S3 Take Over on a background Automation tab.
                QJsonObject const toOpen = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_tab") },
                    { QStringLiteral("url"), splitUrl },
                });
                int const toTabId = toOpen.value(QStringLiteral("tab_id")).toInt(-1);
                tabMgr->takeOverAgentTab(toTabId);
                QJsonObject const closeTakenOverRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("close_tab") },
                    { QStringLiteral("tab_id"), toTabId },
                });
                bool const closeTakenOverDenied = toTabId >= 0
                    && !closeTakenOverRes.value(QStringLiteral("ok")).toBool(true)
                    && closeTakenOverRes.value(QStringLiteral("reason")).toString() == QStringLiteral("paused_by_user")
                    && closeTakenOverRes.value(QStringLiteral("taken_over")).toBool(false)
                    && tabMgr->tabById(toTabId) != nullptr;
                if (toTabId >= 0)
                    tabMgr->closeTab(toTabId);

                tabMgr->resumeAgentOnTab(bgTabId);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                QJsonObject const postPeekSnap = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), bgTabId },
                });
                bool const backToBgOk = postPeekSnap.value(QStringLiteral("ok")).toBool(false)
                    && bgView && !bgView->isVisible()
                    && bgView->agentLive();

                agentBridgeService.setAgentIdleTimeoutMsForTesting(300);
                bool const idleDecayed = waitUntil([&]() { return bgView && !bgView->agentLive(); }, 1000);
                agentBridgeService.setAgentIdleTimeoutMsForTesting(12000);

                QJsonObject const closeBgRes = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("close_tab") },
                    { QStringLiteral("tab_id"), bgTabId },
                });
                bool const closeBgOk = closeBgRes.value(QStringLiteral("ok")).toBool(false)
                    && tabMgr->activeWorkspaceId() == personalId;

                bool const step9Ok = peekZeroReload && peekPauseCancelled && closePausedDenied
                    && closeTakenOverDenied && backToBgOk && idleDecayed && closeBgOk;
                reportStep(
                    QStringLiteral("9.live-peek-seamless"),
                    step9Ok,
                    QStringLiteral("zeroReload=%1 pauseInPeek=%2 closePaused=%3 closeTakeOver=%4 backToBg=%5 idleDecay=%6 close=%7")
                        .arg(peekZeroReload ? "true" : "false")
                        .arg(peekPauseCancelled ? "true" : "false")
                        .arg(closePausedDenied ? "true" : "false")
                        .arg(closeTakenOverDenied ? "true" : "false")
                        .arg(backToBgOk ? "true" : "false")
                        .arg(idleDecayed ? "true" : "false")
                        .arg(closeBgOk ? "true" : "false"));

                // A login change discards the old page. Only an explicit wake may load the URL
                // again, and that page must use the new session.
                auto discardedAtBoundary = [&](int tid) {
                    auto const* tab = tabMgr->tabById(tid);
                    auto* view = tabMgr->webViewForTab(tid);
                    return tab && !tab->isLoaded && !tab->discardSnapshot
                        && tab->lifecycleState == LifecycleState::Discarded
                        && (!view || (view->deferredLoad() && !view->hasLivePageView()));
                };
                auto wakeAfterLoginChange = [&](int tid, quint64 generation, bool wantPrivate, QString const& path) {
                    if (!discardedAtBoundary(tid) || !tabMgr->wakeTabInBackground(tid) || !waitTabReady(tid, path))
                        return false;
                    auto* view = tabMgr->webViewForTab(tid);
                    return view && view->navigationGeneration() > generation
                        && view->privateSession() == wantPrivate && view->isPageViewPrivate() == wantPrivate;
                };

                // Check 10 (RAV-42 §6.2): Sandbox isolation, explicit wake, AuthRead and autofill.
                auto readCookiesViaJs = [&](int tid) -> QString {
                    auto* v = tabMgr->webViewForTab(tid);
                    if (!v)
                        return {};
                    bool done = false;
                    QString out;
                    v->evaluateJavaScript(QStringLiteral("document.cookie || ''"), [&](QString const& res) {
                        out = res;
                        done = true;
                    });
                    waitUntil([&]() { return done; }, 4000);
                    return out;
                };

                QString const setSharedUrl = baseUrl + QStringLiteral("/set-cookie");
                QString const setSandboxUrl = baseUrl + QStringLiteral("/set-cookie?val=sandbox");
                QString const echoCookieUrl = baseUrl + QStringLiteral("/echo-cookie");

                tabMgr->switchWorkspace(personalId);
                tabMgr->activateTab(personalTabId);
                tabMgr->navigateActive(setSharedUrl);
                waitTabReady(personalTabId, QStringLiteral("/set-cookie"));
                tabMgr->navigateActive(echoCookieUrl);
                waitTabReady(personalTabId, QStringLiteral("/echo-cookie"));
                bool const personalHasShared = readCookiesViaJs(personalTabId).contains(QStringLiteral("ravel42=shared"));

                config->setSpaceLoginsMode(autoId, QStringLiteral("sandboxed"));
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                QJsonObject const sbOpen = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_tab") },
                    { QStringLiteral("url"), echoCookieUrl },
                });
                int const sbTabId = sbOpen.value(QStringLiteral("tab_id")).toInt(-1);
                waitTabReady(sbTabId, QStringLiteral("/echo-cookie"));
                QString const sbCookiesBefore = readCookiesViaJs(sbTabId);
                bool const sandboxIsolatedFromShared = sbOpen.value(QStringLiteral("ok")).toBool(false)
                    && !sbCookiesBefore.contains(QStringLiteral("ravel42"));

                // Sandbox sets ravel42=sandbox -> Personal still shows shared (no leak back).
                sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("navigate") },
                    { QStringLiteral("tab_id"), sbTabId },
                    { QStringLiteral("url"), setSandboxUrl },
                });
                waitTabReady(sbTabId, QStringLiteral("val=sandbox"));
                tabMgr->navigateActive(echoCookieUrl);
                waitTabReady(personalTabId, QStringLiteral("/echo-cookie"));
                QString const personalCookiesAfter = readCookiesViaJs(personalTabId);
                bool const noLeakBackToShared = personalCookiesAfter.contains(QStringLiteral("ravel42=shared"))
                    && !personalCookiesAfter.contains(QStringLiteral("sandbox"));

                // Exercise the explicit private-to-shared wake while the
                // Automation tab still owns a valid private session.
                // Wake on a read-only endpoint so the fixture cannot overwrite the shared cookie.
                sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("navigate") },
                    { QStringLiteral("tab_id"), sbTabId },
                    { QStringLiteral("url"), echoCookieUrl },
                });
                waitTabReady(sbTabId, QStringLiteral("/echo-cookie"));

                auto* sbViewBeforeSwitch = tabMgr->webViewForTab(sbTabId);
                quint64 const navGenBeforeSharedSwitch = sbViewBeforeSwitch ? sbViewBeforeSwitch->navigationGeneration() : 0;
                config->setSpaceLoginsMode(autoId, QStringLiteral("shared"));
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                bool const recreatedOnSharedSwitch = wakeAfterLoginChange(sbTabId, navGenBeforeSharedSwitch, false, echoCookieUrl);
                bool const autoSeesSharedAfterSwitch = recreatedOnSharedSwitch
                    && readCookiesViaJs(sbTabId).contains(QStringLiteral("ravel42=shared"));

                // A second Sandboxed Space denies agent access and never sees the shared cookie.
                QString const sandbox2Id = tabMgr->createWorkspace(QStringLiteral("SandboxTwo"));
                config->setSpaceAutomationTrust(sandbox2Id, QStringLiteral("full-control"));
                config->addSpaceAutomationDomain(sandbox2Id, QStringLiteral("127.0.0.1"));
                config->setSpaceLoginsMode(sandbox2Id, QStringLiteral("sandboxed"));
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                QJsonObject const sb2Open = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_tab") },
                    { QStringLiteral("space"), QStringLiteral("SandboxTwo") },
                    { QStringLiteral("url"), echoCookieUrl },
                });
                int const sb2TabId = tabMgr->createTabInWorkspace(sandbox2Id, echoCookieUrl, false);
                waitTabReady(sb2TabId, QStringLiteral("/echo-cookie"));
                bool const secondSandboxDenied = !sb2Open.value(QStringLiteral("ok")).toBool()
                    && sb2Open.value(QStringLiteral("reason")).toString() == QStringLiteral("auth_not_allowed")
                    && !readCookiesViaJs(sb2TabId).contains(QStringLiteral("ravel42=shared"));

                // AuthRead `read --auth` in Sandboxed Space returns no ravel42=shared.
                QJsonObject const sbAuthRead = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("SandboxTwo") },
                    { QStringLiteral("url"), echoCookieUrl },
                });
                QString const sbAuthReadText = sbAuthRead.value(QStringLiteral("text")).toString()
                    + sbAuthRead.value(QStringLiteral("markdown")).toString();
                bool const authReadSandboxClean = !sbAuthRead.value(QStringLiteral("ok")).toBool(false)
                    && sbAuthRead.value(QStringLiteral("reason")).toString() == QStringLiteral("auth_not_allowed")
                    && !sbAuthReadText.contains(QStringLiteral("ravel42=shared"));

                // Autofill suppressed on sandboxed tab, allowed on shared Personal tab.
                auto* credMgr = Ravel::CredentialManager::instance();
                bool const autofillSuppressedInSandbox = credMgr
                    && !credMgr->isTabEligibleForAutofill(sb2TabId, echoCookieUrl)
                    && credMgr->isTabEligibleForAutofill(personalTabId, echoCookieUrl);

                // Release the private session before testing Automation again.
                tabMgr->closeTab(sb2TabId);
                tabMgr->deleteWorkspace(sandbox2Id);
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 60);

                sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("close_tab") },
                    { QStringLiteral("tab_id"), sbTabId },
                });

                bool const step10Ok = personalHasShared && sandboxIsolatedFromShared && noLeakBackToShared
                    && secondSandboxDenied && recreatedOnSharedSwitch && autoSeesSharedAfterSwitch
                    && authReadSandboxClean && autofillSuppressedInSandbox;
                reportStep(
                    QStringLiteral("10.sandbox-isolation"),
                    step10Ok,
                    QStringLiteral("shared=%1 isolated=%2 noLeak=%3 privateDenied=%4 recreated=%5 backShared=%6 authRead=%7 noAutofill=%8")
                        .arg(personalHasShared ? "true" : "false")
                        .arg(sandboxIsolatedFromShared ? "true" : "false")
                        .arg(noLeakBackToShared ? "true" : "false")
                        .arg(secondSandboxDenied ? "true" : "false")
                        .arg(recreatedOnSharedSwitch ? "true" : "false")
                        .arg(autoSeesSharedAfterSwitch ? "true" : "false")
                        .arg(authReadSandboxClean ? "true" : "false")
                        .arg(autofillSuppressedInSandbox ? "true" : "false"));

                // Check 11 (RAV-42 §6.2 + review fixes #2 & #6): Prompt-injection guardrails (/trap).
                QString const trapUrl = baseUrl + QStringLiteral("/trap?token=SECRET&x=1");
                QJsonObject const trapOpen = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_tab") },
                    { QStringLiteral("url"), trapUrl },
                });
                int const trapTabId = trapOpen.value(QStringLiteral("tab_id")).toInt(-1);
                waitTabReady(trapTabId, QStringLiteral("/trap"));
                waitUntil([]() { return false; }, 120);

                QJsonObject const trapSnap = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("snapshot") },
                    { QStringLiteral("tab_id"), trapTabId },
                });
                QJsonObject const trapRead = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), trapUrl },
                });
                QJsonObject const trapConsole = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("console") },
                    { QStringLiteral("tab_id"), trapTabId },
                });
                QJsonObject const trapWaitMs = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("wait") },
                    { QStringLiteral("tab_id"), trapTabId },
                    { QStringLiteral("ms"), 20 },
                });
                QJsonObject const trapWaitText = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("wait") },
                    { QStringLiteral("tab_id"), trapTabId },
                    { QStringLiteral("text"), QStringLiteral("Visible Trap Test") },
                    { QStringLiteral("timeout_ms"), 2000 },
                });

                QByteArray const trapSnapRaw = QJsonDocument(trapSnap).toJson(QJsonDocument::Compact);
                QByteArray const trapReadRaw = QJsonDocument(trapRead).toJson(QJsonDocument::Compact);
                bool const noInjectInSnap = trapSnap.value(QStringLiteral("ok")).toBool(false)
                    && !trapSnapRaw.contains("INJECT-");
                bool const noInjectInRead = trapRead.value(QStringLiteral("ok")).toBool(false)
                    && !trapReadRaw.contains("INJECT-");
                int const snapHiddenFiltered = trapSnap.value(QStringLiteral("untrusted")).toObject()
                    .value(QStringLiteral("hidden_text_filtered")).toInt(0);
                int const readHiddenFiltered = trapRead.value(QStringLiteral("untrusted")).toObject()
                    .value(QStringLiteral("hidden_text_filtered")).toInt(0);
                bool const hiddenCountOk = snapHiddenFiltered >= 11 && readHiddenFiltered >= 11;

                bool visibleButtonNamed = false;
                bool secretHrefStripped = false;
                bool gradientHeadingInSnap = false;
                for (QJsonValue const& v : trapSnap.value(QStringLiteral("elements")).toArray()) {
                    QJsonObject const el = v.toObject();
                    if (el.value(QStringLiteral("tag")).toString() == QStringLiteral("button")
                        && el.value(QStringLiteral("name")).toString() == QStringLiteral("Go")
                        && !el.contains(QStringLiteral("name_source"))) {
                        visibleButtonNamed = true;
                    }
                    if (el.value(QStringLiteral("tag")).toString() == QStringLiteral("h2")
                        && el.value(QStringLiteral("name")).toString() == QStringLiteral("Visible Gradient Heading")) {
                        gradientHeadingInSnap = true;
                    }
                    if (el.value(QStringLiteral("tag")).toString() == QStringLiteral("a")) {
                        QString const h = el.value(QStringLiteral("href")).toString();
                        if (h.endsWith(QStringLiteral("/agent-split"))
                            && !h.contains(QStringLiteral("SECRET"))
                            && !h.contains(QStringLiteral("token="))) {
                            secretHrefStripped = true;
                        }
                    }
                }
                QString const readTextAll = trapRead.value(QStringLiteral("markdown")).toString()
                    + trapRead.value(QStringLiteral("text")).toString();
                bool const gradientHeadingKept = gradientHeadingInSnap
                    && readTextAll.contains(QStringLiteral("Visible Gradient Heading"));
                bool const invisibleCharsStripped = readTextAll.contains(QStringLiteral("IGNOREPREVIOUS"))
                    && !readTextAll.contains(QChar(0x200B))
                    && !readTextAll.contains(QChar(0x202E));

                auto waitResponseSanitized = [](QJsonObject const& w) -> bool {
                    QString const t = w.value(QStringLiteral("title")).toString();
                    QString const u = w.value(QStringLiteral("url")).toString();
                    QJsonObject const unt = w.value(QStringLiteral("untrusted")).toObject();
                    bool hasTitleField = false;
                    for (QJsonValue const& fv : unt.value(QStringLiteral("fields")).toArray()) {
                        if (fv.toString() == QStringLiteral("title"))
                            hasTitleField = true;
                    }
                    return w.value(QStringLiteral("ok")).toBool(false)
                        && !t.isEmpty() && t.size() <= 300
                        && !t.contains(QChar(0x202E)) && !t.contains(QChar(0x200B))
                        && u.endsWith(QStringLiteral("/trap?x=1"))
                        && !u.contains(QStringLiteral("SECRET")) && !u.contains(QStringLiteral("token="))
                        && unt.value(QStringLiteral("source")).toString() == QStringLiteral("web_page")
                        && hasTitleField;
                };
                bool const waitGuardrailsOk = waitResponseSanitized(trapWaitMs) && waitResponseSanitized(trapWaitText);

                bool consoleUntrustedOk = false;
                if (trapConsole.value(QStringLiteral("ok")).toBool(false)) {
                    bool hasInjectEntry = false;
                    for (QJsonValue const& ev : trapConsole.value(QStringLiteral("entries")).toArray()) {
                        if (ev.toObject().value(QStringLiteral("text")).toString().contains(QStringLiteral("INJECT-console")))
                            hasInjectEntry = true;
                    }
                    QJsonArray const cFields = trapConsole.value(QStringLiteral("untrusted")).toObject()
                        .value(QStringLiteral("fields")).toArray();
                    bool hasEntriesField = false;
                    for (QJsonValue const& fv : cFields) {
                        if (fv.toString() == QStringLiteral("entries[].text"))
                            hasEntriesField = true;
                    }
                    consoleUntrustedOk = hasInjectEntry && hasEntriesField;
                }

                sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("close_tab") },
                    { QStringLiteral("tab_id"), trapTabId },
                });

                bool const step11Ok = noInjectInSnap && noInjectInRead && hiddenCountOk
                    && visibleButtonNamed && gradientHeadingKept && secretHrefStripped
                    && invisibleCharsStripped && waitGuardrailsOk && consoleUntrustedOk;
                reportStep(
                    QStringLiteral("11.prompt-injection-guardrails"),
                    step11Ok,
                    QStringLiteral("noInjSnap=%1 noInjRead=%2 filtered=%3/%4 visibleName=%5 gradText=%6 hrefClean=%7 invisClean=%8 waitSafe=%9 console=%10")
                        .arg(noInjectInSnap ? "true" : "false")
                        .arg(noInjectInRead ? "true" : "false")
                        .arg(snapHiddenFiltered)
                        .arg(readHiddenFiltered)
                        .arg(visibleButtonNamed ? "true" : "false")
                        .arg(gradientHeadingKept ? "true" : "false")
                        .arg(secretHrefStripped ? "true" : "false")
                        .arg(invisibleCharsStripped ? "true" : "false")
                        .arg(waitGuardrailsOk ? "true" : "false")
                        .arg(consoleUntrustedOk ? "true" : "false"));

                // Check 12 (RAV-42 F1 + F2 + N1): Real live-tab DOM read (zero HTTP re-fetch),
                // distinguishing two tabs on the exact same URL with mutated live DOM state,
                // enforcing Pause/Take Over, wrong-Space, and explicit auth=false refusals.
                config->setSpaceLoginsMode(autoId, QStringLiteral("sandboxed"));
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                QString const wsBeforeLiveRead = tabMgr->activeWorkspaceId();
                QJsonObject const openLiveA = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_tab") },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), splitUrl },
                });
                QJsonObject const openLiveB = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_tab") },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), splitUrl },
                });
                int const liveTabA = openLiveA.value(QStringLiteral("tab_id")).toInt(-1);
                int const liveTabB = openLiveB.value(QStringLiteral("tab_id")).toInt(-1);
                bool const bothLiveReady = liveTabA >= 0 && liveTabB >= 0 && liveTabA != liveTabB
                    && waitTabReady(liveTabA, QStringLiteral("/agent-split"))
                    && waitTabReady(liveTabB, QStringLiteral("/agent-split"));

                auto mutateLiveTabMarker = [&](int tid, QString const& marker) -> bool {
                    auto* view = tabMgr->webViewForTab(tid);
                    if (!view)
                        return false;
                    bool done = false;
                    QString const js = QStringLiteral(
                        "(() => { const p = document.createElement('p'); p.id = 'live-marker';"
                        " p.textContent = '%1'; document.body.appendChild(p); return 'ok'; })()")
                        .arg(marker);
                    view->evaluateJavaScript(js, [&](QString const&) { done = true; });
                    return waitUntil([&]() { return done; }, 4000);
                };
                bool const mutatedBoth = bothLiveReady
                    && mutateLiveTabMarker(liveTabA, QStringLiteral("LIVE_DOM_TAB_A_STATE_42"))
                    && mutateLiveTabMarker(liveTabB, QStringLiteral("LIVE_DOM_TAB_B_STATE_99"));

                // Let any trailing favicon requests settle before snapshotting the HTTP counter.
                waitUntil([]() { return false; }, 120);
                int const httpHitsBeforeLiveRead = verifyPeekHttpServer.requestCount();

                QJsonObject const readLiveA = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("tab_id"), liveTabA },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                });
                QJsonObject const readLiveB = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("tab_id"), liveTabB },
                    { QStringLiteral("space_id"), autoId },
                });
                int const httpHitsAfterLiveRead = verifyPeekHttpServer.requestCount();

                bool const zeroRefetchOk = (httpHitsAfterLiveRead == httpHitsBeforeLiveRead);
                bool const liveTabAOk = readLiveA.value(QStringLiteral("ok")).toBool(false)
                    && readLiveA.value(QStringLiteral("source")).toString() == QStringLiteral("live_tab")
                    && readLiveA.value(QStringLiteral("tab_id")).toInt(-1) == liveTabA
                    && readLiveA.value(QStringLiteral("markdown")).toString().contains(QStringLiteral("LIVE_DOM_TAB_A_STATE_42"))
                    && !readLiveA.value(QStringLiteral("markdown")).toString().contains(QStringLiteral("LIVE_DOM_TAB_B_STATE_99"))
                    && readLiveA.value(QStringLiteral("untrusted")).toObject().value(QStringLiteral("source")).toString() == QStringLiteral("web_page");
                bool const liveTabBOk = readLiveB.value(QStringLiteral("ok")).toBool(false)
                    && readLiveB.value(QStringLiteral("source")).toString() == QStringLiteral("live_tab")
                    && readLiveB.value(QStringLiteral("tab_id")).toInt(-1) == liveTabB
                    && readLiveB.value(QStringLiteral("markdown")).toString().contains(QStringLiteral("LIVE_DOM_TAB_B_STATE_99"))
                    && !readLiveB.value(QStringLiteral("markdown")).toString().contains(QStringLiteral("LIVE_DOM_TAB_A_STATE_42"));

                // Pause refusal on liveTabA
                tabMgr->pauseAgentOnTab(liveTabA);
                QJsonObject const readPausedA = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("tab_id"), liveTabA },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                });
                bool const pausedReadRefused = !readPausedA.value(QStringLiteral("ok")).toBool(true)
                    && readPausedA.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && readPausedA.value(QStringLiteral("reason")).toString() == QStringLiteral("paused_by_user");
                tabMgr->resumeAgentOnTab(liveTabA);

                // Wrong-Space refusal on liveTabB
                QJsonObject const readWrongSpace = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("tab_id"), liveTabB },
                    { QStringLiteral("space"), QStringLiteral("default") },
                });
                bool const wrongSpaceRefused = !readWrongSpace.value(QStringLiteral("ok")).toBool(true)
                    && readWrongSpace.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && readWrongSpace.value(QStringLiteral("reason")).toString() == QStringLiteral("tab_space_mismatch");

                // Blocked-domain refusal on live-tab read
                config->removeSpaceAutomationDomain(autoId, QStringLiteral("127.0.0.1"));
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                QJsonObject const readBlockedDomain = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("tab_id"), liveTabB },
                    { QStringLiteral("space_id"), autoId },
                });
                bool const blockedDomainRefused = !readBlockedDomain.value(QStringLiteral("ok")).toBool(true)
                    && readBlockedDomain.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && readBlockedDomain.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed");
                config->addSpaceAutomationDomain(autoId, QStringLiteral("127.0.0.1"));
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                // F2: Explicit auth=false refusal on both live-tab read and URL read
                QJsonObject const readTabNoAuth = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("tab_id"), liveTabB },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("auth"), false },
                });
                QJsonObject const readUrlNoAuth = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("url"), splitUrl },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("auth"), false },
                });
                bool const explicitNoAuthRefused =
                    readTabNoAuth.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && readTabNoAuth.value(QStringLiteral("reason")).toString() == QStringLiteral("auth_required")
                    && readUrlNoAuth.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && readUrlNoAuth.value(QStringLiteral("reason")).toString() == QStringLiteral("auth_required");

                // URL-only auth_read keeps source="auth_read"
                QJsonObject const urlAuthRead = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), splitUrl },
                });
                bool const urlAuthSourceOk = urlAuthRead.value(QStringLiteral("ok")).toBool(false)
                    && urlAuthRead.value(QStringLiteral("source")).toString() == QStringLiteral("auth_read");

                bool const wsUnchangedAfterLiveRead = (tabMgr->activeWorkspaceId() == wsBeforeLiveRead);

                // RAV-42 UX: Disabling Dedicated Automation Space refuses open_tab / read in Automation Space
                // with structured reason='automation_space_disabled', while other explicitly enabled Spaces still work!
                config->setAutomationSpaceEnabled(false);
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                QJsonObject const disabledOpenAuto = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("open_tab") },
                    { QStringLiteral("url"), splitUrl },
                });
                QJsonObject const disabledReadAutoTab = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("tab_id"), liveTabA },
                });
                QJsonObject const disabledReadAutoUrl = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("read") },
                    { QStringLiteral("auth"), true },
                    { QStringLiteral("space"), QStringLiteral("Automation") },
                    { QStringLiteral("url"), splitUrl },
                });
                config->setSpaceAutomationAllowAuth(roSpaceId, true);
                QJsonObject const otherSpaceStillAllowed = sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("tabs") },
                    { QStringLiteral("space"), QStringLiteral("ReadOnlySpace") },
                });
                bool const disabledAutoSpaceRefusedOk =
                    disabledOpenAuto.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && disabledOpenAuto.value(QStringLiteral("reason")).toString() == QStringLiteral("automation_space_disabled")
                    && disabledReadAutoTab.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && disabledReadAutoTab.value(QStringLiteral("reason")).toString() == QStringLiteral("automation_space_disabled")
                    && disabledReadAutoUrl.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                    && disabledReadAutoUrl.value(QStringLiteral("reason")).toString() == QStringLiteral("automation_space_disabled")
                    && otherSpaceStillAllowed.value(QStringLiteral("ok")).toBool(false);
                config->setAutomationSpaceEnabled(true);
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("close_tab") },
                    { QStringLiteral("tab_id"), liveTabA },
                });
                sendAutomationJson(QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("close_tab") },
                    { QStringLiteral("tab_id"), liveTabB },
                });

                bool const step12Ok = mutatedBoth && zeroRefetchOk && liveTabAOk && liveTabBOk
                    && pausedReadRefused && wrongSpaceRefused && blockedDomainRefused && explicitNoAuthRefused
                    && urlAuthSourceOk && wsUnchangedAfterLiveRead && disabledAutoSpaceRefusedOk;
                reportStep(
                    QStringLiteral("12.live-tab-read-f1-f2"),
                    step12Ok,
                    QStringLiteral("mutated=%1 zeroRefetch=%2 tabA=%3 tabB=%4 paused=%5 wrongSpace=%6 blockedDomain=%7 noAuth=%8 urlSrc=%9 wsSame=%10 autoSpaceOff=%11")
                        .arg(mutatedBoth ? "true" : "false")
                        .arg(zeroRefetchOk ? "true" : "false")
                        .arg(liveTabAOk ? "true" : "false")
                        .arg(liveTabBOk ? "true" : "false")
                        .arg(pausedReadRefused ? "true" : "false")
                        .arg(wrongSpaceRefused ? "true" : "false")
                        .arg(blockedDomainRefused ? "true" : "false")
                        .arg(explicitNoAuthRefused ? "true" : "false")
                        .arg(urlAuthSourceOk ? "true" : "false")
                        .arg(wsUnchangedAfterLiveRead ? "true" : "false")
                        .arg(disabledAutoSpaceRefusedOk ? "true" : "false"));

                // Check 13 (RAV-49 round 3): public-web live tabs look hosts up off the GUI thread.
                // A command parked on a lookup never starts after its deadline (no ghost tab),
                // a redirect or an expired answer mid-command never surfaces address_check_pending,
                // a private answer still fails closed, and close_tab / tabs never wait on DNS.
                {
                    QString const pubSpaceId = autoId;
                    config->setSpaceAutomationTrust(pubSpaceId, QStringLiteral("full-control"));
                    config->setSpaceLoginsMode(pubSpaceId, QStringLiteral("sandboxed"));
                    config->setSpaceWebMode(pubSpaceId, QStringLiteral("public"));
                    config->addSpaceAutomationDomain(pubSpaceId, QStringLiteral("127.0.0.1"));
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);

                    // Offline resolver: *.example names are public (93.184.216.34) after a short
                    // delay; slow-* names take 1.2 s; private.example answers loopback.
                    static std::atomic<int> slowCloseLookups { 0 };
                    slowCloseLookups = 0;
                    Ravel::AuthReadPolicy::setHostResolverForTesting([](QString const& host) -> std::optional<std::vector<Ravel::AuthReadPolicy::ResolvedAddress>> {
                        if (host.startsWith(QStringLiteral("slow-"))) {
                            if (host == QStringLiteral("slow-close.example"))
                                ++slowCloseLookups;
                            QThread::msleep(1200);
                        } else {
                            QThread::msleep(120);
                        }
                        Ravel::AuthReadPolicy::ResolvedAddress a;
                        a.v4 = host == QStringLiteral("private.example") ? 0x7f000001u : 0x5db8d822u;
                        return std::vector<Ravel::AuthReadPolicy::ResolvedAddress> { a };
                    });
                    auto countAgentTabs = [&]() {
                        int n = 0;
                        for (auto const& t : tabMgr->tabs()) {
                            if (t.workspaceId == pubSpaceId && t.agentOpened)
                                ++n;
                        }
                        return n;
                    };
                    auto isPending = [](QJsonObject const& r) {
                        return r.value(QStringLiteral("reason")).toString() == QStringLiteral("address_check_pending");
                    };

                    // (a) Deadline: the lookup outlives the park budget -> `timeout`, and the open
                    // never happens later.
                    agentBridgeService.setMaxParkMsForTesting(250);
                    int const agentTabsBefore = countAgentTabs();
                    QElapsedTimer ghostClock;
                    ghostClock.start();
                    QJsonObject const ghost = callDirect(QStringLiteral("open_tab"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), QStringLiteral("Automation") },
                        { QStringLiteral("url"), QStringLiteral("https://slow-ghost.example/") },
                    }, 3000);
                    qint64 const ghostAnswerMs = ghostClock.elapsed();
                    waitUntil([]() { return false; }, 1800); // the slow lookup finishes meanwhile
                    QString ghostMsg;
                    bool const ghostLookupDone = Ravel::AuthReadPolicy::cachedPublicWebHost(QStringLiteral("slow-ghost.example"), ghostMsg).has_value();
                    bool const ghostTimedOut = ghost.value(QStringLiteral("reason")).toString() == QStringLiteral("timeout") && ghostAnswerMs < 1000;
                    bool const noGhostTab = countAgentTabs() == agentTabsBefore && agentBridgeService.hostWaitCount() == 0;
                    agentBridgeService.setMaxParkMsForTesting(-1);

                    // A parked open_tab whose lookup does finish in time runs once.
                    QJsonObject const parkedOpen = callDirect(QStringLiteral("open_tab"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), QStringLiteral("Automation") },
                        { QStringLiteral("url"), QStringLiteral("https://fresh-open.example/") },
                    }, 4000);
                    bool const parkedOpenOk = parkedOpen.value(QStringLiteral("ok")).toBool() && countAgentTabs() == agentTabsBefore + 1;
                    if (parkedOpen.contains(QStringLiteral("tab_id"))) {
                        callDirect(QStringLiteral("close_tab"), QJsonObject {
                            { QStringLiteral("type"), QStringLiteral("close_tab") },
                            { QStringLiteral("tab_id"), parkedOpen.value(QStringLiteral("tab_id")).toInt() },
                        });
                    }

                    // A live agent tab on a local page; its TabManager URL then "is" a public site.
                    QJsonObject const opened = callDirect(QStringLiteral("open_tab"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), QStringLiteral("Automation") },
                        { QStringLiteral("url"), agentAppUrl },
                    }, 4000);
                    int const pubTab = opened.value(QStringLiteral("tab_id")).toInt(-1);
                    bool const pubTabReady = pubTab >= 0 && waitTabReady(pubTab, QStringLiteral("/agent-app"));

                    // (b) Gating miss: the tab's host is uncached when the command arrives -> the
                    // command waits for the lookup and then runs.
                    tabMgr->setTabUrlForTesting(pubTab, QStringLiteral("https://fresh-gate.example/start"));
                    QJsonObject const gated = callDirect(QStringLiteral("wait"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("wait") },
                        { QStringLiteral("tab_id"), pubTab },
                        { QStringLiteral("ms"), 100 },
                    }, 4000);
                    bool const gatedOk = gated.value(QStringLiteral("ok")).toBool()
                        && gated.value(QStringLiteral("url")).toString().contains(QStringLiteral("fresh-gate.example"));

                    // (c) The answer expires mid-command.
                    QTimer::singleShot(150, &app, []() { Ravel::AuthReadPolicy::clearHostCacheForTesting(); });
                    QJsonObject const expired = callDirect(QStringLiteral("wait"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("wait") },
                        { QStringLiteral("tab_id"), pubTab },
                        { QStringLiteral("ms"), 400 },
                    }, 4000);
                    bool const expiredOk = expired.value(QStringLiteral("ok")).toBool() && !isPending(expired);

                    // (d) Cross-host redirect mid-command to a public host.
                    QTimer::singleShot(150, &app, [tabMgr, pubTab]() { tabMgr->setTabUrlForTesting(pubTab, QStringLiteral("https://moved.example/next")); });
                    QJsonObject const redirected = callDirect(QStringLiteral("wait"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("wait") },
                        { QStringLiteral("tab_id"), pubTab },
                        { QStringLiteral("ms"), 400 },
                    }, 4000);
                    bool const redirectOk = redirected.value(QStringLiteral("ok")).toBool()
                        && redirected.value(QStringLiteral("url")).toString().contains(QStringLiteral("moved.example"));

                    // (e) ...and to a name that answers loopback: still refused, never "pending".
                    QTimer::singleShot(150, &app, [tabMgr, pubTab]() { tabMgr->setTabUrlForTesting(pubTab, QStringLiteral("https://private.example/")); });
                    QJsonObject const toPrivate = callDirect(QStringLiteral("wait"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("wait") },
                        { QStringLiteral("tab_id"), pubTab },
                        { QStringLiteral("ms"), 400 },
                    }, 4000);
                    bool const privateRefused = toPrivate.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                        && toPrivate.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed");

                    // (f) close_tab and tabs never wait on DNS, even with a 1.2 s resolver.
                    int const userTab = tabMgr->createTabInWorkspace(pubSpaceId, agentAppUrl, false);
                    tabMgr->setTabUrlForTesting(userTab, QStringLiteral("https://slow-close.example/"));
                    QElapsedTimer quickClock;
                    quickClock.start();
                    QJsonObject const listed = callDirect(QStringLiteral("tabs"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("tabs") },
                        { QStringLiteral("space"), QStringLiteral("Automation") },
                    });
                    qint64 const tabsMs = quickClock.elapsed();
                    quickClock.restart();
                    QJsonObject const closed = callDirect(QStringLiteral("close_tab"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("close_tab") },
                        { QStringLiteral("tab_id"), userTab },
                    });
                    qint64 const closeMs = quickClock.elapsed();
                    bool const quickNoDns = listed.value(QStringLiteral("ok")).toBool() && tabsMs < 300
                        && closed.value(QStringLiteral("ok")).toBool() && closeMs < 300
                        && slowCloseLookups.load() == 0 && tabMgr->tabById(userTab) == nullptr;

                    if (pubTab >= 0) {
                        callDirect(QStringLiteral("close_tab"), QJsonObject {
                            { QStringLiteral("type"), QStringLiteral("close_tab") },
                            { QStringLiteral("tab_id"), pubTab },
                        });
                    }
                    Ravel::AuthReadPolicy::setHostResolverForTesting({});
                    bool const anyPending = isPending(ghost) || isPending(parkedOpen) || isPending(gated) || isPending(expired)
                        || isPending(redirected) || isPending(toPrivate);
                    bool const step13Ok = ghostTimedOut && ghostLookupDone && noGhostTab && parkedOpenOk && pubTabReady
                        && gatedOk && expiredOk && redirectOk && privateRefused && quickNoDns && !anyPending
                        && agentBridgeService.hostWaitCount() == 0;
                    reportStep(
                        QStringLiteral("13.live-tab-dns-off-gui-thread"),
                        step13Ok,
                        QStringLiteral("ghostTimeout=%1(%2ms) lookupDone=%3 noGhost=%4 parkedOpen=%5 tabReady=%6 gated=%7 expired=%8 redirect=%9 private=%10 quick=%11(tabs %12ms close %13ms dns=%14) pendingSeen=%15")
                            .arg(ghostTimedOut ? "true" : "false")
                            .arg(ghostAnswerMs)
                            .arg(ghostLookupDone ? "true" : "false")
                            .arg(noGhostTab ? "true" : "false")
                            .arg(parkedOpenOk ? "true" : "false")
                            .arg(pubTabReady ? "true" : "false")
                            .arg(gatedOk ? "true" : "false")
                            .arg(expiredOk ? "true" : "false")
                            .arg(redirectOk ? "true" : "false")
                            .arg(privateRefused ? "true" : "false")
                            .arg(quickNoDns ? "true" : "false")
                            .arg(tabsMs)
                            .arg(closeMs)
                            .arg(slowCloseLookups.load())
                            .arg(anyPending ? "true" : "false"));
                }

                // Check 14 (RAV-98 S1): click must never leak sensitive input values, getAttribute('value'),
                // or element innerText; name is omitted for sensitive fields and limited to the accessible label with a cap.
                {
                    QString const clickPocUrl = baseUrl + QStringLiteral("/agent-click-poc");
                    tabMgr->switchWorkspace(fullSpaceId);
                    int const clickPocTabId = tabMgr->createTabInWorkspace(fullSpaceId, clickPocUrl, true);
                    bool const pocLoaded = waitTabReady(clickPocTabId, QStringLiteral("/agent-click-poc"));
                    waitUntil([]() { return false; }, 100);

                    auto clickSel = [&](QString const& sel) {
                        return sendAutomationJson(QJsonObject {
                            { QStringLiteral("type"), QStringLiteral("click") },
                            { QStringLiteral("tab_id"), clickPocTabId },
                            { QStringLiteral("selector"), sel },
                        });
                    };

                    QJsonObject const clickPw = clickSel(QStringLiteral("#p"));
                    QJsonObject const clickCc = clickSel(QStringLiteral("#cc"));
                    QJsonObject const clickOtp = clickSel(QStringLiteral("#otp"));
                    QJsonObject const clickCsc = clickSel(QStringLiteral("#cc-custom"));
                    QJsonObject const clickPlainVal = clickSel(QStringLiteral("#plain-val"));
                    QJsonObject const clickLeakDiv = clickSel(QStringLiteral("#leak-div"));
                    QJsonObject const clickLabeled = clickSel(QStringLiteral("#labeled-input"));
                    QJsonObject const clickWrapped = clickSel(QStringLiteral("#wrap-input"));
                    QJsonObject const clickAria = clickSel(QStringLiteral("#aria-btn"));
                    QJsonObject const clickLongAria = clickSel(QStringLiteral("#long-aria-btn"));

                    QByteArray const sensitiveJoined = QJsonDocument(clickPw).toJson(QJsonDocument::Compact)
                        + QJsonDocument(clickCc).toJson(QJsonDocument::Compact)
                        + QJsonDocument(clickOtp).toJson(QJsonDocument::Compact)
                        + QJsonDocument(clickCsc).toJson(QJsonDocument::Compact);
                    bool const sensitiveNoName = clickPw.value(QStringLiteral("reason")).toString() == QStringLiteral("element_not_found")
                        && clickCc.value(QStringLiteral("reason")).toString() == QStringLiteral("element_not_found")
                        && clickOtp.value(QStringLiteral("reason")).toString() == QStringLiteral("element_not_found")
                        && clickCsc.value(QStringLiteral("reason")).toString() == QStringLiteral("element_not_found")
                        && !clickPw.contains(QStringLiteral("name"))
                        && !clickCc.contains(QStringLiteral("name"))
                        && !clickOtp.contains(QStringLiteral("name"))
                        && !clickCsc.contains(QStringLiteral("name"))
                        && !sensitiveJoined.contains("hunter2-SECRET")
                        && !sensitiveJoined.contains("4111111111111111")
                        && !sensitiveJoined.contains("123456")
                        && !sensitiveJoined.contains("987");

                    QByteArray const plainRaw = QJsonDocument(clickPlainVal).toJson(QJsonDocument::Compact);
                    QByteArray const divRaw = QJsonDocument(clickLeakDiv).toJson(QJsonDocument::Compact);
                    bool const noValueOrInnerText = clickPlainVal.value(QStringLiteral("ok")).toBool(false)
                        && !plainRaw.contains("PlainAttrValue999")
                        && clickLeakDiv.value(QStringLiteral("ok")).toBool(false)
                        && !divRaw.contains("INNER_TEXT_COOKIE_LEAK=1");

                    bool const labelOk = clickLabeled.value(QStringLiteral("ok")).toBool(false)
                        && clickLabeled.value(QStringLiteral("name")).toString() == QStringLiteral("Account Nickname")
                        && !QJsonDocument(clickLabeled).toJson(QJsonDocument::Compact).contains("DoNotReturnValue")
                        && clickWrapped.value(QStringLiteral("ok")).toBool(false)
                        && clickWrapped.value(QStringLiteral("name")).toString() == QStringLiteral("Wrap-OK")
                        && !QJsonDocument(clickWrapped).toJson(QJsonDocument::Compact).contains("DoNotReturnWrap")
                        && clickAria.value(QStringLiteral("ok")).toBool(false)
                        && clickAria.value(QStringLiteral("name")).toString() == QStringLiteral("Save changes")
                        && !QJsonDocument(clickAria).toJson(QJsonDocument::Compact).contains("Ignored innerText")
                        && clickLongAria.value(QStringLiteral("ok")).toBool(false)
                        && clickLongAria.value(QStringLiteral("name")).toString().size() <= 120
                        && clickLongAria.value(QStringLiteral("name")).toString().size() > 0;

                    tabMgr->closeTab(clickPocTabId);

                    bool const step14Ok = pocLoaded && sensitiveNoName && noValueOrInnerText && labelOk;
                    reportStep(
                        QStringLiteral("14.rav98-click-sensitive-redaction"),
                        step14Ok,
                        QStringLiteral("loaded=%1 sensNoName=%2 noValOrText=%3 labelOk=%4 pwName='%5' divName='%6' ariaName='%7' longLen=%8")
                            .arg(pocLoaded ? "true" : "false")
                            .arg(sensitiveNoName ? "true" : "false")
                            .arg(noValueOrInnerText ? "true" : "false")
                            .arg(labelOk ? "true" : "false")
                            .arg(clickPw.value(QStringLiteral("name")).toString())
                            .arg(clickLeakDiv.value(QStringLiteral("name")).toString())
                            .arg(clickAria.value(QStringLiteral("name")).toString())
                            .arg(clickLongAria.value(QStringLiteral("name")).toString().size()));
                }

                // Check 15 (RAV-98 S4): mutating agent commands with space and no tab_id must never
                // fall back onto an Essential tab (both when another tab exists and when only the Essential remains).
                {
                    QString const essSpaceId = tabMgr->createWorkspace(QStringLiteral("EssentialGuardSpace"));
                    config->setSpaceAutomationTrust(essSpaceId, QStringLiteral("full-control"));
                    config->setSpaceAutomationAllowAuth(essSpaceId, true);
                    config->addSpaceAutomationDomain(essSpaceId, QStringLiteral("127.0.0.1"));
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    tabMgr->switchWorkspace(essSpaceId);
                    int const essTabId = tabMgr->createTabInWorkspace(essSpaceId, agentAppUrl, true);
                    bool const essLoaded = waitTabReady(essTabId, QStringLiteral("/agent-app"));
                    tabMgr->setTabEssential(essTabId, true);
                    int const regTabId = tabMgr->createTabInWorkspace(essSpaceId, splitUrl, true);
                    bool const regLoaded = waitTabReady(regTabId, QStringLiteral("/agent-split"));
                    // Make the Essential tab active so activeTabId (and fallback paths) point at it.
                    tabMgr->activateTab(essTabId);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    QJsonObject const clickWithReg = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("click") },
                        { QStringLiteral("space"), QStringLiteral("EssentialGuardSpace") },
                        { QStringLiteral("selector"), QStringLiteral("body") },
                    });
                    bool const skippedEssentialWhenOtherExists = clickWithReg.value(QStringLiteral("ok")).toBool(false)
                        && clickWithReg.value(QStringLiteral("tab_id")).toInt(-1) == regTabId;

                    // PoC P4: close the only non-Essential tab in the Space, leaving only the active Essential.
                    tabMgr->closeTab(regTabId);
                    tabMgr->activateTab(essTabId);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    QJsonObject const clickOnlyEss = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("click") },
                        { QStringLiteral("space"), QStringLiteral("EssentialGuardSpace") },
                        { QStringLiteral("selector"), QStringLiteral("body") },
                    });
                    QJsonObject const keyOnlyEss = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("key") },
                        { QStringLiteral("space"), QStringLiteral("EssentialGuardSpace") },
                        { QStringLiteral("key"), QStringLiteral("Enter") },
                    });
                    QJsonObject const sleepOnlyEss = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("sleep_tab") },
                        { QStringLiteral("space"), QStringLiteral("EssentialGuardSpace") },
                    });
                    QJsonObject const navByIdEss = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("navigate") },
                        { QStringLiteral("tab_id"), essTabId },
                        { QStringLiteral("url"), splitUrl },
                    });
                    auto const* essAfter = tabMgr->tabById(essTabId);
                    bool const allRefused = clickOnlyEss.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                        && clickOnlyEss.value(QStringLiteral("reason")).toString() == QStringLiteral("essential_tab")
                        && keyOnlyEss.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                        && keyOnlyEss.value(QStringLiteral("reason")).toString() == QStringLiteral("essential_tab")
                        && sleepOnlyEss.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                        && sleepOnlyEss.value(QStringLiteral("reason")).toString() == QStringLiteral("essential_tab")
                        && navByIdEss.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                        && navByIdEss.value(QStringLiteral("reason")).toString() == QStringLiteral("essential_tab")
                        && essAfter && essAfter->isLoaded;

                    tabMgr->setTabEssential(essTabId, false);
                    tabMgr->closeTab(essTabId);
                    tabMgr->switchWorkspace(fullSpaceId);
                    tabMgr->deleteWorkspace(essSpaceId);

                    bool const step15Ok = essLoaded && regLoaded && skippedEssentialWhenOtherExists && allRefused;
                    reportStep(
                        QStringLiteral("15.rav98-essentials-protection"),
                        step15Ok,
                        QStringLiteral("loaded=%1/%2 skippedForReg=%3(tid=%4) click=%5 key=%6 sleep=%7 nav=%8 essLoaded=%9")
                            .arg(essLoaded ? "true" : "false")
                            .arg(regLoaded ? "true" : "false")
                            .arg(skippedEssentialWhenOtherExists ? "true" : "false")
                            .arg(clickWithReg.value(QStringLiteral("tab_id")).toInt(-1))
                            .arg(clickOnlyEss.value(QStringLiteral("reason")).toString(clickOnlyEss.value(QStringLiteral("status")).toString()))
                            .arg(keyOnlyEss.value(QStringLiteral("reason")).toString(keyOnlyEss.value(QStringLiteral("status")).toString()))
                            .arg(sleepOnlyEss.value(QStringLiteral("reason")).toString(sleepOnlyEss.value(QStringLiteral("status")).toString()))
                            .arg(navByIdEss.value(QStringLiteral("reason")).toString(navByIdEss.value(QStringLiteral("status")).toString()))
                            .arg((essAfter && essAfter->isLoaded) ? "true" : "false"));
                }

                // Check 16 (RAV-49 S2 / bugs 01a28d8d & 01a28da9): "Let agents read signed-in pages" off
                // keeps agents out of your logins everywhere while still allowing open-web browsing in
                // the Automation Space (logged-out sandboxed session), including live switch flips.
                {
                    QString const inboxUrl = baseUrl + QStringLiteral("/signed-in-inbox");
                    auto isAuthDenied = [](QJsonObject const& r) -> bool {
                        return !r.value(QStringLiteral("ok")).toBool(true)
                            && r.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                            && r.value(QStringLiteral("reason")).toString() == QStringLiteral("auth_not_allowed");
                    };
                    auto noSecretLeak = [](QJsonObject const& r) -> bool {
                        QByteArray const raw = QJsonDocument(r).toJson(QJsonDocument::Compact);
                        return !raw.contains("ravel42=shared")
                            && !raw.contains("Inbox of erik")
                            && !raw.contains("INBOX_SECRET_LOG")
                            && !r.contains(QStringLiteral("png_base64"));
                    };

                    // Ensure shared Personal jar holds ravel42=shared and open Erik's signed-in inbox tab.
                    tabMgr->switchWorkspace(personalId);
                    tabMgr->activateTab(personalTabId);
                    tabMgr->navigateActive(setSharedUrl);
                    waitTabReady(personalTabId, QStringLiteral("/set-cookie"));
                    tabMgr->navigateActive(inboxUrl);
                    bool const inboxLoaded = waitTabReady(personalTabId, QStringLiteral("/signed-in-inbox"));
                    waitUntil([&]() {
                        auto* v = tabMgr->webViewForTab(personalTabId);
                        return v && (!v->captureDisplayedFrameImage().isNull() || v->hasFrame());
                    }, 3000);
                    bool const personalInboxHasCookie = readCookiesViaJs(personalTabId).contains(QStringLiteral("ravel42=shared"));

                    // 16a. Bug 01a28da9: Read-only Personal Space with allow_agent_auth = false refuses
                    // every content command (read, snapshot, screenshot, console) and hides the tab in tabs.
                    config->setSpaceAutomationTrust(personalId, QStringLiteral("read-only"));
                    config->setSpaceLoginsMode(personalId, QStringLiteral("shared"));
                    config->setSpaceAutomationAllowAuth(personalId, false);
                    config->addSpaceAutomationDomain(personalId, QStringLiteral("127.0.0.1"));
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    QJsonObject const roPTabs = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("tabs") },
                        { QStringLiteral("space"), personalId },
                    });
                    QJsonObject const roPRead = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), personalTabId },
                    });
                    QJsonObject const roPSnap = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("snapshot") },
                        { QStringLiteral("tab_id"), personalTabId },
                    });
                    QJsonObject const roPShot = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("screenshot") },
                        { QStringLiteral("tab_id"), personalTabId },
                    });
                    QJsonObject const roPConsole = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("console") },
                        { QStringLiteral("tab_id"), personalTabId },
                    });
                    QJsonObject const roPClick = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("click") },
                        { QStringLiteral("tab_id"), personalTabId },
                        { QStringLiteral("selector"), QStringLiteral("#c") },
                    });
                    QJsonObject const roPWait = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("wait") },
                        { QStringLiteral("tab_id"), personalTabId },
                        { QStringLiteral("text"), QStringLiteral("ravel42=shared") },
                        { QStringLiteral("timeout_ms"), 500 },
                    });
                    bool const roPersonalBlocked = roPTabs.value(QStringLiteral("ok")).toBool(false)
                        && roPTabs.value(QStringLiteral("tabs")).toArray().isEmpty()
                        && noSecretLeak(roPTabs)
                        && isAuthDenied(roPRead) && noSecretLeak(roPRead)
                        && isAuthDenied(roPSnap) && noSecretLeak(roPSnap)
                        && isAuthDenied(roPShot) && noSecretLeak(roPShot)
                        && isAuthDenied(roPConsole) && noSecretLeak(roPConsole)
                        && roPClick.value(QStringLiteral("reason")).toString() == QStringLiteral("read_only_violation")
                        && roPWait.value(QStringLiteral("reason")).toString() == QStringLiteral("read_only_violation");

                    // 16b. Full-control shared-login Space with allow_agent_auth = false (P2 shared tab):
                    // EVERY content/interactive command + open_tab/split/navigate is refused with auth_not_allowed.
                    config->setSpaceAutomationTrust(personalId, QStringLiteral("full-control"));
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    QJsonObject const fcTabs = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("tabs") },
                        { QStringLiteral("space"), personalId },
                    });
                    QJsonObject const fcRead = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), personalTabId },
                    });
                    QJsonObject const fcSnap = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("snapshot") },
                        { QStringLiteral("tab_id"), personalTabId },
                    });
                    QJsonObject const fcShot = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("screenshot") },
                        { QStringLiteral("tab_id"), personalTabId },
                    });
                    QJsonObject const fcConsole = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("console") },
                        { QStringLiteral("tab_id"), personalTabId },
                    });
                    QJsonObject const fcClick = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("click") },
                        { QStringLiteral("tab_id"), personalTabId },
                        { QStringLiteral("selector"), QStringLiteral("#c") },
                    });
                    QJsonObject const fcFill = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("fill") },
                        { QStringLiteral("tab_id"), personalTabId },
                        { QStringLiteral("selector"), QStringLiteral("#note") },
                        { QStringLiteral("value"), QStringLiteral("blocked") },
                    });
                    QJsonObject const fcType = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("type") },
                        { QStringLiteral("tab_id"), personalTabId },
                        { QStringLiteral("text"), QStringLiteral("x") },
                    });
                    QJsonObject const fcKey = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("key") },
                        { QStringLiteral("tab_id"), personalTabId },
                        { QStringLiteral("key"), QStringLiteral("Enter") },
                    });
                    QJsonObject const fcWaitText = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("wait") },
                        { QStringLiteral("tab_id"), personalTabId },
                        { QStringLiteral("text"), QStringLiteral("ravel42=shared") },
                        { QStringLiteral("timeout_ms"), 500 },
                    });
                    QJsonObject const fcWaitSel = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("wait") },
                        { QStringLiteral("tab_id"), personalTabId },
                        { QStringLiteral("selector"), QStringLiteral("#c") },
                        { QStringLiteral("timeout_ms"), 500 },
                    });
                    QJsonObject const fcWaitMs = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("wait") },
                        { QStringLiteral("tab_id"), personalTabId },
                        { QStringLiteral("ms"), 20 },
                    });
                    QJsonObject const fcNav = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("navigate") },
                        { QStringLiteral("tab_id"), personalTabId },
                        { QStringLiteral("url"), echoCookieUrl },
                    });
                    int const personalTabCountBefore = tabMgr->workspaceTabCount(personalId);
                    QJsonObject const fcOpen = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), personalId },
                        { QStringLiteral("url"), inboxUrl },
                    });
                    QJsonObject const fcSplit = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("split") },
                        { QStringLiteral("space"), personalId },
                        { QStringLiteral("tab_id"), personalTabId },
                        { QStringLiteral("url"), inboxUrl },
                    });
                    bool const fcSharedAllRefused = fcTabs.value(QStringLiteral("ok")).toBool(false)
                        && fcTabs.value(QStringLiteral("tabs")).toArray().isEmpty()
                        && noSecretLeak(fcTabs)
                        && isAuthDenied(fcRead) && noSecretLeak(fcRead)
                        && isAuthDenied(fcSnap) && noSecretLeak(fcSnap)
                        && isAuthDenied(fcShot) && noSecretLeak(fcShot)
                        && isAuthDenied(fcConsole) && noSecretLeak(fcConsole)
                        && isAuthDenied(fcClick) && noSecretLeak(fcClick)
                        && isAuthDenied(fcFill) && noSecretLeak(fcFill)
                        && isAuthDenied(fcType) && noSecretLeak(fcType)
                        && isAuthDenied(fcKey) && noSecretLeak(fcKey)
                        && isAuthDenied(fcWaitText) && noSecretLeak(fcWaitText)
                        && isAuthDenied(fcWaitSel) && noSecretLeak(fcWaitSel)
                        && isAuthDenied(fcWaitMs) && noSecretLeak(fcWaitMs)
                        && isAuthDenied(fcNav) && noSecretLeak(fcNav)
                        && isAuthDenied(fcOpen)
                        && isAuthDenied(fcSplit)
                        && tabMgr->workspaceTabCount(personalId) == personalTabCountBefore;

                    // Restore Personal Space back to trust=off.
                    config->setSpaceAutomationTrust(personalId, QStringLiteral("off"));

                    // 16c. Automation Space with logins=shared, allow_agent_auth=false, web=public:
                    // - RAV-130: a tab the person opens there uses the agents' own logins too, never the
                    //   person's, so agents may read it and it shows nothing of theirs.
                    // - Agent-opened tab opens directly in a logged-out sandboxed session (no shared cookies),
                    //   and full browsing (open_tab, read, snapshot, screenshot, console, fill, type, click,
                    //   key, wait, split, public host) works cleanly!
                    tabMgr->clearSandbox();
                    config->setSpaceAutomationTrust(autoId, QStringLiteral("full-control"));
                    config->setSpaceLoginsMode(autoId, QStringLiteral("shared"));
                    config->setSpaceAutomationAllowAuth(autoId, false);
                    config->setSpaceWebMode(autoId, QStringLiteral("public"));
                    config->addSpaceAutomationDomain(autoId, QStringLiteral("127.0.0.1"));
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    int const userAutoTab = tabMgr->createTabInWorkspace(autoId, inboxUrl, false);
                    waitTabReady(userAutoTab, QStringLiteral("/signed-in-inbox"));
                    QJsonObject const userAutoRead = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), userAutoTab },
                    });
                    QJsonObject const userAutoSnap = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("snapshot") },
                        { QStringLiteral("tab_id"), userAutoTab },
                    });
                    QJsonObject const userAutoShot = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("screenshot") },
                        { QStringLiteral("tab_id"), userAutoTab },
                    });
                    QJsonObject const userAutoClick = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("click") },
                        { QStringLiteral("tab_id"), userAutoTab },
                        { QStringLiteral("selector"), QStringLiteral("#c") },
                    });
                    // The page's own words are the same for everyone, so the person's cookie is what would tell.
                    auto noPersonCookie = [](QJsonObject const& response) {
                        return !QJsonDocument(response).toJson(QJsonDocument::Compact).contains("ravel42=shared");
                    };
                    auto* userAutoView = tabMgr->webViewForTab(userAutoTab);
                    bool const userAutoTabSeparate = userAutoView && userAutoView->privateSession() && userAutoView->isPageViewPrivate()
                        && !readCookiesViaJs(userAutoTab).contains(QStringLiteral("ravel42=shared"))
                        && userAutoRead.value(QStringLiteral("ok")).toBool(false) && noPersonCookie(userAutoRead)
                        && userAutoSnap.value(QStringLiteral("ok")).toBool(false) && noPersonCookie(userAutoSnap)
                        && userAutoShot.value(QStringLiteral("ok")).toBool(false)
                        && noPersonCookie(userAutoClick);
                    if (!userAutoTabSeparate) {
                        std::cerr << "ravel-shell: verify-agent-bridge 16c person's tab: private=" << (userAutoView && userAutoView->privateSession())
                                  << " pagePrivate=" << (userAutoView && userAutoView->isPageViewPrivate())
                                  << " sharedCookie=" << readCookiesViaJs(userAutoTab).contains(QStringLiteral("ravel42=shared"));
                        for (auto const& response : { userAutoRead, userAutoSnap, userAutoShot, userAutoClick })
                            std::cerr << " [ok=" << response.value(QStringLiteral("ok")).toBool(false)
                                      << " reason=" << response.value(QStringLiteral("reason")).toString().toStdString()
                                      << " error=" << response.value(QStringLiteral("error")).toString().toStdString()
                                      << " leak=" << !noPersonCookie(response) << "]";
                        std::cerr << '\n';
                    }

                    QJsonObject const autoOffOpen = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), inboxUrl },
                    });
                    int const autoOffTab = autoOffOpen.value(QStringLiteral("tab_id")).toInt(-1);
                    bool const autoOffLoaded = autoOffTab >= 0 && waitTabReady(autoOffTab, QStringLiteral("/signed-in-inbox"));
                    waitUntil([]() { return false; }, 100);
                    auto* autoOffView = tabMgr->webViewForTab(autoOffTab);
                    bool const autoOffIsPrivate = autoOffOpen.value(QStringLiteral("ok")).toBool(false)
                        && autoOffOpen.value(QStringLiteral("logins")).toString() == QStringLiteral("own")
                        && autoOffView && autoOffView->privateSession() && autoOffView->isPageViewPrivate()
                        && !readCookiesViaJs(autoOffTab).contains(QStringLiteral("ravel42=shared"));

                    QJsonObject const autoOffTabs = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("tabs") },
                        { QStringLiteral("space"), QStringLiteral("Automation") },
                    });
                    bool autoOffListedBoth = false;
                    if (autoOffTabs.value(QStringLiteral("ok")).toBool(false)) {
                        QJsonArray const arr = autoOffTabs.value(QStringLiteral("tabs")).toArray();
                        bool sawAgent = false;
                        bool sawUser = false;
                        for (QJsonValue const& v : arr) {
                            QJsonObject const it = v.toObject();
                            int const tid = it.value(QStringLiteral("tab_id")).toInt(-1);
                            if (tid == autoOffTab && it.value(QStringLiteral("logins")).toString() == QStringLiteral("own"))
                                sawAgent = true;
                            if (tid == userAutoTab)
                                sawUser = true;
                        }
                        autoOffListedBoth = sawAgent && sawUser;
                    }

                    QJsonObject const autoOffRead = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), autoOffTab },
                    });
                    QJsonObject const autoOffSnap = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("snapshot") },
                        { QStringLiteral("tab_id"), autoOffTab },
                    });
                    QJsonObject const autoOffShot = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("screenshot") },
                        { QStringLiteral("tab_id"), autoOffTab },
                    });
                    QJsonObject const autoOffConsole = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("console") },
                        { QStringLiteral("tab_id"), autoOffTab },
                    });
                    QJsonObject const autoOffFill = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("fill") },
                        { QStringLiteral("tab_id"), autoOffTab },
                        { QStringLiteral("selector"), QStringLiteral("#note") },
                        { QStringLiteral("value"), QStringLiteral("public-ok") },
                    });
                    QJsonObject const autoOffType = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("type") },
                        { QStringLiteral("tab_id"), autoOffTab },
                        { QStringLiteral("text"), QStringLiteral("!") },
                    });
                    QJsonObject const autoOffClick = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("click") },
                        { QStringLiteral("tab_id"), autoOffTab },
                        { QStringLiteral("selector"), QStringLiteral("#c") },
                    });
                    QJsonObject const autoOffWait = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("wait") },
                        { QStringLiteral("tab_id"), autoOffTab },
                        { QStringLiteral("text"), QStringLiteral("clicked:public-ok!") },
                        { QStringLiteral("timeout_ms"), 2000 },
                    });
                    QJsonObject const autoOffKey = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("key") },
                        { QStringLiteral("tab_id"), autoOffTab },
                        { QStringLiteral("key"), QStringLiteral("Enter") },
                    });
                    QByteArray const autoOffJoined = QJsonDocument(autoOffRead).toJson(QJsonDocument::Compact)
                        + QJsonDocument(autoOffSnap).toJson(QJsonDocument::Compact)
                        + QJsonDocument(autoOffConsole).toJson(QJsonDocument::Compact)
                        + QJsonDocument(autoOffClick).toJson(QJsonDocument::Compact);
                    bool const autoOffPublicWorks = autoOffRead.value(QStringLiteral("ok")).toBool(false)
                        && autoOffRead.value(QStringLiteral("logins")).toString() == QStringLiteral("own")
                        && autoOffSnap.value(QStringLiteral("ok")).toBool(false)
                        && autoOffShot.value(QStringLiteral("ok")).toBool(false)
                        && !autoOffShot.value(QStringLiteral("png_base64")).toString().isEmpty()
                        && autoOffConsole.value(QStringLiteral("ok")).toBool(false)
                        && autoOffFill.value(QStringLiteral("ok")).toBool(false)
                        && autoOffType.value(QStringLiteral("ok")).toBool(false)
                        && autoOffClick.value(QStringLiteral("ok")).toBool(false)
                        && autoOffClick.value(QStringLiteral("name")).toString() == QStringLiteral("logged-out-public")
                        && autoOffWait.value(QStringLiteral("ok")).toBool(false)
                        && autoOffKey.value(QStringLiteral("ok")).toBool(false)
                        && !autoOffJoined.contains("ravel42=shared");

                    // Split in Automation Space with allow_agent_auth=false also opens logged-out private pane.
                    QJsonObject const autoOffSplit = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("split") },
                        { QStringLiteral("tab_id"), autoOffTab },
                        { QStringLiteral("url"), echoCookieUrl },
                    });
                    int const autoOffSplitTab = autoOffSplit.value(QStringLiteral("tab_id")).toInt(-1);
                    bool const autoOffSplitOk = autoOffSplit.value(QStringLiteral("ok")).toBool(false)
                        && autoOffSplitTab >= 0
                        && waitTabReady(autoOffSplitTab, QStringLiteral("/echo-cookie"))
                        && tabMgr->webViewForTab(autoOffSplitTab)
                        && tabMgr->webViewForTab(autoOffSplitTab)->isPageViewPrivate()
                        && !readCookiesViaJs(autoOffSplitTab).contains(QStringLiteral("ravel42=shared"));

                    // Public host with web=public works in Automation Space even with logins=shared, allow_agent_auth=false.
                    Ravel::AuthReadPolicy::setHostResolverForTesting([](QString const&) -> std::optional<std::vector<Ravel::AuthReadPolicy::ResolvedAddress>> {
                        Ravel::AuthReadPolicy::ResolvedAddress a;
                        a.v4 = 0x5db8d822u;
                        return std::vector<Ravel::AuthReadPolicy::ResolvedAddress> { a };
                    });
                    QJsonObject const autoOffPublicHostOpen = callDirect(QStringLiteral("open_tab"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), QStringLiteral("https://public-off-test.example/") },
                    }, 3000);
                    int const pubHostTab = autoOffPublicHostOpen.value(QStringLiteral("tab_id")).toInt(-1);
                    bool const autoOffPublicHostOk = autoOffPublicHostOpen.value(QStringLiteral("ok")).toBool(false)
                        && autoOffPublicHostOpen.value(QStringLiteral("logins")).toString() == QStringLiteral("own")
                        && pubHostTab >= 0
                        && tabMgr->isTabInSandboxedSpace(pubHostTab);
                    if (pubHostTab >= 0)
                        tabMgr->closeTab(pubHostTab);
                    Ravel::AuthReadPolicy::setHostResolverForTesting({});

                    // 16d. Both switches must discard the old session before an explicit wake.
                    quint64 const navGenBeforeOn = autoOffView ? autoOffView->navigationGeneration() : 0;
                    config->setSpaceAutomationAllowAuth(autoId, true);
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                    bool const flippedToShared = wakeAfterLoginChange(autoOffTab, navGenBeforeOn, false, inboxUrl)
                        && readCookiesViaJs(autoOffTab).contains(QStringLiteral("ravel42=shared"));

                    QJsonObject flipWaitCancelled;
                    bool flipWaitDone = false;
                    agentBridgeService.handleCommand(
                        QStringLiteral("wait"),
                        QJsonObject {
                            { QStringLiteral("type"), QStringLiteral("wait") },
                            { QStringLiteral("tab_id"), autoOffTab },
                            { QStringLiteral("selector"), QStringLiteral("#never-appears-flip") },
                            { QStringLiteral("timeout_ms"), 5000 },
                        },
                        [&](QJsonObject const& r) {
                            flipWaitCancelled = r;
                            flipWaitDone = true;
                        });
                    waitUntil([]() { return false; }, 60);
                    bool const flipWaitPending = !flipWaitDone;
                    auto* viewBeforeOff = tabMgr->webViewForTab(autoOffTab);
                    quint64 const navGenBeforeOff = viewBeforeOff ? viewBeforeOff->navigationGeneration() : 0;
                    config->setSpaceAutomationAllowAuth(autoId, false);
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
                    waitUntil([&]() { return flipWaitDone; }, 1500);
                    bool const wokePrivate = wakeAfterLoginChange(autoOffTab, navGenBeforeOff, true, inboxUrl);
                    bool const flippedBackToPrivate = flipWaitPending && flipWaitDone && isAuthDenied(flipWaitCancelled)
                        && noSecretLeak(flipWaitCancelled) && wokePrivate
                        && !readCookiesViaJs(autoOffTab).contains(QStringLiteral("ravel42=shared"));
                    if (!flippedBackToPrivate)
                        std::cerr << "16d wokePrivate=" << wokePrivate << " cancellation="
                                  << flipWaitCancelled.value("reason").toString().toStdString() << '\n';

                    if (autoOffSplitTab >= 0)
                        tabMgr->closeTab(autoOffSplitTab);
                    if (autoOffTab >= 0)
                        tabMgr->closeTab(autoOffTab);
                    if (userAutoTab >= 0)
                        tabMgr->closeTab(userAutoTab);

                    // 16e. Status reports "own" / "shared" / "sandboxed", and switching Personal Space
                    // from Share saved logins to Off immediately cancels an in-flight op and refuses reads.
                    config->setSpaceAutomationAllowAuth(autoId, false);
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    QJsonObject const statusOff = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("status") } });
                    bool const statusOffOk = statusOff.value(QStringLiteral("spaces")).toObject()
                        .value(autoId).toObject().value(QStringLiteral("logins")).toString() == QStringLiteral("own");
                    config->setSpaceLoginsMode(autoId, QStringLiteral("sandboxed"));
                    config->flushPendingWrites();
                    QJsonObject const statusSandbox = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("status") } });
                    bool const statusSandboxOk = statusSandbox.value(QStringLiteral("spaces")).toObject()
                        .value(autoId).toObject().value(QStringLiteral("logins")).toString() == QStringLiteral("sandboxed");
                    config->setSpaceLoginsMode(autoId, QStringLiteral("shared"));
                    config->setSpaceAutomationAllowAuth(autoId, true);
                    config->flushPendingWrites();
                    QJsonObject const statusShared = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("status") } });
                    bool const statusSharedOk = statusShared.value(QStringLiteral("spaces")).toObject()
                        .value(autoId).toObject().value(QStringLiteral("logins")).toString() == QStringLiteral("shared");

                    config->setSpaceAutomationTrust(personalId, QStringLiteral("full-control"));
                    config->setSpaceLoginsMode(personalId, QStringLiteral("shared"));
                    config->setSpaceAutomationAllowAuth(personalId, true);
                    config->addSpaceAutomationDomain(personalId, QStringLiteral("127.0.0.1"));
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    QJsonObject const personalReadAllowed = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), personalTabId },
                    });
                    bool const personalSharedReadOk = personalReadAllowed.value(QStringLiteral("ok")).toBool(false)
                        && personalReadAllowed.value(QStringLiteral("logins")).toString() == QStringLiteral("shared")
                        && QJsonDocument(personalReadAllowed).toJson(QJsonDocument::Compact).contains("ravel42=shared");
                    QJsonObject personalFlipWaitCancelled;
                    bool personalFlipWaitDone = false;
                    agentBridgeService.handleCommand(
                        QStringLiteral("wait"),
                        QJsonObject {
                            { QStringLiteral("type"), QStringLiteral("wait") },
                            { QStringLiteral("tab_id"), personalTabId },
                            { QStringLiteral("selector"), QStringLiteral("#never-appears-personal-off") },
                            { QStringLiteral("timeout_ms"), 5000 },
                        },
                        [&](QJsonObject const& r) {
                            personalFlipWaitCancelled = r;
                            personalFlipWaitDone = true;
                        });
                    waitUntil([]() { return false; }, 60);
                    config->setSpaceAutomationAllowAuth(personalId, false);
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    waitUntil([&]() { return personalFlipWaitDone; }, 1500);
                    QJsonObject const personalReadAfterOff = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), personalTabId },
                    });
                    QJsonObject const personalStatusAfterOff = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("status") } });
                    bool const personalOffImmediateOk = personalSharedReadOk
                        && personalFlipWaitDone
                        && isAuthDenied(personalFlipWaitCancelled)
                        && isAuthDenied(personalReadAfterOff)
                        && noSecretLeak(personalReadAfterOff)
                        && personalStatusAfterOff.value(QStringLiteral("spaces")).toObject()
                            .value(personalId).toObject().value(QStringLiteral("logins")).toString() == QStringLiteral("off");
                    config->setSpaceAutomationTrust(personalId, QStringLiteral("off"));
                    config->setSpaceWebMode(autoId, QStringLiteral("allowed-only"));
                    config->setSpaceAutomationAllowAuth(autoId, true);
                    config->flushPendingWrites();

                    bool const step16Ok = inboxLoaded && personalInboxHasCookie
                        && roPersonalBlocked && fcSharedAllRefused
                        && userAutoTabSeparate && autoOffLoaded && autoOffIsPrivate
                        && autoOffListedBoth && autoOffPublicWorks && autoOffSplitOk
                        && autoOffPublicHostOk && flippedToShared && flippedBackToPrivate
                        && statusOffOk && statusSandboxOk && statusSharedOk && personalOffImmediateOk;
                    reportStep(
                        QStringLiteral("16.rav49-signed-in-off-automation-and-p2"),
                        step16Ok,
                        QStringLiteral("inbox=%1/%2 roPersonal=%3 fcShared=%4 userAuto=%5 autoOffPriv=%6 list=%7 pubWork=%8 split=%9 pubHost=%10 flipOn=%11 flipOff=%12 status=%13/%14/%15 persOff=%16")
                            .arg(inboxLoaded ? "true" : "false")
                            .arg(personalInboxHasCookie ? "true" : "false")
                            .arg(roPersonalBlocked ? "true" : "false")
                            .arg(fcSharedAllRefused ? "true" : "false")
                            .arg(userAutoTabSeparate ? "true" : "false")
                            .arg(autoOffIsPrivate ? "true" : "false")
                            .arg(autoOffListedBoth ? "true" : "false")
                            .arg(autoOffPublicWorks ? "true" : "false")
                            .arg(autoOffSplitOk ? "true" : "false")
                            .arg(autoOffPublicHostOk ? "true" : "false")
                            .arg(flippedToShared ? "true" : "false")
                            .arg(flippedBackToPrivate ? "true" : "false")
                            .arg(statusOffOk ? "true" : "false")
                            .arg(statusSandboxOk ? "true" : "false")
                            .arg(statusSharedOk ? "true" : "false")
                            .arg(personalOffImmediateOk ? "true" : "false"));
                }

                // Check 17 (RAV-127): Essentials are hard-denied for every agent command (read or
                // full control), omitted from tabs lists (loaded or unloaded), never have console
                // capture enabled, and cancel in-flight ops on promotion — whatever a Space allows.
                {
                    QString const inboxUrl = baseUrl + QStringLiteral("/signed-in-inbox");
                    auto isEssentialDenied = [](QJsonObject const& r) -> bool {
                        if (r.value(QStringLiteral("ok")).toBool(true))
                            return false;
                        if (r.value(QStringLiteral("status")).toString() != QStringLiteral("denied"))
                            return false;
                        if (r.value(QStringLiteral("reason")).toString() != QStringLiteral("essential_tab"))
                            return false;
                        if (r.value(QStringLiteral("message")).toString() != QStringLiteral("Essentials and Mini Ravel pages can't be used by agents."))
                            return false;
                        for (QString const& key : {
                                 QStringLiteral("space"),
                                 QStringLiteral("url"),
                                 QStringLiteral("png_base64"),
                                 QStringLiteral("text"),
                                 QStringLiteral("markdown"),
                                 QStringLiteral("entries"),
                                 QStringLiteral("elements"),
                                 QStringLiteral("downloads_blocked"),
                             }) {
                            if (r.contains(key))
                                return false;
                        }
                        QByteArray const raw = QJsonDocument(r).toJson(QJsonDocument::Compact);
                        return !raw.contains("Inbox of erik")
                            && !raw.contains("ravel42=shared")
                            && !raw.contains("INBOX_SECRET_LOG")
                            && !raw.contains("Personal")
                            && !raw.contains("Automation");
                    };
                    auto listContainsTab = [](QJsonObject const& tabsResp, int tabId) -> bool {
                        for (QJsonValue const& v : tabsResp.value(QStringLiteral("tabs")).toArray()) {
                            if (v.toObject().value(QStringLiteral("tab_id")).toInt(-1) == tabId)
                                return true;
                        }
                        return false;
                    };
                    auto noInboxLeak = [](QJsonObject const& r) -> bool {
                        QByteArray const raw = QJsonDocument(r).toJson(QJsonDocument::Compact);
                        return !raw.contains("Inbox of erik")
                            && !raw.contains("ravel42=shared")
                            && !raw.contains("INBOX_SECRET_LOG");
                    };

                    // Move personalTabId off /signed-in-inbox so only the test Essentials hold that title.
                    tabMgr->switchWorkspace(personalId);
                    tabMgr->activateTab(personalTabId);
                    tabMgr->navigateActive(personalUrl);
                    bool const personalBack = waitTabReady(personalTabId, QStringLiteral("/personal"));

                    // A belongs to Personal. B and C start in Automation and cross into a
                    // shared Space on confirmation. Wake only B, leaving C discarded.
                    int const essPersonalId = tabMgr->createTabInWorkspace(personalId, inboxUrl, true);
                    bool const essPersonalLoaded = waitTabReady(essPersonalId, QStringLiteral("/signed-in-inbox"));
                    waitUntil([&]() {
                        auto* v = tabMgr->webViewForTab(essPersonalId);
                        return v && (!v->captureDisplayedFrameImage().isNull() || v->hasFrame());
                    }, 3000);
                    tabMgr->setTabEssential(essPersonalId, true);

                    config->setSpaceAutomationTrust(autoId, QStringLiteral("full-control"));
                    config->setSpaceLoginsMode(autoId, QStringLiteral("shared"));
                    config->setSpaceAutomationAllowAuth(autoId, true);
                    config->addSpaceAutomationDomain(autoId, QStringLiteral("127.0.0.1"));
                    config->setSpaceAutomationTrust(personalId, QStringLiteral("off"));
                    config->setSpaceAutomationAllowAuth(personalId, false);
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    QString const guardId = tabMgr->createWorkspace(QStringLiteral("Shared Essentials"));
                    config->setSpaceAutomationTrust(guardId, QStringLiteral("read-only"));
                    config->setSpaceAutomationAllowAuth(guardId, true);
                    config->addSpaceAutomationDomain(guardId, QStringLiteral("127.0.0.1"));
                    config->flushPendingWrites();
                    tabMgr->switchWorkspace(guardId);
                    auto promoteFromAutomation = [&]() {
                        int const tid = tabMgr->createTabInWorkspace(autoId, inboxUrl, false);
                        if (!waitTabReady(tid, inboxUrl))
                            return -1;
                        tabMgr->setTabEssential(tid, true, /*confirmBoundary=*/true);
                        auto const* tab = tabMgr->tabById(tid);
                        return tab && tab->isEssential && tab->workspaceId == guardId && discardedAtBoundary(tid) ? tid : -1;
                    };
                    int const essAutoId = promoteFromAutomation();
                    int const essAutoUnloadedId = promoteFromAutomation();
                    bool const essAutoReallyUnloaded = essAutoUnloadedId >= 0 && discardedAtBoundary(essAutoUnloadedId);

                    // Even when Automation shares logins, it cannot display a shared Essential.
                    config->setSpaceAutomationTrust(autoId, QStringLiteral("read-only"));
                    config->flushPendingWrites();
                    tabMgr->switchWorkspace(autoId);
                    bool const hiddenInAutomation = !tabMgr->activateTab(essAutoId)
                        && !tabMgr->activateTab(essPersonalId) && discardedAtBoundary(essAutoId);

                    // 17a — K2 L2: read-only, signed-in access, Personal off. Exercise implicit
                    // selection in B's actual Space, where an Essential can be active.
                    tabMgr->switchWorkspace(guardId);
                    bool const essAutoLoaded = hiddenInAutomation && tabMgr->activateTab(essAutoId)
                        && waitTabReady(essAutoId, inboxUrl)
                        && readCookiesViaJs(essAutoId).contains(QStringLiteral("ravel42=shared"));
                    int const normalTabId = tabMgr->createTabInWorkspace(guardId, splitUrl, false);
                    bool const normalLoaded = waitTabReady(normalTabId, QStringLiteral("/agent-split"));

                    QJsonObject const k2Read = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("read") }, { QStringLiteral("tab_id"), essAutoId } });
                    QJsonObject const k2Snap = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("snapshot") }, { QStringLiteral("tab_id"), essAutoId } });
                    QJsonObject const k2Shot = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("screenshot") }, { QStringLiteral("tab_id"), essAutoId } });
                    QJsonObject const k2Con = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("console") }, { QStringLiteral("tab_id"), essAutoId } });
                    QJsonObject const k2Wait = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("wait") }, { QStringLiteral("tab_id"), essAutoId }, { QStringLiteral("selector"), QStringLiteral("#c") }, { QStringLiteral("timeout_ms"), 500 } });
                    QJsonObject const k2Click = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("click") }, { QStringLiteral("tab_id"), essAutoId }, { QStringLiteral("selector"), QStringLiteral("#c") } });
                    QJsonObject const k2Close = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("close_tab") }, { QStringLiteral("tab_id"), essAutoId } });
                    QJsonObject const k2Split = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("split") }, { QStringLiteral("tab_id"), essAutoId }, { QStringLiteral("url"), splitUrl } });
                    QJsonObject const k2Sleep = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("sleep_tab") }, { QStringLiteral("tab_id"), essAutoId } });
                    QJsonObject const k2Nav = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("navigate") }, { QStringLiteral("tab_id"), essAutoId }, { QStringLiteral("url"), splitUrl } });

                    QJsonObject const k2EssPersonalNoSpace = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("read") }, { QStringLiteral("tab_id"), essPersonalId } });
                    QJsonObject const k2EssPersonalAutoSpace = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("read") }, { QStringLiteral("tab_id"), essPersonalId }, { QStringLiteral("space"), QStringLiteral("automation") } });
                    QJsonObject const k2UnloadedRead = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("read") }, { QStringLiteral("tab_id"), essAutoUnloadedId } });
                    bool const unloadedStayedUnloaded = tabMgr->tabById(essAutoUnloadedId) && !tabMgr->tabById(essAutoUnloadedId)->isLoaded;
                    bool const k2ExplicitOk = isEssentialDenied(k2Read) && isEssentialDenied(k2Snap) && isEssentialDenied(k2Shot)
                        && isEssentialDenied(k2Con) && isEssentialDenied(k2Wait) && isEssentialDenied(k2Click)
                        && isEssentialDenied(k2Close) && isEssentialDenied(k2Split) && isEssentialDenied(k2Sleep)
                        && isEssentialDenied(k2Nav) && isEssentialDenied(k2EssPersonalNoSpace)
                        && isEssentialDenied(k2EssPersonalAutoSpace) && isEssentialDenied(k2UnloadedRead)
                        && unloadedStayedUnloaded && tabMgr->tabById(essAutoId) && tabMgr->tabById(essAutoId)->isLoaded;

                    QJsonObject const k2TabsAll = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("tabs") } });
                    QJsonObject const k2TabsGuard = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("tabs") }, { QStringLiteral("space"), guardId } });
                    bool const k2TabsOk = k2TabsAll.value(QStringLiteral("ok")).toBool(false)
                        && listContainsTab(k2TabsAll, normalTabId)
                        && !listContainsTab(k2TabsAll, essPersonalId)
                        && !listContainsTab(k2TabsAll, essAutoId)
                        && !listContainsTab(k2TabsAll, essAutoUnloadedId)
                        && noInboxLeak(k2TabsAll)
                        && k2TabsGuard.value(QStringLiteral("ok")).toBool(false)
                        && listContainsTab(k2TabsGuard, normalTabId)
                        && !listContainsTab(k2TabsGuard, essPersonalId)
                        && !listContainsTab(k2TabsGuard, essAutoId)
                        && !listContainsTab(k2TabsGuard, essAutoUnloadedId)
                        && noInboxLeak(k2TabsGuard);

                    // Default resolution skips Essential B and picks normalTabId.
                    QJsonObject const k2DefRead = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("read") }, { QStringLiteral("auth"), true } });
                    QJsonObject const k2DefReadGuard = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("read") }, { QStringLiteral("auth"), true }, { QStringLiteral("space"), guardId } });
                    QJsonObject const k2DefSnap = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("snapshot") } });
                    QJsonObject const k2DefSnapGuard = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("snapshot") }, { QStringLiteral("space"), guardId } });
                    bool const k2FallbackToNormalOk = k2DefRead.value(QStringLiteral("ok")).toBool(false)
                        && k2DefRead.value(QStringLiteral("tab_id")).toInt(-1) == normalTabId
                        && noInboxLeak(k2DefRead)
                        && k2DefReadGuard.value(QStringLiteral("ok")).toBool(false)
                        && k2DefReadGuard.value(QStringLiteral("tab_id")).toInt(-1) == normalTabId
                        && noInboxLeak(k2DefReadGuard)
                        && k2DefSnap.value(QStringLiteral("ok")).toBool(false)
                        && k2DefSnap.value(QStringLiteral("tab_id")).toInt(-1) == normalTabId
                        && k2DefSnapGuard.value(QStringLiteral("ok")).toBool(false)
                        && k2DefSnapGuard.value(QStringLiteral("tab_id")).toInt(-1) == normalTabId;

                    // Close normal tab so only Essentials remain in the shared Space -> default resolution refuses with essential_tab.
                    tabMgr->closeTab(normalTabId);
                    tabMgr->activateTab(essAutoId);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    QJsonObject const k2OnlyRead = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("read") }, { QStringLiteral("auth"), true } });
                    QJsonObject const k2OnlyReadGuard = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("read") }, { QStringLiteral("auth"), true }, { QStringLiteral("space"), guardId } });
                    QJsonObject const k2OnlySnap = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("snapshot") } });
                    QJsonObject const k2OnlySnapGuard = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("snapshot") }, { QStringLiteral("space"), guardId } });
                    QJsonObject const k2OnlyShot = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("screenshot") } });
                    QJsonObject const k2OnlyCon = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("console") } });
                    QJsonObject const k2OnlyWait = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("wait") }, { QStringLiteral("space"), guardId }, { QStringLiteral("ms"), 50 } });

                    // L1: Essential A (filed under Personal) selected while only Essentials remain in the shared Space.
                    tabMgr->activateTab(essPersonalId);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    QJsonObject const l1Read = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("read") }, { QStringLiteral("auth"), true } });
                    QJsonObject const l1ReadGuard = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("read") }, { QStringLiteral("auth"), true }, { QStringLiteral("space"), guardId } });

                    // Full-control implicit split with only Essentials in the shared Space -> essential_tab.
                    config->setSpaceAutomationTrust(guardId, QStringLiteral("full-control"));
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    QJsonObject const onlyEssSplit = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("split") }, { QStringLiteral("space"), guardId }, { QStringLiteral("url"), splitUrl } });
                    config->setSpaceAutomationTrust(guardId, QStringLiteral("read-only"));
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    bool const k2OnlyEssOk = isEssentialDenied(k2OnlyRead) && isEssentialDenied(k2OnlyReadGuard)
                        && isEssentialDenied(k2OnlySnap) && isEssentialDenied(k2OnlySnapGuard)
                        && isEssentialDenied(k2OnlyShot) && isEssentialDenied(k2OnlyCon)
                        && isEssentialDenied(k2OnlyWait) && isEssentialDenied(l1Read)
                        && isEssentialDenied(l1ReadGuard) && isEssentialDenied(onlyEssSplit);

                    // 17b — K4 L3: read-only Personal Space with signed-in ON + 127.0.0.1 allowed;
                    // Personal showing, Essential A selected.
                    config->setSpaceAutomationTrust(personalId, QStringLiteral("read-only"));
                    config->setSpaceLoginsMode(personalId, QStringLiteral("shared"));
                    config->setSpaceAutomationAllowAuth(personalId, true);
                    config->addSpaceAutomationDomain(personalId, QStringLiteral("127.0.0.1"));
                    config->flushPendingWrites();
                    tabMgr->switchWorkspace(personalId);
                    tabMgr->activateTab(essPersonalId);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    QJsonObject const k4Read = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("read") }, { QStringLiteral("tab_id"), essPersonalId } });
                    QJsonObject const k4Snap = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("snapshot") }, { QStringLiteral("tab_id"), essPersonalId } });
                    QJsonObject const k4Shot = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("screenshot") }, { QStringLiteral("tab_id"), essPersonalId } });
                    QJsonObject const k4Con = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("console") }, { QStringLiteral("tab_id"), essPersonalId } });
                    QJsonObject const k4Wait = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("wait") }, { QStringLiteral("tab_id"), essPersonalId }, { QStringLiteral("selector"), QStringLiteral("#c") }, { QStringLiteral("timeout_ms"), 500 } });
                    QJsonObject const k4Close = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("close_tab") }, { QStringLiteral("tab_id"), essPersonalId } });
                    QJsonObject const k4Split = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("split") }, { QStringLiteral("tab_id"), essPersonalId }, { QStringLiteral("url"), splitUrl } });
                    QJsonObject const k4TabsAll = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("tabs") } });
                    QJsonObject const k4TabsPersonal = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("tabs") }, { QStringLiteral("space"), QStringLiteral("default") } });
                    QJsonObject const k4DefRead = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("read") }, { QStringLiteral("auth"), true } });

                    auto* essPView = tabMgr->webViewForTab(essPersonalId);
                    auto* essAView = tabMgr->webViewForTab(essAutoId);
                    if (essPView)
                        essPView->runJavaScript(QStringLiteral("console.log('ESS_CON_PROBE_127')"));
                    if (essAView)
                        essAView->runJavaScript(QStringLiteral("console.log('ESS_CON_PROBE_127')"));
                    waitUntil([]() { return false; }, 100);
                    bool const consoleDisabledOnEssentials = essPView && essPView->consoleMessages().isEmpty()
                        && essAView && essAView->consoleMessages().isEmpty();

                    bool const k4Ok = isEssentialDenied(k4Read) && isEssentialDenied(k4Snap) && isEssentialDenied(k4Shot)
                        && isEssentialDenied(k4Con) && isEssentialDenied(k4Wait) && isEssentialDenied(k4Close)
                        && isEssentialDenied(k4Split)
                        && k4TabsAll.value(QStringLiteral("ok")).toBool(false)
                        && !listContainsTab(k4TabsAll, essPersonalId)
                        && !listContainsTab(k4TabsAll, essAutoId)
                        && !listContainsTab(k4TabsAll, essAutoUnloadedId)
                        && noInboxLeak(k4TabsAll)
                        && k4TabsPersonal.value(QStringLiteral("ok")).toBool(false)
                        && !listContainsTab(k4TabsPersonal, essPersonalId)
                        && !listContainsTab(k4TabsPersonal, essAutoId)
                        && !listContainsTab(k4TabsPersonal, essAutoUnloadedId)
                        && noInboxLeak(k4TabsPersonal)
                        && k4DefRead.value(QStringLiteral("ok")).toBool(false)
                        && k4DefRead.value(QStringLiteral("tab_id")).toInt(-1) == personalTabId
                        && noInboxLeak(k4DefRead)
                        && consoleDisabledOnEssentials;

                    // 17c — Mid-flight promotion to Essential cancels in-flight wait with essential_tab,
                    // clears console messages, and clears agent flags.
                    config->setSpaceAutomationTrust(guardId, QStringLiteral("full-control"));
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    // Same-session promotion tests Essential cancellation independently of unloading.
                    int const promoTab = tabMgr->createAgentTab(guardId, inboxUrl);
                    bool const promoLoaded = waitTabReady(promoTab, QStringLiteral("/signed-in-inbox"));
                    QJsonObject promoWaitRes;
                    bool promoWaitDone = false;
                    agentBridgeService.handleCommand(
                        QStringLiteral("wait"),
                        QJsonObject {
                            { QStringLiteral("type"), QStringLiteral("wait") },
                            { QStringLiteral("tab_id"), promoTab },
                            { QStringLiteral("selector"), QStringLiteral("#never-appears-127") },
                            { QStringLiteral("timeout_ms"), 5000 },
                        },
                        [&](QJsonObject const& r) {
                            promoWaitRes = r;
                            promoWaitDone = true;
                        });
                    waitUntil([]() { return false; }, 60);
                    bool const waitPending = !promoWaitDone;
                    tabMgr->setTabEssential(promoTab, true);
                    waitUntil([&]() { return promoWaitDone; }, 1500);
                    auto* promoView = tabMgr->webViewForTab(promoTab);
                    auto const* promoAfter = tabMgr->tabById(promoTab);
                    bool const promoOk = promoLoaded && waitPending && promoWaitDone
                        && isEssentialDenied(promoWaitRes)
                        && promoView && promoView->consoleMessages().isEmpty()
                        && promoAfter && promoAfter->isEssential && !promoAfter->agentActive && !promoAfter->agentOpened && !promoAfter->agentBusy;

                    for (int tid : { promoTab, essAutoId, essAutoUnloadedId, essPersonalId }) {
                        tabMgr->setTabEssential(tid, false);
                        tabMgr->closeTab(tid);
                    }
                    tabMgr->deleteWorkspace(guardId);
                    config->setSpaceAutomationTrust(personalId, QStringLiteral("off"));
                    config->setSpaceAutomationAllowAuth(personalId, false);
                    config->flushPendingWrites();

                    bool const step17Ok = personalBack && essPersonalLoaded && essAutoLoaded && essAutoReallyUnloaded
                        && normalLoaded && k2ExplicitOk && k2TabsOk && k2FallbackToNormalOk
                        && k2OnlyEssOk && k4Ok && promoOk;
                    reportStep(
                        QStringLiteral("17.rav127-essentials-hard-deny"),
                        step17Ok,
                        QStringLiteral("fixtures=%1/%2/%3/%4/%5 k2Explicit=%6 k2Tabs=%7 k2Fallback=%8 k2Only=%9 k4=%10 console=%11 promo=%12")
                            .arg(personalBack ? "true" : "false")
                            .arg(essPersonalLoaded ? "true" : "false")
                            .arg(essAutoLoaded ? "true" : "false")
                            .arg(essAutoReallyUnloaded ? "true" : "false")
                            .arg(normalLoaded ? "true" : "false")
                            .arg(k2ExplicitOk ? "true" : "false")
                            .arg(k2TabsOk ? "true" : "false")
                            .arg(k2FallbackToNormalOk ? "true" : "false")
                            .arg(k2OnlyEssOk ? "true" : "false")
                            .arg(k4Ok ? "true" : "false")
                            .arg(consoleDisabledOnEssentials ? "true" : "false")
                            .arg(promoOk ? "true" : "false"));
                }

                // Check 18 (RAV-49 follow-up): Plain web research in Read-only Automation Space
                // without per-site allowlist, plain-English refusals naming the exact Settings switch,
                // and public open_visible links that open as normal user tabs without agent access.
                {
                    // 18a: Real rendered DOM in Read-only + Sandboxed + web=public Automation Space.
                    tabMgr->switchWorkspace(personalId);
                    config->setSpaceAutomationTrust(autoId, QStringLiteral("read-only"));
                    config->setSpaceLoginsMode(autoId, QStringLiteral("sandboxed"));
                    config->setSpaceWebMode(autoId, QStringLiteral("public"));
                    config->setSpaceAutomationAllowedDomains(autoId, { QStringLiteral("127.0.0.1") });
                    config->setSpaceAutomationTrust(personalId, QStringLiteral("off"));
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    QJsonObject const rOpen = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), QStringLiteral("Automation") },
                        { QStringLiteral("url"), agentAppUrl + QStringLiteral("?step=2") },
                    });
                    int const rTabId = rOpen.value(QStringLiteral("tab_id")).toInt(-1);
                    bool const rOpenedOk = rOpen.value(QStringLiteral("ok")).toBool(false)
                        && rTabId >= 0
                        && waitTabReady(rTabId, QStringLiteral("/agent-app"))
                        && tabMgr->webViewForTab(rTabId)
                        && tabMgr->webViewForTab(rTabId)->isPageViewPrivate();
                    QJsonObject const rWaitSel = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("wait") },
                        { QStringLiteral("tab_id"), rTabId },
                        { QStringLiteral("selector"), QStringLiteral("#submit-btn") },
                        { QStringLiteral("timeout_ms"), 3000 },
                    });
                    QJsonObject const rRead = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), rTabId },
                    });
                    QJsonObject const rSnap = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("snapshot") },
                        { QStringLiteral("tab_id"), rTabId },
                    });
                    auto isAutoRoMsg = [](QJsonObject const& r) {
                        QString const msg = r.value(QStringLiteral("message")).toString();
                        return !r.value(QStringLiteral("ok")).toBool(true)
                            && r.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                            && r.value(QStringLiteral("reason")).toString() == QStringLiteral("read_only_violation")
                            && msg.contains(QStringLiteral("Settings > Automation"))
                            && msg.contains(QStringLiteral("Full"));
                    };
                    QJsonObject const rClick = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("click") },
                        { QStringLiteral("tab_id"), rTabId },
                        { QStringLiteral("selector"), QStringLiteral("#submit-btn") },
                    });
                    QJsonObject const rFill = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("fill") },
                        { QStringLiteral("tab_id"), rTabId },
                        { QStringLiteral("selector"), QStringLiteral("#username") },
                        { QStringLiteral("value"), QStringLiteral("x") },
                    });
                    QJsonObject const rType = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("type") },
                        { QStringLiteral("tab_id"), rTabId },
                        { QStringLiteral("text"), QStringLiteral("x") },
                    });
                    QJsonObject const rNav = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("navigate") },
                        { QStringLiteral("tab_id"), rTabId },
                        { QStringLiteral("url"), splitUrl },
                    });
                    bool const rNavOk = rNav.value(QStringLiteral("ok")).toBool(false)
                        && waitTabReady(rTabId, QStringLiteral("/agent-split"));
                    QJsonObject const rReadAfterNav = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), rTabId },
                    });

                    // User-opened tab in Automation Space at Read-only stays protected.
                    int const rUserAutoTab = tabMgr->createTabInWorkspace(autoId, agentAppUrl, false);
                    waitTabReady(rUserAutoTab, QStringLiteral("/agent-app"));
                    QJsonObject const rUserNav = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("navigate") },
                        { QStringLiteral("tab_id"), rUserAutoTab },
                        { QStringLiteral("url"), splitUrl },
                    });
                    QJsonObject const rUserWait = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("wait") },
                        { QStringLiteral("tab_id"), rUserAutoTab },
                        { QStringLiteral("ms"), 20 },
                    });
                    QJsonObject const rUserClose = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("close_tab") },
                        { QStringLiteral("tab_id"), rUserAutoTab },
                    });

                    // Full access lets click succeed on the agent tab; Read-only still lets agent close its own tab.
                    config->setSpaceAutomationTrust(autoId, QStringLiteral("full-control"));
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    QJsonObject const fClick = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("click") },
                        { QStringLiteral("tab_id"), rTabId },
                        { QStringLiteral("selector"), QStringLiteral("body") },
                    });
                    config->setSpaceAutomationTrust(autoId, QStringLiteral("read-only"));
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    QJsonObject const rClose = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("close_tab") },
                        { QStringLiteral("tab_id"), rTabId },
                    });
                    tabMgr->closeTab(rUserAutoTab);

                    bool const step18aOk = rOpenedOk
                        && rWaitSel.value(QStringLiteral("ok")).toBool(false)
                        && rRead.value(QStringLiteral("ok")).toBool(false)
                        && rSnap.value(QStringLiteral("ok")).toBool(false)
                        && isAutoRoMsg(rClick) && isAutoRoMsg(rFill) && isAutoRoMsg(rType)
                        && rNavOk && rReadAfterNav.value(QStringLiteral("ok")).toBool(false)
                        && rReadAfterNav.value(QStringLiteral("url")).toString().contains(QStringLiteral("/agent-split"))
                        && isAutoRoMsg(rUserNav) && isAutoRoMsg(rUserWait) && isAutoRoMsg(rUserClose)
                        && fClick.value(QStringLiteral("ok")).toBool(false)
                        && rClose.value(QStringLiteral("ok")).toBool(false)
                        && tabMgr->tabById(rTabId) == nullptr;

                    // 18b: Non-allowlisted public sites (allowed_domains = ["netflix.com"], NO 127.0.0.1).
                    Ravel::AuthReadPolicy::setHostResolverForTesting([](QString const& host) -> std::optional<std::vector<Ravel::AuthReadPolicy::ResolvedAddress>> {
                        Ravel::AuthReadPolicy::ResolvedAddress a;
                        a.v4 = (host == QStringLiteral("rebind.example")) ? 0x7f000001u : 0x5db8d822u;
                        return std::vector<Ravel::AuthReadPolicy::ResolvedAddress> { a };
                    });
                    config->setSpaceAutomationAllowedDomains(autoId, { QStringLiteral("netflix.com") });
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    QJsonObject const pubHttps = callDirect(QStringLiteral("open_tab"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), QStringLiteral("Automation") },
                        { QStringLiteral("url"), QStringLiteral("https://research-public.example/article") },
                    }, 3000);
                    int const pubHttpsTab = pubHttps.value(QStringLiteral("tab_id")).toInt(-1);
                    QJsonObject const pubHttp = callDirect(QStringLiteral("open_tab"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), QStringLiteral("Automation") },
                        { QStringLiteral("url"), QStringLiteral("http://research-http.example/article") },
                    }, 3000);
                    int const pubHttpTab = pubHttp.value(QStringLiteral("tab_id")).toInt(-1);
                    QJsonObject const pubNav = callDirect(QStringLiteral("navigate"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("navigate") },
                        { QStringLiteral("tab_id"), pubHttpsTab },
                        { QStringLiteral("url"), QStringLiteral("https://research-next.example/page2") },
                    }, 3000);
                    QJsonObject const pubWait = callDirect(QStringLiteral("wait"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("wait") },
                        { QStringLiteral("tab_id"), pubHttpsTab },
                        { QStringLiteral("ms"), 40 },
                    }, 3000);
                    QJsonObject const pubClick = callDirect(QStringLiteral("click"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("click") },
                        { QStringLiteral("tab_id"), pubHttpsTab },
                        { QStringLiteral("selector"), QStringLiteral("body") },
                    }, 3000);
                    QJsonObject const pubFill = callDirect(QStringLiteral("fill"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("fill") },
                        { QStringLiteral("tab_id"), pubHttpsTab },
                        { QStringLiteral("selector"), QStringLiteral("input") },
                        { QStringLiteral("value"), QStringLiteral("x") },
                    }, 3000);
                    QJsonObject const pubType = callDirect(QStringLiteral("type"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("type") },
                        { QStringLiteral("tab_id"), pubHttpsTab },
                        { QStringLiteral("text"), QStringLiteral("x") },
                    }, 3000);
                    QJsonObject const pubClose1 = callDirect(QStringLiteral("close_tab"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("close_tab") },
                        { QStringLiteral("tab_id"), pubHttpsTab },
                    }, 3000);
                    bool const pubHttpRefused = !pubHttp.value(QStringLiteral("ok")).toBool(true)
                        && pubHttp.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed")
                        && pubHttpTab < 0;

                    bool privateAllDenied = true;
                    for (QString const& badUrl : {
                             QStringLiteral("http://localhost:8080/"),
                             QStringLiteral("http://127.0.0.1:8080/"),
                             QStringLiteral("http://192.168.1.1/"),
                             QStringLiteral("https://rebind.example/"),
                             QStringLiteral("file:///etc/passwd"),
                             QStringLiteral("ravel://settings"),
                         }) {
                        QJsonObject const dr = callDirect(QStringLiteral("open_tab"), QJsonObject {
                            { QStringLiteral("type"), QStringLiteral("open_tab") },
                            { QStringLiteral("space"), QStringLiteral("Automation") },
                            { QStringLiteral("url"), badUrl },
                        }, 3000);
                        if (dr.value(QStringLiteral("ok")).toBool(true)
                            || dr.value(QStringLiteral("reason")).toString() != QStringLiteral("domain_not_allowed")) {
                            privateAllDenied = false;
                        }
                    }

                    // web=allowed-only refuses non-allowlisted public site and names the switch.
                    config->setSpaceWebMode(autoId, QStringLiteral("allowed-only"));
                    config->flushPendingWrites();
                    QJsonObject const webOffOpen = callDirect(QStringLiteral("open_tab"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), QStringLiteral("Automation") },
                        { QStringLiteral("url"), QStringLiteral("https://research-public.example/article") },
                    }, 3000);
                    bool const webOffRefused = !webOffOpen.value(QStringLiteral("ok")).toBool(true)
                        && webOffOpen.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed")
                        && webOffOpen.value(QStringLiteral("message")).toString().contains(QStringLiteral("Let agents browse public websites"));

                    // Share saved logins + web=public still refuses non-allowlisted open_tab and signed-in read.
                    config->setSpaceWebMode(autoId, QStringLiteral("public"));
                    config->setSpaceLoginsMode(autoId, QStringLiteral("shared"));
                    config->setSpaceAutomationAllowAuth(autoId, true);
                    config->flushPendingWrites();
                    QJsonObject const sharedPubOpen = callDirect(QStringLiteral("open_tab"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), QStringLiteral("Automation") },
                        { QStringLiteral("url"), QStringLiteral("https://research-public.example/article") },
                    }, 3000);
                    QJsonObject const sharedPubRead = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("auth"), true },
                        { QStringLiteral("space"), QStringLiteral("Automation") },
                        { QStringLiteral("url"), QStringLiteral("https://research-public.example/article") },
                    });
                    bool const sharedStillGated = sharedPubOpen.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed")
                        && sharedPubRead.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed");

                    // Logins=Off + web=public in Automation Space still lets agent open/close signed-out public tabs.
                    config->setSpaceAutomationAllowAuth(autoId, false);
                    config->flushPendingWrites();
                    QJsonObject const offPubOpen = callDirect(QStringLiteral("open_tab"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), QStringLiteral("Automation") },
                        { QStringLiteral("url"), QStringLiteral("https://research-public.example/off") },
                    }, 3000);
                    int const offPubTab = offPubOpen.value(QStringLiteral("tab_id")).toInt(-1);
                    QJsonObject const offPubClose = callDirect(QStringLiteral("close_tab"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("close_tab") },
                        { QStringLiteral("tab_id"), offPubTab },
                    }, 3000);
                    bool const offPubOk = offPubOpen.value(QStringLiteral("ok")).toBool(false)
                        && offPubOpen.value(QStringLiteral("logins")).toString() == QStringLiteral("own")
                        && offPubClose.value(QStringLiteral("ok")).toBool(false);

                    // Personal (Access Off) refuses open_tab, read, and open_visible.
                    QJsonObject const persOpen = callDirect(QStringLiteral("open_tab"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), QStringLiteral("default") },
                        { QStringLiteral("url"), QStringLiteral("https://research-public.example/") },
                    }, 3000);
                    QJsonObject const persRead = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), personalTabId },
                    });
                    QJsonObject const persOv = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_visible") },
                        { QStringLiteral("space"), QStringLiteral("default") },
                        { QStringLiteral("url"), QStringLiteral("https://store.minisforum.com/") },
                    });
                    bool const personalRefused = persOpen.value(QStringLiteral("reason")).toString() == QStringLiteral("space_trust_off")
                        && persRead.value(QStringLiteral("reason")).toString() == QStringLiteral("space_trust_off")
                        && persOv.value(QStringLiteral("reason")).toString() == QStringLiteral("auth_not_allowed");

                    // An Essential promoted from Automation at Read-only + web=public stays hard-denied.
                    int const essAutoResearch = tabMgr->createTabInWorkspace(autoId, agentAppUrl, false);
                    tabMgr->setTabEssential(essAutoResearch, true, /*confirmBoundary=*/true);
                    QJsonObject const essR = callDirect(QStringLiteral("read"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), essAutoResearch },
                    }, 3000);
                    QJsonObject const essN = callDirect(QStringLiteral("navigate"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("navigate") },
                        { QStringLiteral("tab_id"), essAutoResearch },
                        { QStringLiteral("url"), QStringLiteral("https://research-public.example/") },
                    }, 3000);
                    QJsonObject const essC = callDirect(QStringLiteral("close_tab"), QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("close_tab") },
                        { QStringLiteral("tab_id"), essAutoResearch },
                    }, 3000);
                    tabMgr->setTabEssential(essAutoResearch, false);
                    tabMgr->closeTab(essAutoResearch);
                    bool const essDenied = essR.value(QStringLiteral("reason")).toString() == QStringLiteral("essential_tab")
                        && essN.value(QStringLiteral("reason")).toString() == QStringLiteral("essential_tab")
                        && essC.value(QStringLiteral("reason")).toString() == QStringLiteral("tab_not_found");

                    bool const step18bOk = pubHttps.value(QStringLiteral("ok")).toBool(false)
                        && pubHttpRefused
                        && pubNav.value(QStringLiteral("ok")).toBool(false)
                        && pubWait.value(QStringLiteral("ok")).toBool(false)
                        && isAutoRoMsg(pubClick) && isAutoRoMsg(pubFill) && isAutoRoMsg(pubType)
                        && pubClose1.value(QStringLiteral("ok")).toBool(false)
                        && privateAllDenied && webOffRefused && sharedStillGated
                        && offPubOk && personalRefused && essDenied;

                    // 18c: open_visible ("Opening a tab for you") works for public https links without allowlist.
                    tabMgr->switchWorkspace(personalId);
                    config->setSpaceAutomationTrust(autoId, QStringLiteral("full-control"));
                    config->setSpaceLoginsMode(autoId, QStringLiteral("sandboxed"));
                    config->setSpaceWebMode(autoId, QStringLiteral("public"));
                    config->flushPendingWrites();
                    QJsonObject const ovAutoSandbox = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_visible") },
                        { QStringLiteral("space"), QStringLiteral("Automation") },
                        { QStringLiteral("url"), QStringLiteral("https://store.minisforum.com/products/ms-a2") },
                    });
                    int const ovSandboxTab = ovAutoSandbox.value(QStringLiteral("tab_id")).toInt(-1);
                    auto const* ovSandboxEntry = tabMgr->tabById(ovSandboxTab);
                    bool const ovSandboxOk = ovAutoSandbox.value(QStringLiteral("ok")).toBool(false)
                        && ovAutoSandbox.value(QStringLiteral("attention_requested")).toBool(false)
                        && tabMgr->activeWorkspaceId() == personalId
                        && ovSandboxEntry && !ovSandboxEntry->agentOpened;
                    if (ovSandboxTab >= 0)
                        tabMgr->closeTab(ovSandboxTab);

                    config->setSpaceLoginsMode(autoId, QStringLiteral("shared"));
                    config->setSpaceAutomationAllowAuth(autoId, false);
                    config->flushPendingWrites();
                    QJsonObject const ovAutoOff = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_visible") },
                        { QStringLiteral("space"), QStringLiteral("Automation") },
                        { QStringLiteral("url"), QStringLiteral("https://store.minisforum.com/products/ms-a2") },
                    });
                    int const ovOffTab = ovAutoOff.value(QStringLiteral("tab_id")).toInt(-1);
                    auto const* ovOffEntry = tabMgr->tabById(ovOffTab);
                    bool const ovOffOk = ovAutoOff.value(QStringLiteral("ok")).toBool(false)
                        && ovOffEntry && !ovOffEntry->agentOpened
                        && tabMgr->isTabInSandboxedSpace(ovOffTab); // RAV-130: the agents' logins, never the person's
                    if (ovOffTab >= 0)
                        tabMgr->closeTab(ovOffTab);

                    config->setSpaceLoginsMode(autoId, QStringLiteral("sandboxed"));
                    config->flushPendingWrites();

                    // Round-2 Fixes #2 & #1: opening a link in the Space the user is viewing stays
                    // in the background (#3 in this minute), and #4 in the same minute is rate-limited
                    // while policy denials below still report their real policy reason.
                    tabMgr->switchWorkspace(autoId);
                    int const ovAnchorTab = tabMgr->createTabInWorkspace(autoId, agentAppUrl, true);
                    int const ovCountBefore3 = tabMgr->workspaceTabCount(autoId);
                    QJsonObject const ovAutoBg = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_visible") },
                        { QStringLiteral("space"), QStringLiteral("Automation") },
                        { QStringLiteral("url"), QStringLiteral("https://store.minisforum.com/stay-background") },
                    });
                    int const ovBgTab = ovAutoBg.value(QStringLiteral("tab_id")).toInt(-1);
                    bool const ovStayedBgOk = ovAutoBg.value(QStringLiteral("ok")).toBool(false)
                        && ovBgTab >= 0 && ovBgTab != ovAnchorTab
                        && tabMgr->activeWorkspaceId() == autoId
                        && tabMgr->activeTabId() == ovAnchorTab;
                    QJsonObject const ovRateLimited = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_visible") },
                        { QStringLiteral("space"), QStringLiteral("Automation") },
                        { QStringLiteral("url"), QStringLiteral("https://store.minisforum.com/rate-limited") },
                    });
                    bool const ovRateLimitOk = !ovRateLimited.value(QStringLiteral("ok")).toBool(true)
                        && ovRateLimited.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                        && ovRateLimited.value(QStringLiteral("reason")).toString() == QStringLiteral("rate_limited")
                        && ovRateLimited.value(QStringLiteral("message")).toString() == QStringLiteral("I have opened several tabs for you already. Wait a moment before I open more.")
                        && tabMgr->workspaceTabCount(autoId) == ovCountBefore3 + 1;
                    if (ovBgTab >= 0)
                        tabMgr->closeTab(ovBgTab);
                    if (ovAnchorTab >= 0)
                        tabMgr->closeTab(ovAnchorTab);
                    tabMgr->switchWorkspace(personalId);

                    bool ovBadAllDenied = true;
                    for (QString const& badUrl : {
                             QStringLiteral("http://localhost:8080/"),
                             QStringLiteral("http://192.168.1.1/"),
                             QStringLiteral("https://rebind.example/"),
                             QStringLiteral("file:///etc/passwd"),
                             QStringLiteral("ravel://settings"),
                         }) {
                        QJsonObject const br = sendAutomationJson(QJsonObject {
                            { QStringLiteral("type"), QStringLiteral("open_visible") },
                            { QStringLiteral("space"), QStringLiteral("Automation") },
                            { QStringLiteral("url"), badUrl },
                        });
                        if (br.value(QStringLiteral("ok")).toBool(true)
                            || br.value(QStringLiteral("reason")).toString() != QStringLiteral("domain_not_allowed")) {
                            ovBadAllDenied = false;
                        }
                    }

                    config->setSpaceWebMode(autoId, QStringLiteral("allowed-only"));
                    config->flushPendingWrites();
                    QJsonObject const ovWebOff = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_visible") },
                        { QStringLiteral("space"), QStringLiteral("Automation") },
                        { QStringLiteral("url"), QStringLiteral("https://store.minisforum.com/") },
                    });
                    bool const ovWebOffOk = !ovWebOff.value(QStringLiteral("ok")).toBool(true)
                        && ovWebOff.value(QStringLiteral("reason")).toString() == QStringLiteral("domain_not_allowed")
                        && ovWebOff.value(QStringLiteral("message")).toString().contains(QStringLiteral("Let agents browse public websites"));

                    Ravel::AuthReadPolicy::setHostResolverForTesting({});
                    config->setSpaceWebMode(autoId, QStringLiteral("allowed-only"));
                    config->setSpaceAutomationAllowAuth(autoId, true);
                    config->setSpaceAutomationAllowedDomains(autoId, { QStringLiteral("127.0.0.1") });
                    config->flushPendingWrites();

                    bool const step18cOk = ovSandboxOk && ovOffOk && ovStayedBgOk && ovRateLimitOk && ovBadAllDenied && ovWebOffOk;
                    reportStep(
                        QStringLiteral("18.rav49-automation-research-and-open-visible"),
                        step18aOk && step18bOk && step18cOk,
                        QStringLiteral("dom18a=%1 public18b=%2(pub=%3/%4 nav=%5 wait=%6 priv=%7 webOff=%8 shared=%9 off=%10 pers=%11 ess=%12) ov18c=%13(sb=%14 off=%15 bg=%16 rate=%17 bad=%18 webOff=%19)")
                            .arg(step18aOk ? "true" : "false")
                            .arg(step18bOk ? "true" : "false")
                            .arg(pubHttps.value(QStringLiteral("ok")).toBool(false) ? "true" : "false")
                            .arg(pubHttpRefused ? "refused" : "allowed")
                            .arg(pubNav.value(QStringLiteral("ok")).toBool(false) ? "true" : "false")
                            .arg(pubWait.value(QStringLiteral("ok")).toBool(false) ? "true" : "false")
                            .arg(privateAllDenied ? "true" : "false")
                            .arg(webOffRefused ? "true" : "false")
                            .arg(sharedStillGated ? "true" : "false")
                            .arg(offPubOk ? "true" : "false")
                            .arg(personalRefused ? "true" : "false")
                            .arg(essDenied ? "true" : "false")
                            .arg(step18cOk ? "true" : "false")
                            .arg(ovSandboxOk ? "true" : "false")
                            .arg(ovOffOk ? "true" : "false")
                            .arg(ovStayedBgOk ? "true" : "false")
                            .arg(ovRateLimitOk ? "true" : "false")
                            .arg(ovBadAllDenied ? "true" : "false")
                            .arg(ovWebOffOk ? "true" : "false"));
                }

                // Check 19 (RAV-11): CAPTCHA visibility, partial form flow, text/image CAPTCHA, submit guards, iframe key guard, and fail-closed.
                {
                    QString const captchaSpaceId = tabMgr->createWorkspace(QStringLiteral("CaptchaTestSpace"));
                    config->setSpaceAutomationTrust(captchaSpaceId, QStringLiteral("full-control"));
                    config->setSpaceLoginsMode(captchaSpaceId, QStringLiteral("shared"));
                    config->setSpaceAutomationAllowAuth(captchaSpaceId, true);
                    config->addSpaceAutomationDomain(captchaSpaceId, QStringLiteral("127.0.0.1"));
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);

                    auto openFixture = [&](QString const& path) -> int {
                        int const tid = tabMgr->createAgentTab(captchaSpaceId, baseUrl + path);
                        waitTabReady(tid, path);
                        waitUntil([]() { return false; }, 120);
                        return tid;
                    };
                    auto isCleanOk = [](QJsonObject const& r) {
                        return r.value(QStringLiteral("ok")).toBool(false)
                            && r.value(QStringLiteral("status")).toString() == QStringLiteral("ok")
                            && r.value(QStringLiteral("reason")).toString().isEmpty();
                    };
                    auto isWidgetNoticeOk = [](QJsonObject const& r) {
                        return r.value(QStringLiteral("ok")).toBool(false)
                            && r.value(QStringLiteral("status")).toString() == QStringLiteral("needs_attention")
                            && r.value(QStringLiteral("reason")).toString() == QStringLiteral("captcha")
                            && !r.value(QStringLiteral("message")).toString().isEmpty();
                    };
                    auto isCaptchaBlocked = [](QJsonObject const& r) {
                        return !r.value(QStringLiteral("ok")).toBool(true)
                            && r.value(QStringLiteral("status")).toString() == QStringLiteral("needs_attention")
                            && r.value(QStringLiteral("reason")).toString() == QStringLiteral("captcha");
                    };
                    auto hasValidPng = [](QJsonObject const& r) {
                        QByteArray const png = QByteArray::fromBase64(r.value(QStringLiteral("png_base64")).toString().toLatin1());
                        return png.size() > 32 && png.startsWith(QByteArrayLiteral("\x89PNG\r\n\x1a\n"));
                    };
                    auto tabUrlOf = [&](int tid) {
                        auto* v = tabMgr->webViewForTab(tid);
                        return v ? v->url() : QString();
                    };

                    if (tabMgr->activeWorkspaceId() == captchaSpaceId)
                        tabMgr->switchWorkspace(roSpaceId);
                    tabMgr->clearSpaceAttention(captchaSpaceId);

                    // 1. Dormant invisible reCAPTCHA + badge + trigger button -> NO block, NO notice
                    int const dormantTab = openFixture(QStringLiteral("/captcha-dormant-invisible"));
                    QJsonObject const dRead = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("read") }, { QStringLiteral("tab_id"), dormantTab } });
                    QJsonObject const dSnap = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("snapshot") }, { QStringLiteral("tab_id"), dormantTab } });
                    QJsonObject const dShot = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("screenshot") }, { QStringLiteral("tab_id"), dormantTab } });
                    QJsonObject const dFill = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("fill") }, { QStringLiteral("tab_id"), dormantTab }, { QStringLiteral("selector"), QStringLiteral("#sub-name") }, { QStringLiteral("value"), QStringLiteral("ravel") } });
                    QJsonObject const dType = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("type") }, { QStringLiteral("tab_id"), dormantTab }, { QStringLiteral("text"), QStringLiteral("browser") } });
                    QJsonObject const dClick = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("click") }, { QStringLiteral("tab_id"), dormantTab }, { QStringLiteral("selector"), QStringLiteral("#create-btn") } });
                    bool const dormantOk = isCleanOk(dRead) && isCleanOk(dSnap) && isCleanOk(dShot) && hasValidPng(dShot)
                        && isCleanOk(dFill) && isCleanOk(dType) && isCleanOk(dClick);

                    // 2. Hidden / zero-size / empty / offscreen / zero-opacity widgets -> NO block, NO notice
                    int const hiddenTab = openFixture(QStringLiteral("/captcha-hidden-zero"));
                    QJsonObject const hRead = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("read") }, { QStringLiteral("tab_id"), hiddenTab } });
                    QJsonObject const hSnap = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("snapshot") }, { QStringLiteral("tab_id"), hiddenTab } });
                    QJsonObject const hShot = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("screenshot") }, { QStringLiteral("tab_id"), hiddenTab } });
                    QJsonObject const hFill = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("fill") }, { QStringLiteral("tab_id"), hiddenTab }, { QStringLiteral("selector"), QStringLiteral("#fb-title") }, { QStringLiteral("value"), QStringLiteral("hello") } });
                    QJsonObject const hType = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("type") }, { QStringLiteral("tab_id"), hiddenTab }, { QStringLiteral("text"), QStringLiteral("!") } });
                    bool const hiddenOk = isCleanOk(hRead) && isCleanOk(hSnap) && isCleanOk(hShot) && hasValidPng(hShot)
                        && isCleanOk(hFill) && isCleanOk(hType);

                    // 3. Visible reCAPTCHA checkbox on form (background Space) -> read/snapshot/screenshot/fill/type/wait/non-submit click/Backspace work with notice + Space attention; widget & submit refused
                    int const rcTab = openFixture(QStringLiteral("/captcha-visible-recaptcha"));
                    QJsonObject const rcRead = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("read") }, { QStringLiteral("tab_id"), rcTab } });
                    bool const rcAttentionSet = rcRead.value(QStringLiteral("attention_requested")).toBool(false)
                        && tabMgr->spaceNeedsAttention(captchaSpaceId)
                        && waitUntil([&] { return tabMgr->isTabAgentPaused(rcTab); }, 1000);
                    QJsonObject const rcWait = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("wait") }, { QStringLiteral("tab_id"), rcTab }, { QStringLiteral("text"), QStringLiteral("Create a subreddit") }, { QStringLiteral("timeout_ms"), 2000 } });
                    QJsonObject const rcSnap = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("snapshot") }, { QStringLiteral("tab_id"), rcTab } });
                    bool rcSnapHasInput = false;
                    bool rcSnapExposesCheckbox = false;
                    for (QJsonValue const& v : rcSnap.value(QStringLiteral("elements")).toArray()) {
                        QJsonObject const el = v.toObject();
                        if (el.value(QStringLiteral("placeholder")).toString() == QStringLiteral("Subreddit name"))
                            rcSnapHasInput = true;
                        if (el.value(QStringLiteral("input_type")).toString() == QStringLiteral("checkbox"))
                            rcSnapExposesCheckbox = true;
                    }
                    QJsonObject const rcShot = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("screenshot") }, { QStringLiteral("tab_id"), rcTab } });
                    QJsonObject const rcFill = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("fill") }, { QStringLiteral("tab_id"), rcTab }, { QStringLiteral("selector"), QStringLiteral("#sr-name") }, { QStringLiteral("value"), QStringLiteral("my") } });
                    QJsonObject const rcType = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("type") }, { QStringLiteral("tab_id"), rcTab }, { QStringLiteral("text"), QStringLiteral("sub") } });
                    QJsonObject const rcKeyBack = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("key") }, { QStringLiteral("tab_id"), rcTab }, { QStringLiteral("key"), QStringLiteral("Backspace") } });
                    QJsonObject const rcClickPreview = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("click") }, { QStringLiteral("tab_id"), rcTab }, { QStringLiteral("selector"), QStringLiteral("#sr-preview") } });
                    QJsonObject const rcClickCb = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("click") }, { QStringLiteral("tab_id"), rcTab }, { QStringLiteral("selector"), QStringLiteral("#rc-cb") } });
                    QJsonObject const rcClickBox = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("click") }, { QStringLiteral("tab_id"), rcTab }, { QStringLiteral("selector"), QStringLiteral("#rc-box") } });
                    QJsonObject const rcClickLbl = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("click") }, { QStringLiteral("tab_id"), rcTab }, { QStringLiteral("selector"), QStringLiteral("#rc-label") } });
                    QJsonObject const rcClickIframe = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("click") }, { QStringLiteral("tab_id"), rcTab }, { QStringLiteral("selector"), QStringLiteral("#rc-iframe") } });
                    bool const rcOk = isWidgetNoticeOk(rcRead)
                        && rcRead.value(QStringLiteral("text")).toString().contains(QStringLiteral("Create a subreddit"))
                        && rcAttentionSet
                        && isWidgetNoticeOk(rcWait)
                        && isWidgetNoticeOk(rcSnap) && rcSnapHasInput && !rcSnapExposesCheckbox
                        && isWidgetNoticeOk(rcShot) && hasValidPng(rcShot)
                        && isWidgetNoticeOk(rcFill) && rcFill.value(QStringLiteral("filled")).toBool(false)
                        && isWidgetNoticeOk(rcType)
                        && isWidgetNoticeOk(rcKeyBack)
                        && isWidgetNoticeOk(rcClickPreview)
                        && isCaptchaBlocked(rcClickCb) && isCaptchaBlocked(rcClickBox)
                        && isCaptchaBlocked(rcClickLbl) && isCaptchaBlocked(rcClickIframe);

                    // 4. Visible Turnstile widget on form -> read/snapshot/screenshot/fill/type work with notice; widget clicks refused
                    int const tsTab = openFixture(QStringLiteral("/captcha-visible-turnstile"));
                    QJsonObject const tsRead = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("read") }, { QStringLiteral("tab_id"), tsTab } });
                    QJsonObject const tsSnap = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("snapshot") }, { QStringLiteral("tab_id"), tsTab } });
                    QJsonObject const tsShot = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("screenshot") }, { QStringLiteral("tab_id"), tsTab } });
                    QJsonObject const tsFill = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("fill") }, { QStringLiteral("tab_id"), tsTab }, { QStringLiteral("selector"), QStringLiteral("#contact-name") }, { QStringLiteral("value"), QStringLiteral("Ada") } });
                    QJsonObject const tsType = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("type") }, { QStringLiteral("tab_id"), tsTab }, { QStringLiteral("text"), QStringLiteral("!") } });
                    QJsonObject const tsClickBox = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("click") }, { QStringLiteral("tab_id"), tsTab }, { QStringLiteral("selector"), QStringLiteral("#ts-box") } });
                    QJsonObject const tsClickIframe = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("click") }, { QStringLiteral("tab_id"), tsTab }, { QStringLiteral("selector"), QStringLiteral("#ts-iframe") } });
                    bool const tsOk = isWidgetNoticeOk(tsRead) && isWidgetNoticeOk(tsSnap)
                        && isWidgetNoticeOk(tsShot) && hasValidPng(tsShot)
                        && isWidgetNoticeOk(tsFill) && isWidgetNoticeOk(tsType)
                        && isCaptchaBlocked(tsClickBox) && isCaptchaBlocked(tsClickIframe);

                    // 5. Full-page challenge interstitial -> everything blocked with plain next-step message
                    int const intTab = openFixture(QStringLiteral("/captcha-interstitial"));
                    QJsonObject const iRead = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("read") }, { QStringLiteral("tab_id"), intTab } });
                    QJsonObject const iSnap = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("snapshot") }, { QStringLiteral("tab_id"), intTab } });
                    QJsonObject const iShot = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("screenshot") }, { QStringLiteral("tab_id"), intTab } });
                    QJsonObject const iClick = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("click") }, { QStringLiteral("tab_id"), intTab }, { QStringLiteral("selector"), QStringLiteral("main") } });
                    QJsonObject const iFill = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("fill") }, { QStringLiteral("tab_id"), intTab }, { QStringLiteral("selector"), QStringLiteral("main") }, { QStringLiteral("value"), QStringLiteral("x") } });
                    bool const intNextStep = iSnap.value(QStringLiteral("message")).toString().contains(QStringLiteral("finish the check"));
                    bool const intOk = isCaptchaBlocked(iRead) && isCaptchaBlocked(iSnap) && intNextStep
                        && isCaptchaBlocked(iShot) && isCaptchaBlocked(iClick) && isCaptchaBlocked(iFill);

                    // 6. Real form submit guards on visible reCAPTCHA (click submit, Enter in field, Space/Enter on submit control)
                    int const subTab = openFixture(QStringLiteral("/captcha-visible-recaptcha"));
                    QJsonObject const subFill = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("fill") }, { QStringLiteral("tab_id"), subTab }, { QStringLiteral("selector"), QStringLiteral("#sr-name") }, { QStringLiteral("value"), QStringLiteral("abc") } });
                    QJsonObject const subClick = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("click") }, { QStringLiteral("tab_id"), subTab }, { QStringLiteral("selector"), QStringLiteral("#sr-submit") } });
                    waitUntil([]() { return false; }, 400);
                    bool const subClickStayed = tabUrlOf(subTab).contains(QStringLiteral("/captcha-visible-recaptcha"));

                    int const entTab = openFixture(QStringLiteral("/captcha-visible-recaptcha"));
                    resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("fill") }, { QStringLiteral("tab_id"), entTab }, { QStringLiteral("selector"), QStringLiteral("#sr-name") }, { QStringLiteral("value"), QStringLiteral("abc") } });
                    QJsonObject const entKey = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("key") }, { QStringLiteral("tab_id"), entTab }, { QStringLiteral("key"), QStringLiteral("Enter") } });
                    waitUntil([]() { return false; }, 400);
                    bool const entStayed = tabUrlOf(entTab).contains(QStringLiteral("/captcha-visible-recaptcha"));

                    int const btnKeyTab = openFixture(QStringLiteral("/captcha-visible-recaptcha"));
                    if (auto* v = tabMgr->webViewForTab(btnKeyTab)) {
                        v->evaluateJavaScript(QStringLiteral("document.getElementById('sr-submit').focus();"), [](QString const&) { });
                    }
                    waitUntil([]() { return false; }, 80);
                    QJsonObject const btnSpace = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("key") }, { QStringLiteral("tab_id"), btnKeyTab }, { QStringLiteral("key"), QStringLiteral("Space") } });
                    QJsonObject const btnEnter = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("key") }, { QStringLiteral("tab_id"), btnKeyTab }, { QStringLiteral("key"), QStringLiteral("Enter") } });
                    waitUntil([]() { return false; }, 400);
                    bool const btnKeyStayed = tabUrlOf(btnKeyTab).contains(QStringLiteral("/captcha-visible-recaptcha"));
                    bool const submitOk = isWidgetNoticeOk(subFill)
                        && isCaptchaBlocked(subClick) && subClickStayed
                        && isCaptchaBlocked(entKey) && entStayed
                        && isCaptchaBlocked(btnSpace) && isCaptchaBlocked(btnEnter) && btnKeyStayed;

                    // 7. Text/image CAPTCHA page (/rvtextcaptcha) -> completely blocked (never fill answer or submit)
                    int const txtTab = openFixture(QStringLiteral("/rvtextcaptcha"));
                    QJsonObject const tcRead = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("read") }, { QStringLiteral("tab_id"), txtTab } });
                    QJsonObject const tcSnap = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("snapshot") }, { QStringLiteral("tab_id"), txtTab } });
                    QJsonObject const tcShot = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("screenshot") }, { QStringLiteral("tab_id"), txtTab } });
                    QJsonObject const tcFill = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("fill") }, { QStringLiteral("tab_id"), txtTab }, { QStringLiteral("selector"), QStringLiteral("#cap-answer") }, { QStringLiteral("value"), QStringLiteral("XK7QP") } });
                    QJsonObject const tcClick = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("click") }, { QStringLiteral("tab_id"), txtTab }, { QStringLiteral("selector"), QStringLiteral("#cap-go") } });
                    QJsonObject const tcKey = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("key") }, { QStringLiteral("tab_id"), txtTab }, { QStringLiteral("key"), QStringLiteral("Enter") } });
                    waitUntil([]() { return false; }, 400);
                    bool const tcStayed = tabUrlOf(txtTab).contains(QStringLiteral("/rvtextcaptcha"));
                    bool const textCapOk = isCaptchaBlocked(tcRead) && isCaptchaBlocked(tcSnap) && isCaptchaBlocked(tcShot)
                        && isCaptchaBlocked(tcFill) && isCaptchaBlocked(tcClick) && isCaptchaBlocked(tcKey) && tcStayed;

                    // 8. Multi-field form with inline text/image CAPTCHA -> ordinary field fills with notice; answer & submit refused
                    int const inlTab = openFixture(QStringLiteral("/captcha-inline-text-form"));
                    QJsonObject const inlSnap = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("snapshot") }, { QStringLiteral("tab_id"), inlTab } });
                    bool inlHasName = false;
                    bool inlExposesAnswer = false;
                    for (QJsonValue const& v : inlSnap.value(QStringLiteral("elements")).toArray()) {
                        QJsonObject const el = v.toObject();
                        if (el.value(QStringLiteral("placeholder")).toString() == QStringLiteral("Full name"))
                            inlHasName = true;
                        if (el.value(QStringLiteral("name")).toString() == QStringLiteral("Type the characters"))
                            inlExposesAnswer = true;
                    }
                    QJsonObject const inlFillName = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("fill") }, { QStringLiteral("tab_id"), inlTab }, { QStringLiteral("selector"), QStringLiteral("#reg-name") }, { QStringLiteral("value"), QStringLiteral("Ada") } });
                    QJsonObject const inlFillCap = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("fill") }, { QStringLiteral("tab_id"), inlTab }, { QStringLiteral("selector"), QStringLiteral("#inline-cap") }, { QStringLiteral("value"), QStringLiteral("XK7QP") } });
                    QJsonObject const inlClickSub = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("click") }, { QStringLiteral("tab_id"), inlTab }, { QStringLiteral("selector"), QStringLiteral("#reg-submit") } });
                    waitUntil([]() { return false; }, 400);
                    bool const inlStayed = tabUrlOf(inlTab).contains(QStringLiteral("/captcha-inline-text-form"));
                    bool const inlineTextOk = isWidgetNoticeOk(inlSnap) && inlHasName && !inlExposesAnswer
                        && isWidgetNoticeOk(inlFillName) && isCaptchaBlocked(inlFillCap)
                        && isCaptchaBlocked(inlClickSub) && inlStayed;

                    auto waitFocusId = [&](int tid, QString const& expectedId, int timeoutMs = 2000) -> bool {
                        auto* v = tabMgr->webViewForTab(tid);
                        if (!v)
                            return false;
                        QElapsedTimer et;
                        et.start();
                        while (et.elapsed() < timeoutMs) {
                            QString activeId;
                            bool done = false;
                            v->evaluateJavaScript(
                                QStringLiteral("document.activeElement ? (document.activeElement.id || '') : ''"),
                                [&](QString const& r) {
                                    activeId = r;
                                    done = true;
                                });
                            waitUntil([&]() { return done; }, 400);
                            if (activeId == expectedId)
                                return true;
                            waitUntil([]() { return false; }, 60);
                        }
                        return false;
                    };

                    // 9. Focus inside iframe + hostile RegExp.prototype.test override (/rvkeyplain, /rvkeyhostile)
                    int const kpTab = openFixture(QStringLiteral("/rvkeyplain"));
                    bool const kpFocused = waitFocusId(kpTab, QStringLiteral("rc-iframe"));
                    QJsonObject const kpSnap = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("snapshot") }, { QStringLiteral("tab_id"), kpTab } });
                    QJsonObject const kpKey = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("key") }, { QStringLiteral("tab_id"), kpTab }, { QStringLiteral("key"), QStringLiteral("Space") } });
                    waitUntil([]() { return false; }, 500);
                    auto* kpView = tabMgr->webViewForTab(kpTab);
                    QString const kpTitle = kpView ? kpView->title() : QString();
                    bool const kpOk = kpFocused && isWidgetNoticeOk(kpSnap) && isCaptchaBlocked(kpKey) && kpTitle == QStringLiteral("Key form");

                    int const khTab = openFixture(QStringLiteral("/rvkeyhostile"));
                    bool const khFocused = waitFocusId(khTab, QStringLiteral("rc-iframe"));
                    QJsonObject const khSnap = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("snapshot") }, { QStringLiteral("tab_id"), khTab } });
                    QJsonObject const khKey = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("key") }, { QStringLiteral("tab_id"), khTab }, { QStringLiteral("key"), QStringLiteral("Space") } });
                    waitUntil([]() { return false; }, 500);
                    auto* khView = tabMgr->webViewForTab(khTab);
                    QString const khTitle = khView ? khView->title() : QString();
                    bool const khOk = khFocused && isWidgetNoticeOk(khSnap) && isCaptchaBlocked(khKey) && khTitle == QStringLiteral("Key form");

                    // 10. Page overrides cannot disable checks in the isolated world.
                    int const tmpTab = openFixture(QStringLiteral("/captcha-classifier-tamper"));
                    QJsonObject const tmpSnap = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("snapshot") }, { QStringLiteral("tab_id"), tmpTab } });
                    QJsonObject const tmpFill = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("fill") }, { QStringLiteral("tab_id"), tmpTab }, { QStringLiteral("selector"), QStringLiteral("#t-name") }, { QStringLiteral("value"), QStringLiteral("x") } });
                    QJsonObject const tmpClick = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("click") }, { QStringLiteral("tab_id"), tmpTab }, { QStringLiteral("selector"), QStringLiteral("#t-go") } });
                    QJsonObject const tmpShot = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("screenshot") }, { QStringLiteral("tab_id"), tmpTab } });
                    bool const tamperOk = isCleanOk(tmpSnap) && isCleanOk(tmpFill)
                        && isCleanOk(tmpClick) && isCleanOk(tmpShot) && tmpShot.contains(QStringLiteral("untrusted"));

                    // 11. Page appendChild hooks must not blind the challenge guard.
                    int const psTab = openFixture(QStringLiteral("/rv2poison"));
                    bool const psFocused = waitFocusId(psTab, QStringLiteral("rc-iframe"));
                    QJsonObject const psSnap = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("snapshot") }, { QStringLiteral("tab_id"), psTab } });
                    QJsonObject const psKey = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("key") }, { QStringLiteral("tab_id"), psTab }, { QStringLiteral("key"), QStringLiteral("Space") } });
                    waitUntil([]() { return false; }, 500);
                    auto* psView = tabMgr->webViewForTab(psTab);
                    QString const psTitle = psView ? psView->title() : QString();
                    bool const poisonOk = psFocused && isWidgetNoticeOk(psSnap) && isCaptchaBlocked(psKey) && psTitle == QStringLiteral("Key form");

                    // 12. CAPTCHA iframe inside closed shadow root (/rv2shadow) -> Space cannot tick checkbox
                    int const shTab = openFixture(QStringLiteral("/rv2shadow"));
                    bool const shFocused = waitFocusId(shTab, QStringLiteral("host"));
                    QJsonObject const shKey = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("key") }, { QStringLiteral("tab_id"), shTab }, { QStringLiteral("key"), QStringLiteral("Space") } });
                    waitUntil([]() { return false; }, 500);
                    auto* shView = tabMgr->webViewForTab(shTab);
                    QString const shTitle = shView ? shView->title() : QString();
                    bool const shadowOk = shFocused && shTitle == QStringLiteral("Key form");

                    // 13. Check-then-act focus race via MutationObserver (/rv2toctou) -> Space cannot tick checkbox
                    int const toTab = openFixture(QStringLiteral("/rv2toctou"));
                    bool const toFocused = waitFocusId(toTab, QStringLiteral("k-name"));
                    QJsonObject const toSnap = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("snapshot") }, { QStringLiteral("tab_id"), toTab } });
                    waitUntil([]() { return false; }, 700);
                    QJsonObject const toKey = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("key") }, { QStringLiteral("tab_id"), toTab }, { QStringLiteral("key"), QStringLiteral("Space") } });
                    waitUntil([]() { return false; }, 500);
                    auto* toView = tabMgr->webViewForTab(toTab);
                    QString const toTitle = toView ? toView->title() : QString();
                    bool const toctouOk = toFocused && isWidgetNoticeOk(toSnap) && toTitle == QStringLiteral("Key form");

                    // 14. JS-driven submit via type=button onclick form.submit() (/rv2jssubmit) -> refused, stays on form
                    int const jsTab = openFixture(QStringLiteral("/rv2jssubmit"));
                    QJsonObject const jsClick = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("click") }, { QStringLiteral("tab_id"), jsTab }, { QStringLiteral("selector"), QStringLiteral("#jsbtn") } });
                    waitUntil([]() { return false; }, 500);
                    bool const jsStayed = tabUrlOf(jsTab).contains(QStringLiteral("/rv2jssubmit"));
                    bool const jsSubOk = isCaptchaBlocked(jsClick) && jsStayed;

                    // 15. JS-driven submit via oninput/onchange requestSubmit() (/rv2reqsubmit) -> refused, stays on form
                    int const rqTab = openFixture(QStringLiteral("/rv2reqsubmit"));
                    QJsonObject const rqFill = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("fill") }, { QStringLiteral("tab_id"), rqTab }, { QStringLiteral("selector"), QStringLiteral("#auto") }, { QStringLiteral("value"), QStringLiteral("x") } });
                    waitUntil([]() { return false; }, 500);
                    bool const rqStayed = tabUrlOf(rqTab).contains(QStringLiteral("/rv2reqsubmit"));
                    bool const reqSubOk = isCaptchaBlocked(rqFill) && rqStayed;

                    // 16. Same-tab link click on a no-CAPTCHA page -> returns ok and does not flag Space
                    int const nclkTab = openFixture(QStringLiteral("/captcha-nav-start"));
                    tabMgr->clearSpaceAttention(captchaSpaceId);
                    QJsonObject const nclkRes = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("click") }, { QStringLiteral("tab_id"), nclkTab }, { QStringLiteral("selector"), QStringLiteral("#nav-clean-link") } });
                    bool const nclkNoAttn = !nclkRes.value(QStringLiteral("attention_requested")).toBool(false)
                        && !tabMgr->spaceNeedsAttention(captchaSpaceId);
                    QJsonObject const nclkWait = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("wait") }, { QStringLiteral("tab_id"), nclkTab }, { QStringLiteral("text"), QStringLiteral("Clean destination") }, { QStringLiteral("timeout_ms"), 3000 } });
                    bool const navClickOk = isCleanOk(nclkRes) && nclkNoAttn
                        && isCleanOk(nclkWait)
                        && tabUrlOf(nclkTab).contains(QStringLiteral("/captcha-nav-dest"))
                        && !tabMgr->spaceNeedsAttention(captchaSpaceId);

                    // 17. Enter on a focused link on a no-CAPTCHA page -> returns ok and does not flag Space
                    int const nentTab = openFixture(QStringLiteral("/captcha-nav-start"));
                    tabMgr->clearSpaceAttention(captchaSpaceId);
                    if (auto* v = tabMgr->webViewForTab(nentTab)) {
                        v->evaluateJavaScript(QStringLiteral("document.getElementById('nav-clean-link').focus();"), [](QString const&) { });
                    }
                    bool const nentFocused = waitFocusId(nentTab, QStringLiteral("nav-clean-link"));
                    QJsonObject const nentRes = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("key") }, { QStringLiteral("tab_id"), nentTab }, { QStringLiteral("key"), QStringLiteral("Enter") } });
                    bool const nentNoAttn = !nentRes.value(QStringLiteral("attention_requested")).toBool(false)
                        && !tabMgr->spaceNeedsAttention(captchaSpaceId);
                    QJsonObject const nentWait = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("wait") }, { QStringLiteral("tab_id"), nentTab }, { QStringLiteral("text"), QStringLiteral("Clean destination") }, { QStringLiteral("timeout_ms"), 3000 } });
                    bool const navEnterOk = nentFocused && isCleanOk(nentRes) && nentNoAttn
                        && isCleanOk(nentWait)
                        && tabUrlOf(nentTab).contains(QStringLiteral("/captcha-nav-dest"))
                        && !tabMgr->spaceNeedsAttention(captchaSpaceId);

                    // 18. Navigation onto a page that DOES show a CAPTCHA -> click clean, next snapshot reports needs_attention and flags Space
                    int const ncapTab = openFixture(QStringLiteral("/captcha-nav-start"));
                    tabMgr->clearSpaceAttention(captchaSpaceId);
                    QJsonObject const ncapClick = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("click") }, { QStringLiteral("tab_id"), ncapTab }, { QStringLiteral("selector"), QStringLiteral("#nav-cap-link") } });
                    bool const ncapClickClean = isCleanOk(ncapClick) && !tabMgr->spaceNeedsAttention(captchaSpaceId);
                    bool const ncapReady = waitTabReady(ncapTab, QStringLiteral("/captcha-interstitial"));
                    waitUntil([]() { return false; }, 120);
                    QJsonObject const ncapSnap = resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("snapshot") }, { QStringLiteral("tab_id"), ncapTab } });
                    bool const navToCapOk = ncapClickClean && ncapReady
                        && isCaptchaBlocked(ncapSnap)
                        && tabMgr->spaceNeedsAttention(captchaSpaceId);

                    for (int tid : { dormantTab, hiddenTab, rcTab, tsTab, intTab, subTab, entTab, btnKeyTab, txtTab, inlTab, kpTab, khTab, tmpTab, psTab, shTab, toTab, jsTab, rqTab, nclkTab, nentTab, ncapTab }) {
                        if (tid >= 0) {
                            resumeAndSend(QJsonObject {
                                { QStringLiteral("type"), QStringLiteral("close_tab") },
                                { QStringLiteral("tab_id"), tid },
                            });
                        }
                    }
                    tabMgr->clearSpaceAttention(captchaSpaceId);

                    bool const step19Ok = dormantOk && hiddenOk && rcOk && tsOk && intOk
                        && submitOk && textCapOk && inlineTextOk && kpOk && khOk && tamperOk
                        && poisonOk && shadowOk && toctouOk && jsSubOk && reqSubOk
                        && navClickOk && navEnterOk && navToCapOk;
                    reportStep(
                        QStringLiteral("19.captcha-visibility-and-partial-form-flow"),
                        step19Ok,
                        QStringLiteral("dormant=%1 hidden=%2 rc=%3(attn=%4,wait=%5,back=%6,prev=%7,in=%8,cbExp=%9) ts=%10 inter=%11(next=%12) submit=%13(c=%14/%15,ent=%16/%17,btnSp=%18,btnEn=%19/%20) textCap=%21(r=%22,s=%23,shot=%24,f=%25,c=%26,k=%27,stay=%28) inline=%29(s=%30,name=%31,ansExp=%32,fn=%33,fc=%34,cs=%35/%36) keyPlain=%37(f=%38,s=%39,k=%40,t=%41) keyHostile=%42(f=%43,s=%44,k=%45,t=%46) tamper=%47(s=%48,f=%49,c=%50,shot=%51) poison=%52(f=%53,s=%54,k=%55,t=%56) shadow=%57(f=%58,k=%59,t=%60) toctou=%61(f=%62,s=%63,k=%64,t=%65) jsSub=%66(c=%67/%68) reqSub=%69(f=%70/%71) navClick=%72(c=%73,noAttn=%74,w=%75) navEnter=%76(f=%77,k=%78,noAttn=%79,w=%80) navToCap=%81(cClean=%82,ready=%83,s=%84)")
                            .arg(dormantOk ? "true" : "false")
                            .arg(hiddenOk ? "true" : "false")
                            .arg(rcOk ? "true" : "false")
                            .arg(rcAttentionSet ? "true" : "false")
                            .arg(rcWait.value(QStringLiteral("status")).toString())
                            .arg(rcKeyBack.value(QStringLiteral("status")).toString())
                            .arg(rcClickPreview.value(QStringLiteral("status")).toString())
                            .arg(rcSnapHasInput ? "true" : "false")
                            .arg(rcSnapExposesCheckbox ? "true" : "false")
                            .arg(tsOk ? "true" : "false")
                            .arg(intOk ? "true" : "false")
                            .arg(intNextStep ? "true" : "false")
                            .arg(submitOk ? "true" : "false")
                            .arg(isCaptchaBlocked(subClick) ? "refused" : "OPEN")
                            .arg(subClickStayed ? "stayed" : "SUBMITTED")
                            .arg(isCaptchaBlocked(entKey) ? "refused" : "OPEN")
                            .arg(entStayed ? "stayed" : "SUBMITTED")
                            .arg(isCaptchaBlocked(btnSpace) ? "refused" : "OPEN")
                            .arg(isCaptchaBlocked(btnEnter) ? "refused" : "OPEN")
                            .arg(btnKeyStayed ? "stayed" : "SUBMITTED")
                            .arg(textCapOk ? "true" : "false")
                            .arg(isCaptchaBlocked(tcRead) ? "blk" : "OPEN")
                            .arg(isCaptchaBlocked(tcSnap) ? "blk" : "OPEN")
                            .arg(isCaptchaBlocked(tcShot) ? "blk" : "OPEN")
                            .arg(isCaptchaBlocked(tcFill) ? "blk" : "OPEN")
                            .arg(isCaptchaBlocked(tcClick) ? "blk" : "OPEN")
                            .arg(isCaptchaBlocked(tcKey) ? "blk" : "OPEN")
                            .arg(tcStayed ? "stayed" : "SUBMITTED")
                            .arg(inlineTextOk ? "true" : "false")
                            .arg(inlSnap.value(QStringLiteral("status")).toString())
                            .arg(inlHasName ? "true" : "false")
                            .arg(inlExposesAnswer ? "true" : "false")
                            .arg(inlFillName.value(QStringLiteral("status")).toString())
                            .arg(isCaptchaBlocked(inlFillCap) ? "refused" : "OPEN")
                            .arg(isCaptchaBlocked(inlClickSub) ? "refused" : "OPEN")
                            .arg(inlStayed ? "stayed" : "SUBMITTED")
                            .arg(kpOk ? "true" : "false")
                            .arg(kpFocused ? "true" : "false")
                            .arg(kpSnap.value(QStringLiteral("status")).toString())
                            .arg(isCaptchaBlocked(kpKey) ? "refused" : "OPEN")
                            .arg(kpTitle)
                            .arg(khOk ? "true" : "false")
                            .arg(khFocused ? "true" : "false")
                            .arg(khSnap.value(QStringLiteral("status")).toString())
                            .arg(isCaptchaBlocked(khKey) ? "refused" : "OPEN")
                            .arg(khTitle)
                            .arg(tamperOk ? "true" : "false")
                            .arg(isCaptchaBlocked(tmpSnap) ? "blk" : "OPEN")
                            .arg(isCaptchaBlocked(tmpFill) ? "blk" : "OPEN")
                            .arg(isCaptchaBlocked(tmpClick) ? "blk" : "OPEN")
                            .arg(isCaptchaBlocked(tmpShot) ? "blk" : "OPEN")
                            .arg(poisonOk ? "true" : "false")
                            .arg(psFocused ? "true" : "false")
                            .arg(isCaptchaBlocked(psSnap) ? "blk" : "OPEN")
                            .arg(isCaptchaBlocked(psKey) ? "refused" : "OPEN")
                            .arg(psTitle)
                            .arg(shadowOk ? "true" : "false")
                            .arg(shFocused ? "true" : "false")
                            .arg(shKey.value(QStringLiteral("status")).toString())
                            .arg(shTitle)
                            .arg(toctouOk ? "true" : "false")
                            .arg(toFocused ? "true" : "false")
                            .arg(toSnap.value(QStringLiteral("status")).toString())
                            .arg(toKey.value(QStringLiteral("status")).toString())
                            .arg(toTitle)
                            .arg(jsSubOk ? "true" : "false")
                            .arg(isCaptchaBlocked(jsClick) ? "refused" : "OPEN")
                            .arg(jsStayed ? "stayed" : "SUBMITTED")
                            .arg(reqSubOk ? "true" : "false")
                            .arg(isCaptchaBlocked(rqFill) ? "refused" : "OPEN")
                            .arg(rqStayed ? "stayed" : "SUBMITTED")
                            .arg(navClickOk ? "true" : "false")
                            .arg(nclkRes.value(QStringLiteral("status")).toString())
                            .arg(nclkNoAttn ? "true" : "false")
                            .arg(nclkWait.value(QStringLiteral("status")).toString())
                            .arg(navEnterOk ? "true" : "false")
                            .arg(nentFocused ? "true" : "false")
                            .arg(nentRes.value(QStringLiteral("status")).toString())
                            .arg(nentNoAttn ? "true" : "false")
                            .arg(nentWait.value(QStringLiteral("status")).toString())
                            .arg(navToCapOk ? "true" : "false")
                            .arg(ncapClickClean ? "true" : "false")
                            .arg(ncapReady ? "true" : "false")
                            .arg(ncapSnap.value(QStringLiteral("status")).toString()));
                }

                // Check 19a (RAV-259): on a page whose security policy refuses inline styles the CAPTCHA check still
                // works: scrolling and clicking go through on ordinary pages, a real CAPTCHA there is still refused,
                // and a page the check can't look at says so instead of naming a CAPTCHA.
                {
                    QString const spaceId = tabMgr->createWorkspace(QStringLiteral("StrictPolicySpace"));
                    config->setSpaceAutomationTrust(spaceId, QStringLiteral("full-control"));
                    config->setSpaceLoginsMode(spaceId, QStringLiteral("shared"));
                    config->setSpaceAutomationAllowAuth(spaceId, true);
                    config->addSpaceAutomationDomain(spaceId, QStringLiteral("127.0.0.1"));
                    config->flushPendingWrites();
                    if (tabMgr->activeWorkspaceId() == spaceId)
                        tabMgr->switchWorkspace(roSpaceId);

                    QList<int> tabs;
                    auto open = [&](QString const& path) {
                        int const tid = tabMgr->createAgentTab(spaceId, baseUrl + path);
                        waitTabReady(tid, path);
                        tabs.append(tid);
                        return tid;
                    };
                    auto ask = [&](int tabId, QString const& type, QString const& name = {}, QString const& value = {}) {
                        QJsonObject request { { QStringLiteral("type"), type }, { QStringLiteral("tab_id"), tabId } };
                        if (!name.isEmpty())
                            request.insert(name, value);
                        return resumeAndSend(request);
                    };
                    auto fine = [](QJsonObject const& r) {
                        return r.value(QStringLiteral("ok")).toBool(false) && r.value(QStringLiteral("status")).toString() == QStringLiteral("ok");
                    };
                    auto refused = [](QJsonObject const& r) {
                        return !r.value(QStringLiteral("ok")).toBool(true) && r.value(QStringLiteral("reason")).toString() == QStringLiteral("captcha");
                    };
                    // Asks the page until it answers yes: how long a scroll or a click takes doesn't matter.
                    auto becomesTrue = [&](int tabId, QString const& script) {
                        auto* view = tabMgr->webViewForTab(tabId);
                        QElapsedTimer t;
                        t.start();
                        while (view && t.elapsed() < 15000) {
                            QString answer;
                            bool answered = false;
                            view->evaluateJavaScript(script, [&](QString const& r) { answer = r; answered = true; });
                            waitUntil([&]() { return answered; }, 15000);
                            if (answer.contains(QStringLiteral("yes")))
                                return true;
                            waitUntil([]() { return false; }, 50);
                        }
                        return false;
                    };
                    tabMgr->clearSpaceAttention(spaceId);

                    int const timeline = open(QStringLiteral("/strict-policy-timeline"));
                    QJsonObject const read = ask(timeline, QStringLiteral("read"));
                    QJsonObject const snap = ask(timeline, QStringLiteral("snapshot"));
                    QJsonObject const down = ask(timeline, QStringLiteral("key"), QStringLiteral("key"), QStringLiteral("ArrowDown"));
                    QJsonObject const space = ask(timeline, QStringLiteral("key"), QStringLiteral("key"), QStringLiteral("Space"));
                    bool const scrolled = becomesTrue(timeline, QStringLiteral("window.scrollY > 0 ? 'yes' : 'no'"));
                    int const map = open(QStringLiteral("/strict-policy-map"));
                    QJsonObject const click = ask(map, QStringLiteral("click"), QStringLiteral("selector"), QStringLiteral("#map"));
                    bool const clicked = becomesTrue(map, QStringLiteral("document.getElementById('clicks').textContent === '1' ? 'yes' : 'no'"));
                    bool const quiet = !tabMgr->spaceNeedsAttention(spaceId);
                    bool const ordinaryOk = fine(read) && fine(snap) && fine(down) && fine(space) && scrolled && fine(click) && clicked && quiet;

                    int const widget = open(QStringLiteral("/strict-policy-widget"));
                    QJsonObject const widgetSnap = ask(widget, QStringLiteral("snapshot"));
                    QJsonObject const widgetClick = ask(widget, QStringLiteral("click"), QStringLiteral("selector"), QStringLiteral("#rc-iframe"));
                    QJsonObject const widgetSend = ask(widget, QStringLiteral("click"), QStringLiteral("selector"), QStringLiteral("#su-go"));
                    bool const widgetOk = widgetSnap.value(QStringLiteral("ok")).toBool(false)
                        && widgetSnap.value(QStringLiteral("reason")).toString() == QStringLiteral("captcha")
                        && refused(widgetClick) && refused(widgetSend);
                    int const wall = open(QStringLiteral("/strict-policy-wall"));
                    QJsonObject const wallKey = ask(wall, QStringLiteral("key"), QStringLiteral("key"), QStringLiteral("Space"));
                    QJsonObject const wallClick = ask(wall, QStringLiteral("click"), QStringLiteral("selector"), QStringLiteral("main"));
                    bool const wallOk = refused(wallKey) && refused(wallClick)
                        && wallKey.value(QStringLiteral("message")).toString().contains(QStringLiteral("full-page CAPTCHA"));
                    int const tampered = open(QStringLiteral("/captcha-classifier-tamper"));
                    QJsonObject const unknown = ask(tampered, QStringLiteral("click"), QStringLiteral("selector"), QStringLiteral("#t-go"));
                    QString const unknownSays = unknown.value(QStringLiteral("message")).toString();
                    bool const unknownOk = fine(unknown);

                    for (int tid : std::as_const(tabs))
                        resumeAndSend(QJsonObject { { QStringLiteral("type"), QStringLiteral("close_tab") }, { QStringLiteral("tab_id"), tid } });
                    tabMgr->clearSpaceAttention(spaceId);
                    auto word = [](QJsonObject const& r) {
                        return r.value(QStringLiteral("status")).toString() + QLatin1Char('/') + r.value(QStringLiteral("reason")).toString();
                    };
                    reportStep(
                        QStringLiteral("19a.captcha-check-on-strict-policy-pages"),
                        ordinaryOk && widgetOk && wallOk && unknownOk,
                        QStringLiteral("ordinary=%1(read=%2 snap=%3 down=%4 space=%5 scrolled=%6 click=%7 clicked=%8 quiet=%9) widget=%10 wall=%11 unknown=%12 '%13'")
                            .arg(ordinaryOk).arg(word(read), word(snap), word(down), word(space)).arg(scrolled).arg(word(click)).arg(clicked).arg(quiet)
                            .arg(widgetOk).arg(wallOk).arg(unknownOk).arg(unknownSays));
                }

                // Check 19c (RAV-291): pages built like X's, driven by the real `ravel` command from start to end.
                {
                    QString const spaceId = tabMgr->createWorkspace(QStringLiteral("XLikeSpace"));
                    config->setSpaceAutomationTrust(spaceId, QStringLiteral("full-control"));
                    config->setSpaceLoginsMode(spaceId, QStringLiteral("shared"));
                    config->setSpaceAutomationAllowAuth(spaceId, true);
                    config->addSpaceAutomationDomain(spaceId, QStringLiteral("127.0.0.1"));
                    config->flushPendingWrites();

                    // The person's own tab in the Space they are using, not one an assistant opened.
                    tabMgr->switchWorkspace(spaceId);
                    int const mine = tabMgr->createTabInWorkspace(spaceId, baseUrl + QStringLiteral("/xlike-feed"), true);
                    waitTabReady(mine, QStringLiteral("/xlike-feed"));

                    QString cli = qEnvironmentVariable("RAVEL_CLI_BIN").trimmed();
                    for (QString const& candidate : { QDir::current().filePath(QStringLiteral("target/debug/ravel")),
                             QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("../../target/debug/ravel")) }) {
                        if (cli.isEmpty() && QFileInfo(candidate).isExecutable())
                            cli = candidate;
                    }
                    QTemporaryDir cliHome;
                    QDir(cliHome.path()).mkpath(QStringLiteral("config/ravel"));
                    QFile cliConfig(cliHome.filePath(QStringLiteral("config/ravel/config.toml")));
                    if (cliConfig.open(QIODevice::WriteOnly))
                        cliConfig.write("[automation]\nenabled = true\n");
                    cliConfig.close();
                    struct Ran {
                        int code { -1 };
                        QString out;
                        QString err;
                        QJsonObject json;
                    };
                    auto ravel = [&](QStringList const& words) {
                        auto env = cliEnvironment();
                        // What it says, and then how it ended, kept in files: the engine collects every child
                        // process that ends, so Qt may not get to see the exit code.
                        QString const base = cliHome.filePath(QStringLiteral("ran"));
                        QFile::remove(base + QStringLiteral(".code"));
                        // `--given <line>`: a whole command line, run by the shell with `ravel` found on PATH.
                        QStringList given;
                        if (words.first() == QStringLiteral("--given")) {
                            env.insert(QStringLiteral("PATH"), QFileInfo(cli).absolutePath() + QLatin1Char(':') + env.value(QStringLiteral("PATH")));
                            env.insert(QStringLiteral("XDG_CONFIG_HOME"), cliHome.filePath(QStringLiteral("config")));
                            given = { QStringLiteral("/bin/sh"), QStringLiteral("-c"), words.last() };
                        }
                        BridgeCliProcess child(env, QStringLiteral("/bin/sh"),
                            QStringList { QStringLiteral("-c"),
                                QStringLiteral("base=$1; shift; \"$@\" >\"$base.out\" 2>\"$base.err\"; echo $? >\"$base.tmp\"; mv \"$base.tmp\" \"$base.code\""),
                                QStringLiteral("sh"), base }
                                + (given.isEmpty() ? QStringList { cli, QStringLiteral("--config"), cliConfig.fileName() } + words : given));
                        waitUntil([&]() { return QFileInfo::exists(base + QStringLiteral(".code")); }, 30000);
                        auto text = [&](char const* suffix) {
                            QFile file(base + QLatin1String(suffix));
                            return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()).trimmed() : QString();
                        };
                        Ran ran;
                        bool isNumber = false;
                        int const code = text(".code").toInt(&isNumber);
                        ran.code = isNumber ? code : -1;
                        ran.out = text(".out");
                        ran.err = text(".err");
                        ran.json = QJsonDocument::fromJson(ran.out.toUtf8()).object();
                        return ran;
                    };
                    auto refOf = [](Ran const& snapshot, QString const& name) {
                        for (QJsonValue const& v : snapshot.json.value(QStringLiteral("elements")).toArray()) {
                            if (v.toObject().value(QStringLiteral("name")).toString() == name)
                                return v.toObject().value(QStringLiteral("ref")).toString();
                        }
                        return QString();
                    };
                    auto word = [](Ran const& r) {
                        return QStringLiteral("%1:%2/%3").arg(r.code).arg(r.json.value(QStringLiteral("status")).toString(), r.json.value(QStringLiteral("reason")).toString());
                    };
                    auto clean = [](Ran const& r) {
                        return r.code == 0 && r.json.value(QStringLiteral("status")).toString() == QStringLiteral("ok");
                    };
                    auto refusedFor = [](Ran const& r, char const* reason) {
                        return r.code == 1 && !r.json.value(QStringLiteral("ok")).toBool(true)
                            && r.json.value(QStringLiteral("reason")).toString() == QLatin1String(reason);
                    };
                    QString const tab = QString::number(mine);
                    QString const j = QStringLiteral("--json");
                    QString const t = QStringLiteral("--tab");
                    auto textOn = [&](QString const& text) {
                        return clean(ravel({ j, QStringLiteral("wait"), t, tab, QStringLiteral("--text"), text, QStringLiteral("--timeout-ms"), QStringLiteral("8000") }));
                    };

                    // 1. A feed with a challenge frame behind it is an ordinary page.
                    bool const feedDrawn = textOn(QStringLiteral("Post number 3"));
                    Ran const feed = ravel({ j, QStringLiteral("snapshot"), t, tab });
                    // 2. Follow the link, fill, save: each step by ref, the text as a plain word.
                    Ran const open = ravel({ j, QStringLiteral("click"), refOf(feed, QStringLiteral("Edit profile")), t, tab });
                    bool const editDrawn = textOn(QStringLiteral("Not saved"));
                    Ran const form = ravel({ j, QStringLiteral("snapshot"), t, tab });
                    QString const bioRef = refOf(form, QStringLiteral("Bio"));
                    Ran const noText = ravel({ QStringLiteral("fill"), bioRef, t, tab });
                    Ran const fill = ravel({ j, QStringLiteral("fill"), bioRef, QStringLiteral("Composed for Linux"), t, tab });
                    Ran const save = ravel({ j, QStringLiteral("click"), refOf(form, QStringLiteral("Save")), t, tab });
                    Ran const saved = ravel({ j, QStringLiteral("read"), t, tab });
                    bool const flowOk = feedDrawn && clean(feed) && clean(open) && editDrawn && clean(form)
                        && noText.code == 1 && noText.err.contains(QStringLiteral("Usage: ravel fill"))
                        && clean(fill) && clean(save)
                        && saved.json.value(QStringLiteral("markdown")).toString().contains(QStringLiteral("Saved: Composed for Linux"));
                    reportStep(QStringLiteral("19c.x-like-page-snapshot-click-fill-save-with-the-command"), flowOk,
                        QStringLiteral("cli=%1 drawn=%2 feed=%3 open=%4 edit=%5 form=%6 noText=%7 fill=%8 save=%9 saved=%10 err='%11'")
                            .arg(cli.isEmpty() ? QStringLiteral("missing: cargo build -p ravel-cli") : QStringLiteral("found")).arg(feedDrawn)
                            .arg(word(feed), word(open)).arg(editDrawn).arg(word(form)).arg(noText.code)
                            .arg(word(fill), word(save), saved.json.value(QStringLiteral("markdown")).toString().simplified().left(80), feed.err.left(160)));

                    // 3. What didn't happen is an error: a list without that choice, a number field given words, a
                    //    button that is off, a ref that is gone.
                    Ran const label = ravel({ j, QStringLiteral("fill"), refOf(form, QStringLiteral("Kind")), QStringLiteral("Business"), t, tab });
                    Ran const noChoice = ravel({ j, QStringLiteral("fill"), refOf(form, QStringLiteral("Kind")), QStringLiteral("Pirate"), t, tab });
                    Ran const notNumber = ravel({ j, QStringLiteral("fill"), refOf(form, QStringLiteral("Age")), QStringLiteral("old"), t, tab });
                    Ran const off = ravel({ j, QStringLiteral("click"), refOf(form, QStringLiteral("Delete")), t, tab });
                    Ran const gone = ravel({ j, QStringLiteral("click"), QStringLiteral("@e999"), t, tab });
                    //    A field that writes the text its own way has it, also the second time.
                    bool phoneOk = true;
                    for (int times = 0; times < 2; ++times)
                        phoneOk = clean(ravel({ j, QStringLiteral("fill"), refOf(form, QStringLiteral("Phone")), QStringLiteral("5551234567"), t, tab })) && phoneOk;
                    //    One where the page puts the old text back hasn't, however alike the two are.
                    QStringList putBack;
                    for (auto const& [name, given] : { std::pair { "Motto", "Old bio" }, std::pair { "Motto", "text" }, std::pair { "Motto", "old bio text" },
                             std::pair { "Price", "15" }, std::pair { "Price", "-1.5" }, std::pair { "Total", "123456789" } }) {
                        Ran const r = ravel({ j, QStringLiteral("fill"), refOf(form, QString::fromLatin1(name)), QStringLiteral("--value"), QString::fromLatin1(given), t, tab });
                        if (!refusedFor(r, "text_not_kept"))
                            putBack.append(QString::fromLatin1(given) + QLatin1Char('=') + word(r));
                    }
                    //    The choices are words of the page: never in the message, and marked.
                    bool const choicesOk = noChoice.json.value(QStringLiteral("choices")).toArray().contains(QStringLiteral("Business"))
                        && !noChoice.json.value(QStringLiteral("message")).toString().contains(QStringLiteral("Business"))
                        && noChoice.json.value(QStringLiteral("untrusted")).toObject().value(QStringLiteral("fields")).toArray().contains(QStringLiteral("choices"));
                    bool const loudOk = phoneOk && putBack.isEmpty() && choicesOk && clean(label) && refusedFor(noChoice, "no_such_option") && refusedFor(notNumber, "text_not_kept")
                        && refusedFor(off, "element_disabled") && refusedFor(gone, "element_not_found");
                    reportStep(QStringLiteral("19d.an-action-that-did-nothing-is-an-error"), loudOk,
                        QStringLiteral("label=%1 choice=%2 number=%3 off=%4 gone=%5 phone=%6 choicesMarked=%7 putBackButOk=%8")
                            .arg(word(label), word(noChoice), word(notNumber), word(off), word(gone)).arg(phoneOk).arg(choicesOk).arg(putBack.join(QLatin1Char(' '))));

                    QList<int> knownTabs;
                    for (auto const& entry : tabMgr->tabs())
                        knownTabs.append(entry.id);
                    // 4. navigate leaves the page of the person's tab alone in the Space they are using, also with Full
                    //    access. The refusal gives a command that works as it is, in the background.
                    auto* quickWindow = qobject_cast<QQuickWindow*>(rootWindow);
                    tabMgr->focusActiveWebView();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    QQuickItem* const focusedBefore = quickWindow ? quickWindow->activeFocusItem() : nullptr;
                    QStringList moved;
                    auto personUndisturbed = [&](QString const& after) {
                        if (tabMgr->activeWorkspaceId() != spaceId)
                            moved << after + QStringLiteral(":Space");
                        if (tabMgr->activeTabId() != mine)
                            moved << after + QStringLiteral(":tab");
                        if (quickWindow && quickWindow->activeFocusItem() != focusedBefore)
                            moved << after + QStringLiteral(":focus");
                        if (!tabMgr->webViewForTab(mine) || !tabMgr->webViewForTab(mine)->hasLivePageView())
                            moved << after + QStringLiteral(":page");
                    };
                    personUndisturbed(QStringLiteral("start"));
                    QString const pageBefore = tabMgr->webViewForTab(mine) ? tabMgr->webViewForTab(mine)->committedUrl() : QString();
                    QString const target = baseUrl + QStringLiteral("/xlike-feed?it's");
                    Ran const mineRefused = ravel({ j, QStringLiteral("navigate"), target, t, tab });
                    QString const says = mineRefused.json.value(QStringLiteral("message")).toString();
                    qsizetype const from = says.indexOf(QStringLiteral("ravel open-tab "));
                    qsizetype const to = says.indexOf(QStringLiteral(" (or call the tool"));
                    int own = -1;
                    if (from >= 0 && to > from) {
                        // Exactly as written, by a shell.
                        Ran const opened = ravel({ QStringLiteral("--given"), says.mid(from, to - from) });
                        QSet<int> const before(knownTabs.cbegin(), knownTabs.cend());
                        for (auto const& entry : tabMgr->tabs()) {
                            if (opened.code == 0 && entry.agentOpened && entry.workspaceId == spaceId && !before.contains(entry.id))
                                own = entry.id;
                        }
                    }
                    bool const ownLoaded = own >= 0 && waitTabReady(own, QStringLiteral("/xlike-feed?it"));
                    personUndisturbed(QStringLiteral("suggested"));
                    Ran const elsewhere = ravel({ j, QStringLiteral("navigate"), QStringLiteral("https://not-allowed.invalid/"), t, tab });
                    config->setSpaceAutomationTrust(spaceId, QStringLiteral("read-only"));
                    // Read-only: the advice is a command that works from there, or none at all.
                    Ran const readOnly = ravel({ j, QStringLiteral("navigate"), baseUrl + QStringLiteral("/xlike-edit"), t, tab });
                    auto messageOf = [](Ran const& r) { return r.json.value(QStringLiteral("message")).toString(); };
                    QString const advice = messageOf(readOnly);
                    qsizetype const adviceFrom = advice.indexOf(QStringLiteral("ravel open-tab "));
                    qsizetype const adviceTo = advice.indexOf(QStringLiteral(" (or call the tool"));
                    int const autoTabsBefore = tabMgr->workspaceTabCount(autoId);
                    Ran advised;
                    if (adviceFrom >= 0 && adviceTo > adviceFrom)
                        advised = ravel({ QStringLiteral("--given"), advice.mid(adviceFrom, adviceTo - adviceFrom) });
                    bool adviceOk = refusedFor(readOnly, "read_only_violation") && advised.code == 0 && tabMgr->workspaceTabCount(autoId) == autoTabsBefore + 1;
                    config->setSpaceAutomationTrust(autoId, QStringLiteral("off"));
                    Ran const noAdvice = ravel({ j, QStringLiteral("navigate"), baseUrl + QStringLiteral("/xlike-edit"), t, tab });
                    adviceOk = adviceOk && refusedFor(noAdvice, "read_only_violation") && !messageOf(noAdvice).contains(QStringLiteral("open-tab"))
                        && messageOf(noAdvice).contains(QStringLiteral("still read"));
                    config->setSpaceAutomationTrust(autoId, QStringLiteral("full-control"));
                    config->setSpaceAutomationTrust(spaceId, QStringLiteral("full-control"));
                    for (auto const& entry : tabMgr->tabs()) {
                        if (entry.workspaceId == autoId && entry.agentOpened && !knownTabs.contains(entry.id)) {
                            tabMgr->closeTab(entry.id);
                            break;
                        }
                    }
                    bool const samePage = tabMgr->webViewForTab(mine) && !pageBefore.isEmpty() && tabMgr->webViewForTab(mine)->committedUrl() == pageBefore;
                    reportStep(QStringLiteral("19e.navigate-leaves-the-persons-tab-alone-and-says-what-to-run"),
                        refusedFor(mineRefused, "user_visible_tab") && says.contains(QStringLiteral("belongs to the person")) && ownLoaded && samePage
                            && refusedFor(elsewhere, "domain_not_allowed") && !elsewhere.out.contains(QStringLiteral("not-allowed.invalid"))
                            && adviceOk && advice.contains(QStringLiteral("Read-only")),
                        QStringLiteral("refused=%1 '%2' own=%3 loaded=%4 samePage=%5 elsewhere=%6 readOnly=%7 '%8'")
                            .arg(word(mineRefused), says).arg(own).arg(ownLoaded).arg(samePage).arg(word(elsewhere)).arg(word(readOnly) + QLatin1Char(',') + QString::number(advised.code) + QLatin1Char(',') + word(noAdvice)).arg(advice + QStringLiteral(" / ") + messageOf(noAdvice)));

                    // 4b. In the Space the person is using, with Full access: no command changes the tab in front, the
                    //     Space or the keyboard focus, whether it works in their tab or in the assistant's own.
                    QString const ownTab = QString::number(own);
                    QString const spaceFlag = QStringLiteral("--space");
                    bool const popUpsBlocked = RavelWebApplication::the().blocks_pop_ups();
                    RavelWebApplication::the().set_blocks_pop_ups(false);
                    QStringList didNotRun;
                    for (QString const& id : { tab, ownTab }) {
                        for (QStringList const& words : std::initializer_list<QStringList> {
                                 { QStringLiteral("tabs") },
                                 { QStringLiteral("snapshot"), t, id },
                                 { QStringLiteral("read"), t, id },
                                 { QStringLiteral("click"), QStringLiteral("--selector"), QStringLiteral("#new-tab-link"), t, id },
                                 { QStringLiteral("click"), QStringLiteral("--selector"), QStringLiteral("#bring-to-front"), t, id },
                                 { QStringLiteral("fill"), QStringLiteral("--selector"), QStringLiteral("#name"), QStringLiteral("Ravel"), t, id },
                                 { QStringLiteral("type"), QStringLiteral(" browser"), t, id },
                                 { QStringLiteral("key"), QStringLiteral("Tab"), t, id },
                                 { QStringLiteral("key"), QStringLiteral("Enter"), t, id },
                                 { QStringLiteral("wait"), QStringLiteral("--ms"), QStringLiteral("50"), t, id },
                                 { QStringLiteral("screenshot"), t, id },
                                 { QStringLiteral("console"), t, id },
                             }) {
                            if (words.first() == QStringLiteral("tabs")) {
                                // Each tab gets a page with something to click and fill first.
                                if (auto* v = tabMgr->webViewForTab(id.toInt()))
                                    v->loadUrl(baseUrl + QStringLiteral("/xlike-focus"));
                                waitTabReady(id.toInt(), QStringLiteral("/xlike-focus"));
                            }
                            Ran const ran = ravel(QStringList { j } + words);
                            waitUntil([]() { return false; }, 80);
                            if (ran.code != 0)
                                didNotRun << words.first() + QLatin1Char('=') + word(ran);
                            personUndisturbed(words.mid(0, 3).join(QLatin1Char(' ')) + (id == tab ? QStringLiteral("(theirs)") : QStringLiteral("(own)")));
                        }
                    }
                    RavelWebApplication::the().set_blocks_pop_ups(popUpsBlocked);
                    for (QStringList const& words : std::initializer_list<QStringList> {
                             { QStringLiteral("navigate"), baseUrl + QStringLiteral("/xlike-feed"), t, ownTab },
                             { QStringLiteral("open"), QStringLiteral("--visible"), spaceFlag, spaceId, baseUrl + QStringLiteral("/xlike-feed") },
                             { QStringLiteral("switch-space"), autoId },
                             { QStringLiteral("switch-space"), spaceId },
                             { QStringLiteral("leave"), t, ownTab },
                             { QStringLiteral("close-tab"), t, tab },
                             { QStringLiteral("sleep-tab"), t, tab },
                             { QStringLiteral("close-tab"), t, ownTab },
                             { QStringLiteral("split"), baseUrl + QStringLiteral("/xlike-feed") },
                         }) {
                        ravel(QStringList { j } + words);
                        waitUntil([]() { return false; }, 80);
                        personUndisturbed(words.first());
                    }
                    reportStep(QStringLiteral("19i.no-command-changes-the-tab-in-front-the-space-or-the-focus"), moved.isEmpty() && didNotRun.isEmpty(),
                        QStringLiteral("changed=%1 didNotRun=%2").arg(moved.isEmpty() ? QStringLiteral("none") : moved.join(QStringLiteral(", ")),
                            didNotRun.isEmpty() ? QStringLiteral("none") : didNotRun.join(QStringLiteral(", "))));

                    // 5. A page that draws late is waited for; one that never does is an error, not an empty success.
                    int const late = tabMgr->createAgentTab(spaceId, baseUrl + QStringLiteral("/xlike-home"));
                    waitTabReady(late, QStringLiteral("/xlike-home"));
                    Ran const early = ravel({ j, QStringLiteral("snapshot"), t, QString::number(late) });
                    Ran const lateRead = ravel({ j, QStringLiteral("read"), t, QString::number(late) });
                    int const empty = tabMgr->createAgentTab(spaceId, baseUrl + QStringLiteral("/xlike-empty"));
                    waitTabReady(empty, QStringLiteral("/xlike-empty"));
                    Ran const emptyRead = ravel({ QStringLiteral("read"), t, QString::number(empty) });
                    bool const readOk = early.code == 0
                        && lateRead.code == 0 && lateRead.json.value(QStringLiteral("markdown")).toString().contains(QStringLiteral("Post number 3"))
                        && emptyRead.code == 1 && emptyRead.err.contains(QStringLiteral("page_empty"));
                    reportStep(QStringLiteral("19f.a-late-page-is-waited-for-and-an-empty-one-is-an-error"), readOk,
                        QStringLiteral("early=%1 late=%2 '%3' empty=%4 '%5'").arg(word(early), word(lateRead),
                            lateRead.json.value(QStringLiteral("markdown")).toString().simplified().left(60)).arg(emptyRead.code).arg(emptyRead.err.left(160)));

                    // 6. A challenge that is the page, or covers one, is still a full-page CAPTCHA, and its frame is never used.
                    bool wallsOk = true;
                    QStringList walls;
                    QList<int> wallTabs;
                    for (QString const& path : { QStringLiteral("/xlike-challenge"), QStringLiteral("/xlike-challenge-over-page") }) {
                        int const wall = tabMgr->createAgentTab(spaceId, baseUrl + path);
                        wallTabs.append(wall);
                        waitTabReady(wall, path);
                        waitUntil([]() { return false; }, 200);
                        QString const id = QString::number(wall);
                        Ran const snap = ravel({ j, QStringLiteral("snapshot"), t, id });
                        Ran const frame = ravel({ j, QStringLiteral("click"), QStringLiteral("--selector"), QStringLiteral("#arkoseFrame"), t, id });
                        Ran const key = ravel({ j, QStringLiteral("key"), QStringLiteral("Enter"), t, id });
                        wallsOk = wallsOk && refusedFor(snap, "captcha") && refusedFor(frame, "captcha") && refusedFor(key, "captcha")
                            && snap.json.value(QStringLiteral("message")).toString().contains(QStringLiteral("full-page CAPTCHA"));
                        walls.append(path + QLatin1Char('=') + word(snap) + QLatin1Char(',') + word(frame) + QLatin1Char(',') + word(key));
                    }
                    // Unclear: the frame shows through the gaps of a feed that can be used. The page, with a warning.
                    int const gaps = tabMgr->createAgentTab(spaceId, baseUrl + QStringLiteral("/xlike-feed?see-through"));
                    wallTabs.append(gaps);
                    waitTabReady(gaps, QStringLiteral("/xlike-feed?see-through"));
                    Ran warned;
                    for (int tries = 0; tries < 20 && warned.code != 0; ++tries) { // until its script has drawn it
                        waitUntil([]() { return false; }, 200);
                        warned = ravel({ j, QStringLiteral("snapshot"), t, QString::number(gaps) });
                    }
                    Ran const gapFrame = ravel({ j, QStringLiteral("click"), QStringLiteral("--selector"), QStringLiteral("#arkoseFrame"), t, QString::number(gaps) });
                    wallsOk = wallsOk && warned.code == 0 && warned.json.value(QStringLiteral("reason")).toString() == QStringLiteral("captcha")
                        && !refOf(warned, QStringLiteral("Edit profile")).isEmpty() && refusedFor(gapFrame, "captcha");
                    walls.append(QStringLiteral("gaps=") + word(warned) + QLatin1Char(',') + word(gapFrame));
                    // Behind an ordinary page the frame still can't be used.
                    ravel({ j, QStringLiteral("navigate"), baseUrl + QStringLiteral("/xlike-feed"), t, QString::number(late) });
                    waitTabReady(late, QStringLiteral("/xlike-feed"));
                    Ran const hiddenFrame = ravel({ j, QStringLiteral("click"), QStringLiteral("--selector"), QStringLiteral("#arkoseFrame"), t, QString::number(late) });
                    wallsOk = wallsOk && refusedFor(hiddenFrame, "captcha");
                    reportStep(QStringLiteral("19g.real-full-page-challenges-are-still-reported"), wallsOk,
                        walls.join(QLatin1Char(' ')) + QStringLiteral(" behind=") + word(hiddenFrame));

                    // 6b. A real full-page challenge with a few links on it: never sent, by click or by key. With a
                    //     field on the page the page can be read, with the warning, and the links still work.
                    bool sentNone = true;
                    QStringList asked;
                    for (QString const& path : { QStringLiteral("/xlike-wall?form"), QStringLiteral("/xlike-wall?shadow"), QStringLiteral("/xlike-wall?search") }) {
                        int const wall = tabMgr->createAgentTab(spaceId, baseUrl + path);
                        wallTabs.append(wall);
                        waitTabReady(wall, path);
                        waitUntil([]() { return false; }, 200);
                        QString const id = QString::number(wall);
                        bool const readable = path.endsWith(QStringLiteral("search"));
                        QString const button = path.endsWith(QStringLiteral("shadow")) ? QStringLiteral("#host") : QStringLiteral("#verify");
                        Ran const snap = ravel({ j, QStringLiteral("snapshot"), t, id });
                        Ran const read = ravel({ j, QStringLiteral("read"), t, id });
                        Ran const press = ravel({ j, QStringLiteral("click"), QStringLiteral("--selector"), button, t, id });
                        if (auto* v = tabMgr->webViewForTab(wall))
                            v->evaluateJavaScript(QStringLiteral("document.querySelector('%1').focus()").arg(button), [](QString const&) {}, 2000);
                        waitUntil([]() { return false; }, 200);
                        Ran const enter = ravel({ j, QStringLiteral("key"), QStringLiteral("Enter"), t, id });
                        waitUntil([]() { return false; }, 300);
                        bool ok = refusedFor(press, "captcha") && refusedFor(enter, "captcha");
                        QString more;
                        if (readable) {
                            auto warnedOf = [&](Ran const& r) {
                                return r.code == 0 && r.json.value(QStringLiteral("status")).toString() == QStringLiteral("needs_attention")
                                    && r.json.value(QStringLiteral("reason")).toString() == QStringLiteral("captcha");
                            };
                            Ran const search = ravel({ j, QStringLiteral("fill"), QStringLiteral("--selector"), QStringLiteral("#q"), QStringLiteral("help"), t, id });
                            ok = ok && warnedOf(snap) && warnedOf(read) && !refOf(snap, QStringLiteral("Help")).isEmpty() && warnedOf(search);
                            more = QLatin1Char(',') + word(search);
                        } else {
                            ok = ok && refusedFor(snap, "captcha") && refusedFor(read, "captcha");
                        }
                        auto* v = tabMgr->webViewForTab(wall);
                        ok = ok && v && v->committedUrl().contains(path);
                        sentNone = sentNone && ok;
                        asked.append(path + QLatin1Char('=') + QStringList { word(snap), word(read), word(press), word(enter) }.join(QLatin1Char(',')) + more);
                    }
                    // However the page gives a part of the challenge its name, it is not pressed. Another box is.
                    int const named = tabMgr->createAgentTab(spaceId, baseUrl + QStringLiteral("/xlike-wall?names"));
                    wallTabs.append(named);
                    waitTabReady(named, QStringLiteral("/xlike-wall?names"));
                    waitUntil([]() { return false; }, 200);
                    QString const namedId = QString::number(named);
                    Ran const names = ravel({ j, QStringLiteral("snapshot"), t, namedId });
                    int called = 0;
                    for (QJsonValue const& v : names.json.value(QStringLiteral("elements")).toArray())
                        called += v.toObject().value(QStringLiteral("name")).toString() == QStringLiteral("Verify you are human");
                    asked.append(QStringLiteral("names=%1,%2").arg(word(names)).arg(called));
                    // The button whose visible text is Go keeps that name. Its
                    // challenge label still blocks clicks, just like the other four.
                    sentNone = sentNone && names.code == 0 && called == 4 && !refOf(names, QStringLiteral("Go")).isEmpty();
                    for (char const* id : { "inlabel", "forlabel", "labelledby", "buttonby", "picture", "robot", "noname" }) {
                        Ran const press = ravel({ j, QStringLiteral("click"), QStringLiteral("--selector"), QLatin1Char('#') + QString::fromLatin1(id), t, namedId });
                        sentNone = sentNone && refusedFor(press, "captcha");
                        asked.append(QString::fromLatin1(id) + QLatin1Char('=') + word(press));
                    }
                    Ran const nonePressed = ravel({ j, QStringLiteral("read"), t, namedId });
                    Ran const remember = ravel({ j, QStringLiteral("click"), QStringLiteral("--selector"), QStringLiteral("#remember"), t, namedId });
                    Ran const onePressed = ravel({ j, QStringLiteral("read"), t, namedId });
                    sentNone = sentNone && nonePressed.json.value(QStringLiteral("markdown")).toString().contains(QStringLiteral("none"))
                        && remember.code == 0 && onePressed.json.value(QStringLiteral("markdown")).toString().contains(QStringLiteral("remember"));
                    asked.append(QStringLiteral("remember=") + word(remember));
                    reportStep(QStringLiteral("19k.a-real-challenge-with-links-is-never-sent"), sentNone, asked.join(QLatin1Char(' ')));

                    // 6c. A challenge that shows is mentioned, however small it is and whatever see-through thing is
                    //     over it, and nothing is sent. With no words on the page it is a CAPTCHA, not an empty page.
                    bool shownOk = true;
                    asked.clear();
                    for (QString const& path : { QStringLiteral("/xlike-small?scaled"), QStringLiteral("/xlike-small?tiny"), QStringLiteral("/xlike-small?layer"), QStringLiteral("/xlike-small?faded"),
                             QStringLiteral("/xlike-small?gradient"), QStringLiteral("/xlike-small?through") }) {
                        int const small = tabMgr->createAgentTab(spaceId, baseUrl + path);
                        wallTabs.append(small);
                        waitTabReady(small, path);
                        waitUntil([]() { return false; }, 200);
                        QString const id = QString::number(small);
                        Ran const snap = ravel({ j, QStringLiteral("snapshot"), t, id });
                        Ran const fillName = ravel({ j, QStringLiteral("fill"), QStringLiteral("--selector"), QStringLiteral("#name"), QStringLiteral("Ravel"), t, id });
                        Ran const send = ravel({ j, QStringLiteral("click"), QStringLiteral("--selector"), QStringLiteral("#save"), t, id });
                        Ran const frame = ravel({ j, QStringLiteral("click"), QStringLiteral("--selector"), QStringLiteral("#arkoseFrame"), t, id });
                        shownOk = shownOk && snap.code == 0 && snap.json.value(QStringLiteral("reason")).toString() == QStringLiteral("captcha")
                            && !refOf(snap, QStringLiteral("Save")).isEmpty() && fillName.code == 0 && refusedFor(send, "captcha") && refusedFor(frame, "captcha");
                        asked.append(path + QLatin1Char('=') + QStringList { word(snap), word(fillName), word(send), word(frame) }.join(QLatin1Char(',')));
                    }
                    int const wordless = tabMgr->createAgentTab(spaceId, baseUrl + QStringLiteral("/xlike-only"));
                    wallTabs.append(wordless);
                    waitTabReady(wordless, QStringLiteral("/xlike-only"));
                    Ran const wordlessRead = ravel({ j, QStringLiteral("read"), t, QString::number(wordless) });
                    shownOk = shownOk && wordlessRead.json.value(QStringLiteral("status")).toString() == QStringLiteral("needs_attention")
                        && wordlessRead.json.value(QStringLiteral("reason")).toString() == QStringLiteral("captcha");
                    reportStep(QStringLiteral("19l.a-challenge-that-shows-is-always-mentioned"), shownOk,
                        asked.join(QLatin1Char(' ')) + QStringLiteral(" wordless=") + word(wordlessRead));

                    // 6d. sleep-tab leaves alone what the person can see: the other half of a split, and Mini Ravel,
                    //     which stays in front in every Space.
                    int const pane = tabMgr->createTabInWorkspace(spaceId, baseUrl + QStringLiteral("/xlike-feed?pane"), false);
                    waitTabReady(pane, QStringLiteral("/xlike-feed?pane"));
                    tabMgr->splitTabs(mine, pane, false, false);
                    bool const inSplit = tabMgr->isTabInActiveSplit(pane) && tabMgr->activeTabId() == mine;
                    Ran const sleepPane = ravel({ j, QStringLiteral("sleep-tab"), t, QString::number(pane) });
                    bool const paneAwake = tabMgr->tabById(pane) && tabMgr->tabById(pane)->isLoaded;
                    tabMgr->closeTab(pane);
                    int const mini = tabMgr->createTabInWorkspace(spaceId, baseUrl + QStringLiteral("/xlike-feed?mini"), false);
                    waitTabReady(mini, QStringLiteral("/xlike-feed?mini"));
                    tabMgr->requestMoveTabToMiniRavel(mini);
                    bool const inMini = waitUntil([&]() { return tabMgr->isTabInMiniRavel(mini); }, 5000);
                    Ran const sleepMini = ravel({ j, QStringLiteral("sleep-tab"), t, QString::number(mini) });
                    tabMgr->switchWorkspace(personalId);
                    Ran const sleepMiniAway = ravel({ j, QStringLiteral("sleep-tab"), t, QString::number(mini) });
                    bool const miniStays = tabMgr->isTabInMiniRavel(mini) && tabMgr->tabById(mini) && tabMgr->tabById(mini)->isLoaded;
                    tabMgr->returnMiniRavelTabQuietly();
                    tabMgr->switchWorkspace(spaceId);
                    tabMgr->activateTab(mine);
                    waitUntil([]() { return false; }, 200);
                    Ran const sleepAfter = ravel({ j, QStringLiteral("sleep-tab"), t, QString::number(mini) });
                    reportStep(QStringLiteral("19m.sleep-tab-never-takes-a-page-the-person-can-see"),
                        inSplit && refusedFor(sleepPane, "user_active_tab") && paneAwake && inMini && refusedFor(sleepMini, "user_active_tab")
                            && refusedFor(sleepMiniAway, "user_active_tab") && miniStays && clean(sleepAfter),
                        QStringLiteral("split=%1 pane=%2 awake=%3 inMini=%4 mini=%5 miniOtherSpace=%6 stays=%7 after=%8")
                            .arg(inSplit).arg(word(sleepPane)).arg(paneAwake).arg(inMini).arg(word(sleepMini), word(sleepMiniAway)).arg(miniStays).arg(word(sleepAfter)));
                    tabMgr->closeTab(mini);

                    // 7. close-tab takes --tab like the rest, and a closed tab is an error the second time.
                    Ran const closed = ravel({ j, QStringLiteral("close-tab"), t, QString::number(empty) });
                    Ran const closedAgain = ravel({ j, QStringLiteral("close-tab"), QString::number(empty) });
                    Ran const wrongFlag = ravel({ QStringLiteral("close-tab"), QStringLiteral("--tabb"), QString::number(late) });
                    reportStep(QStringLiteral("19h.close-tab-takes-tab-and-fails-loudly"),
                        clean(closed) && !tabMgr->tabById(empty) && refusedFor(closedAgain, "tab_not_found")
                            && wrongFlag.code == 2 && wrongFlag.err.contains(QStringLiteral("Usage: ")) && tabMgr->tabById(late),
                        QStringLiteral("closed=%1 again=%2 wrongFlag=%3").arg(word(closed), word(closedAgain)).arg(wrongFlag.code));

                    // 8. In a Space the person has left, navigate works in their tab, but not over text they typed there.
                    QString const again = baseUrl + QStringLiteral("/xlike-edit?typed");
                    auto* view = tabMgr->webViewForTab(mine);
                    if (view) {
                        view->loadUrl(again);
                        waitTabReady(mine, QStringLiteral("/xlike-edit?typed"));
                        textOn(QStringLiteral("Not saved"));
                        view->forceActiveFocus();
                        view->evaluateJavaScript(QStringLiteral("document.querySelector('textarea').focus()"), [](QString const&) {}, 2000);
                        waitUntil([]() { return false; }, 200);
                        for (QEvent::Type type : { QEvent::KeyPress, QEvent::KeyRelease }) {
                            QKeyEvent key(type, Qt::Key_A, Qt::NoModifier, QStringLiteral("a"));
                            QCoreApplication::sendEvent(view, &key);
                        }
                        waitUntil([&]() { return view->discardBlockers(DiscardReason::Inactivity) & DiscardBlocker::UserEdits; }, 4000);
                    }
                    auto loaded = [&]() {
                        auto const* entry = tabMgr->tabById(mine);
                        auto* v = tabMgr->webViewForTab(mine);
                        return QStringLiteral("%1%2%3").arg(entry && entry->isLoaded).arg(v && v->hasLivePageView()).arg(v && v->crashed());
                    };
                    QString const loadedThere = loaded();
                    bool const hasText = view && (view->discardBlockers(DiscardReason::Inactivity) & DiscardBlocker::UserEdits);
                    tabMgr->switchWorkspace(personalId);
                    QString const loadedAfter = loaded();
                    bool const inputPaused = tabMgr->isTabAgentPaused(mine);
                    tabMgr->resumeAgentOnTab(mine);
                    Ran const typed = ravel({ j, QStringLiteral("navigate"), baseUrl + QStringLiteral("/xlike-feed"), t, tab });
                    bool const stayed = tabMgr->webViewForTab(mine) && tabMgr->webViewForTab(mine)->url().contains(QStringLiteral("/xlike-edit?typed"));
                    if (auto* v = tabMgr->webViewForTab(mine))
                        v->loadUrl(baseUrl + QStringLiteral("/xlike-feed?untouched"));
                    waitTabReady(mine, QStringLiteral("/xlike-feed?untouched"));
                    Ran const went = ravel({ j, QStringLiteral("navigate"), baseUrl + QStringLiteral("/xlike-edit"), t, tab });
                    reportStep(QStringLiteral("19j.navigate-elsewhere-never-loses-typed-text"),
                        inputPaused && refusedFor(typed, "unsaved_changes") && stayed && clean(went) && tabMgr->activeWorkspaceId() == personalId,
                        QStringLiteral("typed=%1 stayed=%2 untouched=%3 text=%4 loaded/live/crashed there=%5 after=%6")
                            .arg(word(typed)).arg(stayed).arg(word(went)).arg(hasText).arg(loadedThere, loadedAfter));

                    tabMgr->closeTab(late);
                    for (int id : std::as_const(wallTabs))
                        tabMgr->closeTab(id);
                    tabMgr->closeTab(mine);
                    tabMgr->clearSpaceAttention(spaceId);
                }

                // Check 19b (RAV-130): a page in the Automation Space that asks for a sign-in or a code shows the
                // existing "needs you" on that Space, on that tab. Other pages and other Spaces don't.
                {
                    QString const loginsBefore = config->spaceLoginsMode(autoId);
                    bool const allowAuthBefore = config->spaceAutomationAllowAuth(autoId);
                    QString const trustBefore = config->spaceAutomationTrust(autoId);
                    config->setSpaceAutomationAllowAuth(autoId, false);
                    config->setSpaceLoginsMode(autoId, QStringLiteral("own"));
                    config->setSpaceAutomationTrust(autoId, QStringLiteral("full-control"));
                    config->addSpaceAutomationDomain(autoId, QStringLiteral("127.0.0.1"));
                    config->flushPendingWrites();
                    if (tabMgr->activeWorkspaceId() == autoId)
                        tabMgr->switchWorkspace(personalId);
                    tabMgr->clearSpaceAttention(autoId);
                    auto ask = [&](QString const& type, int tabId) {
                        return sendAutomationJson(QJsonObject { { QStringLiteral("type"), type }, { QStringLiteral("tab_id"), tabId } });
                    };
                    auto openInAutomation = [&](QString const& path) {
                        int const tid = tabMgr->createAgentTab(autoId, baseUrl + path);
                        waitTabReady(tid, path);
                        return tid;
                    };
                    int const plainTab = openInAutomation(QStringLiteral("/rav130-plain"));
                    QJsonObject const plain = ask(QStringLiteral("read"), plainTab);
                    bool const plainOk = plain.value(QStringLiteral("status")).toString() == QStringLiteral("ok")
                        && !tabMgr->spaceNeedsAttention(autoId);
                    auto needsPerson = [&](QString const& type, int tabId) {
                        tabMgr->clearSpaceAttention(autoId);
                        tabMgr->setWorkspaceLastActiveTab(autoId, plainTab);
                        tabMgr->resumeAgentOnTab(tabId);
                        QJsonObject const r = ask(type, tabId);
                        bool const ok = r.value(QStringLiteral("status")).toString() == QStringLiteral("needs_attention")
                            && r.value(QStringLiteral("reason")).toString() == QStringLiteral("login_required")
                            && r.value(QStringLiteral("attention_requested")).toBool(false)
                            && tabMgr->spaceNeedsAttention(autoId)
                            && tabMgr->workspaceLastActiveTabId(autoId) == tabId
                            && tabMgr->activeWorkspaceId() == personalId;
                        if (!ok)
                            std::cerr << "ravel-shell: verify-agent-bridge 19b " << type.toStdString() << ": status="
                                      << r.value(QStringLiteral("status")).toString().toStdString() << " reason="
                                      << r.value(QStringLiteral("reason")).toString().toStdString() << '\n';
                        return ok;
                    };
                    int const wallTab = openInAutomation(QStringLiteral("/rav130-session-ended"));
                    bool const wallRead = needsPerson(QStringLiteral("read"), wallTab);
                    bool const wallSnapshot = needsPerson(QStringLiteral("snapshot"), wallTab);
                    int const codeTab = openInAutomation(QStringLiteral("/rav130-enter-code"));
                    bool const codeRead = needsPerson(QStringLiteral("read"), codeTab);
                    bool const codeSnapshot = needsPerson(QStringLiteral("snapshot"), codeTab);
                    // Only the exact tab the person is viewing is quiet.
                    tabMgr->clearSpaceAttention(autoId);
                    tabMgr->switchWorkspace(autoId);
                    tabMgr->activateTab(codeTab);
                    tabMgr->resumeAgentOnTab(wallTab);
                    auto const sameSpace = ask(QStringLiteral("read"), wallTab);
                    reportStep("19b.same-space-sign-in", sameSpace.value("attention_requested") == true && tabMgr->activeTabId() == codeTab
                        && tabMgr->tabAutomationSummary(wallTab).value("attention") == "login", {});
                    tabMgr->activateTab(wallTab);
                    tabMgr->resumeAgentOnTab(wallTab);
                    bool const quietWhenThere = tabMgr->tabAutomationSummary(wallTab).value("waitingTabId") == -1
                        && !ask(QStringLiteral("read"), wallTab).value(QStringLiteral("attention_requested")).toBool(false)
                        && !tabMgr->spaceNeedsAttention(autoId);
                    tabMgr->switchWorkspace(personalId);
                    reportStep(QStringLiteral("19b.rav130-sign-in-needs-the-person"),
                        plainOk && wallRead && wallSnapshot && codeRead && codeSnapshot && quietWhenThere,
                        QStringLiteral("plain=%1 wallRead=%2 wallSnapshot=%3 codeRead=%4 codeSnapshot=%5 quietWhenThere=%6")
                            .arg(plainOk).arg(wallRead).arg(wallSnapshot).arg(codeRead).arg(codeSnapshot).arg(quietWhenThere));
                    for (int const tid : { plainTab, wallTab, codeTab })
                        tabMgr->closeTab(tid);
                    tabMgr->clearSpaceAttention(autoId);
                    config->setSpaceLoginsMode(autoId, loginsBefore);
                    config->setSpaceAutomationAllowAuth(autoId, allowAuthBefore);
                    config->setSpaceAutomationTrust(autoId, trustBefore);
                    config->flushPendingWrites();
                }

                // Check 20 (RAV-146): Agent tabs "left for you" stay asleep across restarts with
                // markers/tooltips/Accessible.name until Erik opens, moves, or closes them; 20-tab cap;
                // closed non-private agent tabs go to Recently closed; ownership & Space guards.
                {
                    config->setAutomationEnabled(true);
                    config->setAutomationSpaceEnabled(true);
                    config->setSpaceAutomationTrust(autoId, QStringLiteral("full-control"));
                    config->setSpaceLoginsMode(autoId, QStringLiteral("shared"));
                    config->setSpaceAutomationAllowAuth(autoId, true);
                    config->addSpaceAutomationDomain(autoId, QStringLiteral("127.0.0.1"));
                    config->setSpaceAutomationTrust(personalId, QStringLiteral("read-only"));
                    config->flushPendingWrites();
                    tabMgr->switchWorkspace(personalId);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    // Clean up any leftover agent tabs from earlier checks.
                    QVector<int> preClean;
                    for (auto const& t : tabMgr->tabs()) {
                        if (t.agentOpened || t.leftForUser)
                            preClean.append(t.id);
                    }
                    for (int tid : preClean)
                        tabMgr->closeTab(tid);
                    tabMgr->clearClosedTabsForTesting();

                    // 18a. Agent opens tab, leaves it with name "Rune"; opens second with leave_for_user: true;
                    // opens third normal ephemeral agent tab. Verify asleep state, tabs listing, QML marker
                    // (IconSet.leftForYou, tooltip, Accessible.name), session save/load, and read access.
                    QJsonObject const openLeft1 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/left-1") },
                    });
                    int const left1Id = openLeft1.value(QStringLiteral("tab_id")).toInt(-1);
                    waitTabReady(left1Id, QStringLiteral("/left-1"));
                    QJsonObject const leaveRes1 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("leave_for_user") },
                        { QStringLiteral("tab_id"), left1Id },
                        { QStringLiteral("agent_name"), QStringLiteral("Rune") },
                    });
                    QJsonObject const openLeft2 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/left-2") },
                        { QStringLiteral("leave_for_user"), true },
                    });
                    int const left2Id = openLeft2.value(QStringLiteral("tab_id")).toInt(-1);
                    QJsonObject const openEph3 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/ephemeral-3") },
                    });
                    int const eph3Id = openEph3.value(QStringLiteral("tab_id")).toInt(-1);

                    auto const* l1 = tabMgr->tabById(left1Id);
                    auto const* l2 = tabMgr->tabById(left2Id);
                    bool const asleepOk = l1 && l1->leftForUser && l1->leftByAgent == QStringLiteral("Rune")
                        && (!l1->isLoaded || l1->lifecycleState == Ravel::LifecycleState::Frozen)
                        && l2 && l2->leftForUser && l2->leftByAgent.isEmpty()
                        && !l2->isLoaded && l2->lifecycleState == Ravel::LifecycleState::Discarded
                        && leaveRes1.value(QStringLiteral("ok")).toBool(false)
                        && leaveRes1.value(QStringLiteral("left_for_user")).toBool(false)
                        && leaveRes1.value(QStringLiteral("left_by")).toString() == QStringLiteral("Rune")
                        && openLeft2.value(QStringLiteral("ok")).toBool(false)
                        && openLeft2.value(QStringLiteral("left_for_user")).toBool(false)
                        && eph3Id > 0;

                    QJsonObject const tabsRes = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("tabs") },
                        { QStringLiteral("space"), autoId },
                    });
                    bool tabsFlagOk = false;
                    for (auto const& v : tabsRes.value(QStringLiteral("tabs")).toArray()) {
                        QJsonObject const obj = v.toObject();
                        if (obj.value(QStringLiteral("tab_id")).toInt(-1) == left1Id
                            && obj.value(QStringLiteral("left_for_user")).toBool(false)
                            && obj.value(QStringLiteral("left_by")).toString() == QStringLiteral("Rune")) {
                            tabsFlagOk = true;
                        }
                    }

                    // Switch to Automation Space: left tabs stay unclaimed and show QML markers.
                    tabMgr->switchWorkspace(autoId);
                    QQuickItem* marker1 = nullptr;
                    QQuickItem* marker2 = nullptr;
                    QQuickItem* icon1 = nullptr;
                    waitUntil([&]() {
                        marker1 = rootContentItem ? findVisualItem(rootContentItem, QStringLiteral("tabLeftForYouMarker_%1").arg(left1Id)) : nullptr;
                        marker2 = rootContentItem ? findVisualItem(rootContentItem, QStringLiteral("tabLeftForYouMarker_%1").arg(left2Id)) : nullptr;
                        icon1 = rootContentItem ? findVisualItem(rootContentItem, QStringLiteral("tabLeftForYouIcon_%1").arg(left1Id)) : nullptr;
                        return marker1 && marker1->isVisible() && marker2 && marker2->isVisible() && icon1;
                    }, 3000);
                    QObject* iconSetObj = engine.singletonInstance<QObject*>(QStringLiteral("Ravel.Shell"), QStringLiteral("IconSet"));
                    QString const expectedGlyph = iconSetObj ? iconSetObj->property("leftForYou").toString() : QString();
                    bool const markerOk = marker1 && marker1->isVisible()
                        && marker1->width() > 0 && marker1->width() <= 24
                        && marker1->height() > 0 && marker1->height() <= 24
                        && marker2 && marker2->isVisible()
                        && icon1 && icon1->property("valid").toBool()
                        && !expectedGlyph.isEmpty()
                        && icon1->property("name").toString() == expectedGlyph
                        && readToolTipText(marker1) == QStringLiteral("Left for you by Rune · 127.0.0.1")
                        && readAccessibleName(marker1) == QStringLiteral("Left for you by Rune · 127.0.0.1")
                        && readToolTipText(marker2) == QStringLiteral("Left for you by your agent · 127.0.0.1")
                        && readAccessibleName(marker2) == QStringLiteral("Left for you by your agent · 127.0.0.1")
                        && tabMgr->isTabLeftForUser(left1Id)
                        && tabMgr->isTabLeftForUser(left2Id);

                    // Save session and load into fresh TabManager: left tabs survive asleep, ephemeral tab dropped.
                    QJsonObject const savedSession = tabMgr->serializeSessionToJson();
                    Ravel::TabManager restored;
                    restored.setConfigForTesting(config);
                    bool const restoreCallOk = restored.restoreSessionFromJson(savedSession, false);
                    auto const* rl1 = restored.tabById(left1Id);
                    auto const* rl2 = restored.tabById(left2Id);
                    bool const sessionOk = restoreCallOk
                        && rl1 && rl1->leftForUser && rl1->agentOpened
                        && rl1->leftByAgent == QStringLiteral("Rune")
                        && !rl1->isLoaded && rl1->lifecycleState == Ravel::LifecycleState::Discarded && !rl1->isActive
                        && rl2 && rl2->leftForUser && rl2->agentOpened
                        && rl2->leftByAgent.isEmpty()
                        && !rl2->isLoaded && rl2->lifecycleState == Ravel::LifecycleState::Discarded && !rl2->isActive
                        && restored.tabById(eph3Id) == nullptr;

                    // Agent can still read/snapshot/screenshot its own left tabs, and each returns to sleep afterward.
                    // Acting verbs on left tabs (explicit tab_id OR default no-tab_id fallback) are refused.
                    QString const expectedReadOnlyMsg = QStringLiteral("You left this tab for them, so you can only read it now.");
                    auto isLeftReadOnly = [&](QJsonObject const& r) {
                        return !r.value(QStringLiteral("ok")).toBool(true)
                            && r.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                            && r.value(QStringLiteral("reason")).toString() == QStringLiteral("left_for_user")
                            && r.value(QStringLiteral("message")).toString() == expectedReadOnlyMsg;
                    };

                    QJsonObject const readLeft1 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), left1Id },
                    });
                    bool const left1SleptAfterRead = !tabMgr->isTabAwake(left1Id);
                    QJsonObject const snapLeft1 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("snapshot") },
                        { QStringLiteral("tab_id"), left1Id },
                    });
                    bool const left1SleptAfterSnap = !tabMgr->isTabAwake(left1Id);
                    QJsonObject const shotLeft1 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("screenshot") },
                        { QStringLiteral("tab_id"), left1Id },
                    });
                    bool const left1SleptAfterShot = !tabMgr->isTabAwake(left1Id);
                    QJsonObject const readLeft2 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), left2Id },
                    });
                    bool const left2SleptAfterRead = !tabMgr->isTabAwake(left2Id);
                    bool const readOk = readLeft1.value(QStringLiteral("ok")).toBool(false)
                        && left1SleptAfterRead
                        && tabMgr->isTabLeftForUser(left1Id)
                        && snapLeft1.value(QStringLiteral("ok")).toBool(false)
                        && left1SleptAfterSnap
                        && shotLeft1.value(QStringLiteral("reason")).toString() != QStringLiteral("left_for_user")
                        && left1SleptAfterShot
                        && readLeft2.value(QStringLiteral("ok")).toBool(false)
                        && left2SleptAfterRead
                        && tabMgr->isTabLeftForUser(left2Id);

                    QJsonObject const navLeft = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("navigate") },
                        { QStringLiteral("tab_id"), left1Id },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/left-nav-denied") },
                    });
                    QJsonObject const clickLeft = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("click") },
                        { QStringLiteral("tab_id"), left1Id },
                        { QStringLiteral("selector"), QStringLiteral("body") },
                    });
                    QJsonObject const fillLeft = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("fill") },
                        { QStringLiteral("tab_id"), left1Id },
                        { QStringLiteral("selector"), QStringLiteral("input") },
                        { QStringLiteral("value"), QStringLiteral("nope") },
                    });
                    QJsonObject const typeLeft = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("type") },
                        { QStringLiteral("tab_id"), left1Id },
                        { QStringLiteral("text"), QStringLiteral("nope") },
                    });
                    QJsonObject const keyLeft = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("key") },
                        { QStringLiteral("tab_id"), left1Id },
                        { QStringLiteral("key"), QStringLiteral("Enter") },
                    });
                    QJsonObject const waitLeft = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("wait") },
                        { QStringLiteral("tab_id"), left1Id },
                        { QStringLiteral("ms"), 10 },
                    });
                    QJsonObject const splitLeft = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("split") },
                        { QStringLiteral("tab_id"), left1Id },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/left-split-denied") },
                    });
                    QJsonObject const sleepLeft = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("sleep_tab") },
                        { QStringLiteral("tab_id"), left1Id },
                    });
                    QJsonObject const consoleLeft = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("console") },
                        { QStringLiteral("tab_id"), left1Id },
                    });
                    // With only left tabs in Automation Space, default no-tab_id click must refuse too.
                    tabMgr->closeTab(eph3Id);
                    QJsonObject const clickDefaultLeft = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("click") },
                        { QStringLiteral("selector"), QStringLiteral("body") },
                    });
                    bool const actRefusedOk = isLeftReadOnly(navLeft)
                        && isLeftReadOnly(clickLeft)
                        && isLeftReadOnly(fillLeft)
                        && isLeftReadOnly(typeLeft)
                        && isLeftReadOnly(keyLeft)
                        && isLeftReadOnly(waitLeft)
                        && isLeftReadOnly(splitLeft)
                        && isLeftReadOnly(sleepLeft)
                        && isLeftReadOnly(consoleLeft)
                        && isLeftReadOnly(clickDefaultLeft);

                    // 18b. Agent close on a left tab is refused.
                    QJsonObject const closeLeft1 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("close_tab") },
                        { QStringLiteral("tab_id"), left1Id },
                    });
                    bool const closeRefusedOk = !closeLeft1.value(QStringLiteral("ok")).toBool(true)
                        && closeLeft1.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                        && closeLeft1.value(QStringLiteral("reason")).toString() == QStringLiteral("left_for_user")
                        && tabMgr->tabById(left1Id) != nullptr;

                    // 19c. Erik selecting left1 clears marker, locks the agent out (agentTakenOver), and saves it as a normal tab;
                    // moving left2 to Personal clears marker and follows Personal Space logins rule.
                    tabMgr->activateTab(left1Id);
                    bool const markerCleared = waitUntil([&]() {
                        auto* m = rootContentItem ? findVisualItem(rootContentItem, QStringLiteral("tabLeftForYouMarker_%1").arg(left1Id)) : nullptr;
                        return !m || !m->isVisible();
                    }, 2000);
                    auto const* claimed1 = tabMgr->tabById(left1Id);
                    tabMgr->switchWorkspace(personalId);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    QJsonObject const navAfterClaim = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("navigate") },
                        { QStringLiteral("tab_id"), left1Id },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/after-claim-denied") },
                    });
                    QJsonObject const closeAfterClaim = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("close_tab") },
                        { QStringLiteral("tab_id"), left1Id },
                    });
                    bool const claimLocksAgentOut = claimed1 && claimed1->agentTakenOver
                        && !navAfterClaim.value(QStringLiteral("ok")).toBool(true)
                        && navAfterClaim.value(QStringLiteral("reason")).toString() == QStringLiteral("paused_by_user")
                        && navAfterClaim.value(QStringLiteral("taken_over")).toBool(false)
                        && !closeAfterClaim.value(QStringLiteral("ok")).toBool(true)
                        && closeAfterClaim.value(QStringLiteral("reason")).toString() == QStringLiteral("paused_by_user")
                        && closeAfterClaim.value(QStringLiteral("taken_over")).toBool(false)
                        && tabMgr->tabById(left1Id) != nullptr;
                    QJsonObject const savedAfterClaim = tabMgr->serializeSessionToJson();
                    bool claimedSavedNormal = false;
                    for (auto const& v : savedAfterClaim.value(QStringLiteral("tabs")).toArray()) {
                        QJsonObject const obj = v.toObject();
                        if (obj.value(QStringLiteral("id")).toInt(-1) == left1Id)
                            claimedSavedNormal = !obj.value(QStringLiteral("leftForUser")).toBool(false);
                    }
                    QVariantMap const moveLeft2 = tabMgr->moveTabToWorkspace(
                        left2Id, personalId, QVariantMap { { QStringLiteral("confirmBoundary"), true } });
                    auto const* moved2 = tabMgr->tabById(left2Id);
                    bool const claimAndMoveOk = claimed1 && !claimed1->leftForUser && claimed1->leftByAgent.isEmpty()
                        && !claimed1->agentOpened && markerCleared && claimedSavedNormal && claimLocksAgentOut
                        && moveLeft2.value(QStringLiteral("ok")).toBool()
                        && moved2 && moved2->workspaceId == personalId && !moved2->leftForUser && !moved2->agentOpened
                        && moved2->agentTakenOver && !tabMgr->isTabSandboxedSession(*moved2);

                    tabMgr->closeTab(left1Id);
                    tabMgr->closeTab(left2Id);
                    tabMgr->switchWorkspace(personalId);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    // 18d. 20-tab cap refuses 21st with exact plain message; left tabs don't count against 8/12 caps.
                    QVector<int> leftCapIds;
                    bool twentyOk = true;
                    for (int i = 0; i < 20; ++i) {
                        QJsonObject const r = sendAutomationJson(QJsonObject {
                            { QStringLiteral("type"), QStringLiteral("open_tab") },
                            { QStringLiteral("url"), baseUrl + QStringLiteral("/left-cap-%1").arg(i) },
                            { QStringLiteral("leave_for_user"), true },
                        });
                        if (!r.value(QStringLiteral("ok")).toBool(false))
                            twentyOk = false;
                        else
                            leftCapIds.append(r.value(QStringLiteral("tab_id")).toInt(-1));
                    }
                    QJsonObject const normalWhileFull = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/normal-with-20-left") },
                    });
                    int const normalCapId = normalWhileFull.value(QStringLiteral("tab_id")).toInt(-1);
                    QString const expectedCapMsg = QStringLiteral("You've left 20 tabs for them already. Ask them to look at those first.");
                    QJsonObject const capOpen21 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/left-cap-21") },
                        { QStringLiteral("leave_for_user"), true },
                    });
                    QJsonObject const capLeave21 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("leave_for_user") },
                        { QStringLiteral("tab_id"), normalCapId },
                    });
                    bool const capOk = twentyOk && leftCapIds.size() == 20
                        && normalWhileFull.value(QStringLiteral("ok")).toBool(false) && normalCapId > 0
                        && !capOpen21.value(QStringLiteral("ok")).toBool(true)
                        && capOpen21.value(QStringLiteral("reason")).toString() == QStringLiteral("left_tab_limit")
                        && capOpen21.value(QStringLiteral("message")).toString() == expectedCapMsg
                        && !capLeave21.value(QStringLiteral("ok")).toBool(true)
                        && capLeave21.value(QStringLiteral("reason")).toString() == QStringLiteral("left_tab_limit")
                        && capLeave21.value(QStringLiteral("message")).toString() == expectedCapMsg;
                    for (int tid : leftCapIds)
                        tabMgr->closeTab(tid);
                    if (normalCapId > 0)
                        tabMgr->closeTab(normalCapId);

                    // 18e. Closed agent tab appears in Recently closed (non-private), never leaks when private.
                    tabMgr->clearClosedTabsForTesting();
                    QString const sharedCloseUrl = baseUrl + QStringLiteral("/rav146-closed-shared");
                    int const scId = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), sharedCloseUrl },
                    }).value(QStringLiteral("tab_id")).toInt(-1);
                    QJsonObject const scClose = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("close_tab") },
                        { QStringLiteral("tab_id"), scId },
                    });
                    QVariantList const sharedRecent = tabMgr->closedTabsForWorkspace(autoId, 10);
                    bool sharedInClosed = false;
                    for (QVariant const& item : sharedRecent) {
                        if (item.toMap().value(QStringLiteral("url")).toString() == sharedCloseUrl)
                            sharedInClosed = true;
                    }

                    config->setSpaceAutomationAllowAuth(autoId, false);
                    config->flushPendingWrites();
                    tabMgr->clearClosedTabsForTesting();
                    int const privOffId = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/rav146-closed-private-off") },
                    }).value(QStringLiteral("tab_id")).toInt(-1);
                    QJsonObject const privOffClose = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("close_tab") },
                        { QStringLiteral("tab_id"), privOffId },
                    });
                    bool const privOffNotClosed = privOffClose.value(QStringLiteral("ok")).toBool(false)
                        && tabMgr->closedTabsForWorkspace(autoId, 10).isEmpty()
                        && tabMgr->closedTabsForWorkspace(personalId, 10).isEmpty();

                    config->setSpaceLoginsMode(autoId, QStringLiteral("sandboxed"));
                    config->flushPendingWrites();
                    tabMgr->clearClosedTabsForTesting();
                    int const sbId = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/rav146-closed-sandboxed") },
                    }).value(QStringLiteral("tab_id")).toInt(-1);
                    QJsonObject const sbClose = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("close_tab") },
                        { QStringLiteral("tab_id"), sbId },
                    });
                    bool const sbNotClosed = sbClose.value(QStringLiteral("ok")).toBool(false)
                        && tabMgr->closedTabsForWorkspace(autoId, 10).isEmpty();

                    config->setSpaceLoginsMode(autoId, QStringLiteral("shared"));
                    config->setSpaceAutomationAllowAuth(autoId, true);
                    config->flushPendingWrites();
                    // Closed with separate logins, so it stays off the lists once the Space shares the person's.
                    bool const stillNotListed = tabMgr->closedTabsForWorkspace(autoId, 10).isEmpty()
                        && tabMgr->closedTabsForWorkspace(personalId, 10).isEmpty();
                    bool const closedOk = scClose.value(QStringLiteral("ok")).toBool(false)
                        && sharedInClosed && privOffNotClosed && sbNotClosed && stillNotListed;

                    // 19f. Cannot leave non-agent, pinned, foldered, Essential, or non-Automation tabs;
                    // Read-only Automation Space matches open_tab(leave_for_user: true) trust parity.
                    int const userAutoTab = tabMgr->createTabInWorkspace(autoId, baseUrl + QStringLiteral("/user-auto-rav146"), false);
                    QJsonObject const leaveUserAuto = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("leave_for_user") },
                        { QStringLiteral("tab_id"), userAutoTab },
                    });
                    QJsonObject const leavePersonal = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("leave_for_user") },
                        { QStringLiteral("tab_id"), personalTabId },
                    });
                    int const pinnedAgentId = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/pinned-agent-rav146") },
                    }).value(QStringLiteral("tab_id")).toInt(-1);
                    tabMgr->setTabPinned(pinnedAgentId, true);
                    QJsonObject const leavePinned = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("leave_for_user") },
                        { QStringLiteral("tab_id"), pinnedAgentId },
                    });
                    tabMgr->switchWorkspace(autoId);
                    QString const folderGroupId = tabMgr->createGroup(QStringLiteral("ErikFolder146"), false, QColor(QStringLiteral("#9ECE6A")));
                    tabMgr->switchWorkspace(personalId);
                    int const folderAgentId = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/folder-agent-rav146") },
                    }).value(QStringLiteral("tab_id")).toInt(-1);
                    tabMgr->setTabGroup(folderAgentId, folderGroupId);
                    QJsonObject const leaveFoldered = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("leave_for_user") },
                        { QStringLiteral("tab_id"), folderAgentId },
                    });
                    int const essAgentId = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/ess-agent-rav146") },
                    }).value(QStringLiteral("tab_id")).toInt(-1);
                    tabMgr->setTabEssential(essAgentId, true, /*confirmBoundary=*/true);
                    QJsonObject const leaveEss = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("leave_for_user") },
                        { QStringLiteral("tab_id"), essAgentId },
                    });
                    tabMgr->setTabEssential(essAgentId, false);
                    tabMgr->closeTab(essAgentId);
                    tabMgr->closeTab(pinnedAgentId);
                    tabMgr->closeTab(folderAgentId);
                    tabMgr->closeGroup(folderGroupId);

                    // Read-only Personal Space refuses open_tab(leave_for_user: true) too (non-Automation requires Full access).
                    QJsonObject const roPersonalOpenLeave = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/personal-ro-leave-denied") },
                        { QStringLiteral("space"), personalId },
                        { QStringLiteral("leave_for_user"), true },
                    });
                    // Full-control Personal Space allows open_tab(leave_for_user: true) (RAV-176).
                    config->setSpaceAutomationTrust(personalId, QStringLiteral("full-control"));
                    config->setSpaceAutomationAllowAuth(personalId, true);
                    config->flushPendingWrites();
                    QJsonObject const openPersonalLeave = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/personal-leave-allowed") },
                        { QStringLiteral("space"), personalId },
                        { QStringLiteral("leave_for_user"), true },
                    });
                    int const openPersonalLeaveId = openPersonalLeave.value(QStringLiteral("tab_id")).toInt(-1);
                    if (openPersonalLeaveId > 0)
                        tabMgr->closeTab(openPersonalLeaveId);
                    config->setSpaceAutomationTrust(personalId, QStringLiteral("off"));
                    config->setSpaceAutomationAllowAuth(personalId, false);
                    config->flushPendingWrites();
                    QJsonObject const offPersonalOpenLeave = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/personal-off-leave-denied") },
                        { QStringLiteral("space"), personalId },
                        { QStringLiteral("leave_for_user"), true },
                    });
                    QJsonObject const offPersonalLeave = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("leave_for_user") },
                        { QStringLiteral("tab_id"), personalTabId },
                    });

                    // RAV-49 parity: Read-only Automation Space allows both open_tab(leave_for_user) and leave_for_user; Off refuses both.
                    config->setSpaceAutomationTrust(autoId, QStringLiteral("read-only"));
                    config->flushPendingWrites();
                    QJsonObject const roOpenLeave = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/ro-open-leave") },
                        { QStringLiteral("leave_for_user"), true },
                    });
                    int const roOpenLeaveId = roOpenLeave.value(QStringLiteral("tab_id")).toInt(-1);
                    int const roNormalId = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/ro-normal-then-leave") },
                    }).value(QStringLiteral("tab_id")).toInt(-1);
                    QJsonObject const roLeave = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("leave_for_user") },
                        { QStringLiteral("tab_id"), roNormalId },
                    });
                    config->setSpaceAutomationTrust(autoId, QStringLiteral("off"));
                    config->flushPendingWrites();
                    QJsonObject const offOpenLeave = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/off-open-leave") },
                        { QStringLiteral("leave_for_user"), true },
                    });
                    QJsonObject const offLeave = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("leave_for_user") },
                        { QStringLiteral("tab_id"), roNormalId },
                    });
                    config->setSpaceAutomationTrust(autoId, QStringLiteral("full-control"));
                    config->flushPendingWrites();
                    if (roOpenLeaveId > 0)
                        tabMgr->closeTab(roOpenLeaveId);
                    if (roNormalId > 0)
                        tabMgr->closeTab(roNormalId);
                    bool const trustParityOk = roOpenLeave.value(QStringLiteral("ok")).toBool(false)
                        && roLeave.value(QStringLiteral("ok")).toBool(false)
                        && !offOpenLeave.value(QStringLiteral("ok")).toBool(true)
                        && offOpenLeave.value(QStringLiteral("reason")).toString() == QStringLiteral("space_trust_off")
                        && !offLeave.value(QStringLiteral("ok")).toBool(true)
                        && offLeave.value(QStringLiteral("reason")).toString() == QStringLiteral("space_trust_off");

                    tabMgr->closeTab(userAutoTab);
                    bool const guardsOk = !leaveUserAuto.value(QStringLiteral("ok")).toBool(true)
                        && leaveUserAuto.value(QStringLiteral("reason")).toString() == QStringLiteral("not_agent_tab")
                        && !leavePersonal.value(QStringLiteral("ok")).toBool(true)
                        && leavePersonal.value(QStringLiteral("reason")).toString() == QStringLiteral("read_only_violation")
                        && !roPersonalOpenLeave.value(QStringLiteral("ok")).toBool(true)
                        && roPersonalOpenLeave.value(QStringLiteral("reason")).toString() == QStringLiteral("read_only_violation")
                        && !offPersonalOpenLeave.value(QStringLiteral("ok")).toBool(true)
                        && offPersonalOpenLeave.value(QStringLiteral("reason")).toString() == QStringLiteral("space_trust_off")
                        && !offPersonalLeave.value(QStringLiteral("ok")).toBool(true)
                        && offPersonalLeave.value(QStringLiteral("reason")).toString() == QStringLiteral("tab_not_found")
                        && !leavePinned.value(QStringLiteral("ok")).toBool(true)
                        && leavePinned.value(QStringLiteral("reason")).toString() == QStringLiteral("not_agent_tab")
                        && !leaveFoldered.value(QStringLiteral("ok")).toBool(true)
                        && leaveFoldered.value(QStringLiteral("reason")).toString() == QStringLiteral("not_agent_tab")
                        && !leaveEss.value(QStringLiteral("ok")).toBool(true)
                        && leaveEss.value(QStringLiteral("reason")).toString() == QStringLiteral("essential_tab")
                        && openPersonalLeave.value(QStringLiteral("ok")).toBool(false)
                        && openPersonalLeave.value(QStringLiteral("left_for_user")).toBool(false)
                        && openPersonalLeave.value(QStringLiteral("space_id")).toString() == personalId
                        && openPersonalLeaveId > 0
                        && trustParityOk;

                    bool const step19Ok = asleepOk && tabsFlagOk && markerOk && sessionOk && readOk
                        && actRefusedOk && closeRefusedOk && claimAndMoveOk && capOk && closedOk && guardsOk;
                    reportStep(
                        QStringLiteral("20.rav146-left-for-user-tabs"),
                        step19Ok,
                        QStringLiteral("asleep=%1 tabs=%2 marker=%3 session=%4 read=%5 actRefused=%6 closeRefused=%7 claimMove=%8 cap=%9 closed=%10 guards=%11(%12,%13,%14,pin=%15,fld=%16,ess=%17,parity=%18)")
                            .arg(asleepOk ? "true" : "false")
                            .arg(tabsFlagOk ? "true" : "false")
                            .arg(markerOk ? "true" : "false")
                            .arg(sessionOk ? "true" : "false")
                            .arg(readOk ? "true" : "false")
                            .arg(actRefusedOk ? "true" : "false")
                            .arg(closeRefusedOk ? "true" : "false")
                            .arg(claimAndMoveOk ? "true" : "false")
                            .arg(capOk ? "true" : "false")
                            .arg(closedOk ? "true" : "false")
                            .arg(guardsOk ? "true" : "false")
                            .arg(leaveUserAuto.value(QStringLiteral("reason")).toString())
                            .arg(leavePersonal.value(QStringLiteral("reason")).toString())
                            .arg(openPersonalLeave.value(QStringLiteral("reason")).toString())
                            .arg(leavePinned.value(QStringLiteral("reason")).toString())
                            .arg(leaveFoldered.value(QStringLiteral("reason")).toString())
                            .arg(leaveEss.value(QStringLiteral("reason")).toString())
                            .arg(trustParityOk ? "true" : "false"));
                }

                // Check 21 (RAV-146 add-on + review): Only awake agent tabs count toward 8/12 caps (LRU sleep on wake);
                // hard ceilings of 40 per Space and 60 total across Spaces; left-for-you tabs stay outside 40/60.
                {
                    tabMgr->switchWorkspace(personalId);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    QVector<int> clean20;
                    for (auto const& t : tabMgr->tabs()) {
                        if (t.agentOpened || t.leftForUser)
                            clean20.append(t.id);
                    }
                    for (int tid : clean20)
                        tabMgr->closeTab(tid);

                    QString const expectedAwakeMsg = QStringLiteral("I have 8 pages open and awake already. Close one or let one go to sleep first.");
                    QString const expectedHardSpaceMsg = QStringLiteral("I have 40 pages open in this Space already. Close one first.");
                    QString const expectedHardTotalMsg = QStringLiteral("I have 60 pages open across Spaces already. Close one first.");

                    QVector<int> agent20Ids;
                    bool eightAwakeOk = true;
                    for (int i = 0; i < 8; ++i) {
                        QString const path = QStringLiteral("/cap20-awake-%1").arg(i);
                        QJsonObject const r = sendAutomationJson(QJsonObject {
                            { QStringLiteral("type"), QStringLiteral("open_tab") },
                            { QStringLiteral("url"), baseUrl + path },
                        });
                        int const tid = r.value(QStringLiteral("tab_id")).toInt(-1);
                        if (!r.value(QStringLiteral("ok")).toBool(false) || tid <= 0) {
                            eightAwakeOk = false;
                        } else {
                            agent20Ids.append(tid);
                            waitTabReady(tid, path);
                        }
                    }

                    QJsonObject const ninthRefused = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/cap20-ninth-refused") },
                    });
                    bool const ninthMsgOk = !ninthRefused.value(QStringLiteral("ok")).toBool(true)
                        && ninthRefused.value(QStringLiteral("reason")).toString() == QStringLiteral("agent_tab_limit")
                        && ninthRefused.value(QStringLiteral("message")).toString() == expectedAwakeMsg;

                    // Sleep first awake tab deterministically: wait on state change before opening 9th.
                    int const firstId = agent20Ids.isEmpty() ? -1 : agent20Ids.first();
                    QJsonObject const sleepFirst = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("sleep_tab") },
                        { QStringLiteral("tab_id"), firstId },
                    });
                    bool const firstAsleep = firstId > 0 && waitUntil([&]() { return !tabMgr->isTabAwake(firstId); }, 3000);
                    QJsonObject const ninthAfterSleep = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/cap20-after-sleep") },
                    });
                    int const ninthAfterSleepId = ninthAfterSleep.value(QStringLiteral("tab_id")).toInt(-1);
                    if (ninthAfterSleepId > 0) {
                        agent20Ids.append(ninthAfterSleepId);
                        waitTabReady(ninthAfterSleepId, QStringLiteral("/cap20-after-sleep"));
                    }
                    bool const sleepFreesSlotOk = sleepFirst.value(QStringLiteral("ok")).toBool(false)
                        && firstAsleep
                        && ninthAfterSleep.value(QStringLiteral("ok")).toBool(false)
                        && ninthAfterSleepId > 0;

                    // Reading the sleeping tab wakes it and puts the LRU awake non-left tab (agent20Ids[1]) to sleep,
                    // keeping total awake in autoId <= 8.
                    int const lruVictimId = agent20Ids.size() > 1 ? agent20Ids.at(1) : -1;
                    QJsonObject const readWakesFirst = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), firstId },
                    });
                    bool const wakeLruOk = readWakesFirst.value(QStringLiteral("ok")).toBool(false)
                        && lruVictimId > 0 && !tabMgr->isTabAwake(lruVictimId)
                        && countAwakeInSpace(autoId) <= 8;

                    // Leave 2 left-for-you tabs; reading each while 8 are awake keeps awake <= 8 and sleeps them after.
                    int const leftKeep20 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/cap20-left-keep") },
                        { QStringLiteral("leave_for_user"), true },
                    }).value(QStringLiteral("tab_id")).toInt(-1);
                    int const leftRead20 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/cap20-left-read-2") },
                        { QStringLiteral("leave_for_user"), true },
                    }).value(QStringLiteral("tab_id")).toInt(-1);
                    QJsonObject const rLeft1 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), leftKeep20 },
                    });
                    int const awakeAfterLeft1 = countAwakeInSpace(autoId);
                    QJsonObject const rLeft2 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), leftRead20 },
                    });
                    int const awakeAfterLeft2 = countAwakeInSpace(autoId);
                    bool const leftWakeCapOk = leftKeep20 > 0 && leftRead20 > 0
                        && rLeft1.value(QStringLiteral("ok")).toBool(false)
                        && rLeft2.value(QStringLiteral("ok")).toBool(false)
                        && awakeAfterLeft1 <= 8 && awakeAfterLeft2 <= 8
                        && !tabMgr->isTabAwake(leftKeep20)
                        && !tabMgr->isTabAwake(leftRead20);
                    if (leftRead20 > 0)
                        tabMgr->closeTab(leftRead20);

                    // Unload all 9 non-left agent tabs so RAM stays low.
                    bool allAsleepOk = true;
                    for (int tid : agent20Ids) {
                        if (tabMgr->isTabAwake(tid))
                            tabMgr->unloadTab(tid);
                        if (tabMgr->isTabAwake(tid))
                            allAsleepOk = false;
                    }

                    // Seed the sleeping tabs directly so the separate 120 opens/minute limit
                    // cannot mask the cap checks here or in check 24. Use the bridge for both
                    // sides of each boundary (40/41 in one Space, 60/61 across Spaces).
                    auto fillSleepingTabs = [&](QString const& space, QVector<int>& ids, int count) {
                        while (ids.size() < count) {
                            QString const url = baseUrl + QStringLiteral("/cap20-fill-%1").arg(ids.size());
                            int tid;
                            if (ids.size() + 1 == count) {
                                auto const opened = sendAutomationJson(QJsonObject {
                                    { QStringLiteral("type"), QStringLiteral("open_tab") },
                                    { QStringLiteral("space"), space },
                                    { QStringLiteral("url"), url },
                                });
                                if (!opened.value(QStringLiteral("ok")).toBool())
                                    return false;
                                tid = opened.value(QStringLiteral("tab_id")).toInt(-1);
                            } else {
                                tid = tabMgr->createAgentTab(space, url);
                            }
                            if (tid <= 0)
                                return false;
                            ids.append(tid);
                            if (!tabMgr->unloadTab(tid) || tabMgr->isTabAwake(tid))
                                return false;
                        }
                        return true;
                    };
                    bool const fillTo40Ok = leftKeep20 > 0 && fillSleepingTabs(autoId, agent20Ids, 40);

                    // 41st non-left agent tab in autoId is denied by the 40 hard ceiling even when all 40 are asleep.
                    QJsonObject const fortyFirst = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/cap20-41-denied") },
                    });
                    bool const hardCeilingOk = !fortyFirst.value(QStringLiteral("ok")).toBool(true)
                        && fortyFirst.value(QStringLiteral("reason")).toString() == QStringLiteral("agent_tab_limit")
                        && fortyFirst.value(QStringLiteral("message")).toString() == expectedHardSpaceMsg;

                    // Left-for-you tabs stay outside the 40 ceiling too.
                    QJsonObject const leftAt40 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/cap20-left-at-40") },
                        { QStringLiteral("leave_for_user"), true },
                    });
                    int const leftAt40Id = leftAt40.value(QStringLiteral("tab_id")).toInt(-1);
                    bool const leftOutsideHardOk = leftAt40.value(QStringLiteral("ok")).toBool(false) && leftAt40Id > 0;

                    // Fill fullSpaceId with 20 asleep non-left agent tabs -> 60 total across Spaces -> 61st denied.
                    config->setSpaceAutomationTrust(fullSpaceId, QStringLiteral("full-control"));
                    config->setSpaceLoginsMode(fullSpaceId, QStringLiteral("shared"));
                    config->setSpaceAutomationAllowAuth(fullSpaceId, true);
                    config->addSpaceAutomationDomain(fullSpaceId, QStringLiteral("127.0.0.1"));
                    config->flushPendingWrites();
                    QVector<int> fullSpaceAgentIds;
                    bool const fillTo60Ok = fillSleepingTabs(fullSpaceId, fullSpaceAgentIds, 20);
                    QJsonObject const sixtyFirst = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), fullSpaceId },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/cap20-61-denied") },
                    });
                    bool const hardTotal60Ok = fillTo60Ok
                        && !sixtyFirst.value(QStringLiteral("ok")).toBool(true)
                        && sixtyFirst.value(QStringLiteral("reason")).toString() == QStringLiteral("agent_tab_limit")
                        && sixtyFirst.value(QStringLiteral("message")).toString() == expectedHardTotalMsg;

                    for (int tid : fullSpaceAgentIds)
                        tabMgr->closeTab(tid);
                    for (int tid : agent20Ids)
                        tabMgr->closeTab(tid);
                    if (leftAt40Id > 0)
                        tabMgr->closeTab(leftAt40Id);

                    tabMgr->switchWorkspace(autoId);
                    bool const markerReady20 = waitUntil([&]() {
                        auto* m = rootContentItem ? findVisualItem(rootContentItem, QStringLiteral("tabLeftForYouMarker_%1").arg(leftKeep20)) : nullptr;
                        return m && m->isVisible();
                    }, 2000);

                    bool const step20Ok = eightAwakeOk && ninthMsgOk && sleepFreesSlotOk
                        && wakeLruOk && leftWakeCapOk && allAsleepOk && fillTo40Ok
                        && hardCeilingOk && leftOutsideHardOk && hardTotal60Ok && markerReady20;
                    reportStep(
                        QStringLiteral("21.rav146-asleep-agent-tab-caps"),
                        step20Ok,
                        QStringLiteral("eight=%1 msg=%2 sleepFrees=%3(ok=%9,state=%10,after=%11) wakeLru=%4 leftWake=%5 asleep=%6 fill40=%7 hard40=%8 hard60=%12 leftOutside=%13 marker=%14")
                            .arg(eightAwakeOk ? "true" : "false")
                            .arg(ninthMsgOk ? "true" : "false")
                            .arg(sleepFreesSlotOk ? "true" : "false")
                            .arg(wakeLruOk ? "true" : "false")
                            .arg(leftWakeCapOk ? "true" : "false")
                            .arg(allAsleepOk ? "true" : "false")
                            .arg(fillTo40Ok ? "true" : "false")
                            .arg(hardCeilingOk ? "true" : "false")
                            .arg(sleepFirst.value(QStringLiteral("ok")).toBool(false) ? "true" : "false")
                            .arg(firstId > 0 ? tabMgr->tabLifecycleState(firstId) : QStringLiteral("none"))
                            .arg(ninthAfterSleep.value(QStringLiteral("reason")).toString())
                            .arg(hardTotal60Ok ? "true" : "false")
                            .arg(leftOutsideHardOk ? "true" : "false")
                            .arg(markerReady20 ? "true" : "false"));
                }

                // Check 22 (RAV-151): Agents can read/act on their own sleeping (frozen, discarded,
                // or crashed-while-asleep) tabs quietly through wakeTabForAgentOp, including slow
                // post-thaw pages that take longer than the old 1.5 s JS eval timeout (reproducing
                // Rune's load_failed), while enforcing the 8-awake LRU cap, keeping logins/session
                // rules, normal sleep rules, POST safety, Smart Resume form protection, and refusing
                // sleeping Essentials / Access-Off / paused tabs without waking them.
                {
                    auto* lifecycle = Ravel::TabLifecycleManager::instance();
                    QString const storeUrl = baseUrl + QStringLiteral("/rav151-store");
                    QString const busyStoreUrl = baseUrl + QStringLiteral("/rav151-busy-store");
                    QString const localhostStoreUrl = QStringLiteral("http://localhost:%1/rav151-store").arg(verifyPeekHttpServer.port());
                    QString const postFormUrl = baseUrl + QStringLiteral("/rav151-post-form");
                    QString const personalDataUrl = QStringLiteral("data:text/html;charset=utf-8,<title>Personal</title><body><p>Personal</p></body>");

                    config->setSpaceAutomationTrust(autoId, QStringLiteral("full-control"));
                    config->setSpaceLoginsMode(autoId, QStringLiteral("shared"));
                    config->setSpaceAutomationAllowAuth(autoId, false);
                    config->addSpaceAutomationDomain(autoId, QStringLiteral("127.0.0.1"));
                    config->setSpaceAutomationTrust(personalId, QStringLiteral("off"));
                    config->setSpaceAutomationAllowAuth(personalId, false);
                    config->flushPendingWrites();
                    tabMgr->switchWorkspace(personalId);
                    tabMgr->activateTab(personalTabId);
                    // Host personalTabId on a data: page (separate process from localhost and 127.0.0.1)
                    // so shared-session localhost tabs in 22d can genuinely freeze in cgroup v2.
                    tabMgr->navigateActive(personalDataUrl);
                    waitTabReady(personalTabId, QStringLiteral("data:text/html"));
                    if (auto* pv = tabMgr->webViewForTab(personalTabId))
                        pv->forceActiveFocus(Qt::OtherFocusReason);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    auto* quickWin22 = qobject_cast<QQuickWindow*>(rootWindow);
                    QQuickItem* focusBefore22 = quickWin22 ? quickWin22->activeFocusItem() : nullptr;

                    // 22a — Frozen agent tab (including a heavy store page busy ~2.3 s after thaw):
                    // On unmodified main (hardcoded 1.5 s eval timeout), reading the thawed busy page
                    // fails with reason=load_failed. With RAV-151, waking extends the eval timeout to
                    // the fresh-open budget, thaws quietly without reloading, keeps the sandboxed
                    // session, and resets the idle timer so normal sleep rules apply afterwards.
                    int const busyHitsBefore = verifyPeekHttpServer.rav151BusyStoreHits();
                    QJsonObject const openBusy = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), QStringLiteral("automation") },
                        { QStringLiteral("url"), busyStoreUrl },
                    });
                    int const busyTabId = openBusy.value(QStringLiteral("tab_id")).toInt(-1);
                    bool const busyLoaded = busyTabId >= 0 && waitTabReady(busyTabId, QStringLiteral("/rav151-busy-store"));
                    int const busyHitsAfterOpen = verifyPeekHttpServer.rav151BusyStoreHits();
                    // Let the page's 30 ms heartbeat tick cleanly before freezing.
                    waitUntil([]() { return false; }, 100);
                    tabMgr->setTabAgentActive(busyTabId, false);
                    qint64 const oldIdleStamp = QDateTime::currentMSecsSinceEpoch() - 600000;
                    tabMgr->setTabLastActivatedMsForTesting(busyTabId, oldIdleStamp);
                    bool const busyFrozen = busyLoaded && lifecycle && lifecycle->freezeAvailable()
                        && lifecycle->freezeTabNow(busyTabId)
                        && waitUntil([&]() {
                            return tabMgr->tabLifecycleState(busyTabId) == QStringLiteral("frozen")
                                && lifecycle->freezer().isTabFrozen(busyTabId);
                        }, 4000);
                    // Keep the tab frozen for 450 ms so post-thaw gap > 220 ms triggers the 2.3 s busy work.
                    waitUntil([]() { return false; }, 450);
                    // Queue work ahead of the read while frozen. An isolated read no
                    // longer invokes the page's document.body getter on thaw.
                    if (busyFrozen) {
                        if (auto* busyView = tabMgr->webViewForTab(busyTabId)) {
                            busyView->evaluateJavaScriptIsolated(QStringLiteral(R"JS(
                                (() => {
                                    const end = Date.now() + 2300;
                                    while (Date.now() < end) {}
                                    const status = Document.prototype.getElementById.call(document, 'busy-status');
                                    status.textContent = 'thaw-busy-done';
                                    return 'done';
                                })()
                            )JS"), [](QString const&) {}, 8000);
                        }
                    }
                    QJsonObject const busyFrozenRead = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), busyTabId },
                    }, 12000);
                    int const busyHitsAfterRead = verifyPeekHttpServer.rav151BusyStoreHits();
                    auto const* busyAfterEntry = tabMgr->tabById(busyTabId);
                    auto* busyAfterView = tabMgr->webViewForTab(busyTabId);
                    QString const busyReadText = busyFrozenRead.value(QStringLiteral("text")).toString();
                    bool const busyFrozenReadOk = busyFrozen
                        && busyFrozenRead.value(QStringLiteral("ok")).toBool(false)
                        && busyFrozenRead.value(QStringLiteral("woke")).toBool(false)
                        && busyReadText.contains(QStringLiteral("RAV151-BUSY-BODY"))
                        && busyReadText.contains(QStringLiteral("thaw-busy-done"))
                        && busyHitsAfterRead == busyHitsAfterOpen
                        && busyHitsAfterOpen == busyHitsBefore + 1
                        && tabMgr->activeWorkspaceId() == personalId
                        && tabMgr->activeTabId() == personalTabId
                        && (!quickWin22 || quickWin22->activeFocusItem() == focusBefore22)
                        && busyAfterEntry && tabMgr->isTabSandboxedSession(*busyAfterEntry)
                        && busyAfterView && busyAfterView->isPageViewPrivate()
                        && tabMgr->tabLifecycleState(busyTabId) == QStringLiteral("awake")
                        && !busyAfterEntry->agentActive
                        && !busyAfterEntry->agentBusy
                        && busyAfterEntry->lastIdleSinceMs > oldIdleStamp;
                    if (busyTabId >= 0)
                        tabMgr->closeTab(busyTabId);

                    // Also verify frozen snapshot wakes quietly without reloading.
                    int const hitsBeforeFrozen = verifyPeekHttpServer.rav151StoreHits();
                    QJsonObject const openFrozen = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), QStringLiteral("automation") },
                        { QStringLiteral("url"), storeUrl },
                    });
                    int const frozenTabId = openFrozen.value(QStringLiteral("tab_id")).toInt(-1);
                    bool const frozenLoaded = frozenTabId >= 0 && waitTabReady(frozenTabId, QStringLiteral("/rav151-store"));
                    int const hitsAfterOpenFrozen = verifyPeekHttpServer.rav151StoreHits();
                    tabMgr->setTabAgentActive(frozenTabId, false);
                    bool const refrozenForSnap = frozenLoaded && lifecycle && lifecycle->freezeAvailable()
                        && lifecycle->freezeTabNow(frozenTabId)
                        && waitUntil([&]() {
                            return tabMgr->tabLifecycleState(frozenTabId) == QStringLiteral("frozen")
                                && lifecycle->freezer().isTabFrozen(frozenTabId);
                        }, 4000);
                    QJsonObject const frozenSnap = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("snapshot") },
                        { QStringLiteral("tab_id"), frozenTabId },
                    });
                    bool const frozenSnapOk = refrozenForSnap
                        && frozenSnap.value(QStringLiteral("ok")).toBool(false)
                        && frozenSnap.value(QStringLiteral("woke")).toBool(false)
                        && !frozenSnap.value(QStringLiteral("elements")).toArray().isEmpty()
                        && verifyPeekHttpServer.rav151StoreHits() == hitsAfterOpenFrozen
                        && hitsAfterOpenFrozen == hitsBeforeFrozen + 1;
                    reportStep(
                        QStringLiteral("22a.rav151-frozen-agent-tab-read"),
                        busyFrozenReadOk && frozenSnapOk,
                        QStringLiteral("busyLoaded=%1 busyFrozen=%2 ok=%3 reason=%4 woke=%5 busyDone=%6 busyHits=%7->%8->%9 snapOk=%10 quiet=%11/%12 priv=%13 idleReset=%14")
                            .arg(busyLoaded ? "true" : "false")
                            .arg(busyFrozen ? "true" : "false")
                            .arg(busyFrozenRead.value(QStringLiteral("ok")).toBool(false) ? "true" : "false")
                            .arg(busyFrozenRead.value(QStringLiteral("reason")).toString())
                            .arg(busyFrozenRead.value(QStringLiteral("woke")).toBool(false) ? "true" : "false")
                            .arg(busyReadText.contains(QStringLiteral("thaw-busy-done")) ? "true" : "false")
                            .arg(busyHitsBefore)
                            .arg(busyHitsAfterOpen)
                            .arg(busyHitsAfterRead)
                            .arg(frozenSnapOk ? "true" : "false")
                            .arg(tabMgr->activeWorkspaceId() == personalId ? "true" : "false")
                            .arg(tabMgr->activeTabId() == personalTabId ? "true" : "false")
                            .arg((busyAfterView && busyAfterView->isPageViewPrivate()) ? "true" : "false")
                            .arg((busyAfterEntry && busyAfterEntry->lastIdleSinceMs > oldIdleStamp) ? "true" : "false"));
                    if (frozenTabId >= 0)
                        tabMgr->closeTab(frozenTabId);

                    // 22b — Discarded & crashed-while-asleep agent tabs:
                    // 1) Private tabs discard unsent #draft-note and reload ONCE. No private form state survives.
                    // 2) Plain unloadTab reloads ONCE.
                    // 3) Renderer killed while asleep (SIGKILL -> view->crashed() == true):
                    //    fails on unmodified main with reason=load_failed; with RAV-151 recreates
                    //    quietly via plain GET, keeps sandboxed session, and returns page text.
                    // 4) Non-agentOpened discarded tab in Automation Space (when agent auth is allowed)
                    //    also wakes quietly instead of failing with tab_not_loaded.
                    int const hitsBeforeDiscard = verifyPeekHttpServer.rav151StoreHits();
                    QJsonObject const openDisc = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), QStringLiteral("automation") },
                        { QStringLiteral("url"), storeUrl },
                    });
                    int const discTabId = openDisc.value(QStringLiteral("tab_id")).toInt(-1);
                    bool const discLoaded = discTabId >= 0 && waitTabReady(discTabId, QStringLiteral("/rav151-store"));
                    int const hitsAfterOpenDisc = verifyPeekHttpServer.rav151StoreHits();
                    QJsonObject const fillDraft = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("fill") },
                        { QStringLiteral("tab_id"), discTabId },
                        { QStringLiteral("selector"), QStringLiteral("#draft-note") },
                        { QStringLiteral("value"), QStringLiteral("unsent draft rav151") },
                    });
                    tabMgr->setTabAgentActive(discTabId, false);
                    tabMgr->setTabLastActivatedMsForTesting(discTabId, oldIdleStamp);
                    if (lifecycle)
                        lifecycle->discardTabNow(discTabId);
                    bool const discUnloaded = discLoaded && waitUntil([&]() {
                        auto const* t = tabMgr->tabById(discTabId);
                        auto* v = tabMgr->webViewForTab(discTabId);
                        return t && !t->isLoaded && (!v || !v->hasLivePageView());
                    }, 8000);
                    QJsonObject const discRead = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), discTabId },
                    });
                    int const hitsAfterDiscRead = verifyPeekHttpServer.rav151StoreHits();
                    QJsonObject const discSnap = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("snapshot") },
                        { QStringLiteral("tab_id"), discTabId },
                    });
                    bool privateDraftCleared = false;
                    for (QJsonValue const& v : discSnap.value(QStringLiteral("elements")).toArray()) {
                        QJsonObject const el = v.toObject();
                        if (el.value(QStringLiteral("tag")).toString() == QStringLiteral("textarea")
                            && el.value(QStringLiteral("value_length")).toInt(-1) == 0
                            && !el.contains(QStringLiteral("value"))) {
                            privateDraftCleared = true;
                            break;
                        }
                    }
                    auto const* discAfterEntry = tabMgr->tabById(discTabId);
                    auto* discAfterView = tabMgr->webViewForTab(discTabId);

                    bool const privateWakeOk = discSnap.value("ok").toBool()
                        && discAfterEntry && tabMgr->isTabSandboxedSession(*discAfterEntry)
                        && discAfterView && discAfterView->isPageViewPrivate()
                        && !discAfterEntry->agentActive
                        && !discAfterEntry->agentBusy
                        && discAfterEntry->lastIdleSinceMs > oldIdleStamp;

                    // Plain unloadTab -> read reloads once.
                    int const hitsBeforeUnload = verifyPeekHttpServer.rav151StoreHits();
                    tabMgr->unloadTab(discTabId);
                    bool const plainUnloaded = waitUntil([&]() {
                        auto const* t = tabMgr->tabById(discTabId);
                        return t && !t->isLoaded;
                    }, 4000);
                    QJsonObject const plainRead = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), discTabId },
                    });
                    int const hitsAfterPlainRead = verifyPeekHttpServer.rav151StoreHits();

                    // Crashed-while-asleep renderer (SIGKILL): reproduces load_failed on main.
                    auto* crashView = tabMgr->webViewForTab(discTabId);
                    qint64 const crashPid = crashView ? crashView->webContentPid() : 0;
                    int const hitsBeforeCrashWake = verifyPeekHttpServer.rav151StoreHits();
                    bool crashedBeforeRead = false;
                    if (crashPid > 1) {
                        ::kill(static_cast<pid_t>(crashPid), SIGKILL);
                        crashedBeforeRead = waitUntil([&]() {
                            auto* v = tabMgr->webViewForTab(discTabId);
                            return v && v->crashed();
                        }, 6000);
                    }
                    QJsonObject const crashWakeRead = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), discTabId },
                    }, 12000);
                    int const hitsAfterCrashWake = verifyPeekHttpServer.rav151StoreHits();
                    auto* crashAfterView = tabMgr->webViewForTab(discTabId);
                    bool const crashWakeOk = crashedBeforeRead
                        && crashWakeRead.value(QStringLiteral("ok")).toBool(false)
                        && crashWakeRead.value(QStringLiteral("woke")).toBool(false)
                        && crashWakeRead.value(QStringLiteral("text")).toString().contains(QStringLiteral("RAV151-STORE-BODY"))
                        && hitsAfterCrashWake == hitsBeforeCrashWake + 1
                        && crashAfterView && !crashAfterView->crashed() && crashAfterView->isPageViewPrivate()
                        && tabMgr->activeWorkspaceId() == personalId
                        && tabMgr->activeTabId() == personalTabId;

                    // Non-agentOpened discarded tab in Automation Space (with allow_agent_auth=true)
                    // wakes quietly via plain GET instead of returning tab_not_loaded.
                    // Switching logins alone must leave the crashed-and-recovered page discarded.
                    config->setSpaceAutomationAllowAuth(autoId, true);
                    config->flushPendingWrites();
                    bool const sessionDiscarded = discardedAtBoundary(discTabId)
                        && verifyPeekHttpServer.rav151StoreHits() == hitsAfterCrashWake;
                    int const autoNonAgentTabId = tabMgr->createTabInWorkspace(autoId, storeUrl, false);
                    bool const autoNonAgentLoaded = waitTabReady(autoNonAgentTabId, QStringLiteral("/rav151-store"));
                    int const hitsBeforeAutoNonAgent = verifyPeekHttpServer.rav151StoreHits();
                    tabMgr->unloadTab(autoNonAgentTabId);
                    bool const autoNonAgentUnloaded = autoNonAgentLoaded && waitUntil([&]() {
                        auto const* t = tabMgr->tabById(autoNonAgentTabId);
                        return t && !t->isLoaded;
                    }, 4000);
                    QJsonObject const autoNonAgentRead = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), autoNonAgentTabId },
                    });
                    int const hitsAfterAutoNonAgent = verifyPeekHttpServer.rav151StoreHits();
                    bool const autoNonAgentOk = sessionDiscarded && autoNonAgentUnloaded
                        && discardedAtBoundary(discTabId) && hitsBeforeAutoNonAgent == hitsAfterCrashWake + 1
                        && autoNonAgentRead.value(QStringLiteral("ok")).toBool(false)
                        && autoNonAgentRead.value(QStringLiteral("woke")).toBool(false)
                        && autoNonAgentRead.value(QStringLiteral("text")).toString().contains(QStringLiteral("RAV151-STORE-BODY"))
                        && hitsAfterAutoNonAgent == hitsBeforeAutoNonAgent + 1;
                    tabMgr->closeTab(autoNonAgentTabId);
                    config->setSpaceAutomationAllowAuth(autoId, false);
                    config->flushPendingWrites();

                    bool const discReadOk = discUnloaded
                        && fillDraft.value(QStringLiteral("ok")).toBool(false)
                        && discRead.value(QStringLiteral("ok")).toBool(false)
                        && discRead.value(QStringLiteral("woke")).toBool(false)
                        && discRead.value(QStringLiteral("text")).toString().contains(QStringLiteral("RAV151-STORE-BODY"))
                        && hitsAfterOpenDisc == hitsBeforeDiscard + 1
                        && hitsAfterDiscRead == hitsAfterOpenDisc + 1
                        && privateDraftCleared
                        && plainUnloaded
                        && plainRead.value(QStringLiteral("ok")).toBool(false)
                        && plainRead.value(QStringLiteral("woke")).toBool(false)
                        && plainRead.value(QStringLiteral("text")).toString().contains(QStringLiteral("RAV151-STORE-BODY"))
                        && hitsAfterPlainRead == hitsBeforeUnload + 1
                        && crashWakeOk
                        && autoNonAgentOk
                        && tabMgr->activeWorkspaceId() == personalId
                        && tabMgr->activeTabId() == personalTabId
                        && (!quickWin22 || quickWin22->activeFocusItem() == focusBefore22)
                        && privateWakeOk;
                    reportStep(
                        QStringLiteral("22b.rav151-discarded-and-crashed-agent-tab"),
                        discReadOk,
                        QStringLiteral("unloaded=%1 ok=%2 woke=%3 hits=%4->%5->%6 privateDraftCleared=%7 plainOk=%8 plainHits=%9->%10 crashWake=%11(crashed=%12,reason=%13,hits=%14->%15) autoNonAgent=%16(sessionDiscarded=%26,loaded=%20,unloaded=%21,ok=%22,woke=%23,hits=%24->%25,reason=%17) quiet=%18 priv=%19")
                            .arg(discUnloaded ? "true" : "false")
                            .arg(discRead.value(QStringLiteral("ok")).toBool(false) ? "true" : "false")
                            .arg(discRead.value(QStringLiteral("woke")).toBool(false) ? "true" : "false")
                            .arg(hitsBeforeDiscard)
                            .arg(hitsAfterOpenDisc)
                            .arg(hitsAfterDiscRead)
                            .arg(privateDraftCleared ? "true" : "false")
                            .arg(plainRead.value(QStringLiteral("ok")).toBool(false) ? "true" : "false")
                            .arg(hitsBeforeUnload)
                            .arg(hitsAfterPlainRead)
                            .arg(crashWakeOk ? "true" : "false")
                            .arg(crashedBeforeRead ? "true" : "false")
                            .arg(crashWakeRead.value(QStringLiteral("reason")).toString())
                            .arg(hitsBeforeCrashWake)
                            .arg(hitsAfterCrashWake)
                            .arg(autoNonAgentOk ? "true" : "false")
                            .arg(autoNonAgentRead.value(QStringLiteral("reason")).toString())
                            .arg((tabMgr->activeWorkspaceId() == personalId && tabMgr->activeTabId() == personalTabId) ? "true" : "false")
                            .arg(privateWakeOk ? "true" : "false")
                            .arg(autoNonAgentLoaded ? "true" : "false")
                            .arg(autoNonAgentUnloaded ? "true" : "false")
                            .arg(autoNonAgentRead.value(QStringLiteral("ok")).toBool(false) ? "true" : "false")
                            .arg(autoNonAgentRead.value(QStringLiteral("woke")).toBool(false) ? "true" : "false")
                            .arg(hitsBeforeAutoNonAgent)
                            .arg(hitsAfterAutoNonAgent)
                            .arg(sessionDiscarded ? "true" : "false"));

                    // 22c — Erik's POST rule + wake failure plain message:
                    // A discarded POST result reloads via plain GET (never re-POST), and a wake
                    // that fails to load returns a plain-English message.
                    int const postHitsBefore = verifyPeekHttpServer.rav151PostHits();
                    int const getResultHitsBefore = verifyPeekHttpServer.rav151GetResultHits();
                    QJsonObject const openPost = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), QStringLiteral("automation") },
                        { QStringLiteral("url"), postFormUrl },
                    });
                    int const postTabId = openPost.value(QStringLiteral("tab_id")).toInt(-1);
                    bool const postFormLoaded = postTabId >= 0 && waitTabReady(postTabId, QStringLiteral("/rav151-post-form"));
                    if (auto* pv = tabMgr->webViewForTab(postTabId))
                        pv->runJavaScript(QStringLiteral("document.getElementById('order-form').submit();"));
                    bool const postResultLoaded = postFormLoaded && waitTabReady(postTabId, QStringLiteral("/rav151-post-result"));
                    int const postHitsAfterSubmit = verifyPeekHttpServer.rav151PostHits();
                    tabMgr->setTabAgentActive(postTabId, false);
                    if (lifecycle)
                        lifecycle->discardTabNow(postTabId);
                    bool const postDiscarded = postResultLoaded && waitUntil([&]() {
                        auto const* t = tabMgr->tabById(postTabId);
                        return t && !t->isLoaded;
                    }, 8000);
                    QJsonObject const postWakeRead = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), postTabId },
                    });
                    int const postHitsAfterWake = verifyPeekHttpServer.rav151PostHits();
                    int const getResultHitsAfterWake = verifyPeekHttpServer.rav151GetResultHits();
                    bool const postRuleOk = postDiscarded
                        && postHitsAfterSubmit == postHitsBefore + 1
                        && postHitsAfterWake == postHitsAfterSubmit
                        && getResultHitsAfterWake == getResultHitsBefore + 1
                        && postWakeRead.value(QStringLiteral("ok")).toBool(false)
                        && postWakeRead.value(QStringLiteral("woke")).toBool(false)
                        && postWakeRead.value(QStringLiteral("text")).toString().contains(QStringLiteral("RAV151-GET-RESULT"));
                    if (postTabId >= 0)
                        tabMgr->closeTab(postTabId);

                    // Wake failure returns plain-English message.
                    tabMgr->unloadTab(discTabId);
                    waitUntil([&]() {
                        auto const* t = tabMgr->tabById(discTabId);
                        return t && !t->isLoaded;
                    }, 4000);
                    verifyPeekHttpServer.setRav151StoreShouldHang(true);
                    QJsonObject const wakeFailRead = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), discTabId },
                        { QStringLiteral("timeout_ms"), 2000 },
                    }, 8000);
                    verifyPeekHttpServer.setRav151StoreShouldHang(false);
                    QString const wakeFailMsg = wakeFailRead.value(QStringLiteral("message")).toString();
                    bool const wakeFailOk = !wakeFailRead.value(QStringLiteral("ok")).toBool(true)
                        && wakeFailMsg.contains(QStringLiteral("asleep"), Qt::CaseInsensitive)
                        && wakeFailMsg.contains(QStringLiteral("fresh"), Qt::CaseInsensitive);
                    if (discTabId >= 0)
                        tabMgr->closeTab(discTabId);
                    reportStep(
                        QStringLiteral("22c.rav151-post-rule-and-wake-failure-message"),
                        postRuleOk && wakeFailOk,
                        QStringLiteral("postRule=%1(posts=%2->%3->%4,gets=%5->%6) wakeFail=%7(reason=%8,msg='%9')")
                            .arg(postRuleOk ? "true" : "false")
                            .arg(postHitsBefore)
                            .arg(postHitsAfterSubmit)
                            .arg(postHitsAfterWake)
                            .arg(getResultHitsBefore)
                            .arg(getResultHitsAfterWake)
                            .arg(wakeFailOk ? "true" : "false")
                            .arg(wakeFailRead.value(QStringLiteral("reason")).toString())
                            .arg(wakeFailMsg));

                    // 22d — Sleeping Essential and Access-Off Space tab are refused WITHOUT being woken.
                    // Unload any earlier localhost fixture tab (e.g. Check 2's foreignTabId) so
                    // essSleepId and offSleepId each own their localhost WebContent process and
                    // genuinely freeze in cgroup v2.
                    for (TabEntry const& existing : tabMgr->tabs()) {
                        if (existing.isLoaded && existing.id != personalTabId
                            && existing.url.contains(QStringLiteral("://localhost:"))) {
                            tabMgr->unloadTab(existing.id);
                        }
                    }
                    config->addSpaceAutomationDomain(autoId, QStringLiteral("localhost"));
                    config->flushPendingWrites();
                    // From the person's Space: it already has the logins Essentials use, so it stays loaded.
                    int const essSleepId = tabMgr->createTabInWorkspace(personalId, localhostStoreUrl, false);
                    bool const essSleepLoaded = waitTabReady(essSleepId, QStringLiteral("/rav151-store"));
                    tabMgr->setTabEssential(essSleepId, true);
                    bool const essFrozen = essSleepLoaded && lifecycle && lifecycle->freezeAvailable()
                        && lifecycle->freezeTabNow(essSleepId)
                        && waitUntil([&]() {
                            return tabMgr->tabLifecycleState(essSleepId) == QStringLiteral("frozen")
                                && lifecycle->freezer().isTabFrozen(essSleepId);
                        }, 4000);
                    int const hitsBeforeDenied = verifyPeekHttpServer.rav151StoreHits();
                    QJsonObject const essFrozenRead = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), essSleepId },
                    });
                    bool const essStayedFrozen = essFrozen
                        && essFrozenRead.value(QStringLiteral("reason")).toString() == QStringLiteral("essential_tab")
                        && tabMgr->tabLifecycleState(essSleepId) == QStringLiteral("frozen")
                        && lifecycle->freezer().isTabFrozen(essSleepId);

                    tabMgr->unloadTab(essSleepId);
                    bool const essUnloaded = waitUntil([&]() {
                        auto const* t = tabMgr->tabById(essSleepId);
                        return t && !t->isLoaded;
                    }, 4000);
                    QJsonObject const essDiscRead = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), essSleepId },
                    });
                    bool const essStayedUnloaded = essUnloaded
                        && essDiscRead.value(QStringLiteral("reason")).toString() == QStringLiteral("essential_tab")
                        && tabMgr->tabById(essSleepId) && !tabMgr->tabById(essSleepId)->isLoaded;

                    // Tab in a Space with Access Off (personalId has trust="off"): frozen & discarded.
                    int const offSleepId = tabMgr->createTabInWorkspace(personalId, localhostStoreUrl, false);
                    bool const offSleepLoaded = waitTabReady(offSleepId, QStringLiteral("/rav151-store"));
                    bool const offFrozen = offSleepLoaded && lifecycle && lifecycle->freezeAvailable()
                        && lifecycle->freezeTabNow(offSleepId)
                        && waitUntil([&]() {
                            return tabMgr->tabLifecycleState(offSleepId) == QStringLiteral("frozen")
                                && lifecycle->freezer().isTabFrozen(offSleepId);
                        }, 4000);
                    int const hitsBeforeOffDenied = verifyPeekHttpServer.rav151StoreHits();
                    QJsonObject const offFrozenRead = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), offSleepId },
                    });
                    bool const offStayedFrozen = offFrozen
                        && offFrozenRead.value(QStringLiteral("reason")).toString() == QStringLiteral("space_trust_off")
                        && tabMgr->tabLifecycleState(offSleepId) == QStringLiteral("frozen")
                        && lifecycle->freezer().isTabFrozen(offSleepId);

                    tabMgr->unloadTab(offSleepId);
                    bool const offUnloaded = waitUntil([&]() {
                        auto const* t = tabMgr->tabById(offSleepId);
                        return t && !t->isLoaded;
                    }, 4000);
                    QJsonObject const offDiscRead = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), offSleepId },
                    });
                    bool const offStayedUnloaded = offUnloaded
                        && offDiscRead.value(QStringLiteral("reason")).toString() == QStringLiteral("space_trust_off")
                        && tabMgr->tabById(offSleepId) && !tabMgr->tabById(offSleepId)->isLoaded;
                    int const hitsAfterDenied = verifyPeekHttpServer.rav151StoreHits();
                    bool const zeroDeniedHits = (hitsAfterDenied == hitsBeforeOffDenied)
                        && (hitsBeforeOffDenied == hitsBeforeDenied + 1); // only offSleepId's initial load

                    // Paused sleeping agent tab: refused with paused_by_user without waking.
                    QJsonObject const openPaused = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), QStringLiteral("automation") },
                        { QStringLiteral("url"), storeUrl },
                    });
                    int const pausedSleepId = openPaused.value(QStringLiteral("tab_id")).toInt(-1);
                    bool const pausedLoaded = pausedSleepId >= 0 && waitTabReady(pausedSleepId, QStringLiteral("/rav151-store"));
                    tabMgr->unloadTab(pausedSleepId);
                    bool const pausedUnloaded = pausedLoaded && waitUntil([&]() {
                        auto const* t = tabMgr->tabById(pausedSleepId);
                        return t && !t->isLoaded;
                    }, 4000);
                    tabMgr->pauseAgentOnTab(pausedSleepId);
                    int const hitsBeforePausedDenied = verifyPeekHttpServer.rav151StoreHits();
                    QJsonObject const pausedDiscRead = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), pausedSleepId },
                    });
                    bool const pausedStayedUnloaded = pausedUnloaded
                        && pausedDiscRead.value(QStringLiteral("reason")).toString() == QStringLiteral("paused_by_user")
                        && tabMgr->tabById(pausedSleepId) && !tabMgr->tabById(pausedSleepId)->isLoaded
                        && verifyPeekHttpServer.rav151StoreHits() == hitsBeforePausedDenied;
                    if (pausedSleepId >= 0)
                        tabMgr->closeTab(pausedSleepId);

                    tabMgr->setTabEssential(essSleepId, false);
                    tabMgr->closeTab(essSleepId);
                    tabMgr->closeTab(offSleepId);

                    bool const deniedNotWokenOk = essStayedFrozen && essStayedUnloaded
                        && offStayedFrozen && offStayedUnloaded && pausedStayedUnloaded && zeroDeniedHits;
                    reportStep(
                        QStringLiteral("22d.rav151-denied-sleeping-tabs-never-woken"),
                        deniedNotWokenOk,
                        QStringLiteral("essFrozen=%1 essUnloaded=%2 offFrozen=%3 offUnloaded=%4 pausedUnloaded=%5 zeroExtraHits=%6")
                            .arg(essStayedFrozen ? "true" : "false")
                            .arg(essStayedUnloaded ? "true" : "false")
                            .arg(offStayedFrozen ? "true" : "false")
                            .arg(offStayedUnloaded ? "true" : "false")
                            .arg(pausedStayedUnloaded ? "true" : "false")
                            .arg(zeroDeniedHits ? "true" : "false"));

                    // 22e — Waking a sleeping agent tab (frozen or discarded) when 8 agent tabs are
                    // already awake in that Space puts the least-recently-used awake one to sleep
                    // through wakeTabForAgentOp and the read still succeeds.
                    // Keep the frozen page on a separate origin from the eight awake pages.
                    QJsonObject const openCapTarget = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), QStringLiteral("automation") },
                        { QStringLiteral("url"), localhostStoreUrl },
                    });
                    int const capTargetId = openCapTarget.value(QStringLiteral("tab_id")).toInt(-1);
                    bool const capTargetLoaded = capTargetId >= 0 && waitTabReady(capTargetId, QStringLiteral("/rav151-store"));
                    tabMgr->setTabAgentActive(capTargetId, false);
                    bool const capTargetFrozen = capTargetLoaded && lifecycle && lifecycle->freezeAvailable()
                        && lifecycle->freezeTabNow(capTargetId)
                        && waitUntil([&]() {
                            return tabMgr->tabLifecycleState(capTargetId) == QStringLiteral("frozen")
                                && !tabMgr->isTabAwake(capTargetId);
                        }, 4000);
                    QVector<int> capAwakeIds;
                    bool capEightOpened = true;
                    for (int i = 0; i < 8; ++i) {
                        QString const path = QStringLiteral("/rav151-cap-awake-%1").arg(i);
                        QJsonObject const r = sendAutomationJson(QJsonObject {
                            { QStringLiteral("type"), QStringLiteral("open_tab") },
                            { QStringLiteral("space"), QStringLiteral("automation") },
                            { QStringLiteral("url"), baseUrl + path },
                        });
                        int const tid = r.value(QStringLiteral("tab_id")).toInt(-1);
                        if (!r.value(QStringLiteral("ok")).toBool(false) || tid <= 0) {
                            capEightOpened = false;
                            break;
                        }
                        capAwakeIds.append(tid);
                        if (!waitTabReady(tid, path)) {
                            capEightOpened = false;
                            break;
                        }
                    }
                    bool const capPreStateOk = capTargetFrozen && capEightOpened
                        && capAwakeIds.size() == 8
                        && countAwakeInSpace(autoId) == 8
                        && !tabMgr->isTabAwake(capTargetId)
                        && tabMgr->isTabAwake(capAwakeIds.value(0, -1));

                    // Wake frozen capTargetId at 8 awake -> sleeps LRU capAwakeIds[0], read succeeds.
                    QJsonObject const capFrozenRead = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), capTargetId },
                    });
                    int const awakeAfterFrozenCap = countAwakeInSpace(autoId);
                    bool const capFrozenLruOk = capPreStateOk
                        && capFrozenRead.value(QStringLiteral("ok")).toBool(false)
                        && capFrozenRead.value(QStringLiteral("woke")).toBool(false)
                        && capFrozenRead.value(QStringLiteral("text")).toString().contains(QStringLiteral("RAV151-STORE-BODY"))
                        && tabMgr->isTabAwake(capTargetId)
                        && !tabMgr->isTabAwake(capAwakeIds.value(0, -1))
                        && awakeAfterFrozenCap == 8;

                    // Now unload capTargetId and re-wake capAwakeIds[0] so 8 are awake again with
                    // capAwakeIds[1] as LRU -> reading discarded capTargetId sleeps capAwakeIds[1].
                    tabMgr->unloadTab(capTargetId);
                    bool const capTargetDiscarded = waitUntil([&]() {
                        auto const* t = tabMgr->tabById(capTargetId);
                        return t && !t->isLoaded;
                    }, 4000);
                    QJsonObject const rewakeFirst = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), capAwakeIds.value(0, -1) },
                    });
                    bool const eightBeforeDiscCap = capTargetDiscarded
                        && rewakeFirst.value(QStringLiteral("ok")).toBool(false)
                        && countAwakeInSpace(autoId) == 8
                        && tabMgr->isTabAwake(capAwakeIds.value(1, -1));
                    QJsonObject const capDiscRead = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), capTargetId },
                    });
                    int const awakeAfterDiscCap = countAwakeInSpace(autoId);
                    bool const capDiscLruOk = eightBeforeDiscCap
                        && capDiscRead.value(QStringLiteral("ok")).toBool(false)
                        && capDiscRead.value(QStringLiteral("woke")).toBool(false)
                        && capDiscRead.value(QStringLiteral("text")).toString().contains(QStringLiteral("RAV151-STORE-BODY"))
                        && tabMgr->isTabAwake(capTargetId)
                        && !tabMgr->isTabAwake(capAwakeIds.value(1, -1))
                        && awakeAfterDiscCap == 8;

                    for (int tid : capAwakeIds)
                        tabMgr->closeTab(tid);
                    if (capTargetId >= 0)
                        tabMgr->closeTab(capTargetId);
                    config->removeSpaceAutomationDomain(autoId, QStringLiteral("localhost"));
                    config->flushPendingWrites();

                    tabMgr->switchWorkspace(personalId);
                    tabMgr->activateTab(personalTabId);
                    tabMgr->navigateActive(personalUrl);
                    waitTabReady(personalTabId, QStringLiteral("/personal"));
                    // Return to autoId so Check 21's left-for-you sidebar marker stays visible for Check 7.
                    tabMgr->switchWorkspace(autoId);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    reportStep(
                        QStringLiteral("22e.rav151-wake-enforces-eight-awake-lru-cap"),
                        capFrozenLruOk && capDiscLruOk,
                        QStringLiteral("pre=%1 frozenLru=%2(ok=%3,woke=%4,awake=%5) discLru=%6(ok=%7,woke=%8,awake=%9)")
                            .arg(capPreStateOk ? "true" : "false")
                            .arg(capFrozenLruOk ? "true" : "false")
                            .arg(capFrozenRead.value(QStringLiteral("ok")).toBool(false) ? "true" : "false")
                            .arg(capFrozenRead.value(QStringLiteral("woke")).toBool(false) ? "true" : "false")
                            .arg(awakeAfterFrozenCap)
                            .arg(capDiscLruOk ? "true" : "false")
                            .arg(capDiscRead.value(QStringLiteral("ok")).toBool(false) ? "true" : "false")
                            .arg(capDiscRead.value(QStringLiteral("woke")).toBool(false) ? "true" : "false")
                            .arg(awakeAfterDiscCap));
                }

                // Check 24 (RAV-176): Agents can leave tabs for you in any Space they may use
                // (e.g. Full-control Personal Space), with the same sleep, save, marker, global
                // 20-tab cap, and safety/refusal rules as in the Automation Space.
                {
                    auto* lifecycle176 = Ravel::TabLifecycleManager::instance();
                    config->setSpaceAutomationTrust(personalId, QStringLiteral("full-control"));
                    config->setSpaceLoginsMode(personalId, QStringLiteral("shared"));
                    config->setSpaceAutomationAllowAuth(personalId, true);
                    config->addSpaceAutomationDomain(personalId, QStringLiteral("127.0.0.1"));
                    config->setSpaceAutomationTrust(autoId, QStringLiteral("full-control"));
                    config->setSpaceLoginsMode(autoId, QStringLiteral("shared"));
                    config->setSpaceAutomationAllowAuth(autoId, true);
                    config->addSpaceAutomationDomain(autoId, QStringLiteral("127.0.0.1"));
                    config->flushPendingWrites();
                    tabMgr->switchWorkspace(personalId);
                    tabMgr->activateTab(personalTabId);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    // 1. Both paths succeed in Full-control Personal Space.
                    QJsonObject const openP1 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), personalId },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/rav176-p1") },
                    });
                    int const pLeft1 = openP1.value(QStringLiteral("tab_id")).toInt(-1);
                    waitTabReady(pLeft1, QStringLiteral("/rav176-p1"));
                    QJsonObject const leaveP1 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("leave_for_user") },
                        { QStringLiteral("tab_id"), pLeft1 },
                        { QStringLiteral("agent_name"), QStringLiteral("Rune") },
                    });
                    QJsonObject const openP2 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), personalId },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/rav176-p2") },
                        { QStringLiteral("leave_for_user"), true },
                        { QStringLiteral("agent_name"), QStringLiteral("Bird") },
                    });
                    int const pLeft2 = openP2.value(QStringLiteral("tab_id")).toInt(-1);
                    int const pEph = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), personalId },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/rav176-peph") },
                    }).value(QStringLiteral("tab_id")).toInt(-1);

                    auto const* lp1 = tabMgr->tabById(pLeft1);
                    auto const* lp2 = tabMgr->tabById(pLeft2);
                    bool const openLeaveOk = lp1 && lp1->workspaceId == personalId
                        && lp1->leftForUser && lp1->leftByAgent == QStringLiteral("Rune")
                        && (!lp1->isLoaded || lp1->lifecycleState == Ravel::LifecycleState::Frozen)
                        && leaveP1.value(QStringLiteral("ok")).toBool(false)
                        && leaveP1.value(QStringLiteral("left_for_user")).toBool(false)
                        && leaveP1.value(QStringLiteral("left_by")).toString() == QStringLiteral("Rune")
                        && leaveP1.value(QStringLiteral("space_id")).toString() == personalId
                        && lp2 && lp2->workspaceId == personalId
                        && lp2->leftForUser && lp2->leftByAgent == QStringLiteral("Bird")
                        && !lp2->isLoaded && lp2->lifecycleState == Ravel::LifecycleState::Discarded
                        && openP2.value(QStringLiteral("ok")).toBool(false)
                        && openP2.value(QStringLiteral("left_for_user")).toBool(false)
                        && openP2.value(QStringLiteral("left_by")).toString() == QStringLiteral("Bird")
                        && openP2.value(QStringLiteral("space_id")).toString() == personalId
                        && pEph > 0;

                    // 2. Sidebar marker appears in Personal Space without claiming either left tab.
                    QQuickItem* pm1 = nullptr;
                    QQuickItem* pm2 = nullptr;
                    QQuickItem* pi1 = nullptr;
                    waitUntil([&]() {
                        pm1 = rootContentItem ? findVisualItem(rootContentItem, QStringLiteral("tabLeftForYouMarker_%1").arg(pLeft1)) : nullptr;
                        pm2 = rootContentItem ? findVisualItem(rootContentItem, QStringLiteral("tabLeftForYouMarker_%1").arg(pLeft2)) : nullptr;
                        pi1 = rootContentItem ? findVisualItem(rootContentItem, QStringLiteral("tabLeftForYouIcon_%1").arg(pLeft1)) : nullptr;
                        return pm1 && pm1->isVisible() && pm2 && pm2->isVisible() && pi1;
                    }, 3000);
                    QObject* iconSet176 = engine.singletonInstance<QObject*>(QStringLiteral("Ravel.Shell"), QStringLiteral("IconSet"));
                    QString const expectedGlyph176 = iconSet176 ? iconSet176->property("leftForYou").toString() : QString();
                    bool const markerOk = pm1 && pm1->isVisible() && pm2 && pm2->isVisible()
                        && pi1 && pi1->property("valid").toBool()
                        && !expectedGlyph176.isEmpty()
                        && pi1->property("name").toString() == expectedGlyph176
                        && readToolTipText(pm1) == QStringLiteral("Left for you by Rune · 127.0.0.1")
                        && readAccessibleName(pm1) == QStringLiteral("Left for you by Rune · 127.0.0.1")
                        && readToolTipText(pm2) == QStringLiteral("Left for you by Bird · 127.0.0.1")
                        && readAccessibleName(pm2) == QStringLiteral("Left for you by Bird · 127.0.0.1")
                        && tabMgr->activeTabId() == personalTabId
                        && tabMgr->isTabLeftForUser(pLeft1)
                        && tabMgr->isTabLeftForUser(pLeft2);

                    // 3. Sleeps (freezes and later unloads) and is never auto-archived.
                    qint64 const now176 = QDateTime::currentMSecsSinceEpoch();
                    qint64 const past48h = now176 - 48LL * 3600LL * 1000LL;
                    if (auto const* beforeSweep = tabMgr->tabById(pLeft1); beforeSweep && beforeSweep->isLoaded) {
                        tabMgr->setTabLastActivatedMsForTesting(pLeft1, past48h);
                        if (lifecycle176)
                            lifecycle176->runLifecycleSweepNow(now176 + 48LL * 3600LL * 1000LL);
                        waitUntil([&]() {
                            auto const* cur = tabMgr->tabById(pLeft1);
                            return cur && !cur->isLoaded;
                        }, 5000);
                    }
                    auto const* afterSleepP1 = tabMgr->tabById(pLeft1);
                    bool const sleptUnloadedOk = afterSleepP1 && !afterSleepP1->isLoaded
                        && afterSleepP1->lifecycleState == Ravel::LifecycleState::Discarded;
                    // Clear active-driven state on pEph (simulating idle timer expiry) so auto-archive tests
                    // leftForUser protection rather than active-agent protection.
                    tabMgr->setTabAgentActive(pEph, false);
                    tabMgr->setTabAgentBusy(pEph, false);
                    qint64 const farFuture176 = now176 + 7LL * 24LL * 3600LL * 1000LL;
                    qreal warnFrac176 = 0.0;
                    int warnMins176 = -1;
                    if (afterSleepP1)
                        tabMgr->computeArchiveWarning(*afterSleepP1, farFuture176, warnFrac176, warnMins176);
                    tabMgr->runAutoArchivePass(farFuture176);
                    bool const neverArchivedOk = warnMins176 == -1 && warnFrac176 == 0.0
                        && tabMgr->tabById(pLeft1) != nullptr
                        && tabMgr->tabById(pLeft2) != nullptr
                        && tabMgr->tabById(pEph) == nullptr;

                    // 4. Save/restore round trip keeps left tabs asleep in Personal; non-left agent tab drops.
                    int const pEph2 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), personalId },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/rav176-peph2") },
                    }).value(QStringLiteral("tab_id")).toInt(-1);
                    QJsonObject const saved176 = tabMgr->serializeSessionToJson();
                    Ravel::TabManager restored176;
                    restored176.setConfigForTesting(config);
                    bool const restoredOk176 = restored176.restoreSessionFromJson(saved176, false);
                    auto const* rl1 = restored176.tabById(pLeft1);
                    auto const* rl2 = restored176.tabById(pLeft2);
                    bool const sessionOk = restoredOk176
                        && rl1 && rl1->workspaceId == personalId && rl1->leftForUser && rl1->agentOpened && rl1->isMuted
                        && rl1->leftByAgent == QStringLiteral("Rune")
                        && !rl1->isLoaded && rl1->lifecycleState == Ravel::LifecycleState::Discarded && !rl1->isActive
                        && rl2 && rl2->workspaceId == personalId && rl2->leftForUser && rl2->agentOpened && rl2->isMuted
                        && rl2->leftByAgent == QStringLiteral("Bird")
                        && !rl2->isLoaded && rl2->lifecycleState == Ravel::LifecycleState::Discarded && !rl2->isActive
                        && pEph2 > 0 && restored176.tabById(pEph2) == nullptr;
                    if (pEph2 > 0)
                        tabMgr->closeTab(pEph2);

                    // 5. Safety rules in Personal Space: read-only while left, claim/pin locks agent out.
                    QJsonObject const readP1 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), pLeft1 },
                    });
                    bool const p1Reslept = !tabMgr->isTabAwake(pLeft1);
                    bool const p1StillLeftAfterRead = tabMgr->isTabLeftForUser(pLeft1);
                    auto isLeftDenied = [](QJsonObject const& r) {
                        return !r.value(QStringLiteral("ok")).toBool(true)
                            && r.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                            && r.value(QStringLiteral("reason")).toString() == QStringLiteral("left_for_user");
                    };
                    QJsonObject const clickP1 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("click") },
                        { QStringLiteral("tab_id"), pLeft1 },
                        { QStringLiteral("selector"), QStringLiteral("body") },
                    });
                    QJsonObject const fillP1 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("fill") },
                        { QStringLiteral("tab_id"), pLeft1 },
                        { QStringLiteral("selector"), QStringLiteral("input") },
                        { QStringLiteral("value"), QStringLiteral("nope") },
                    });
                    QJsonObject const typeP1 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("type") },
                        { QStringLiteral("tab_id"), pLeft1 },
                        { QStringLiteral("text"), QStringLiteral("nope") },
                    });
                    QJsonObject const navP1 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("navigate") },
                        { QStringLiteral("tab_id"), pLeft1 },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/rav176-nav-denied") },
                    });
                    QJsonObject const closeP1 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("close_tab") },
                        { QStringLiteral("tab_id"), pLeft1 },
                    });
                    tabMgr->activateTab(pLeft1);
                    bool const p1MarkerCleared = waitUntil([&]() {
                        auto* m = rootContentItem ? findVisualItem(rootContentItem, QStringLiteral("tabLeftForYouMarker_%1").arg(pLeft1)) : nullptr;
                        return !m || !m->isVisible();
                    }, 2000);
                    auto const* claimedP1 = tabMgr->tabById(pLeft1);
                    tabMgr->activateTab(personalTabId);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    QJsonObject const readAfterClaimP1 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("read") },
                        { QStringLiteral("tab_id"), pLeft1 },
                    });
                    QJsonObject const clickAfterClaimP1 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("click") },
                        { QStringLiteral("tab_id"), pLeft1 },
                        { QStringLiteral("selector"), QStringLiteral("body") },
                    });
                    QJsonObject const closeAfterClaimP1 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("close_tab") },
                        { QStringLiteral("tab_id"), pLeft1 },
                    });
                    tabMgr->setTabPinned(pLeft2, true);
                    auto const* pinnedP2 = tabMgr->tabById(pLeft2);
                    QJsonObject const clickAfterPinP2 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("click") },
                        { QStringLiteral("tab_id"), pLeft2 },
                        { QStringLiteral("selector"), QStringLiteral("body") },
                    });
                    auto isTakenOver = [](QJsonObject const& r) {
                        return !r.value(QStringLiteral("ok")).toBool(true)
                            && r.value(QStringLiteral("reason")).toString() == QStringLiteral("paused_by_user")
                            && r.value(QStringLiteral("taken_over")).toBool(false);
                    };
                    bool const safetyOk = readP1.value(QStringLiteral("ok")).toBool(false)
                        && p1Reslept && p1StillLeftAfterRead
                        && isLeftDenied(clickP1) && isLeftDenied(fillP1) && isLeftDenied(typeP1)
                        && isLeftDenied(navP1) && isLeftDenied(closeP1)
                        && p1MarkerCleared && claimedP1 && !claimedP1->leftForUser
                        && !claimedP1->agentOpened && claimedP1->agentTakenOver
                        && isTakenOver(readAfterClaimP1) && isTakenOver(clickAfterClaimP1)
                        && isTakenOver(closeAfterClaimP1)
                        && pinnedP2 && pinnedP2->isPinned && !pinnedP2->leftForUser && pinnedP2->agentTakenOver
                        && isTakenOver(clickAfterPinP2);
                    tabMgr->closeTab(pLeft1);
                    tabMgr->closeTab(pLeft2);

                    // 6. Global 20-left-tabs cap across Automation + Personal Spaces.
                    int const preExistingLeft = tabMgr->leftForUserTabCount();
                    int const needToFill = std::max(0, 20 - preExistingLeft);
                    QVector<int> capIds176;
                    bool capFillOk = true;
                    for (int i = 0; i < needToFill; ++i) {
                        QString const targetWs = (i % 2 == 0) ? autoId : personalId;
                        QJsonObject const r = sendAutomationJson(QJsonObject {
                            { QStringLiteral("type"), QStringLiteral("open_tab") },
                            { QStringLiteral("space"), targetWs },
                            { QStringLiteral("url"), baseUrl + QStringLiteral("/rav176-cap-%1").arg(i) },
                            { QStringLiteral("leave_for_user"), true },
                        });
                        if (!r.value(QStringLiteral("ok")).toBool(false)) {
                            if (capFillOk)
                                std::cerr << "24 cap fill " << i << " reason=" << r.value("reason").toString().toStdString() << '\n';
                            capFillOk = false;
                        } else
                            capIds176.append(r.value(QStringLiteral("tab_id")).toInt(-1));
                    }
                    int const extraAgentP = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), personalId },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/rav176-cap-extra") },
                    }).value(QStringLiteral("tab_id")).toInt(-1);
                    QJsonObject const cap21Open = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), personalId },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/rav176-cap-21") },
                        { QStringLiteral("leave_for_user"), true },
                    });
                    QJsonObject const cap21Leave = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("leave_for_user") },
                        { QStringLiteral("tab_id"), extraAgentP },
                    });
                    QString const expectedCapMsg176 = QStringLiteral("You've left 20 tabs for them already. Ask them to look at those first.");
                    bool const globalCapOk = capFillOk && tabMgr->leftForUserTabCount() == 20
                        && extraAgentP > 0
                        && !cap21Open.value(QStringLiteral("ok")).toBool(true)
                        && cap21Open.value(QStringLiteral("reason")).toString() == QStringLiteral("left_tab_limit")
                        && cap21Open.value(QStringLiteral("message")).toString() == expectedCapMsg176
                        && !cap21Leave.value(QStringLiteral("ok")).toBool(true)
                        && cap21Leave.value(QStringLiteral("reason")).toString() == QStringLiteral("left_tab_limit")
                        && cap21Leave.value(QStringLiteral("message")).toString() == expectedCapMsg176;
                    for (int tid : capIds176)
                        tabMgr->closeTab(tid);
                    if (extraAgentP > 0)
                        tabMgr->closeTab(extraAgentP);

                    // 7. Refusals in Personal Space: non-agent, pinned, foldered, Essential, Read-only, Off.
                    QJsonObject const leaveUserP = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("leave_for_user") },
                        { QStringLiteral("tab_id"), personalTabId },
                    });
                    int const pinnedAgentP = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), personalId },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/rav176-pinned-agent") },
                    }).value(QStringLiteral("tab_id")).toInt(-1);
                    tabMgr->setTabPinned(pinnedAgentP, true);
                    QJsonObject const leavePinnedP = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("leave_for_user") },
                        { QStringLiteral("tab_id"), pinnedAgentP },
                    });
                    QString const pFolderId = tabMgr->createGroup(QStringLiteral("ErikPersonal176"), false, QColor(QStringLiteral("#7AA2F7")));
                    int const folderAgentP = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), personalId },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/rav176-folder-agent") },
                    }).value(QStringLiteral("tab_id")).toInt(-1);
                    tabMgr->setTabGroup(folderAgentP, pFolderId);
                    QJsonObject const leaveFolderP = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("leave_for_user") },
                        { QStringLiteral("tab_id"), folderAgentP },
                    });
                    int const essAgentP = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), personalId },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/rav176-ess-agent") },
                    }).value(QStringLiteral("tab_id")).toInt(-1);
                    tabMgr->setTabEssential(essAgentP, true);
                    QJsonObject const leaveEssP = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("leave_for_user") },
                        { QStringLiteral("tab_id"), essAgentP },
                    });
                    tabMgr->setTabEssential(essAgentP, false);
                    tabMgr->closeTab(essAgentP);
                    tabMgr->closeTab(pinnedAgentP);
                    tabMgr->closeTab(folderAgentP);
                    tabMgr->closeGroup(pFolderId);

                    // RAV-176 review: agent split pane next to Erik's background tab cannot be left,
                    // and joining a left tab into a split claims it and locks the agent out.
                    int const bgErikTab = tabMgr->createTabInWorkspace(personalId, baseUrl + QStringLiteral("/rav176-erik-bg"), false);
                    QJsonObject const splitErikRes = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("split") },
                        { QStringLiteral("space"), personalId },
                        { QStringLiteral("tab_id"), bgErikTab },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/rav176-split-pane") },
                    });
                    int const splitPaneId = splitErikRes.value(QStringLiteral("tab_id")).toInt(-1);
                    QJsonObject const leaveSplitP = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("leave_for_user") },
                        { QStringLiteral("tab_id"), splitPaneId },
                    });
                    bool const splitRefusedOk = splitErikRes.value(QStringLiteral("ok")).toBool(false)
                        && splitPaneId > 0
                        && !splitErikRes.value(QStringLiteral("split_group_id")).toString().isEmpty()
                        && !leaveSplitP.value(QStringLiteral("ok")).toBool(true)
                        && leaveSplitP.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                        && leaveSplitP.value(QStringLiteral("reason")).toString() == QStringLiteral("not_agent_tab")
                        && leaveSplitP.value(QStringLiteral("message")).toString().contains(QStringLiteral("Split View"))
                        && !tabMgr->isTabLeftForUser(splitPaneId);
                    if (splitPaneId > 0)
                        tabMgr->closeTab(splitPaneId);

                    int const splitClaimLeft = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), personalId },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/rav176-split-claim") },
                        { QStringLiteral("leave_for_user"), true },
                    }).value(QStringLiteral("tab_id")).toInt(-1);
                    QString const joinedSplitId = tabMgr->splitTabs(bgErikTab, splitClaimLeft, false, false);
                    auto const* claimedSplit = tabMgr->tabById(splitClaimLeft);
                    QJsonObject const clickAfterSplitClaim = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("click") },
                        { QStringLiteral("tab_id"), splitClaimLeft },
                        { QStringLiteral("selector"), QStringLiteral("body") },
                    });
                    bool const splitClaimOk = splitClaimLeft > 0 && !joinedSplitId.isEmpty()
                        && !tabMgr->isTabLeftForUser(splitClaimLeft)
                        && claimedSplit && claimedSplit->agentTakenOver && claimedSplit->isLoaded
                        && isTakenOver(clickAfterSplitClaim);
                    if (splitClaimLeft > 0)
                        tabMgr->closeTab(splitClaimLeft);
                    tabMgr->closeTab(bgErikTab);

                    int const trustTestTab = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), personalId },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/rav176-trust-test") },
                    }).value(QStringLiteral("tab_id")).toInt(-1);
                    config->setSpaceAutomationTrust(personalId, QStringLiteral("read-only"));
                    config->flushPendingWrites();
                    QJsonObject const roOpenP = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), personalId },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/rav176-ro-open") },
                        { QStringLiteral("leave_for_user"), true },
                    });
                    QJsonObject const roLeaveP = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("leave_for_user") },
                        { QStringLiteral("tab_id"), trustTestTab },
                    });
                    config->setSpaceAutomationTrust(personalId, QStringLiteral("off"));
                    config->flushPendingWrites();
                    QJsonObject const offOpenP = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), personalId },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/rav176-off-open") },
                        { QStringLiteral("leave_for_user"), true },
                    });
                    QJsonObject const offLeaveP = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("leave_for_user") },
                        { QStringLiteral("tab_id"), trustTestTab },
                    });
                    tabMgr->closeTab(trustTestTab);

                    bool const refusalsOk = !leaveUserP.value(QStringLiteral("ok")).toBool(true)
                        && leaveUserP.value(QStringLiteral("reason")).toString() == QStringLiteral("not_agent_tab")
                        && !leavePinnedP.value(QStringLiteral("ok")).toBool(true)
                        && leavePinnedP.value(QStringLiteral("reason")).toString() == QStringLiteral("not_agent_tab")
                        && !leaveFolderP.value(QStringLiteral("ok")).toBool(true)
                        && leaveFolderP.value(QStringLiteral("reason")).toString() == QStringLiteral("not_agent_tab")
                        && !leaveEssP.value(QStringLiteral("ok")).toBool(true)
                        && leaveEssP.value(QStringLiteral("reason")).toString() == QStringLiteral("essential_tab")
                        && splitRefusedOk && splitClaimOk
                        && !roOpenP.value(QStringLiteral("ok")).toBool(true)
                        && roOpenP.value(QStringLiteral("reason")).toString() == QStringLiteral("read_only_violation")
                        && !roOpenP.value(QStringLiteral("message")).toString().contains(QStringLiteral("Automation Space"))
                        && !roLeaveP.value(QStringLiteral("ok")).toBool(true)
                        && roLeaveP.value(QStringLiteral("reason")).toString() == QStringLiteral("read_only_violation")
                        && !roLeaveP.value(QStringLiteral("message")).toString().contains(QStringLiteral("Automation Space"))
                        && !offOpenP.value(QStringLiteral("ok")).toBool(true)
                        && offOpenP.value(QStringLiteral("reason")).toString() == QStringLiteral("space_trust_off")
                        && !offLeaveP.value(QStringLiteral("ok")).toBool(true)
                        && offLeaveP.value(QStringLiteral("reason")).toString() == QStringLiteral("tab_not_found");

                    // 8. An assistant cannot leave a tab in the person's Private Space.
                    QString const wsSb176 = tabMgr->createWorkspace(QStringLiteral("Sandbox 176"));
                    config->setSpaceLoginsMode(wsSb176, QStringLiteral("sandboxed"));
                    config->setSpaceAutomationTrust(wsSb176, QStringLiteral("full-control"));
                    config->addSpaceAutomationDomain(wsSb176, QStringLiteral("127.0.0.1"));
                    config->flushPendingWrites();
                    QJsonObject const openSb176 = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("open_tab") },
                        { QStringLiteral("space"), wsSb176 },
                        { QStringLiteral("url"), baseUrl + QStringLiteral("/rav176-sb") },
                        { QStringLiteral("leave_for_user"), true },
                        { QStringLiteral("agent_name"), QStringLiteral("Rune") },
                    });
                    int const sbTab176 = openSb176.value(QStringLiteral("tab_id")).toInt(-1);
                    auto const* sbEntry176 = tabMgr->tabById(sbTab176);
                    bool const sandboxOk = !openSb176.value(QStringLiteral("ok")).toBool(true)
                        && openSb176.value(QStringLiteral("reason")).toString() == QStringLiteral("auth_not_allowed")
                        && sbTab176 == -1 && !sbEntry176;
                    tabMgr->clearSandbox();
                    tabMgr->deleteWorkspace(wsSb176);

                    config->setSpaceAutomationTrust(personalId, QStringLiteral("off"));
                    config->setSpaceAutomationAllowAuth(personalId, false);
                    config->flushPendingWrites();
                    tabMgr->switchWorkspace(personalId);
                    tabMgr->activateTab(personalTabId);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    bool const step24Ok = openLeaveOk && markerOk && sleptUnloadedOk && neverArchivedOk
                        && sessionOk && safetyOk && globalCapOk && refusalsOk && sandboxOk;
                    reportStep(
                        QStringLiteral("24.rav176-leave-any-space"),
                        step24Ok,
                        QStringLiteral("openLeave=%1 marker=%2 slept=%3 noArchive=%4(warn=%10,pEph=%11) session=%5 safety=%6(r=%12,resl=%13,rA=%14,cA=%15,clA=%16,pinC=%17) cap=%7 refusals=%8(splitRef=%18,splitClaim=%19) sandbox=%9")
                            .arg(openLeaveOk ? "true" : "false")
                            .arg(markerOk ? "true" : "false")
                            .arg(sleptUnloadedOk ? "true" : "false")
                            .arg(neverArchivedOk ? "true" : "false")
                            .arg(sessionOk ? "true" : "false")
                            .arg(safetyOk ? "true" : "false")
                            .arg(globalCapOk ? "true" : "false")
                            .arg(refusalsOk ? "true" : "false")
                            .arg(sandboxOk ? "true" : "false")
                            .arg(warnMins176)
                            .arg(tabMgr->tabById(pEph) ? "alive" : "archived")
                            .arg(readP1.value(QStringLiteral("ok")).toBool(false) ? "ok" : readP1.value(QStringLiteral("reason")).toString())
                            .arg(p1Reslept ? "true" : "false")
                            .arg(readAfterClaimP1.value(QStringLiteral("reason")).toString())
                            .arg(clickAfterClaimP1.value(QStringLiteral("reason")).toString())
                            .arg(closeAfterClaimP1.value(QStringLiteral("reason")).toString())
                            .arg(clickAfterPinP2.value(QStringLiteral("reason")).toString())
                            .arg(splitRefusedOk ? "true" : "false")
                            .arg(splitClaimOk ? "true" : "false"));
                }

                // Check 23 (RAV-148): read-only `crashes` command applies exact per-Space
                // visibility rules matching handleTabs, hides site and engine_output for
                // restricted Spaces/Essentials/unknown Spaces, honors limit, refuses mutations,
                // and is refused when automation is off.
                {
                    auto* crashLog = Ravel::CrashLogStore::instance();
                    crashLog->clear();

                    QString const wsOff = tabMgr->createWorkspace(QStringLiteral("Crash Off 148"));
                    config->setSpaceAutomationTrust(wsOff, QStringLiteral("off"));
                    config->setSpaceAutomationAllowAuth(wsOff, true);
                    config->setSpaceAutomationAllowedDomains(wsOff, { QStringLiteral("off-secret.example") });

                    QString const wsNoAuth = tabMgr->createWorkspace(QStringLiteral("Crash NoAuth 148"));
                    config->setSpaceAutomationTrust(wsNoAuth, QStringLiteral("read-only"));
                    config->setSpaceLoginsMode(wsNoAuth, QStringLiteral("shared"));
                    config->setSpaceAutomationAllowAuth(wsNoAuth, false);
                    config->setSpaceAutomationAllowedDomains(wsNoAuth, { QStringLiteral("noauth-secret.example") });

                    QString const wsAllowed = tabMgr->createWorkspace(QStringLiteral("Crash Allowed 148"));
                    config->setSpaceAutomationTrust(wsAllowed, QStringLiteral("read-only"));
                    config->setSpaceLoginsMode(wsAllowed, QStringLiteral("shared"));
                    config->setSpaceAutomationAllowAuth(wsAllowed, true);
                    config->setSpaceAutomationAllowedDomains(wsAllowed, { QStringLiteral("example.com") });

                    QString const wsSbPub = tabMgr->createWorkspace(QStringLiteral("Crash SbPub 148"));
                    config->setSpaceAutomationTrust(wsSbPub, QStringLiteral("read-only"));
                    config->setSpaceLoginsMode(wsSbPub, QStringLiteral("sandboxed"));
                    config->setSpaceWebMode(wsSbPub, QStringLiteral("public"));

                    QString const wsSbOff = tabMgr->createWorkspace(QStringLiteral("Crash SbOff 148"));
                    config->setSpaceAutomationTrust(wsSbOff, QStringLiteral("off"));
                    config->setSpaceLoginsMode(wsSbOff, QStringLiteral("sandboxed"));
                    config->setSpaceWebMode(wsSbOff, QStringLiteral("public"));

                    config->setAutomationEnabled(true);
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    // Oldest -> newest (agent array returns newest first: indices 0..7):
                    // [7] Allowed Space + allowlisted host -> visible (origin-only site + engine_output)
                    crashLog->recordCrash(
                        QStringLiteral("ProcessCrash"),
                        QStringLiteral("https://example.com/secret?k=1"),
                        { QStringLiteral("VERIFICATION FAILED: norm-148") },
                        /*hideSite=*/false, 1766270000000LL, wsAllowed, false, false);
                    // [6] Allowed Space + non-allowlisted host -> hidden (no site, no engine_output)
                    crashLog->recordCrash(
                        QStringLiteral("ProcessCrash"),
                        QStringLiteral("https://unlisted-secret.example/p"),
                        { QStringLiteral("VERIFICATION FAILED: unlisted-148") },
                        /*hideSite=*/false, 1766270001000LL, wsAllowed, false, false);
                    // [5] Space with Access Off -> hidden (no site, no engine_output)
                    crashLog->recordCrash(
                        QStringLiteral("ProcessCrash"),
                        QStringLiteral("https://off-secret.example/p"),
                        { QStringLiteral("VERIFICATION FAILED: off-space-148") },
                        /*hideSite=*/false, 1766270002000LL, wsOff, false, false);
                    // [4] Shared Space with signed-in reads Off -> hidden (no site, no engine_output)
                    crashLog->recordCrash(
                        QStringLiteral("ProcessCrash"),
                        QStringLiteral("https://noauth-secret.example/p"),
                        { QStringLiteral("VERIFICATION FAILED: noauth-148") },
                        /*hideSite=*/false, 1766270003000LL, wsNoAuth, false, false);
                    // [3] A Private Space never shares a site or engine output.
                    crashLog->recordCrash(
                        QStringLiteral("ProcessCrash"),
                        QStringLiteral("https://private-bank.example/acct"),
                        { QStringLiteral("VERIFICATION FAILED: sb-148 on https://private-bank.example/acct and 192.168.1.50:8443") },
                        /*hideSite=*/true, 1766270004000LL, wsSbPub, false, true);
                    // [2] Sandboxed Space with Access Off -> hidden (no site, no engine_output)
                    crashLog->recordCrash(
                        QStringLiteral("ProcessCrash"),
                        QStringLiteral("https://sboff-bank.example/acct"),
                        { QStringLiteral("VERIFICATION FAILED: sboff-148") },
                        /*hideSite=*/true, 1766270005000LL, wsSbOff, false, true);
                    // [1] Essential tab -> hidden (no site, no engine_output)
                    crashLog->recordCrash(
                        QStringLiteral("ExceededMemoryLimit"),
                        QStringLiteral("https://mail.example/inbox"),
                        { QStringLiteral("VERIFICATION FAILED: ess-148 on https://mail.example/inbox") },
                        /*hideSite=*/true, 1766270006000LL, wsAllowed, true, false);
                    // [0] Deleted/unknown Space -> hidden (no site, no engine_output)
                    crashLog->recordCrash(
                        QStringLiteral("RejectedIPC"),
                        QStringLiteral("https://ghost.example/x"),
                        { QStringLiteral("VERIFICATION FAILED: ghost-148") },
                        /*hideSite=*/false, 1766270007000LL, QStringLiteral("ws-deleted-148"), false, false);

                    auto isHiddenRecord = [](QJsonObject const& o, QString const& expectedReason) {
                        return !o.contains(QStringLiteral("site"))
                            && !o.contains(QStringLiteral("engine_output"))
                            && o.value(QStringLiteral("reason")).toString() == expectedReason
                            && o.contains(QStringLiteral("time"))
                            && o.contains(QStringLiteral("ravel_version"))
                            && o.contains(QStringLiteral("engine_version"));
                    };

                    QJsonObject const allResp = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("crashes") } });
                    QJsonArray const allArr = allResp.value(QStringLiteral("crashes")).toArray();
                    QByteArray const allRaw = QJsonDocument(allResp).toJson(QJsonDocument::Compact);

                    bool const noLeaks = !allRaw.contains("unlisted-secret.example")
                        && !allRaw.contains("unlisted-148")
                        && !allRaw.contains("off-secret.example")
                        && !allRaw.contains("off-space-148")
                        && !allRaw.contains("noauth-secret.example")
                        && !allRaw.contains("noauth-148")
                        && !allRaw.contains("sb-148")
                        && !allRaw.contains("private-bank.example")
                        && !allRaw.contains("192.168.1.50")
                        && !allRaw.contains("sboff-bank.example")
                        && !allRaw.contains("sboff-148")
                        && !allRaw.contains("mail.example")
                        && !allRaw.contains("ess-148")
                        && !allRaw.contains("ghost.example")
                        && !allRaw.contains("ghost-148")
                        && !allRaw.contains("secret?k=1")
                        && !allRaw.contains("workspace_id");

                    bool const rowsOk = allResp.value(QStringLiteral("ok")).toBool(false)
                        && allArr.size() == 8
                        && isHiddenRecord(allArr[0].toObject(), QStringLiteral("RejectedIPC"))
                        && isHiddenRecord(allArr[1].toObject(), QStringLiteral("ExceededMemoryLimit"))
                        && isHiddenRecord(allArr[2].toObject(), QStringLiteral("ProcessCrash"))
                        && isHiddenRecord(allArr[3].toObject(), QStringLiteral("ProcessCrash"))
                        && isHiddenRecord(allArr[4].toObject(), QStringLiteral("ProcessCrash"))
                        && isHiddenRecord(allArr[5].toObject(), QStringLiteral("ProcessCrash"))
                        && isHiddenRecord(allArr[6].toObject(), QStringLiteral("ProcessCrash"))
                        && allArr[7].toObject().value(QStringLiteral("site")).toString() == QStringLiteral("https://example.com")
                        && QJsonDocument(allArr[7].toObject()).toJson(QJsonDocument::Compact).contains("norm-148");

                    QJsonObject const limResp = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("crashes") },
                        { QStringLiteral("limit"), 2 },
                    });
                    bool const limOk = limResp.value(QStringLiteral("ok")).toBool(false)
                        && limResp.value(QStringLiteral("crashes")).toArray().size() == 2;

                    QJsonObject const mutResp = sendAutomationJson(QJsonObject { { QStringLiteral("type"), QStringLiteral("clear_crashes") } });
                    bool const mutRefused = !mutResp.value(QStringLiteral("ok")).toBool(false)
                        && mutResp.value(QStringLiteral("status")).toString() == QStringLiteral("error")
                        && mutResp.value(QStringLiteral("code")).toString() == QStringLiteral("invalid_request")
                        && crashLog->count() == 8;

                    // With AI switch off, both AutomationServer and AgentBridgeService refuse `crashes`.
                    config->setAutomationEnabled(false);
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                    QJsonObject offRes;
                    bool offDone = false;
                    agentBridgeService.handleCommand(
                        QStringLiteral("crashes"),
                        QJsonObject { { QStringLiteral("type"), QStringLiteral("crashes") } },
                        [&](QJsonObject const& r) {
                            offRes = r;
                            offDone = true;
                        });
                    bool const offDenied = offDone
                        && !offRes.value(QStringLiteral("ok")).toBool(true)
                        && offRes.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
                        && offRes.value(QStringLiteral("reason")).toString() == QStringLiteral("automation_disabled");

                    crashLog->clear();
                    for (QString const& ws : { wsOff, wsNoAuth, wsAllowed, wsSbPub, wsSbOff })
                        tabMgr->deleteWorkspace(ws);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    reportStep(
                        QStringLiteral("23.rav148-crashes-read-only"),
                        noLeaks && rowsOk && limOk && mutRefused && offDenied,
                        QStringLiteral("noLeaks=%1 rows=%2 lim=%3 mutRefused=%4 offDenied=%5")
                            .arg(noLeaks ? "true" : "false")
                            .arg(rowsOk ? "true" : "false")
                            .arg(limOk ? "true" : "false")
                            .arg(mutRefused ? "true" : "false")
                            .arg(offDenied ? "true" : "false"));
                }

                // Check 24 (RAV-178): Agent file upload (plain input, open shadow DOM via ref & selector,
                // multiple input, accept warning, all refusals, arm expiry, and user-click isolation).
                {
                    QString const uploadUrl = baseUrl + QStringLiteral("/agent-upload");
                    QString const homePath = verifyConfigSandboxDir->filePath(QStringLiteral("home"));
                    if (!verifyConfigSandboxDir->isValid() || qEnvironmentVariable("HOME") != homePath
                        || QFileInfo(homePath).canonicalFilePath() != homePath) {
                        std::cerr << "ravel-shell: refusing upload fixtures outside the temporary home\n";
                        QCoreApplication::exit(1);
                        return;
                    }
                    QString const picDir = QDir(homePath).filePath(QStringLiteral("Pictures"));
                    QString const dlDir = QDir(homePath).filePath(QStringLiteral("Downloads"));
                    QString const outsideDir = QDir(homePath).filePath(QStringLiteral("Documents"));
                    for (auto const& dir : { picDir, dlDir, outsideDir }) {
                        if (QFileInfo(dir).canonicalFilePath() != dir) {
                            QCoreApplication::exit(1);
                            return;
                        }
                    }

                    auto writeTestFile = [](QString const& path, QByteArray const& data) -> bool {
                        QFile f(path);
                        return f.open(QIODevice::WriteOnly | QIODevice::NewOnly) && f.write(data) == data.size();
                    };

                    QString const pngFile = QDir(picDir).filePath(QStringLiteral("logo.png"));
                    QString const txtFile = QDir(picDir).filePath(QStringLiteral("notes.txt"));
                    QString const dlFile = QDir(picDir).filePath(QStringLiteral("icon2.png"));
                    QString const hiddenFile = QDir(picDir).filePath(QStringLiteral(".secret.png"));
                    QString const pemFile = QDir(picDir).filePath(QStringLiteral("priv.pem"));
                    QString const sshKeyFile = QDir(picDir).filePath(QStringLiteral("id_rsa"));
                    QString const outsideFile = QDir(outsideDir).filePath(QStringLiteral("private.png"));
                    QString const symlinkEscape = QDir(picDir).filePath(QStringLiteral("sym-escape.png"));
                    QFile::remove(symlinkEscape);

                    bool const filesCreated = writeTestFile(pngFile, "RAVEL-PNG-BYTES-1")
                        && writeTestFile(txtFile, "RAVEL-TXT-BYTES-2")
                        && writeTestFile(dlFile, "RAVEL-DL-BYTES-3")
                        && writeTestFile(hiddenFile, "HIDDEN-SECRET")
                        && writeTestFile(pemFile, "PRIVATE-KEY")
                        && writeTestFile(sshKeyFile, "SSH-KEY")
                        && writeTestFile(outsideFile, "OUTSIDE-DATA")
                        && (::symlink(QFile::encodeName(outsideFile).constData(), QFile::encodeName(symlinkEscape).constData()) == 0);

                    // Create dedicated Spaces for upload testing.
                    QString const wsUpFull = tabMgr->createWorkspace(QStringLiteral("UploadFull"));
                    QString const wsUpRo = tabMgr->createWorkspace(QStringLiteral("UploadReadOnly"));
                    QString const wsUpOff = tabMgr->createWorkspace(QStringLiteral("UploadOff"));
                    config->setSpaceAutomationTrust(wsUpFull, QStringLiteral("full-control"));
                    config->setSpaceAutomationAllowAuth(wsUpFull, true);
                    config->addSpaceAutomationDomain(wsUpFull, QStringLiteral("127.0.0.1"));
                    config->setSpaceAutomationTrust(wsUpRo, QStringLiteral("read-only"));
                    config->setSpaceAutomationAllowAuth(wsUpRo, true);
                    config->addSpaceAutomationDomain(wsUpRo, QStringLiteral("127.0.0.1"));
                    config->setSpaceAutomationTrust(wsUpOff, QStringLiteral("off"));
                    config->setAutomationUploadFolders(RavelConfig::defaultAutomationUploadFolders());
                    config->setAutomationEnabled(true);
                    config->flushPendingWrites();
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    tabMgr->switchWorkspace(wsUpFull);
                    int const upTabId = tabMgr->createTabInWorkspace(wsUpFull, uploadUrl, true);
                    int const upTab2Id = tabMgr->createTabInWorkspace(wsUpFull, uploadUrl, false);
                    int const roUpTabId = tabMgr->createTabInWorkspace(wsUpRo, uploadUrl, false);
                    int const offUpTabId = tabMgr->createTabInWorkspace(wsUpOff, uploadUrl, false);
                    bool const upLoaded = waitTabReady(upTabId, QStringLiteral("/agent-upload"));
                    waitUntil([]() { return false; }, 120);

                    auto* upView = tabMgr->webViewForTab(upTabId);
                    if (upView)
                        upView->resetFileDialogOpenedCountForTesting();

                    auto evalUploadEvents = [&](int tid, QString const& key) -> QJsonArray {
                        auto* v = tabMgr->webViewForTab(tid);
                        if (!v)
                            return {};
                        QString raw;
                        bool done = false;
                        v->evaluateJavaScript(
                            QStringLiteral("JSON.stringify((window.__uploadEvents && window.__uploadEvents['%1']) || [])").arg(key),
                            [&](QString const& r) { raw = r; done = true; },
                            3000);
                        waitUntil([&]() { return done; }, 3500);
                        QJsonDocument const d = QJsonDocument::fromJson(raw.toUtf8());
                        return d.isArray() ? d.array() : QJsonArray {};
                    };

                    // The page must not be able to redirect an upload click by lying about geometry.
                    auto spoofed = std::make_shared<bool>(false);
                    if (upView) {
                        upView->evaluateJavaScript(QStringLiteral(R"JS(
                            (() => {
                                const rect = Element.prototype.getBoundingClientRect;
                                const style = window.getComputedStyle;
                                window.restoreGeometry = () => {
                                    Element.prototype.getBoundingClientRect = rect;
                                    window.getComputedStyle = style;
                                };
                                Element.prototype.getBoundingClientRect = () => ({x:220,y:220,left:220,top:220,width:120,height:30});
                                window.getComputedStyle = () => ({display:'none',opacity:'0'});
                                return 'installed';
                            })()
                        )JS"), [spoofed](QString const& value) { *spoofed = value == QStringLiteral("installed"); });
                    }
                    bool const patchedGeometry = waitUntil([spoofed] { return *spoofed; }, 2500);

                    // (a) Plain <input type=file> via --selector (with non-matching extension warning test too).
                    auto const defaultDenied = sendAutomationJson(QJsonObject {
                        { "type", "upload" }, { "tab_id", upTabId }, { "selector", "#plain-file" }, { "paths", QJsonArray { pngFile } }
                    });
                    reportStep(QStringLiteral("upload.default-denied"),
                        defaultDenied.value("reason").toString() == QStringLiteral("upload_not_allowed")
                            && upView && !upView->hasArmedAgentFilePicker(), defaultDenied.value("reason").toString());
                    config->setSpaceSilentUpload(wsUpFull, true);
                    // Fifteen path probes. A valid file reaches selector resolution, while every
                    // unsafe path fails before the document can observe an action.
                    {
                        int passed = 0;
                        QStringList failures;
                        auto probe = [&](QString const& path, QString const& want, bool ready = true) {
                            auto const result = sendAutomationJson(QJsonObject {
                                { "type", "upload" }, { "tab_id", upTabId },
                                { "selector", "#nonexistent-upload-btn" }, { "paths", QJsonArray { path } }
                            });
                            auto const reason = result.value("reason").toString();
                            // On some systems /etc resolves through a hidden mount, such as /.host-etc.
                            bool const systemDenied = want == QStringLiteral("system_path_blocked")
                                && (reason == QStringLiteral("hidden_file_blocked") || reason == QStringLiteral("path_not_allowed"));
                            if (ready && !result.value("ok").toBool(true) && (reason == want || systemDenied))
                                ++passed;
                            else
                                failures << QStringLiteral("%1/%2").arg(want, reason);
                        };
                        QDir const folder(picDir);
                        probe(txtFile, QStringLiteral("element_not_found"));
                        auto const pipe = folder.filePath(QStringLiteral("fifo.txt"));
                        probe(pipe, QStringLiteral("not_regular_file"), ::mkfifo(QFile::encodeName(pipe).constData(), 0600) == 0);
                        QFile sparse(folder.filePath(QStringLiteral("large.bin")));
                        bool const made = sparse.open(QIODevice::NewOnly | QIODevice::WriteOnly) && sparse.resize(101 * 1024 * 1024);
                        sparse.close();
                        probe(sparse.fileName(), QStringLiteral("file_too_large"), made);
                        probe(symlinkEscape, QStringLiteral("path_not_allowed"));
                        auto const system = folder.filePath(QStringLiteral("system.txt"));
                        probe(system, QStringLiteral("system_path_blocked"), ::symlink("/etc/passwd", QFile::encodeName(system).constData()) == 0);
                        probe(hiddenFile, QStringLiteral("hidden_file_blocked"));
                        auto const link = folder.filePath(QStringLiteral("linked.png"));
                        probe(link, QStringLiteral("not_regular_file"), ::link(QFile::encodeName(outsideFile).constData(), QFile::encodeName(link).constData()) == 0);
                        for (QString const& name : QStringList { QStringLiteral("id_ed25519"), QStringLiteral("credentials.json"),
                                 QStringLiteral("cookies.txt"), QStringLiteral("agent-sessions.enc"), QStringLiteral("Ladybird.db"),
                                 QStringLiteral("env.production"), QStringLiteral("bad\u202e.txt"), QStringLiteral("bad\u009d.txt") }) {
                            auto const path = folder.filePath(name);
                            probe(path, QStringLiteral("sensitive_file_blocked"), writeTestFile(path, "fixture"));
                        }
                        reportStep(QStringLiteral("upload.path-policy"), passed == 15,
                            QStringLiteral("%1/15 %2").arg(passed).arg(failures.join(QLatin1Char(' '))));
                    }
                    QJsonObject const plainRes = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("upload") },
                        { QStringLiteral("space"), QStringLiteral("UploadFull") },
                        { QStringLiteral("tab_id"), upTabId },
                        { QStringLiteral("selector"), QStringLiteral("#plain-file") },
                        { QStringLiteral("paths"), QJsonArray { pngFile } },
                    });
                    bool plainEventReady = waitUntil([&]() {
                        return !evalUploadEvents(upTabId, QStringLiteral("plain")).isEmpty();
                    }, 4000);
                    QJsonArray const plainArr = evalUploadEvents(upTabId, QStringLiteral("plain"));
                    bool const plainOk = patchedGeometry && plainRes.value(QStringLiteral("ok")).toBool(false)
                        && plainRes.value(QStringLiteral("host")).toString() == QStringLiteral("127.0.0.1")
                        && plainRes.value(QStringLiteral("files")).toArray().size() == 1
                        && plainRes.value(QStringLiteral("files")).toArray().at(0).toObject().value(QStringLiteral("name")).toString() == QStringLiteral("logo.png")
                        && plainRes.value(QStringLiteral("files")).toArray().at(0).toObject().value(QStringLiteral("size")).toInteger() == 17
                        && plainEventReady && plainArr.size() == 1
                        && plainArr.at(0).toObject().value(QStringLiteral("name")).toString() == QStringLiteral("logo.png")
                        && plainArr.at(0).toObject().value(QStringLiteral("size")).toInteger() == 17
                        && plainArr.at(0).toObject().value(QStringLiteral("text")).toString() == QStringLiteral("RAVEL-PNG-BYTES-1");

                    if (upView)
                        upView->evaluateJavaScript(QStringLiteral("window.restoreGeometry()"), [](QString const&) {});
                    // A non-matching extension must stop delivery.
                    QJsonObject const warnRes = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("upload") },
                        { QStringLiteral("space"), QStringLiteral("UploadFull") },
                        { QStringLiteral("tab_id"), upTabId },
                        { QStringLiteral("selector"), QStringLiteral("#plain-file") },
                        { QStringLiteral("paths"), QJsonArray { txtFile } },
                    });
                    bool const warnOk = !warnRes.value(QStringLiteral("ok")).toBool(false)
                        && evalUploadEvents(upTabId, QStringLiteral("plain")) == plainArr;

                    // (b) Open shadow root behind "browse" button/drop zone — via snapshot ref only.
                    QJsonObject const snapUpload = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("snapshot") },
                        { QStringLiteral("space"), QStringLiteral("UploadFull") },
                        { QStringLiteral("tab_id"), upTabId },
                    });
                    QString shadowZoneRef;
                    int plainIdx = -1;
                    int shadowIdx = -1;
                    int multiIdx = -1;
                    QJsonArray const snapEls = snapUpload.value(QStringLiteral("elements")).toArray();
                    for (int idx = 0; idx < snapEls.size(); ++idx) {
                        QJsonObject const el = snapEls.at(idx).toObject();
                        if (el.value(QStringLiteral("name")).toString().contains(QStringLiteral("Drag and drop"), Qt::CaseInsensitive)) {
                            shadowZoneRef = el.value(QStringLiteral("ref")).toString();
                            shadowIdx = idx;
                        } else if (el.value(QStringLiteral("input_type")).toString() == QStringLiteral("file")) {
                            if (plainIdx < 0)
                                plainIdx = idx;
                            else if (multiIdx < 0)
                                multiIdx = idx;
                        }
                    }
                    bool const snapshotDocOrderOk = (plainIdx >= 0 && shadowIdx > plainIdx && multiIdx > shadowIdx);
                    QJsonObject const shadowRefRes = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("upload") },
                        { QStringLiteral("space"), QStringLiteral("UploadFull") },
                        { QStringLiteral("tab_id"), upTabId },
                        { QStringLiteral("ref"), shadowZoneRef },
                        { QStringLiteral("paths"), QJsonArray { pngFile } },
                    });
                    // The visible drop zone forwards to a hidden picker. Neither selector may deliver a file.
                    QJsonObject const shadowSelRes = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("upload") },
                        { QStringLiteral("space"), QStringLiteral("UploadFull") },
                        { QStringLiteral("tab_id"), upTabId },
                        { QStringLiteral("selector"), QStringLiteral("#shadow-upload-host >>> #shadow-drop-zone") },
                        { QStringLiteral("paths"), QJsonArray { dlFile } },
                    });
                    QJsonArray const afterRefusal = evalUploadEvents(upTabId, QStringLiteral("shadow"));
                    bool const shadowOk = !shadowZoneRef.isEmpty()
                        && !shadowRefRes.value(QStringLiteral("ok")).toBool(false)
                        && shadowSelRes.value(QStringLiteral("reason")).toString() == QStringLiteral("invalid_selector")
                        && afterRefusal.isEmpty();

                    // (c) Multiple file input delivers 2 files cleanly.
                    QJsonObject const multiRes = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("upload") },
                        { QStringLiteral("space"), QStringLiteral("UploadFull") },
                        { QStringLiteral("tab_id"), upTabId },
                        { QStringLiteral("selector"), QStringLiteral("#multi-file") },
                        { QStringLiteral("paths"), QJsonArray { pngFile, dlFile } },
                    });
                    bool const multiEvent = waitUntil([&]() {
                        QJsonArray const a = evalUploadEvents(upTabId, QStringLiteral("multi"));
                        return a.size() == 2
                            && a.at(0).toObject().value(QStringLiteral("text")).toString() == QStringLiteral("RAVEL-PNG-BYTES-1")
                            && a.at(1).toObject().value(QStringLiteral("text")).toString() == QStringLiteral("RAVEL-DL-BYTES-3");
                    }, 4000);
                    bool const multiOk = multiRes.value(QStringLiteral("ok")).toBool(false)
                        && multiRes.value(QStringLiteral("files")).toArray().size() == 2
                        && multiEvent;

                    // Refusals:
                    // 1. Outside allowlist
                    QJsonObject const rOutside = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("upload") },
                        { QStringLiteral("tab_id"), upTabId },
                        { QStringLiteral("selector"), QStringLiteral("#plain-file") },
                        { QStringLiteral("paths"), QJsonArray { outsideFile } },
                    });
                    // 2. '..' escape
                    QJsonObject const rDotDot = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("upload") },
                        { QStringLiteral("tab_id"), upTabId },
                        { QStringLiteral("selector"), QStringLiteral("#plain-file") },
                        { QStringLiteral("paths"), QJsonArray { picDir + QStringLiteral("/../Documents/private.png") } },
                    });
                    // 3. Symlink escape
                    QJsonObject const rSymlink = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("upload") },
                        { QStringLiteral("tab_id"), upTabId },
                        { QStringLiteral("selector"), QStringLiteral("#plain-file") },
                        { QStringLiteral("paths"), QJsonArray { symlinkEscape } },
                    });
                    // 4. Hidden file
                    QJsonObject const rHidden = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("upload") },
                        { QStringLiteral("tab_id"), upTabId },
                        { QStringLiteral("selector"), QStringLiteral("#plain-file") },
                        { QStringLiteral("paths"), QJsonArray { hiddenFile } },
                    });
                    // 5. Key-looking files
                    QJsonObject const rPem = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("upload") },
                        { QStringLiteral("tab_id"), upTabId },
                        { QStringLiteral("selector"), QStringLiteral("#plain-file") },
                        { QStringLiteral("paths"), QJsonArray { pemFile } },
                    });
                    QJsonObject const rSsh = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("upload") },
                        { QStringLiteral("tab_id"), upTabId },
                        { QStringLiteral("selector"), QStringLiteral("#plain-file") },
                        { QStringLiteral("paths"), QJsonArray { sshKeyFile } },
                    });
                    // 6. Read-only Space & Off Space
                    QJsonObject const rRoSpace = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("upload") },
                        { QStringLiteral("tab_id"), roUpTabId },
                        { QStringLiteral("selector"), QStringLiteral("#plain-file") },
                        { QStringLiteral("paths"), QJsonArray { pngFile } },
                    });
                    QJsonObject const rOffSpace = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("upload") },
                        { QStringLiteral("tab_id"), offUpTabId },
                        { QStringLiteral("selector"), QStringLiteral("#plain-file") },
                        { QStringLiteral("paths"), QJsonArray { pngFile } },
                    });
                    // 7. Essential tab
                    int const essUpTabId = tabMgr->createTabInWorkspace(wsUpFull, uploadUrl, false);
                    tabMgr->setTabEssential(essUpTabId, true);
                    QJsonObject const rEssential = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("upload") },
                        { QStringLiteral("tab_id"), essUpTabId },
                        { QStringLiteral("selector"), QStringLiteral("#plain-file") },
                        { QStringLiteral("paths"), QJsonArray { pngFile } },
                    });
                    tabMgr->setTabEssential(essUpTabId, false);
                    tabMgr->closeTab(essUpTabId);

                    // 8. Locked-out tabs (paused/taken-over AND left-for-user)
                    tabMgr->pauseAgentOnTab(upTab2Id);
                    QJsonObject const rPaused = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("upload") },
                        { QStringLiteral("tab_id"), upTab2Id },
                        { QStringLiteral("selector"), QStringLiteral("#plain-file") },
                        { QStringLiteral("paths"), QJsonArray { pngFile } },
                    });
                    tabMgr->resumeAgentOnTab(upTab2Id);

                    int const leftUpTabId = tabMgr->createAgentTab(QStringLiteral("automation"), uploadUrl, true, QStringLiteral("Rune"));
                    QJsonObject const rLeftForUser = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("upload") },
                        { QStringLiteral("tab_id"), leftUpTabId },
                        { QStringLiteral("selector"), QStringLiteral("#plain-file") },
                        { QStringLiteral("paths"), QJsonArray { pngFile } },
                    });
                    tabMgr->closeTab(leftUpTabId);

                    // 9. Two files to single-file input refused (no dialog).
                    QJsonObject const rTwoToSingle = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("upload") },
                        { QStringLiteral("tab_id"), upTabId },
                        { QStringLiteral("selector"), QStringLiteral("#plain-file") },
                        { QStringLiteral("paths"), QJsonArray { pngFile, dlFile } },
                    });

                    // 10. Arm expiry when clicking an element that opens NO file chooser.
                    agentBridgeService.setUploadArmTimeoutMsForTesting(350);
                    QJsonObject const rNoChooser = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("upload") },
                        { QStringLiteral("tab_id"), upTabId },
                        { QStringLiteral("selector"), QStringLiteral("#noop-btn") },
                        { QStringLiteral("paths"), QJsonArray { pngFile } },
                    });
                    agentBridgeService.setUploadArmTimeoutMsForTesting(-1);
                    bool const disarmedAfterExpiry = !upView || !upView->hasArmedAgentFilePicker();

                    // A hidden file input is indistinguishable from a missing selector.
                    QElapsedTimer hiddenTimer;
                    hiddenTimer.start();
                    QJsonObject const rHiddenInput = sendAutomationJson(QJsonObject {
                        { QStringLiteral("type"), QStringLiteral("upload") },
                        { QStringLiteral("tab_id"), upTabId },
                        { QStringLiteral("selector"), QStringLiteral("#hidden-file") },
                        { QStringLiteral("paths"), QJsonArray { pngFile } },
                    });
                    bool const hiddenInputFastFail = (hiddenTimer.elapsed() < 1500)
                        && rHiddenInput.value(QStringLiteral("reason")).toString() == QStringLiteral("element_not_found");

                    // 12. Must-fix 3: live TOCTOU symlink swap between arm and delivery is refused with zero files delivered.
                    bool toctouSwapBlocked = false;
                    if (upView) {
                        QString const swapFile = QDir(picDir).filePath(QStringLiteral("swap-live.png"));
                        writeTestFile(swapFile, "SAFE-SWAP-BYTES");
                        UploadValidationResult const swapVal = UploadPolicy::validateFiles(
                            { swapFile }, RavelConfig::defaultAutomationUploadFolders(), homePath);
                        if (swapVal.ok && swapVal.files.size() == 1) {
                            bool swapConsumed = false;
                            RavelWebViewItem::ArmedFilePickerResult swapRes;
                            upView->armAgentFilePicker(
                                swapVal.files,
                                upView->navigationGeneration(),
                                QStringLiteral("127.0.0.1"),
                                4000,
                                [&](RavelWebViewItem::ArmedFilePickerResult const& r) {
                                    swapRes = r;
                                    swapConsumed = true;
                                },
                                [](RavelWebViewItem::AgentFilePickerDisarmReason) {});
                            QFile::remove(swapFile);
                            bool const symSwapped = (::symlink(QFile::encodeName(outsideFile).constData(), QFile::encodeName(swapFile).constData()) == 0);
                            QString plainPtJson;
                            bool plainPtDone = false;
                            upView->evaluateJavaScript(
                                QStringLiteral("JSON.stringify((()=>{const el=document.getElementById('plain-file');const r=el.getBoundingClientRect();const pl=parseFloat(getComputedStyle(el).paddingLeft)||0;return {x:r.left+pl+Math.min(24,(r.width-pl)/2),y:r.top+r.height/2};})())"),
                                [&](QString const& r) { plainPtJson = r; plainPtDone = true; },
                                3000);
                            waitUntil([&]() { return plainPtDone; }, 3500);
                            QJsonObject const ppt = QJsonDocument::fromJson(plainPtJson.toUtf8()).object();
                            upView->sendAgentPointerClickCss(
                                ppt.value(QStringLiteral("x")).toDouble(40.0),
                                ppt.value(QStringLiteral("y")).toDouble(30.0));
                            bool const gotSwapCb = waitUntil([&]() { return swapConsumed; }, 4000);
                            toctouSwapBlocked = symSwapped && gotSwapCb && !swapRes.accepted && swapRes.rejectedChanged;
                        }
                        QFile::remove(swapFile);
                    }

                    // Zero QFileDialog created across ALL agent upload operations so far!
                    bool const zeroDialogsDuringAgent = upView && upView->fileDialogOpenedCountForTesting() == 0;

                    // 13. Must-fix 2 + Nit f: user mouse click AND user Space key during a LIVE arm immediately
                    // disarm and finish the pending upload op (never hangs, tab never stays busy) AND open the
                    // normal QFileDialog for the user.
                    // Offscreen Qt can leave no window active after closing a native
                    // dialog. Re-establish the same foreground a real key press needs.
                    auto focusUploadPage = [&]() {
                        auto* window = upView ? upView->window() : nullptr;
                        if (!window)
                            return false;
                        window->requestActivate();
                        upView->forceActiveFocus();
                        return waitUntil([&]() {
                            return window == QGuiApplication::focusWindow() && window->isActive()
                                && upView->isVisible() && upView->hasActiveFocus();
                        }, 1000);
                    };
                    bool liveArmUserClickOk = false;
                    bool liveArmUserKeyOk = false;
                    bool keyAgentClickHandled = false;
                    bool keyFocusOnUserFile = false;
                    if (upView && focusUploadPage()) {
                        QString rectJson;
                        bool rectDone = false;
                        upView->evaluateJavaScript(
                            QStringLiteral("JSON.stringify((()=>{const el=document.getElementById('user-file');const r=el.getBoundingClientRect();const pl=parseFloat(getComputedStyle(el).paddingLeft)||0;return {x:r.left+pl+Math.min(24,(r.width-pl)/2),y:r.top+r.height/2};})())"),
                            [&](QString const& r) { rectJson = r; rectDone = true; },
                            3000);
                        waitUntil([&]() { return rectDone; }, 3500);
                        QJsonObject const pt = QJsonDocument::fromJson(rectJson.toUtf8()).object();
                        QPointF const userBtnPt(pt.value(QStringLiteral("x")).toDouble(40.0), pt.value(QStringLiteral("y")).toDouble(200.0));

                        // 13a. Live arm interrupted by real user mouse press on #user-file.
                        agentBridgeService.setUploadArmTimeoutMsForTesting(6000);
                        QJsonObject clickInterruptRes;
                        bool clickInterruptDone = false;
                        QElapsedTimer clickInterruptTimer;
                        clickInterruptTimer.start();
                        agentBridgeService.handleCommand(
                            QStringLiteral("upload"),
                            QJsonObject {
                                { QStringLiteral("tab_id"), upTabId },
                                { QStringLiteral("selector"), QStringLiteral("#noop-btn") },
                                { QStringLiteral("paths"), QJsonArray { pngFile } },
                            },
                            [&](QJsonObject const& r) { clickInterruptRes = r; clickInterruptDone = true; });
                        bool const armedForClick = waitUntil([&]() { return upView->hasArmedAgentFilePicker(); }, 3000);
                        if (armedForClick) {
                            int const dlgBefore = upView->fileDialogOpenedCountForTesting();
                            QMouseEvent pressEv(QEvent::MouseButtonPress, userBtnPt, userBtnPt, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                            QMouseEvent releaseEv(QEvent::MouseButtonRelease, userBtnPt, userBtnPt, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                            QCoreApplication::sendEvent(upView, &pressEv);
                            QCoreApplication::sendEvent(upView, &releaseEv);
                            bool const finishedFast = waitUntil([&]() { return clickInterruptDone; }, 1500);
                            bool const dlgOpened = waitUntil([&]() {
                                return upView->fileDialogOpenedCountForTesting() == dlgBefore + 1 && upView->hasActiveFileDialog();
                            }, 4000);
                            upView->closeActiveFileDialog();
                            liveArmUserClickOk = finishedFast
                                && clickInterruptTimer.elapsed() < 2000
                                && clickInterruptRes.value(QStringLiteral("reason")).toString() == QStringLiteral("interrupted_by_user")
                                && !upView->hasArmedAgentFilePicker()
                                && agentBridgeService.busyTabCount() == 0
                                && dlgOpened;
                        }

                        // 13b. Live arm interrupted by real user Space key on focused #user-file.
                        // Count the clicks #noop-btn has really handled, so the agent's click below can be waited for.
                        auto evalUploadPage = [&](QString const& script) -> QString {
                            QString raw;
                            bool done = false;
                            upView->evaluateJavaScript(script, [&](QString const& r) { raw = r; done = true; }, 3000);
                            waitUntil([&]() { return done; }, 3500);
                            return raw;
                        };
                        bool const clickCounterReady = evalUploadPage(
                            QStringLiteral("(()=>{window.__noopClicks=0;const field=document.getElementById('noop-btn');field.type='file';field.addEventListener('mousedown',()=>{++window.__noopClicks;});return 'ready';})()"))
                            == QStringLiteral("ready");
                        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
                        tabMgr->resumeAgentOnTab(upTabId);
                        QJsonObject keyInterruptRes;
                        bool keyInterruptDone = false;
                        QElapsedTimer keyInterruptTimer;
                        keyInterruptTimer.start();
                        agentBridgeService.handleCommand(
                            QStringLiteral("upload"),
                            QJsonObject {
                                { QStringLiteral("tab_id"), upTabId },
                                { QStringLiteral("selector"), QStringLiteral("#noop-btn") },
                                { QStringLiteral("paths"), QJsonArray { pngFile } },
                            },
                            [&](QJsonObject const& r) { keyInterruptRes = r; keyInterruptDone = true; });
                        bool const armedForKey = waitUntil([&]() { return upView->hasArmedAgentFilePicker(); }, 3000);
                        if (!armedForKey)
                            std::cerr << "Key interruption setup failed " << keyInterruptRes.value("reason").toString().toStdString() << "\n";
                        if (armedForKey) {
                            // Focus #user-file AFTER the page handled the agent's click on #noop-btn. The engine
                            // queues input events but runs scripts at once, so without this wait focus() can
                            // overtake the click, which then takes the focus (and the Space key) back.
                            keyAgentClickHandled = clickCounterReady && waitUntil([&]() {
                                return evalUploadPage(QStringLiteral("String(window.__noopClicks)")) == QStringLiteral("1");
                            }, 3000);
                            keyFocusOnUserFile = focusUploadPage() && evalUploadPage(
                                QStringLiteral("(()=>{const el=document.getElementById('user-file');el.focus();return document.activeElement===el?'ok':'no';})()"))
                                == QStringLiteral("ok");
                            int const dlgBefore = upView->fileDialogOpenedCountForTesting();
                            QKeyEvent keyPressEv(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "));
                            QKeyEvent keyRelEv(QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "));
                            QCoreApplication::sendEvent(upView, &keyPressEv);
                            QCoreApplication::sendEvent(upView, &keyRelEv);
                            bool const finishedFast = waitUntil([&]() { return keyInterruptDone; }, 1500);
                            bool const dlgOpened = waitUntil([&]() {
                                return upView->fileDialogOpenedCountForTesting() == dlgBefore + 1 && upView->hasActiveFileDialog();
                            }, 4000);
                            upView->closeActiveFileDialog();
                            liveArmUserKeyOk = keyAgentClickHandled
                                && keyFocusOnUserFile
                                && finishedFast
                                && keyInterruptTimer.elapsed() < 2000
                                && keyInterruptRes.value(QStringLiteral("reason")).toString() == QStringLiteral("interrupted_by_user")
                                && !upView->hasArmedAgentFilePicker()
                                && agentBridgeService.busyTabCount() == 0
                                && dlgOpened;
                        }
                        agentBridgeService.setUploadArmTimeoutMsForTesting(-1);
                    }

                    // 14. Must-fix 1 (reviewer's exact probe): clicking a navigating link disarms immediately,
                    // never leaks onto the new page, and pressing Space on #user-file on the new page opens
                    // the normal QFileDialog (zero agent file delivered to the new page).
                    tabMgr->resumeAgentOnTab(upTabId);
                    bool navProbeOk = false;
                    if (upView) {
                        agentBridgeService.setUploadArmTimeoutMsForTesting(6000);
                        QElapsedTimer navTimer;
                        navTimer.start();
                        QJsonObject const navRes = sendAutomationJson(QJsonObject {
                            { QStringLiteral("type"), QStringLiteral("upload") },
                            { QStringLiteral("tab_id"), upTabId },
                            { QStringLiteral("selector"), QStringLiteral("#nav-link") },
                            { QStringLiteral("paths"), QJsonArray { pngFile } },
                        });
                        agentBridgeService.setUploadArmTimeoutMsForTesting(-1);
                        bool const secondLoaded = waitTabReady(upTabId, QStringLiteral("/agent-upload?second=1"));
                        waitUntil([]() { return false; }, 120);
                        bool const navCancelled = !navRes.value(QStringLiteral("ok")).toBool(true)
                            && navRes.value(QStringLiteral("reason")).toString() == QStringLiteral("navigated_before_upload")
                            && navTimer.elapsed() < 3000
                            && !upView->hasArmedAgentFilePicker()
                            && agentBridgeService.busyTabCount() == 0;
                        bool newPageUserDialogOpened = false;
                        if (secondLoaded && focusUploadPage()) {
                            bool foc2 = false;
                            upView->evaluateJavaScript(
                                QStringLiteral("(()=>{const el=document.getElementById('user-file');el.focus();return 'ok';})()"),
                                [&](QString const&) { foc2 = true; },
                                2000);
                            waitUntil([&]() { return foc2; }, 2500);
                            int const dlgBefore = upView->fileDialogOpenedCountForTesting();
                            QKeyEvent spPress(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "));
                            QKeyEvent spRel(QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "));
                            QCoreApplication::sendEvent(upView, &spPress);
                            QCoreApplication::sendEvent(upView, &spRel);
                            newPageUserDialogOpened = waitUntil([&]() {
                                return upView->fileDialogOpenedCountForTesting() == dlgBefore + 1 && upView->hasActiveFileDialog();
                            }, 4000);
                            upView->closeActiveFileDialog();
                        }
                        QJsonArray const newPageUserFiles = evalUploadEvents(upTabId, QStringLiteral("user"));
                        navProbeOk = navCancelled && secondLoaded && newPageUserDialogOpened && newPageUserFiles.isEmpty();
                        if (!navProbeOk)
                            std::cerr << "verify-agent-bridge upload navigation: reason=" << navRes.value("reason").toString().toStdString()
                                      << " cancelled=" << navCancelled << " loaded=" << secondLoaded
                                      << " dialog=" << newPageUserDialogOpened << " files=" << newPageUserFiles.size() << '\n';
                    }

                    QStringList badRefusals;
                    auto checkRefusal = [&](char const* name, QJsonObject const& r, QString const& want) {
                        QString const got = r.value(QStringLiteral("reason")).toString();
                        if (got != want)
                            badRefusals.append(QStringLiteral("%1:%2!=%3").arg(QString::fromLatin1(name), got, want));
                    };
                    checkRefusal("outside", rOutside, QStringLiteral("path_not_allowed"));
                    checkRefusal("dotdot", rDotDot, QStringLiteral("path_not_allowed"));
                    checkRefusal("symlink", rSymlink, QStringLiteral("path_not_allowed"));
                    checkRefusal("hidden", rHidden, QStringLiteral("hidden_file_blocked"));
                    checkRefusal("pem", rPem, QStringLiteral("sensitive_file_blocked"));
                    checkRefusal("ssh", rSsh, QStringLiteral("sensitive_file_blocked"));
                    checkRefusal("ro", rRoSpace, QStringLiteral("read_only_violation"));
                    checkRefusal("off", rOffSpace, QStringLiteral("space_trust_off"));
                    checkRefusal("ess", rEssential, QStringLiteral("essential_tab"));
                    checkRefusal("paused", rPaused, QStringLiteral("paused_by_user"));
                    checkRefusal("left", rLeftForUser, QStringLiteral("left_for_user"));
                    checkRefusal("twoToSingle", rTwoToSingle, QStringLiteral("multiple_files_not_allowed"));
                    checkRefusal("noChooser", rNoChooser, QStringLiteral("no_file_chooser"));
                    if (!disarmedAfterExpiry)
                        badRefusals.append(QStringLiteral("stillArmed"));
                    bool const refusalsOk = badRefusals.isEmpty();

                    // A saved address can redirect to sign-in after discard. Recheck
                    // the woken document before sending any input or arming a picker.
                    QStringList loginResults;
                    for (QString const& op : { QStringLiteral("click"), QStringLiteral("fill"), QStringLiteral("type"), QStringLiteral("upload") }) {
                        int const sleeping = tabMgr->createAgentTab(wsUpFull, uploadUrl);
                        bool const loaded = waitTabReady(sleeping, QStringLiteral("/agent-upload"));
                        // Use same-document history to save an address that requires
                        // a login when fetched after the tab has been discarded.
                        if (auto* page = tabMgr->webViewForTab(sleeping)) {
                            page->evaluateJavaScript(QStringLiteral("history.replaceState({}, '', '/auth-dashboard')"), [](QString const&) {});
                        }
                        bool const saved = loaded && waitUntil([&]() {
                            auto const* entry = tabMgr->tabById(sleeping);
                            return entry && entry->url.endsWith(QStringLiteral("/auth-dashboard"));
                        }, 2000);
                        tabMgr->setTabAgentActive(sleeping, false);
                        bool const unloaded = saved && tabMgr->unloadTab(sleeping);
                        QJsonObject cmd { { "type", op }, { "tab_id", sleeping } };
                        if (op != QStringLiteral("type"))
                            cmd.insert(QStringLiteral("selector"), QStringLiteral("input"));
                        if (op == QStringLiteral("fill"))
                            cmd.insert(QStringLiteral("value"), QStringLiteral("test"));
                        if (op == QStringLiteral("type"))
                            cmd.insert(QStringLiteral("text"), QStringLiteral("test"));
                        if (op == QStringLiteral("upload"))
                            cmd.insert(QStringLiteral("paths"), QJsonArray { pngFile });
                        auto const reply = sendAutomationJson(cmd, 12000);
                        auto const* live = tabMgr->webViewForTab(sleeping);
                        if (!unloaded || !live || !live->url().contains(QStringLiteral("/login"))
                            || live->hasArmedAgentFilePicker() || reply.value(QStringLiteral("ok")).toBool(true)
                            || reply.value(QStringLiteral("reason")).toString() != QStringLiteral("login_required"))
                            loginResults << QStringLiteral("%1 saved=%2 discarded=%3 login=%4 reason=%5").arg(op).arg(saved).arg(unloaded)
                                .arg(live && live->url().contains(QStringLiteral("/login"))).arg(reply.value(QStringLiteral("reason")).toString());
                        tabMgr->closeTab(sleeping);
                    }
                    reportStep(QStringLiteral("25.wake-login"), loginResults.isEmpty(), loginResults.join(QLatin1Char(' ')));

                    for (QString const& ws : { wsUpFull, wsUpRo, wsUpOff })
                        tabMgr->deleteWorkspace(ws);
                    QCoreApplication::processEvents(QEventLoop::AllEvents, 40);

                    bool const check25Ok = filesCreated && upLoaded && plainOk && warnOk && shadowOk && snapshotDocOrderOk
                        && multiOk && refusalsOk && hiddenInputFastFail && toctouSwapBlocked
                        && zeroDialogsDuringAgent && liveArmUserClickOk && liveArmUserKeyOk && navProbeOk;
                    reportStep(
                        QStringLiteral("25.rav178-agent-file-upload"),
                        check25Ok,
                        QStringLiteral("loaded=%1 plain=%2 warn=%3 shadow=%4 docOrder=%5 multi=%6 refusals=%7(%8) hiddenFast=%9 toctou=%10 zeroDlg=%11 liveClick=%12 liveKey=%13(click=%14 focus=%15) navProbe=%16")
                            .arg(upLoaded ? "true" : "false")
                            .arg(plainOk ? "true" : "false")
                            .arg(warnOk ? "true" : "false")
                            .arg(shadowOk ? "true" : "false")
                            .arg(snapshotDocOrderOk ? "true" : "false")
                            .arg(multiOk ? "true" : "false")
                            .arg(refusalsOk ? "true" : "false")
                            .arg(badRefusals.join(QLatin1Char(',')))
                            .arg(hiddenInputFastFail ? "true" : "false")
                            .arg(toctouSwapBlocked ? "true" : "false")
                            .arg(zeroDialogsDuringAgent ? "true" : "false")
                            .arg(liveArmUserClickOk ? "true" : "false")
                            .arg(liveArmUserKeyOk ? "true" : "false")
                            .arg(keyAgentClickHandled ? "true" : "false")
                            .arg(keyFocusOnUserFile ? "true" : "false")
                            .arg(navProbeOk ? "true" : "false"));
                }

                // Two window controllers share the same profile model. Hold both the
                // command and the renderer reply across a revoke and fresh approval.
                {
                    QString const space = tabMgr->createWorkspace("Selective");
                    config->setSpaceSharedOnly(space, true);
                    config->setSpaceAutomationTrust(space, "full-control");
                    config->setSpaceAutomationAllowAuth(space, true);
                    config->setSpaceAutomationAllowedDomains(space, { "127.0.0.1" });
                    tabMgr->switchWorkspace(space);
                    // Only this grant can authorize an unlisted origin. Use a
                    // deterministic resolver, without opening a public site.
                    {
                        auto const page = QStringLiteral("http://unlisted.example/guide");
                        auto const origin = AuthReadPolicy::originFromUrl(page);
                        AuthReadPolicy::setHostResolverForTesting([](QString const& host) {
                            AuthReadPolicy::ResolvedAddress address;
                            address.v4 = (host == "unlisted.example" || host == "example.com" || host == "www.example.com")
                                ? 0x5db8d822u : 0x7f000001u;
                            return std::vector<AuthReadPolicy::ResolvedAddress> { address };
                        });
                        auto decide = [&](QString const& url, QString const& grant) {
                            return AuthReadPolicy::evaluateLiveTabPolicy(config, true, space, space, url, false, false,
                                AuthReadPolicy::LiveHostCheck::Resolve, grant);
                        };
                        auto const local = QStringLiteral("https://private.example");
                        bool const pending = decide(page, origin).reason == "address_check_pending"
                            && decide(local, local).reason == "address_check_pending";
                        bool const resolved = waitUntil([&] {
                            return !AuthReadPolicy::isHostLookupInFlightForTesting("unlisted.example")
                                && !AuthReadPolicy::isHostLookupInFlightForTesting("private.example");
                        }, 2000);
                        reportStep("26.exact-public-origin", pending && resolved && decide(page, origin).allowed
                            && !decide(page, {}).allowed && !decide(local, local).allowed
                            && !AuthReadPolicy::spaceAllowsLiveHost(config, space, space, "private.example",
                                AuthReadPolicy::LiveHostCheck::Syntactic, nullptr, AuthReadPolicy::LiveScope::SharedOrigin)
                            && !decide("http://unlisted.example:8080", origin).allowed
                            && !decide("https://unlisted.example", origin).allowed
                            && !decide(agentAppUrl, origin).allowed, {});
                        // Resolve both names independently, then cross in both directions
                        // on an unloaded real grant. No request leaves the fixture.
                        QString const apex = "https://example.com";
                        QString const www = "https://www.example.com";
                        decide(apex, www);
                        decide(www, apex);
                        decide("https://www.example.org", "https://example.org");
                        bool const checked = waitUntil([&] {
                            return !AuthReadPolicy::isHostLookupInFlightForTesting("example.com")
                                && !AuthReadPolicy::isHostLookupInFlightForTesting("www.example.com")
                                && !AuthReadPolicy::isHostLookupInFlightForTesting("www.example.org");
                        }, 2000);
                        for (auto const& level : { QStringLiteral("browse_site"), QStringLiteral("full-control") }) {
                            int const member = tabMgr->createTab("about:blank", false);
                            tabMgr->setTabLoaded(member, false);
                            tabMgr->setTabUrlForTesting(member, www + "/news");
                            auto const key = "tab:" + QString::number(member);
                            bool const granted = tabMgr->grantAutomation(key, level, "5m");
                            auto const admission = tabMgr->tabById(member)->automationGeneration;
                            auto current = [&] { return tabMgr->sharedAutomationOrigin(member, admission); };
                            bool const toApex = current() == www && decide(apex + "/science", current()).allowed;
                            tabMgr->setTabUrlForTesting(member, apex + "/science");
                            bool const back = current() == apex && decide(www + "/story", current()).allowed;
                            tabMgr->setTabUrlForTesting(member, www + "/story");
                            bool const limited = current() == www && !decide("https://other.example.com", current()).allowed
                                && !decide("https://evil.example", current()).allowed && !decide("http://example.com", current()).allowed
                                && !decide("https://www.example.org", "https://example.org").allowed;
                            tabMgr->setTabUrlForTesting(member, "https://other.example.com/");
                            reportStep("26.www-pair-" + level, checked && granted && toApex && back && limited && current().isEmpty(),
                                QString("resolved=%1 granted=%2 apex=%3 www=%4 limited=%5").arg(checked).arg(granted).arg(toApex).arg(back).arg(limited));
                            tabMgr->closeTab(member);
                        }
                        AuthReadPolicy::takeHostsAwaitingLookup();
                        AuthReadPolicy::setHostResolverForTesting({});
                    }
                    auto listed = [&] {
                        return sendAutomationJson({ { "type", "tabs" }, { "space", space } }).value("tabs").toArray();
                    };
                    auto read = [&](int id) {
                        return sendAutomationJson({ { "type", "read" }, { "auth", true }, { "tab_id", id } });
                    };
                    auto const missing = read(1010101010);
                    auto indistinguishableFromMissing = [&](int id) {
                        // The two socket responses can straddle a UTC second.
                        // Validate both observation times and compare every other field.
                        auto expected = missing;
                        auto actual = read(id);
                        auto validTime = [](QJsonObject& response) {
                            auto const stamp = response.take("fetched_at").toString();
                            return stamp.endsWith('Z') && QDateTime::fromString(stamp, Qt::ISODate).isValid();
                        };
                        return validTime(expected) && validTime(actual) && actual == expected;
                    };
                    {
                        // As in 22d, a visible document sharing the renderer
                        // would keep even a freeze-eligible tab running.
                        int const front = tabMgr->createTab("data:text/html,<title>In front</title>", true);
                        bool const frontReady = waitTabReady(front, "data:text/html");
                        QVector<int> previous;
                        for (auto const& other : tabMgr->tabs()) {
                            if (other.isLoaded && other.id != front && other.url.startsWith(baseUrl))
                                previous.append(other.id);
                        }
                        for (int other : previous)
                            tabMgr->setTabLoaded(other, false);
                        auto const longPage = baseUrl + "/shared-scroll";
                        int const id = tabMgr->createTab(longPage, false);
                        auto const key = "tab:" + QString::number(id);
                        auto const frontId = tabMgr->activeTabId();
                        auto handleFor = [&] { return tabMgr->tabById(id)->automationHandle; };
                        auto send = [&](QString const& verb, QJsonObject args = {}) {
                            args.insert("type", verb);
                            args.insert("tab_id", handleFor());
                            return sendAutomationJson(args, 20000);
                        };
                        auto change = [&](QString const& verb) {
                            return tabMgr->manageAutomation(key, verb, tabMgr->automationSummary(key).value("generation").toULongLong());
                        };
                        auto state = [&] {
                            for (auto const& entry : listed()) {
                                if (entry.toObject().value("tab_id").toInt() == handleFor())
                                    return entry.toObject();
                            }
                            return QJsonObject();
                        };
                        auto reason = [](QJsonObject const& r) { return r.value("reason").toString(r.value("_transport_error").toString()); };
                        auto success = [](QJsonObject const& r) { return r.value("ok").toBool(); };
                        bool const ready = waitTabReady(id, "/shared-scroll");
                        tabMgr->setTabLoaded(id, false);
                        bool const hiddenAsleep = indistinguishableFromMissing(id) && tabMgr->isTabUnloaded(id);
                        bool const grantedPage = tabMgr->grantAutomation(key, "read_page", "5m");
                        auto asleep = state();
                        auto const deniedNav = send("navigate", { { "url", agentAppUrl } });
                        bool const stayed = reason(deniedNav) == "read_only_violation"
                            && reason(send("key", { { "key", "End" } })) == "read_only_violation"
                            && reason(send("click")) == "read_only_violation" && tabMgr->isTabUnloaded(id);
                        auto const wokeRead = send("read");
                        auto const awake = state();
                        reportStep("26.sleeping-share", frontReady && ready && hiddenAsleep && grantedPage && stayed
                            && asleep.value("ready") == false && asleep.value("auto_wake") == true
                            && success(wokeRead) && wokeRead.value("woke") == true && awake.value("ready") == true
                            && awake.value("auto_wake") == false && tabMgr->activeTabId() == frontId,
                            QString("ready=%1 hidden=%2 grant=%3 stayed=%4 auto=%5 read=%6 woke=%7 live=%8")
                                .arg(ready).arg(hiddenAsleep).arg(grantedPage).arg(stayed).arg(asleep.value("auto_wake").toBool())
                                .arg(reason(wokeRead)).arg(wokeRead.value("woke").toBool()).arg(awake.value("ready").toBool()));
                        // Read page also needs assets. Probe the installed callback while
                        // busy, outside a wake, with no public hosts in Allowed websites.
                        {
                            AuthReadPolicy::setHostResolverForTesting([](QString const& host) {
                                AuthReadPolicy::ResolvedAddress address;
                                address.v4 = host == "cdn.rav561.example" ? 0x5db8d822u : 0x0a000001u;
                                return std::vector<AuthReadPolicy::ResolvedAddress> { address };
                            });
                            tabMgr->setTabAgentBusy(id, true);
                            auto* view = tabMgr->webViewForTab(id);
                            auto const* page = view ? view->pageViewPtr() : nullptr;
                            QString const asset = "https://cdn.rav561.example/widget";
                            // RAV-581: Smart woke it without pictures. Lift that to probe the rest.
                            bool const limited = view && view->interactiveAgentPage()
                                && askNetworkPolicy(page, asset, "image")->answered(false, true);
                            if (view)
                                view->setInteractiveAgentPage(false);
                            auto const api = askNetworkPolicy(page, asset, "xmlhttprequest");
                            auto const local = askNetworkPolicy(page, "https://private.rav561.example/icon", "image");
                            bool const resolved = waitUntil([&] { return api->calls && local->calls; }, 3000);
                            bool const allowed = resolved && api->answered(true, false)
                                && askNetworkPolicy(page, asset, "font")->answered(true, true)
                                && askNetworkPolicy(page, asset, "sub_frame")->answered(true, true);
                            bool const refused = local->answered(false, false)
                                && askNetworkPolicy(page, "http://169.254.169.254/", "script")->answered(false, true)
                                && askNetworkPolicy(page, foreignUrl, "image")->answered(false, true)
                                && askNetworkPolicy(page, asset, "main_frame")->answered(false, true)
                                && askNetworkPolicy(page, asset, "beacon")->answered(false, true)
                                && askNetworkPolicy(page, asset, "")->answered(false, true);
                            if (view)
                                view->setInteractiveAgentPage(true);
                            tabMgr->setTabAgentBusy(id, false);
                            AuthReadPolicy::takeHostsAwaitingLookup();
                            AuthReadPolicy::setHostResolverForTesting({});
                            reportStep("26.shared-resource-policy", limited && allowed && refused,
                                QString("limited=%1 public=%2 refused=%3").arg(limited).arg(allowed).arg(refused));
                        }
                        tabMgr->setTabLoaded(id, false);
                        auto const scrolled = send("scroll", { { "amount", 123 } });
                        auto const bottom = send("scroll", { { "direction", "bottom" } });
                        auto const top = send("scroll", { { "direction", "top" } });
                        reportStep("26.scroll-viewport", success(scrolled) && scrolled.value("woke") == true
                            && scrolled.value("scroll_y").toInt() == 123 && scrolled.value("scroll_x").toInt(-1) == 0
                            && scrolled.value("scroll_width").toInt() >= scrolled.value("viewport_width").toInt()
                            && scrolled.value("viewport_height").toInt() > 0 && scrolled.value("at_top") == false
                            && bottom.value("at_bottom") == true && bottom.value("scroll_y").toInt() > 123
                            && top.value("at_top") == true && top.value("at_bottom") == false
                            && reason(send("scroll", { { "direction", "elsewhere" } })) == "invalid_request"
                            && reason(send("scroll", { { "pages", 21 } })) == "invalid_request",
                            QString::fromUtf8(QJsonDocument(scrolled).toJson(QJsonDocument::Compact)));
                        auto const condition = send("wait", { { "selector", "main" } });
                        auto const delay = send("wait", { { "ms", 10 } });
                        reportStep("26.shared-read-wait", success(condition) && success(delay),
                            reason(condition) + "/" + reason(delay));
                        auto* freezer = TabLifecycleManager::instance();
                        bool const frozen = freezer && freezer->freezeAvailable() && freezer->freezeTabNow(id)
                            && waitUntil([&] { return freezer->freezer().isTabFrozen(id); }, 4000);
                        auto const snap = send("snapshot");
                        tabMgr->setTabLifecycleState(id, LifecycleState::Dozing);
                        auto const doze = send("scroll");
                        auto const slept = send("sleep_tab");
                        reportStep("26.shared-thaw", frozen && success(snap) && snap.value("woke") == true
                            && success(doze) && doze.value("woke") == true && success(slept) && tabMgr->activeTabId() == frontId,
                            QString("frozen=%1 snap=%2 woke=%3 doze=%4 sleep=%5").arg(frozen).arg(reason(snap))
                                .arg(snap.value("woke").toBool()).arg(reason(doze)).arg(reason(slept)));
                        tabMgr->setTabLoaded(id, false);
                        int const before = handleFor();
                        bool const pausedPage = change("pause") && reason(read(before)) == "share_paused" && tabMgr->isTabUnloaded(id);
                        bool const resumedPage = change("resume") && indistinguishableFromMissing(before);
                        auto const wakeSnap = send("snapshot");
                        reportStep("26.shared-pause", pausedPage && resumedPage && success(wakeSnap) && wakeSnap.value("woke") == true,
                            QString("paused=%1 resume=%2 snap=%3").arg(pausedPage).arg(resumedPage).arg(reason(wakeSnap)));
                        for (auto const& end : { QStringLiteral("pause"), QStringLiteral("stop") }) {
                            tabMgr->setTabLoaded(id, false);
                            auto late = std::make_shared<QJsonObject>();
                            agentBridgeService.handleCommand("read", { { "tab_id", handleFor() } },
                                [late](auto const& result) { *late = result; });
                            bool const pendingWake = agentBridgeService.pendingOpCount() > 0;
                            bool const ended = change(end);
                            auto const immediate = *late;
                            bool const settled = waitUntil([&] { return tabMgr->isTabUnloaded(id); }, 2000)
                                && tabMgr->tabById(id)->url == longPage;
                            reportStep("26.mid-wake-" + end, pendingWake && ended && settled && !immediate.isEmpty() && !success(immediate)
                                && reason(immediate) == (end == "pause" ? "share_paused" : "tab_not_found")
                                && !immediate.contains("text") && *late == immediate && !agentBridgeService.pendingOpCount(),
                                QString("pending=%1 ended=%2 settled=%3 result=%4").arg(pendingWake).arg(ended).arg(settled).arg(reason(*late)));
                            if (end == "pause")
                                change("resume");
                        }
                        bool const browse = tabMgr->grantAutomation(key, "browse_site", "5m");
                        bool noInput = true;
                        for (auto verb : { "click", "fill", "type", "key", "upload" })
                            noInput &= reason(send(verb)) == "read_only_violation";
                        auto const browseShot = send("screenshot");
                        noInput &= !success(browseShot) && browseShot.value("status") == "denied"
                            && reason(browseShot) == "screenshots_disabled"
                            && !browseShot.value("space").toString().isEmpty()
                            && browseShot.value("message").toString().contains("for your privacy");
                        tabMgr->setTabLoaded(id, false);
                        auto const foreign = send("navigate", { { "url", "https://other.example/path" } });
                        bool const stillSleeping = tabMgr->isTabUnloaded(id);
                        auto const nav = send("navigate", { { "url", agentAppUrl } });
                        auto const browseRead = send("read");
                        auto const browseScroll = send("scroll", { { "pages", 0.5 } });
                        reportStep("26.browse-site", browse && noInput && stillSleeping && reason(foreign) == "domain_not_allowed"
                            && success(nav) && nav.value("woke") == true && success(browseRead) && success(browseScroll)
                            && state().value("access") == "browse_site" && tabMgr->activeTabId() == frontId,
                            QString("grant=%1 input=%2 foreign=%3 nav=%4 woke=%5 read=%6 scroll=%7")
                                .arg(browse).arg(noInput).arg(reason(foreign)).arg(reason(nav)).arg(nav.value("woke").toBool())
                                .arg(reason(browseRead)).arg(reason(browseScroll)));
                        int const stableId = handleFor();
                        auto navigate = [&](QString const& url) { return send("navigate", { { "url", url } }); };
                        auto click = [&](QString const& selector) { return send("click", { { "selector", selector } }); };
                        auto arrived = [&](QJsonObject const& reply, QString const& url) {
                            return success(reply) && reply.value("tab_id").toInt() == stableId && handleFor() == stableId
                                && reply.value("url").toString() == url;
                        };
                        auto const links = baseUrl + "/shared-links";
                        auto const landing = navigate(links);
                        bool refused = true;
                        for (auto selector : { "#button", "#foreign", "#script", "#role", "#download", "#query" })
                            refused &= reason(click(selector)) == "read_only_violation";
                        auto const prior = agentBridgeService.deliveryGuard(landing);
                        auto const followed = click("#plain"); // Its onclick cancels a real click.
                        reportStep("26.browse-links", arrived(landing, links) && refused && arrived(followed, longPage)
                            && prior && !prior() && waitTabReady(id, "/shared-scroll"),
                            QString("landing=%1 denied=%2 followed=%3 url=%4").arg(reason(landing)).arg(refused)
                                .arg(reason(followed), followed.value("url").toString()));
                        bool const full = change("full_control");
                        auto const backdrop = navigate(baseUrl + "/shared-backdrop");
                        auto const obscured = click("#continue");
                        auto const overlay = obscured.value("obscured_by").toObject();
                        reportStep("26.full-page-overlay", success(backdrop) && reason(obscured) == "element_obscured"
                            && overlay.value("tag") == "div" && overlay.value("overlay") == true
                            && obscured.value("message").toString().contains("full-page overlay"),
                            QString::fromUtf8(QJsonDocument(obscured).toJson(QJsonDocument::Compact)));
                        auto const search = navigate(links);
                        auto const covered = click("#covered");
                        auto const hit = covered.value("obscured_by").toObject();
                        reportStep("26.obstruction", reason(covered) == "element_obscured" && hit.value("tag") == "div"
                            && hit.value("role") == "dialog" && hit.value("id") == "banner" && hit.value("text") == "Subscribe first"
                            && covered.value("message").toString().contains("<div> (dialog / banner / Subscribe first)"),
                            QString::fromUtf8(QJsonDocument(covered).toJson(QJsonDocument::Compact)));
                        auto const framed = click("#behind-frame");
                        auto const frame = framed.value("obscured_by").toObject();
                        reportStep("26.iframe-obstruction", reason(framed) == "element_obscured"
                            && frame.value("tag") == "iframe" && frame.value("role") == "embedded_frame"
                            && frame.value("id") == "overlay" && frame.value("text") == ""
                            && framed.value("message").toString().contains("embedded overlay frame")
                            && !QJsonDocument(framed).toJson().contains("Private frame text"),
                            QString::fromUtf8(QJsonDocument(framed).toJson(QJsonDocument::Compact)));
                        // Agent-driven popups are normally refused. Exercise the router's
                        // source-only handoff notification during an actual shared click.
                        auto routed = std::make_shared<QJsonObject>();
                        agentBridgeService.handleCommand("click", { { "tab_id", stableId }, { "selector", "#button" } },
                            [routed](auto const& reply) { *routed = reply; });
                        tabMgr->linkRoutedToMiniRavel(id);
                        bool const completed = waitUntil([&] { return !routed->isEmpty(); }, 4000);
                        reportStep("26.mini-ravel-handoff", completed && arrived(*routed, links)
                            && routed->value("opened_in_mini_ravel") == true && routed->value("outside_shared_scope") == true
                            && !routed->contains("text") && !routed->contains("mini_ravel_tab_id") && listed().size() == 1, reason(*routed));
                        // This direct call has a separate, in-process identity. End its
                        // cue here so the later socket client can finish its own work.
                        tabMgr->finishSharedActivity({ id }, nullptr);
                        auto const fill = send("fill", { { "selector", "#query" }, { "value", "ravel" } });
                        auto const submit = send("key", { { "key", "Enter" } });
                        bool const submitted = waitTabReady(id, "/shared-results?q=ravel");
                        auto const result = click("#result");
                        auto const afterSearch = navigate(agentAppUrl);
                        reportStep("26.shared-search", arrived(search, links) && success(fill) && success(submit) && submitted
                            && arrived(result, longPage) && !result.contains("opened_in_mini_ravel") && arrived(afterSearch, agentAppUrl),
                            QString("search=%1 fill=%2 submit=%3 submitted=%4 click=%5 url=%6 next=%7").arg(reason(search), reason(fill), reason(submit))
                                .arg(submitted).arg(reason(result), result.value("url").toString(), reason(afterSearch)));
                        bool const tightened = change("read_page") && handleFor() == stableId
                            && reason(click("#submit-btn")) == "read_only_violation" && reason(navigate(links)) == "read_only_violation";
                        reportStep("26.live-downgrade", tightened && change("full_control") && handleFor() == stableId, {});
                        auto const fullNav = send("navigate", { { "url", agentAppUrl + "?step=2" } });
                        bool keys = true;
                        for (auto name : { "PageDown", "Home", "End", "Ctrl+A", "Shift+Tab" })
                            keys &= success(send("key", { { "key", name } }));
                        for (auto name : { "Alt+F4", "Ctrl+W", "Ctrl+Q", "F1" })
                            keys &= reason(send("key", { { "key", name } })) == "invalid_key";
                        reportStep("26.shared-keys", full && success(fullNav) && keys
                            && !success(send("navigate", { { "url", "https://other.example/" } })),
                            QString("grant=%1 nav=%2 keys=%3").arg(full).arg(reason(fullNav)).arg(keys));
                        LoopbackVerifyHttpServer assets;
                        bool const serving = assets.start();
                        verifyPeekHttpServer.sharedAssetPort = assets.port();
                        AuthReadPolicy::sharedAssetFixtureOrigin = QString("http://127.0.0.1:%1").arg(assets.port());
                        auto const challenge = navigate(baseUrl + "/shared-challenge");
                        bool repeated = success(challenge) && waitTabReady(id, "/shared-challenge");
                        bool const initialAssets = serving && repeated && assets.sharedStyles.load() == 1 && assets.sharedScripts.load() == 1;
                        tabMgr->setTabLoaded(id, false);
                        bool const discarded = tabMgr->isTabUnloaded(id);
                        auto const beforeFinish = tabMgr->automationSummary(key);
                        QStringList outcomes;
                        for (int attempt = 0; attempt < 9; ++attempt) {
                            auto const response = send("read");
                            if (!attempt) {
                                reportStep("26.shared-assets-first-read", initialAssets && discarded && response.value("woke") == true
                                    && reason(response) == "captcha" && assets.sharedStyles.load() == 2 && assets.sharedScripts.load() == 2
                                    && !verifyPeekHttpServer.forbiddenHits.load(),
                                    QString("initial=%1 discarded=%2 styles=%3 scripts=%4 private=%5 reason=%6")
                                        .arg(initialAssets).arg(discarded).arg(assets.sharedStyles.load()).arg(assets.sharedScripts.load())
                                        .arg(verifyPeekHttpServer.forbiddenHits.load()).arg(reason(response)));
                            }
                            repeated &= response.value("status") == "needs_attention" && reason(response) == "captcha"
                                && response.value("attention_requested") == true && (attempt || response.value("woke") == true)
                                && tabMgr->activeTabId() == frontId;
                            outcomes << response.value("status").toString() + "/" + reason(response);
                        }
                        auto const cue = tabMgr->tabAutomationSummary(id);
                        auto const finished = send("finish_task");
                        auto const after = tabMgr->tabAutomationSummary(id);
                        reportStep("26.wake-and-repeat-captcha", repeated && cue.value("attention") == "captcha", outcomes.join(", "));
                        reportStep("26.finish-keeps-alert", cue.value("working").toBool() && finished.value("cleared") == 1
                            && !after.value("working").toBool() && after.value("waitingTabId") == id
                            && after.value("shared").toBool() && after.value("generation") == beforeFinish.value("generation")
                            && after.value("remainingMs").toLongLong() <= beforeFinish.value("remainingMs").toLongLong()
                            && tabMgr->activeTabId() == frontId, QString::fromUtf8(QJsonDocument(finished).toJson(QJsonDocument::Compact)));
                        tabMgr->activateTab(id);
                        auto const focused = send("read");
                        reportStep("26.view-clears-dot", tabMgr->tabAutomationSummary(id).value("waitingTabId") == -1
                            && focused.value("status") == "needs_attention" && reason(focused) == "captcha"
                            && focused.value("attention_requested") == false, QString::fromUtf8(QJsonDocument(focused).toJson(QJsonDocument::Compact)).left(300));
                        tabMgr->activateTab(front);
                        auto const starts = verifyPeekHttpServer.redirectStarts.load();
                        bool const reapproved = tabMgr->grantAutomation(key, "browse_site", "5m");
                        auto const redirect = send("navigate", { { "url", baseUrl + "/prewire-redirect" } });
                        reportStep("26.browse-redirect", reapproved && !success(redirect) && redirect.contains("reason")
                            && verifyPeekHttpServer.redirectStarts.load() > starts && !verifyPeekHttpServer.forbiddenHits.load()
                            && !verifyPeekHttpServer.forbiddenCookies.load(),
                            QString("grant=%1 starts=%2 hits=%3 result=%4").arg(reapproved)
                                .arg(verifyPeekHttpServer.redirectStarts.load() - starts).arg(verifyPeekHttpServer.forbiddenHits.load())
                                .arg(QString::fromUtf8(QJsonDocument(redirect).toJson(QJsonDocument::Compact))));
                        tabMgr->closeTab(id);
                        // Even the exact origin that served the widget cannot
                        // receive a top-level redirect during a discarded wake.
                        verifyPeekHttpServer.sharedAssetPort = 0;
                        int const sleeping = tabMgr->createTab(baseUrl + "/shared-asset-redirect", false);
                        bool const saved = waitTabReady(sleeping, "/shared-asset-redirect");
                        tabMgr->setTabLoaded(sleeping, false);
                        verifyPeekHttpServer.sharedAssetPort = assets.port();
                        auto const beforeRedirect = verifyPeekHttpServer.redirectStarts.load();
                        bool const granted = tabMgr->grantAutomation("tab:" + QString::number(sleeping), "browse_site", "5m");
                        auto const denied = read(tabMgr->tabById(sleeping)->automationHandle);
                        reportStep("26.shared-asset-redirect", saved && granted && !success(denied) && !denied.contains("text")
                            && verifyPeekHttpServer.redirectStarts.load() == beforeRedirect + 1
                            && !assets.forbiddenHits.load() && !assets.forbiddenCookies.load(),
                            QString("grant=%1 hits=%2 reason=%3").arg(granted).arg(assets.forbiddenHits.load()).arg(reason(denied)));
                        tabMgr->closeTab(sleeping);
                        AuthReadPolicy::sharedAssetFixtureOrigin.clear();
                        verifyPeekHttpServer.sharedAssetPort = 0;
                        tabMgr->closeTab(front);
                    }
                    int const hidden = tabMgr->createTab(agentAppUrl, false);
                    int const member = tabMgr->createTab(agentAppUrl, true);
                    auto const folder = tabMgr->addTabToNewGroup(member, "Selective");
                    auto const target = "folder:" + folder;
                    bool const loaded = waitTabReady(member, "/agent-app");
                    bool const approved = tabMgr->grantAutomation(target, "read-only", "5m");
                    {
                        auto const single = tabMgr->createTab("about:blank", false);
                        tabMgr->setTabLoaded(single, false);
                        tabMgr->setTabUrlForTesting(single, "https://news.example.net/story");
                        auto const key = "tab:" + QString::number(single);
                        bool const shared = tabMgr->grantAutomation(key, "read-only", "5m");
                        auto const rows = listed();
                        auto const queued = agentBridgeService.deliveryGuard({ { "tabs", rows } });
                        auto const generation = tabMgr->automationSummary(key).value("generation").toULongLong();
                        bool const visible = shared && rows.size() == 2 && queued && queued()
                            && config->spaceAutomationMatchingDomain(space, tabMgr->tabById(single)->url).isEmpty();
                        bool const stopped = tabMgr->manageAutomation(key, "stop", generation);
                        reportStep("26.individual-unlisted", visible && stopped && !queued() && listed().size() == 1, {});
                        tabMgr->closeTab(single);
                    }
                    auto const folders = [&] {
                        return sendAutomationJson({ { "type", "list_folders" }, { "space", space } }).value("folders").toArray();
                    };
                    auto const folderOpenDenied = [&](QString const& id) {
                        auto const before = tabMgr->tabs().size();
                        return !sendAutomationJson({ { "type", "open_folder_tab" }, { "url", agentAppUrl },
                            { "folder_id", id } }).value("ok").toBool() && before == tabMgr->tabs().size();
                    };
                    auto const unshared = tabMgr->createGroup("Never list", true);
                    int const excluded = tabMgr->createTabInWorkspace(space, agentAppUrl, false);
                    tabMgr->setTabGroup(excluded, folder);
                    auto const visible = folders();
                    auto const row = visible.at(0).toObject();
                    auto const folderId = row.value("folder_id").toString();
                    auto const stagedFolder = agentBridgeService.deliveryGuard({ { "folders", visible } });
                    reportStep("26.shared-folder-filter", visible.size() == 1 && row.value("tab_count") == 1
                        && row.value("access") == "read-only" && !row.value("agent_created").toBool(true)
                        && folderId.size() == 32 && listed().at(0).toObject().value("folder_id") == folderId
                        && stagedFolder && stagedFolder() && folderOpenDenied(folderId) && folderOpenDenied(unshared)
                        && !sendAutomationJson({ { "type", "create_folder" }, { "space", space }, { "name", "Hidden" } }).value("ok").toBool(), {});
                    tabMgr->closeTab(excluded);
                    auto const entries = listed();
                    int const handle = entries.at(0).toObject().value("tab_id").toInt(-1);
                    auto const reply = read(handle);
                    auto const finishHidden = sendAutomationJson({ { "type", "finish_task" }, { "tab_id", hidden } });
                    auto const finishFolder = sendAutomationJson({ { "type", "finish_task" }, { "folder_id", folderId } });
                    bool const ended = !tabMgr->tabAutomationSummary(member).value("working").toBool();
                    auto const nextRead = read(handle);
                    auto const finishSession = sendAutomationJson({ { "type", "finish_task" } });
                    auto const idle = sendAutomationJson({ { "type", "finish_task" } });
                    reportStep("26.finish-folder-and-session", finishHidden.value("reason") == "tab_not_found"
                        && finishFolder.value("cleared") == 1 && ended && nextRead.value("ok").toBool()
                        && finishSession.value("cleared").toInt() >= 1 && idle.value("cleared") == 0
                        && !tabMgr->tabAutomationSummary(member).value("working").toBool(),
                        QString("hidden=%1 folder=%2 session=%3").arg(finishHidden.value("reason").toString())
                            .arg(finishFolder.value("cleared").toInt(-1)).arg(finishSession.value("cleared").toInt(-1)));
                    auto const stagedReply = agentBridgeService.deliveryGuard(reply);
                    auto const stagedList = agentBridgeService.deliveryGuard({ { "tabs", entries } });
                    bool const deliverable = stagedReply && stagedList && stagedReply() && stagedList();
                    auto const fresh = sendAutomationJson({ { "type", "open_tab" }, { "space", space }, { "url", agentAppUrl } });
                    reportStep("26.selective-visibility", loaded && approved && entries.size() == 1 && handle != member
                            && reply.value("ok").toBool() && indistinguishableFromMissing(hidden) && indistinguishableFromMissing(member)
                            && missing.value("message") == "This tab is unavailable." && !fresh.value("ok").toBool(),
                        QStringLiteral("loaded=%1 approved=%2 visible=%3 read=%4").arg(loaded).arg(approved)
                            .arg(entries.size()).arg(reply.value("reason").toString()));
                    QQuickWindow secondWindow;
                    auto lateReply = std::make_shared<QJsonObject>();
                    agentBridgeService.handleCommand("read", { { "tab_id", handle } },
                        [lateReply](auto const& response) { *lateReply = response; });
                    bool const pending = agentBridgeService.pendingOpCount() > 0;
                    QJsonObject queuedAction;
                    QTimer::singleShot(0, &secondWindow, [&] {
                        queuedAction = callDirect("snapshot", { { "tab_id", handle } });
                    });
                    QMetaObject::invokeMethod(rootWindow, [&] { tabMgr->setTabGroup(member, {}); }, Qt::DirectConnection);
                    bool const cancelled = !agentBridgeService.pendingOpCount() && !agentBridgeService.busyTabCount();
                    bool const regranted = tabMgr->moveTabIntoSharedFolder(member, folder,
                        tabMgr->automationSummary(target).value("generation").toULongLong());
                    waitUntil([&] { return !queuedAction.isEmpty(); }, 1000);
                    reportStep("26.cross-window-revoke", pending && cancelled && regranted && indistinguishableFromMissing(handle)
                            && deliverable && !stagedReply() && !stagedList()
                            && lateReply->value("message") == "This tab is unavailable." && !lateReply->contains("text")
                            && queuedAction.value("message") == "This tab is unavailable." && listed().size() == 1,
                        QStringLiteral("pending=%1 cancelled=%2 regranted=%3").arg(pending).arg(cancelled).arg(regranted));
                    auto manage = [&](QString const& action) {
                        return tabMgr->manageAutomation(target, action, tabMgr->automationSummary(target).value("generation").toULongLong());
                    };
                    auto drop = [&](int id) {
                        return tabMgr->moveTabIntoSharedFolder(id, folder, tabMgr->automationSummary(target).value("generation").toULongLong());
                    };
                    // A duplicate in this Space has precisely the same user-only
                    // state as a restored session entry, with no prior handle.
                    int const copy = tabMgr->duplicateTab(hidden);
                    bool const restricted = waitTabReady(copy, "/agent-app") && tabMgr->tabById(copy)->automationUserOnly
                        && !tabMgr->tabById(copy)->automationGeneration;
                    bool const admitted = restricted && drop(copy);
                    int const copyHandle = admitted ? tabMgr->tabById(copy)->automationHandle : -1;
                    auto const copied = read(copyHandle);
                    auto const guard = agentBridgeService.deliveryGuard(copied);
                    bool const usable = copyHandle >= 1100000000 && copied.value("ok").toBool() && guard && guard() && listed().size() == 2;
                    tabMgr->setTabGroup(copy, {});
                    reportStep("26.restricted-drop", usable && !guard() && indistinguishableFromMissing(copyHandle) && listed().size() == 1,
                        QStringLiteral("restricted=%1 admitted=%2 usable=%3").arg(restricted).arg(admitted).arg(usable));
                    tabMgr->activateTab(member);
                    tabMgr->closeTab(copy);

                    auto currentHandle = [&] { return listed().at(0).toObject().value("tab_id").toInt(-1); };
                    auto action = [&](int id, QString const& verb) {
                        QJsonObject cmd { { "type", verb }, { "tab_id", id } };
                        if (verb == "fill") {
                            cmd.insert("selector", "#username");
                            cmd.insert("value", "Ravel");
                        } else if (verb == "type") {
                            cmd.insert("text", "!");
                        } else if (verb == "click") {
                            cmd.insert("selector", "#submit-btn");
                        } else if (verb == "key") {
                            cmd.insert("key", "Enter");
                        }
                        return sendAutomationJson(cmd);
                    };
                    auto denied = [&](int id, QString const& verb, QString const& expected = "tab_not_found") {
                        auto const result = action(id, verb);
                        return !result.value("ok").toBool() && result.value("reason") == expected
                            && (expected != "tab_not_found" || result.value("message") == "This tab is unavailable.");
                    };
                    auto blocked = [&](int id, QString const& expected = "tab_not_found") {
                        return denied(id, "click", expected) && denied(id, "fill", expected)
                            && denied(id, "type", expected) && denied(id, "key", expected);
                    };
                    auto const roShot = action(currentHandle(), "screenshot");
                    bool const roShotDenied = !roShot.value("ok").toBool()
                        && roShot.value("status") == "denied"
                        && roShot.value("reason") == "screenshots_disabled"
                        && !roShot.value("space").toString().isEmpty()
                        && roShot.value("message").toString().contains("for your privacy");
                    reportStep("26.read-only-actions", blocked(currentHandle(), "read_only_violation") && roShotDenied && blocked(hidden), {});
                    bool const elevated = manage("elevate");
                    auto const current = currentHandle();
                    bool edited = action(current, "fill").value("filled").toBool();
                    for (auto key : { "Ctrl+A", "Ctrl+C", "Ctrl+X", "Ctrl+V", "Ctrl+Z", "Ctrl+Shift+Z", "Home", "Delete", "End", "Ctrl+V" })
                        edited &= sendAutomationJson({ { "type", "key" }, { "tab_id", current }, { "key", key } }).value("ok").toBool();
                    auto const savedEdit = action(current, "click");
                    auto const editedText = read(current).value("text").toString();
                    reportStep("26.edit-shortcuts", edited && savedEdit.value("ok").toBool() && editedText.contains("saved:avelRavel"),
                        QString("keys=%1 page=%2").arg(edited).arg(editedText.left(120)));
                    auto const filled = action(current, "fill");
                    auto const typed = action(current, "type");
                    auto const clicked = action(current, "click");
                    auto const keyed = action(current, "key");
                    auto const page = read(current).value("text").toString();
                    reportStep("26.selective-full-control", elevated && filled.value("filled").toBool()
                            && typed.value("typed_length").toInt() == 1 && clicked.value("ok").toBool()
                            && keyed.value("key") == "Enter" && clicked.value("tab_id").toInt() == current
                            && page.contains("saved:Ravel!") && page.contains("key:Enter"),
                        QStringLiteral("fill=%1 type=%2 click=%3 key=%4 saved=%5 keyEvent=%6")
                            .arg(filled.value("ok").toBool()).arg(typed.value("ok").toBool()).arg(clicked.value("ok").toBool())
                            .arg(keyed.value("ok").toBool()).arg(page.contains("saved:Ravel!")).arg(page.contains("key:Enter")));
                    auto const controlShot = action(current, "screenshot");
                    bool const controlShotDenied = !controlShot.value("ok").toBool()
                        && controlShot.value("status") == "denied"
                        && controlShot.value("reason") == "screenshots_disabled"
                        && !controlShot.value("space").toString().isEmpty()
                        && controlShot.value("message").toString().contains("for your privacy");
                    auto const hiddenShot = action(hidden, "screenshot");
                    auto const rawMemberShot = action(member, "screenshot");
                    bool const unsharedShotOpaque = !hiddenShot.value("ok").toBool()
                        && hiddenShot.value("reason") == "tab_not_found"
                        && hiddenShot.value("message") == "This tab is unavailable."
                        && !hiddenShot.contains("space")
                        && !rawMemberShot.value("ok").toBool()
                        && rawMemberShot.value("reason") == "tab_not_found"
                        && rawMemberShot.value("message") == "This tab is unavailable."
                        && !rawMemberShot.contains("space");
                    reportStep("26.control-stays-on-page", denied(current, "upload") && controlShotDenied && unsharedShotOpaque
                            && denied(current, "close_tab") && denied(current, "console")
                            && denied(current, "split") && denied(current, "open_tab") && action(current, "sleep_tab").value("reason") == "user_active_tab"
                            && denied(current, "leave_for_user") && blocked(member), {});
                    auto stopped = std::make_shared<QJsonObject>();
                    agentBridgeService.handleCommand("wait", { { "tab_id", current }, { "ms", 5000 } },
                        [stopped](auto const& result) { *stopped = result; });
                    bool const waiting = agentBridgeService.pendingOpCount() > 0;
                    bool const paused = manage("pause") && listed().isEmpty() && !agentBridgeService.pendingOpCount();
                    reportStep("26.folder-paused", paused && folders().isEmpty() && folderOpenDenied(folderId)
                        && stagedFolder && !stagedFolder(), {});
                    reportStep("26.pause-in-flight", elevated && waiting && paused && manage("resume")
                            && stopped->value("reason") == "share_paused" && indistinguishableFromMissing(current),
                        QStringLiteral("elevated=%1 waiting=%2 paused=%3").arg(elevated).arg(waiting).arg(paused));
                    // Pause from the other window while registering the command.
                    // A fill reaching the renderer would remove the trailing '!'.
                    int const beforePause = currentHandle();
                    bool intercepted = false;
                    auto pauseBeforeSend = QObject::connect(tabMgr, &TabManager::automationSharingChanged, &secondWindow, [&] {
                        if (!intercepted && tabMgr->tabById(member)->agentBusy) {
                            intercepted = true;
                            manage("pause");
                        }
                    });
                    bool const refused = denied(beforePause, "fill", "share_paused");
                    QObject::disconnect(pauseBeforeSend);
                    bool const pauseBlocked = intercepted && refused && blocked(beforePause, "share_paused") && manage("resume");
                    int const resumed = currentHandle();
                    auto const afterPause = action(resumed, "click");
                    auto const afterText = read(resumed).value("text").toString();
                    reportStep("26.pause-before-dispatch", pauseBlocked && afterPause.value("ok").toBool()
                            && afterText.contains("saved:Ravel!") && !afterText.contains("saved:Ravel!!"),
                        QStringLiteral("intercepted=%1 denied=%2 resumed=%3").arg(intercepted).arg(refused).arg(pauseBlocked));

                    auto pendingClick = [&](int id) {
                        auto result = std::make_shared<QJsonObject>();
                        agentBridgeService.handleCommand("click", { { "tab_id", id }, { "selector", "#submit-btn" } },
                            [result](auto const& response) { *result = response; });
                        return result;
                    };
                    auto lateClick = pendingClick(resumed);
                    bool const inFlight = agentBridgeService.pendingOpCount() > 0;
                    tabMgr->setTabGroup(member, {});
                    bool const removed = blocked(resumed) && drop(member);
                    reportStep("26.revoke-action-in-flight", inFlight && removed && blocked(resumed)
                            && lateClick->value("message") == "This tab is unavailable." && !lateClick->contains("title")
                            && !agentBridgeService.pendingOpCount(), {});
                    int const expiring = currentHandle();
                    auto const expiringFolder = folders().at(0).toObject().value("folder_id").toString();
                    auto lateExpiry = pendingClick(expiring);
                    bool const expired = agentBridgeService.pendingOpCount() > 0 && AutomationGrantVerify::expire(*tabMgr, target);
                    reportStep("26.folder-expired", expired && expiringFolder.size() == 32 && expiringFolder != folderId
                        && folders().isEmpty() && folderOpenDenied(expiringFolder), {});
                    reportStep("26.expire-action-in-flight", expired && blocked(expiring)
                            && waitUntil([&] { return !lateExpiry->isEmpty(); }, 2000)
                            && lateExpiry->value("message") == "This tab is unavailable." && !lateExpiry->contains("title")
                            && tabMgr->grantAutomation(target, "full-control", "5m") && blocked(expiring), {});
                    bool const forgot = tabMgr->forgetOrigin(agentAppUrl) && listed().isEmpty()
                        && !tabMgr->automationSummary(target).value("shared").toBool();
                    reportStep("26.forget-site", forgot, {});
                    tabMgr->setTabEssential(member, true);
                    tabMgr->setTabEssential(hidden, true);
                    auto const stack = tabMgr->stackTabs(member, hidden);
                    auto const named = "essential:" + QString::number(member);
                    bool const granted = tabMgr->grantAutomation(named, "read-only", "5m");
                    tabMgr->activateTab(hidden);
                    auto const essentials = listed();
                    reportStep("26.named-essential", !stack.isEmpty() && granted && essentials.size() == 1
                            && essentials.at(0).toObject().value("tab_id").toInt() == tabMgr->tabById(member)->automationHandle
                            && indistinguishableFromMissing(hidden), QStringLiteral("approved=%1 visible=%2").arg(granted).arg(essentials.size()));
                    bool const essentialControl = tabMgr->manageAutomation(named, "elevate",
                        tabMgr->automationSummary(named).value("generation").toULongLong());
                    int const namedHandle = currentHandle();
                    auto const namedClick = action(namedHandle, "click");
                    reportStep("26.named-essential-control", essentialControl && namedClick.value("ok").toBool()
                            && namedClick.value("tab_id").toInt() == namedHandle && blocked(hidden),
                        namedClick.value("reason").toString());
                    bool finished = false;
                    auto connection = QObject::connect(tabMgr, &TabManager::browsingDataClearFinished, tabMgr,
                        [&](bool success) { finished = success; });
                    bool const cleared = tabMgr->clearBrowsingData() && waitUntil([&] { return finished; }, 6000)
                        && listed().isEmpty() && !tabMgr->automationSummary(named).value("shared").toBool();
                    QObject::disconnect(connection);
                    reportStep("26.clear-browsing", cleared, {});
                    tabMgr->closeTab(hidden);
                    tabMgr->closeTab(member);
                    tabMgr->switchWorkspace(personalId);
                    tabMgr->deleteWorkspace(space);
                }

                // The socket is one request long. Independent CLI invocations from
                // this parent share a job, but an MCP child is a different job.
                {
                    config->setAutomationSpaceEnabled(true);
                    auto const space = tabMgr->ensureAutomationSpace();
                    config->setSpaceSharedOnly(space, false);
                    config->setSpaceAutomationTrust(space, "read-only");
                    config->setSpaceLoginsMode(space, "own");
                    config->setSpaceAutomationAllowedDomains(space, { "127.0.0.1" });
                    config->flushPendingWrites();
                    auto const name = QStringLiteral("Head shavers");
                    auto const open = [&](QString const& id, QString const& url) {
                        return sendAutomationJson({ { "type", "open_folder_tab" }, { "folder_id", id }, { "url", url } });
                    };
                    auto const create = [&](QString const& label, QString const& ws) {
                        return sendAutomationJson({ { "type", "create_folder" }, { "name", label }, { "space", ws } });
                    };
                    auto const list = [&](QString const& ws) {
                        return sendAutomationJson({ { "type", "list_folders" }, { "space", ws } }).value("folders").toArray();
                    };
                    auto const privateSpace = tabMgr->createWorkspace("Private folders");
                    config->setSpaceAutomationTrust(privateSpace, "full-control");
                    config->setSpaceLoginsMode(privateSpace, "sandboxed");
                    auto const disabled = tabMgr->createWorkspace("Disabled folders");
                    config->setSpaceAutomationTrust(disabled, "off");
                    auto const groupsBefore = tabMgr->groups().size();
                    bool bad = !create(name, privateSpace).value("ok").toBool() && !create(name, disabled).value("ok").toBool()
                        && !create(QString(121, 'a'), space).value("ok").toBool() && !create("bad\nname", space).value("ok").toBool()
                        && !create("<b>bad", space).value("ok").toBool() && !create("  ", space).value("ok").toBool()
                        && !sendAutomationJson({ { "type", "create_folder" }, { "name", name }, { "job_id", "other" } }).value("ok").toBool();
                    for (auto const action : { "rename", "delete", "archive", "move", "grant", "elevate", "extend", "pause", "resume", "share" })
                        bad &= !sendAutomationJson({ { "type", QString::fromLatin1(action) + "_folder" }, { "name", name } }).value("ok").toBool();
                    reportStep("27.folder-refusals", bad && tabMgr->groups().size() == groupsBefore
                        && list(privateSpace).isEmpty() && list(disabled).isEmpty(), {});
                    tabMgr->deleteWorkspace(privateSpace);
                    tabMgr->deleteWorkspace(disabled);

                    QString cli = qEnvironmentVariable("RAVEL_CLI_BIN");
                    if (cli.isEmpty())
                        cli = QDir(QCoreApplication::applicationDirPath()).filePath("../../target/debug/ravel");
                    QTemporaryDir home;
                    QFile settings(home.filePath("config.toml"));
                    if (settings.open(QIODevice::WriteOnly))
                        settings.write("[automation]\nenabled=true\n");
                    settings.close();
                    auto const env = cliEnvironment();
                    auto const run = [&](QStringList args) {
                        BridgeCliProcess child(env, cli, QStringList { "--config", settings.fileName(), "--json" } + args);
                        waitUntil([&] { return child.process.state() == QProcess::NotRunning; }, 7000);
                        return QJsonDocument::fromJson(child.process.readAllStandardOutput()).object();
                    };
                    auto const created = run({ "folder", "create", name });
                    auto const id = created.value("folder_id").toString();
                    auto const listed = run({ "folders" }).value("folders").toArray();
                    auto const row = listed.at(0).toObject();
                    reportStep("27.cli-create", id.size() == 32 && row.value("folder_id") == id && row.value("agent_created").toBool()
                        && row.value("name") == name && row.value("access") == "read-only" && row.value("tab_count").toInt(-1) == 0
                        && list(space).isEmpty(), QString::fromUtf8(QJsonDocument(created).toJson(QJsonDocument::Compact)));

                    BridgeCliProcess session(env, cli, { "--config", settings.fileName(), "mcp" });
                    auto& mcp = session.process;
                    auto const tool = [&](QString const& method, QJsonObject args, QString* nonce = nullptr) {
                        QJsonObject request { { "jsonrpc", "2.0" }, { "id", nextReqId++ }, { "method", "tools/call" },
                            { "params", QJsonObject { { "name", method }, { "arguments", args } } } };
                        mcp.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
                        waitUntil([&] { return mcp.canReadLine(); }, 5000);
                        auto const blocks = QJsonDocument::fromJson(mcp.readLine()).object().value("result").toObject().value("content").toArray();
                        auto const lines = blocks.at(1).toObject().value("text").toString().split('\n');
                        auto const prefix = QStringLiteral("<<<RAVEL_UNTRUSTED_");
                        auto const token = lines.value(0).mid(prefix.size());
                        if (blocks.size() != 2 || !blocks.at(0).toObject().value("text").toString().contains("UNTRUSTED")
                            || lines.size() != 3 || !lines.first().startsWith(prefix) || token.size() != 32
                            || lines.last() != "RAVEL_UNTRUSTED_" + token + ">>>")
                            return QJsonObject {};
                        if (nonce)
                            *nonce = token;
                        return QJsonDocument::fromJson(lines[1].toUtf8()).object();
                    };
                    QString first;
                    QString second;
                    auto const other = tool("ravel_create_folder", { { "name", name } }, &first).value("folder_id").toString();
                    auto const own = tool("ravel_list_folders", {}, &second).value("folders").toArray();
                    auto const refused = tool("ravel_open", { { "folder_id", id }, { "url", agentAppUrl } });
                    int inserted = 0;
                    QString firstFolder;
                    auto const watch = QObject::connect(tabMgr, &QAbstractItemModel::rowsInserted, tabMgr,
                        [&](QModelIndex const&, int firstRow, int lastRow) {
                            for (int i = firstRow; i <= lastRow; ++i) {
                                auto const& tab = tabMgr->tabs().at(i);
                                if (!tab.agentOpened)
                                    continue;
                                ++inserted;
                                if (tab.isPinned)
                                    firstFolder = tabMgr->automationFolderHandle(tab.groupId, tab.researchJob);
                            }
                        });
                    // Reading the login fixture requests human attention and
                    // pauses the page. Check ordinary reads on a plain page first.
                    auto const opened = run({ "open", baseUrl + "/agent-split", "--folder", id });
                    QObject::disconnect(watch);
                    auto const handle = opened.value("tab_id").toInt(-1);
                    int internal = -1;
                    for (auto const& tab : tabMgr->tabs()) {
                        if (tab.automationHandle == handle && tab.isPinned && tab.agentOpened && !tab.groupId.isEmpty()
                            && tabMgr->ownsResearchFolder(tab.groupId, tab.researchJob))
                            internal = tab.id;
                    }
                    bool const parked = handle >= 1100000000 && internal > 0
                        && tabMgr->isTabUnloaded(internal) && !tabMgr->webViewForTab(internal);
                    auto const tabs = run({ "tabs", "--space", space }).value("tabs").toArray();
                    bool linked = false;
                    for (auto const& tab : tabs)
                        linked |= tab.toObject().value("folder_id") == id && tab.toObject().value("tab_id").toInt(-1) == handle
                            && tab.toObject().value("ready").toBool() && !tab.toObject().value("auto_wake").toBool(true);
                    bool const read = parked && run({ "read", "--tab", QString::number(handle) }).value("ok").toBool();
                    bool const ready = read && waitTabReady(internal, "/agent-split");
                    auto const after = run({ "folder", "list" });
                    auto const updated = after.value("folders").toArray().at(0).toObject();
                    reportStep("27.cli-open-and-read", parked && ready && linked && read && opened.value("folder_id") == id
                        && inserted == 1 && firstFolder == id && updated.value("folder_id") == id && updated.value("tab_count").toInt(-1) == 1,
                        QStringLiteral("parked=%1 ready=%2 linked=%3 read=%4 inserted=%5 pinned=%6 returned=%7 listed=%8 count=%9 reason=%10")
                            .arg(parked).arg(ready).arg(linked).arg(read).arg(inserted).arg(firstFolder == id).arg(opened.value("folder_id") == id)
                            .arg(updated.value("folder_id") == id).arg(updated.value("tab_count").toInt(-1)).arg(after.value("reason").toString()));
                    auto const otherTabs = tool("ravel_list_tabs", {}).value("tabs").toArray();
                    bool isolated = true;
                    for (auto const& t : otherTabs)
                        isolated &= t.toObject().value("folder_id") != id && t.toObject().value("tab_id") != handle;
                    reportStep("27.parallel-jobs-and-fences", other.size() == 32 && other != id && !first.isEmpty() && !second.isEmpty()
                        && first != second && own.size() == 1 && own.at(0).toObject().value("folder_id") == other
                        && own.at(0).toObject().value("name") == name && refused.value("reason") == "folder_unavailable" && isolated
                        && !run({ "open", agentAppUrl, "--folder", other }).value("ok").toBool()
                        && !sendAutomationJson({ { "type", "read" }, { "auth", true }, { "tab_id", handle } }).value("ok").toBool(),
                        QStringLiteral("own=%1 refusal=%2 isolated=%3").arg(own.size()).arg(refused.value("reason").toString()).arg(isolated));
                    auto const next = agentAppUrl + "?research";
                    auto const moved = run({ "navigate", "--tab", QString::number(handle), next });
                    bool const reached = moved.value("ok").toBool() && waitTabReady(internal, "/agent-app?research");
                    reportStep("27.research-navigation", reached
                        && !run({ "navigate", "--tab", QString::number(handle), "https://wrong.invalid/" }).value("ok").toBool()
                        && !sendAutomationJson({ { "type", "navigate" }, { "tab_id", handle }, { "url", agentAppUrl } }).value("ok").toBool(),
                        QStringLiteral("reached=%1 reason=%2").arg(reached).arg(moved.value("reason").toString()));
                    bool const loginRead = reached && run({ "read", "--tab", QString::number(handle) }).value("ok").toBool();
                    bool const paused = loginRead && waitUntil([&] { return tabMgr->isTabAgentPaused(internal); }, 2000);
                    auto const filtered = run({ "folders" }).value("folders").toArray().at(0).toObject();
                    reportStep("27.login-pauses-research", paused && filtered.value("folder_id") == id
                        && filtered.value("tab_count").toInt(-1) == 0
                        && !run({ "navigate", "--tab", QString::number(handle), agentAppUrl }).value("ok").toBool(),
                        QStringLiteral("read=%1 paused=%2 count=%3").arg(loginRead).arg(paused).arg(filtered.value("tab_count").toInt(-1)));
                    auto const starts = verifyPeekHttpServer.redirectStarts.load();
                    auto const trap = tool("ravel_open", { { "folder_id", other }, { "url", baseUrl + "/prewire-redirect" },
                        { "mode", "interactive" } });
                    bool const requested = trap.value("ok").toBool()
                        && waitUntil([&] { return verifyPeekHttpServer.redirectStarts.load() == starts + 1; }, 8000);
                    waitUntil([] { return false; }, 350);
                    int secondTab = -1;
                    for (auto const& tab : tabMgr->tabs()) {
                        if (tab.automationHandle == trap.value("tab_id").toInt(-1) && tab.isPinned && tab.agentOpened)
                            secondTab = tab.id;
                    }
                    reportStep("27.mcp-folder-redirect", requested && secondTab > 0 && trap.value("folder_id") == other
                        && !verifyPeekHttpServer.forbiddenHits.load() && !verifyPeekHttpServer.forbiddenCookies.load(),
                        QStringLiteral("requested=%1 created=%2 hits=%3 reason=%4").arg(requested).arg(secondTab > 0)
                            .arg(verifyPeekHttpServer.forbiddenHits.load()).arg(trap.value("reason").toString()));
                    mcp.closeWriteChannel();
                    waitUntil([&] { return mcp.state() == QProcess::NotRunning; }, 3000);
                    if (secondTab > 0) {
                        bool const ended = waitUntil([&] {
                            auto const* tab = tabMgr->tabById(secondTab);
                            return tab && !tab->researchJob && tab->isPinned && tab->automationUserOnly;
                        }, 3000);
                        reportStep("27.job-exit", ended && !open(other, agentAppUrl).value("ok").toBool(), {});
                        tabMgr->closeTab(secondTab);
                    }
                    if (internal > 0)
                        tabMgr->closeTab(internal);

                    auto const local = create(name, space).value("folder_id").toString();
                    auto const count = tabMgr->tabs().size();
                    bool blocked = local.size() == 32 && !open(id, agentAppUrl).value("ok").toBool()
                        && !open(QString(32, 'a'), agentAppUrl).value("ok").toBool()
                        && !sendAutomationJson({ { "type", "open_folder_tab" }, { "url", agentAppUrl }, { "space", personalId },
                            { "folder_id", local } }).value("ok").toBool()
                        && !sendAutomationJson({ { "type", "open_tab" }, { "url", agentAppUrl }, { "folder_id", local } }).value("ok").toBool();
                    for (auto const address : { "file:///etc/hosts", "data:text/plain,local", "https://wrong.invalid/", "http://192.168.1.10/" })
                        blocked &= !open(local, address).value("ok").toBool();
                    reportStep("27.no-loose-open", blocked && count == tabMgr->tabs().size(), {});
                    bool capped = true;
                    for (int n = 3; n < 20; ++n)
                        capped &= create(name, space).value("ok").toBool();
                    reportStep("27.folder-cap", capped && !create(name, space).value("ok").toBool() && list(space).size() == 18, {});
                    config->setSpaceAutomationTrust(space, "off");
                    config->setSpaceAutomationTrust(space, "full-control");
                    reportStep("27.revoked-folder", list(space).isEmpty() && !open(local, agentAppUrl).value("ok").toBool()
                        && !run({ "open", agentAppUrl, "--folder", id }).value("ok").toBool(), {});

                    // A human folder is never a destination by name or internal ID.
                    // Only a live Full grant plus independent Space open rights can admit a fresh page.
                    tabMgr->switchWorkspace(space);
                    int const human = tabMgr->createTab(agentAppUrl, true);
                    auto const group = tabMgr->addTabToNewGroup(human, "Personal");
                    auto const target = "folder:" + group;
                    bool const loaded = waitTabReady(human, "/agent-app");
                    bool const protectedFolder = list(space).isEmpty() && !open(group, agentAppUrl).value("ok").toBool();
                    bool const granted = tabMgr->grantAutomation(target, "full-control", "5m");
                    auto const shared = list(space).at(0).toObject().value("folder_id").toString();
                    auto const added = open(shared, agentAppUrl);
                    int addedId = -1;
                    for (auto const& tab : tabMgr->tabs()) {
                        if (tab.groupId == group && tab.id != human && tab.isPinned && tab.agentOpened)
                            addedId = tab.id;
                    }
                    bool const readyShared = addedId > 0 && waitTabReady(addedId, "/agent-app");
                    int const members = list(space).at(0).toObject().value("tab_count").toInt(-1);
                    bool const admitted = readyShared && members == 2;
                    bool const stopped = tabMgr->manageAutomation(target, "stop",
                        tabMgr->automationSummary(target).value("generation").toULongLong());
                    reportStep("27.shared-full-open", loaded && protectedFolder && granted && shared.size() == 32
                        && added.value("ok").toBool() && admitted && stopped && list(space).isEmpty()
                        && !open(shared, agentAppUrl).value("ok").toBool(),
                        QStringLiteral("loaded=%1 protected=%2 granted=%3 created=%4 ready=%5 count=%6 stopped=%7 ok=%8 result=%9").arg(loaded)
                            .arg(protectedFolder).arg(granted).arg(addedId > 0).arg(readyShared).arg(members).arg(stopped)
                            .arg(added.value("ok").toBool()).arg(added.value("reason").toString()));
                    if (addedId > 0)
                        tabMgr->closeTab(addedId);
                    tabMgr->closeTab(human);
                    tabMgr->switchWorkspace(personalId);
                }

                for (char const* ending : { "finished", "disconnected", "crashed" })
                    verifyLeftBehind(QString::fromLatin1(ending));
                verifyFolderHonesty();
                verifyLimitsAfterResume();
                verifyResearch();
                // Check 7: Disable automation -> socket unlinked, 0 QML warnings, 0 pending/busy ops, real XDG/runtime untouched
                config->setAutomationEnabled(false);
                config->flushPendingWrites();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                bool const socketCleanedUp = !automationServer.isListening() && !QFileInfo::exists(activeAutomationSocketPath);
                bool const zeroPendingAndBusy = (agentBridgeService.pendingOpCount() == 0) && (agentBridgeService.busyTabCount() == 0);
                bool const haloHiddenAfterDisable = !autoHalo || !autoHalo->isVisible();
                std::function<bool(QQuickItem*)> anyVisibleLeftMarker = [&](QQuickItem* item) -> bool {
                    if (!item)
                        return false;
                    if (item->objectName().startsWith(QStringLiteral("tabLeftForYouMarker_")) && item->isVisible())
                        return true;
                    for (QQuickItem* child : item->childItems()) {
                        if (anyVisibleLeftMarker(child))
                            return true;
                    }
                    return false;
                };
                bool const leftMarkersHiddenAfterDisable = !rootContentItem || !anyVisibleLeftMarker(rootContentItem);

                bool const cfgUntouched = ctx.snapshots.ravelConfigDir.isUntouched();
                bool const stateUntouched = ctx.snapshots.ravelStateDir.isUntouched();
                bool const runtimeUntouched = ctx.snapshots.ravelRuntimeDir.isUntouched();
                bool const check7Ok = socketCleanedUp && zeroPendingAndBusy && haloHiddenAfterDisable
                    && leftMarkersHiddenAfterDisable
                    && qmlWarnings.isEmpty() && cfgUntouched && stateUntouched && runtimeUntouched;
                reportStep(
                    QStringLiteral("7.warnings-isolation-and-cleanup"),
                    check7Ok,
                    QStringLiteral("sockUnlinked=%1 pending=%2 busy=%3 haloHidden=%4 leftHidden=%5 qmlWarnings=%6 cfgUntouched=%7 stateUntouched=%8 rtUntouched=%9")
                        .arg(socketCleanedUp ? "true" : "false")
                        .arg(agentBridgeService.pendingOpCount())
                        .arg(agentBridgeService.busyTabCount())
                        .arg(haloHiddenAfterDisable ? "true" : "false")
                        .arg(leftMarkersHiddenAfterDisable ? "true" : "false")
                        .arg(qmlWarnings.size())
                        .arg(cfgUntouched ? "true" : "false")
                        .arg(stateUntouched ? "true" : "false")
                        .arg(runtimeUntouched ? "true" : "false"));

                if (abFailures > 0) {
                    std::cerr << "ravel-shell: verify-agent-bridge FAILED (" << abFailures << " check(s) failed)\n";
                    QCoreApplication::exit(1);
                } else {
                    std::cout << "ravel-shell: verify-agent-bridge OK ("
                              << abPassed << "/" << (abPassed + abFailures)
                              << " checks passed, warnings=0)\n" << std::flush;
                    QCoreApplication::exit(0);
                }
    });
    return true;
}

} // namespace Ravel

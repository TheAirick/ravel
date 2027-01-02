#include "automation/AgentActivity.h"
#include "automation/AgentBridgeService.h"
#include "automation/AuthReadService.h"
#include "config/HostEnvironment.h"
#include "config/RavelConfig.h"
#include "engine/ContentBlockerBridge.h"
#include "engine/RavelWebViewItem.h"
#include "model/TabManager.h"

#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QScopedValueRollback>
#include <QTimer>
#include <QUrl>

namespace Ravel {
namespace {

using Binding = ResearchStore::Binding;
using Callback = AgentBridgeBackend::CompletionCallback;
using Worker = HostEnvironment::SignedOutWorker;
using Access = TabManager::AutomationAccess;

QJsonObject denied(QString reason = "unavailable")
{
    QJsonObject result { { "ok", false }, { "status", "denied" }, { "reason", reason } };
    if (reason == "rate_limited")
        result.insert("retry_after_ms", 60000);
    return result;
}

bool fields(QJsonObject const& obj, QSet<QString> const& allowed)
{
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        if (!allowed.contains(it.key()) || it.value().isNull())
            return false;
    }
    return true;
}

bool token(QString const& value)
{
    static QRegularExpression const pattern("\\A[0-9a-f]{32}\\z");
    return pattern.match(value).hasMatch();
}

int handleOf(QJsonValue const& value)
{
    auto const text = value.toString();
    int const id = text.toInt();
    return id > 0 && QString::number(id) == text ? id : -1;
}

TabEntry const* resolve(TabManager* tabs, QObject* job, int handle)
{
    if (!tabs || handle < 1 || !automationJobAlive(job))
        return nullptr;
    for (auto const& tab : tabs->tabs()) {
        int const key = tabs->automationRestricted(tab.id) ? tab.automationHandle : tab.id;
        if (key == handle && !tab.agentPaused && !tab.agentTakenOver && !tab.leftForUser
            && tab.internalPage.isEmpty() && (!tab.researchJob || tab.researchJob == job)
            && tabs->effectiveTabAutomationPolicy(tab.id, job) != Access::Denied)
            return tabs->tabById(tab.id);
    }
    return nullptr;
}

bool owned(TabManager* tabs, TabEntry const& tab, QObject* job)
{
    return job && tab.agentOpened && tab.researchJob == job && tabs->isAutomationWorkspace(tab.workspaceId)
        && tabs->ownsResearchFolder(tab.groupId, job) && !tab.isEssential && tab.splitGroupId.isEmpty()
        && tab.stackId.isEmpty() && tab.internalPage.isEmpty() && !tab.inMiniRavel && !tab.miniRavelLink
        && !tab.isActive && !tab.agentBusy && tab.agentAttention.isEmpty() && tab.isMuted
        && !AuthReadPolicy::isLoginOrSsoUrl(tab.url);
}

// What keeps the caller's own tab from being handed to the person right now.
QString pickObstacle(TabEntry const* tab, QObject const* job)
{
    if (!tab || !job || tab->researchJob != job)
        return QStringLiteral("unavailable");
    if (tab->agentPaused)
        return tab->agentPausedForAttention ? QStringLiteral("needs_attention") : QStringLiteral("paused_by_user");
    if (tab->isActive)
        return QStringLiteral("user_active_tab");
    if (tab->agentBusy)
        return QStringLiteral("tab_busy");
    return tab->agentAttention.isEmpty() ? QStringLiteral("unavailable") : QStringLiteral("needs_attention");
}

QJsonObject notReady(RavelWebViewItem const* view)
{
    auto const reason = view && view->crashed() ? QStringLiteral("page_crashed")
        : view && view->openRefused() ? QStringLiteral("domain_not_allowed")
        : view && view->hasTlsOrLoadError() ? QStringLiteral("load_failed") : QStringLiteral("page_not_ready");
    return { { "ok", false }, { "status", "not_ready" }, { "reason", reason } };
}

struct Target {
    Binding binding;
    QString url;
    QString since;
    QString failure;
    int timeout { 15000 };
    std::optional<AgentMode> choice;
    std::optional<ResearchStore::Entry> link;
    int index {};
    bool usedPublicWorker { false };
    bool escalated { false };
    bool research { false };
    qint64 frameStartMs { 0 };
    bool domSettled { false };
    bool sentElsewhere { false };
    bool checkingDomReady { false };
    bool checkingAsyncFrame { false };
    bool frameVerified { false };
};

bool validItem(QJsonObject const& item, bool batch)
{
    if (!fields(item, { "tab_id", "url", "auth", "since", "mode", "read_id", "index", "indexed", "max_chars", "timeout_ms" })
        || (item.contains("since") && !token(item.value("since").toString()))
        || (item.contains("indexed") && item.value("indexed") != true)
        || (item.contains("mode") && !parseAgentMode(item.value("mode").toString())))
        return false;
    int const limit = item.contains("max_chars") ? item.value("max_chars").toInt() : 16000;
    int const timeout = item.contains("timeout_ms") ? item.value("timeout_ms").toInt() : 15000;
    if (limit < 1 || limit > (batch ? 64000 : 524288) || timeout < 1 || timeout > 15000)
        return false;
    if (item.contains("tab_id"))
        return handleOf(item.value("tab_id")) > 0 && !item.contains("url") && !item.contains("auth")
            && !item.contains("read_id") && !item.contains("index");
    if (item.contains("url")) {
        auto const text = item.value("url").toString();
        return !text.isEmpty() && text.toUtf8().size() <= 8192 && item.value("auth").isBool()
            && !item.contains("read_id") && !item.contains("index");
    }
    return batch && !item.contains("auth") && token(item.value("read_id").toString())
        && item.value("index").toInt() > 0 && item.value("index").toInt() <= 256;
}

bool publicTarget(QString const& url)
{
#if RAVEL_BUILD_TESTS
    if (!AuthReadPolicy::publicLightweightFixtureOrigin.isEmpty()
        && AuthReadPolicy::originFromUrl(url) == AuthReadPolicy::publicLightweightFixtureOrigin)
        return true;
#endif
    QString norm, host, message;
    return url.startsWith("https://") && AuthReadPolicy::checkPublicWebUrl(url, norm, host, message) == PublicWebCheck::Ok;
}

bool isSignedInAllowedDomain(RavelConfig const* cfg, QString const& space, QString const& url)
{
    if (!cfg)
        return false;
    QString const logins = cfg->spaceEffectiveLoginsMode(space);
    bool const hasSignedInSession = logins != QStringLiteral("off") && logins != QStringLiteral("sandboxed");
    return hasSignedInSession && !cfg->spaceAutomationMatchingDomain(space, url).isEmpty();
}

// Why a signed-out read may hand over to a real page under Smart. A site's
// rate limit, an unreachable site and a cancelled call gain nothing from one.
bool needsRealPage(QString const& reason)
{
    static QSet<QString> const reasons { "interactive_required", "visibility_unknown", "budget_exceeded", "denied",
        "login_required", "captcha", "captcha_check_failed", "page_empty", "lightweight_unavailable", "unavailable" };
    return reasons.contains(reason);
}

QString actorLabelForTab(TabManager const* tabs, int tabId)
{
    if (tabs) {
        QString const creator = tabs->tabAgentModeInfo(tabId).value(QStringLiteral("creator")).toString().trimmed();
        if (!creator.isEmpty())
            return creator;
    }
    return QStringLiteral("Agent");
}

QString origin(QString const& url)
{
    return AuthReadPolicy::originFromUrl(url);
}

}

// A call owns a single active item. Concurrent calls share the profile's
// scheduler. No per-item queue survives the enclosing request.
class ResearchCall final : public QObject {
public:
    ResearchCall(AgentBridgeService* bridge, Callback done)
        : QObject(bridge)
        , service(bridge)
        , tabs(bridge->m_tabManager)
        , cfg(bridge->m_config)
        , revision(cfg->automationRevision())
        , callback(std::move(done))
    {
        connect(client, &QObject::destroyed, this, [this] { stop(); });
        connect(job, &QObject::destroyed, this, [this] { finish(denied()); });
        connect(cfg, &RavelConfig::configChanged, this, [this] {
            if (!valid())
                finish(denied());
        });
        timer.setSingleShot(true);
        connect(&timer, &QTimer::timeout, this, [this] { complete(denied("timeout")); });
    }
    ~ResearchCall() override
    {
        if (service && presenting) {
            service->m_presenting.remove(presenting);
            presenting = nullptr;
        }
    }

    void begin(QJsonObject command);

private:
    QPointer<AgentBridgeService> service;
    QPointer<TabManager> tabs;
    QPointer<RavelConfig> cfg;
    int revision;
    Callback callback;
    QPointer<QObject> job { automationJob };
    QPointer<QObject> client { automationClient };
    QPointer<QObject> itemScope;
    QPointer<Worker> worker;
    ResearchStore::Lease lease;
    QTimer timer;
    QString operation;
    QString space;
    QString name;
    QList<Target> targets;
    QJsonArray results;
    QList<std::function<bool()>> guards;
    QList<Binding> picks;
    qint64 deadline { ResearchStore::now() + 30000 };
    qint64 itemDeadline {};
    int position {};
    bool done {};
    QObject* presenting { nullptr };

    bool valid() const
    {
        return !done && service && tabs && cfg && client && automationJobAlive(job)
            && cfg->automationEnabled() && cfg->lastConfigValid() && revision == cfg->automationRevision();
    }
    bool live(int seq) const { return !done && seq == position && itemScope; }
    Target& current() { return targets[position]; }
    TabEntry const* member(Binding const& b, bool checkDocument = true) const
    {
        auto* t = resolve(tabs, job, b.handle);
        return t && t->id == b.tab && t->workspaceId == b.space && t->automationGeneration == b.grant
                && (!checkDocument || t->automationDocument == b.document)
                && "live:" + service->effectiveTabLoginsMode(t->id, b.space) == b.login
            ? t : nullptr;
    }
    void stopItem();
    void stop();
    void finish(QJsonObject);
    QSet<int> handOffPicks(QJsonObject& response);
    void next();
    void complete(QJsonObject);
    void startItem();
    void readTab();
    void readPublic();
    void readLive();
    void signedOutFailed(QString const& reason);
    void extracted(QJsonObject);
    void recordSignedOut(QString const& action, TabEntry const&);
    void navigate(QString const&);
    void present();
    void frame();
};

void ResearchCall::begin(QJsonObject command)
{
    auto invalid = [] { return denied("invalid_request"); };
    if (!valid())
        return finish(denied());
    command.remove("type");
    operation = command.take("operation").toString();
    if (operation == "capabilities" && command.isEmpty())
        return finish({ { "ok", true }, { "status", "ok" }, { "agent_mode_v1", true },
            { "authenticated_lightweight", false }, { "max_batch", 4 }, { "max_picks", 3 } });
    auto const requested = command.take("space");
    QString const query = requested.toString();
    if (!requested.isUndefined() && (query.trimmed().isEmpty() || query != query.trimmed() || query.size() > 256))
        return finish(invalid());
    if (!query.isEmpty() && service->resolveCommandSpace(*cfg, query, space, name))
        return finish(denied());
    if (operation == "open") {
        if (!fields(command, { "folder_id", "url", "mode" }) || !token(command.value("folder_id").toString())
            || !parseAgentMode(command.value("mode").toString()) || command.value("url").toString().isEmpty())
            return finish(invalid());
        command.insert("_mode", command.take("mode"));
        if (!space.isEmpty())
            command.insert("space", space);
        service->handleCommand("open_folder_tab", command, [self = QPointer(this)](QJsonObject result) {
            if (!self)
                return;
            if (!self->valid()) {
                self->finish(denied());
                return;
            }
            if (auto* t = resolve(self->tabs, self->job, result.value("tab_id").toInt()); t && t->agentPage) {
                result.insert("mode", agentModeName(t->agentPage->backing));
                result.insert("preference", agentModeName(self->tabs->resolvedAgentMode(t->id)));
            }
            self->finish(result);
        });
        return;
    }
    bool const batch = operation == "read_batch";
    QJsonArray items;
    if (operation == "read") {
        if (!fields(command, { "item" }) || !command.value("item").isObject())
            return finish(invalid());
        items.append(command.value("item"));
    } else if (batch) {
        items = command.value("items").toArray();
        if (space.isEmpty() || !fields(command, { "items" }) || items.isEmpty() || items.size() > 4)
            return finish(invalid());
    } else if (operation == "present") {
        auto const ids = command.value("tab_ids").toArray();
        if (!query.isEmpty() || !fields(command, { "tab_ids" }) || ids.isEmpty() || ids.size() > 3)
            return finish(invalid());
        for (auto const& id : ids)
            items.append(QJsonObject { { "tab_id", id } });
    } else if (operation == "follow") {
        if (!fields(command, { "tab_id", "read_id", "index" }) || !token(command.value("read_id").toString())
            || command.value("index").toInt() <= 0 || command.value("index").toInt() > 256)
            return finish(invalid());
        items.append(QJsonObject { { "tab_id", command.value("tab_id") } });
    } else {
        return finish(invalid());
    }
    QSet<QString> seen;
    QString context;
    int batchKind = -1; // 0 = tab_id, 1 = url+auth:true, 2 = url+auth:false
    for (auto const& raw : items) {
        auto const item = raw.toObject();
        if (!validItem(item, batch))
            return finish(invalid());
        if (batch && !item.contains("read_id")) {
            int const kind = item.contains("tab_id") ? 0 : (item.value("auth").toBool() ? 1 : 2);
            if (batchKind != -1 && batchKind != kind)
                return finish(invalid());
            batchKind = kind;
        }
        Target target;
        auto& b = target.binding;
        b.job = job;
        b.policy = revision;
        b.limit = item.value("max_chars").toInt(16000);
        target.timeout = operation == "present" ? 25000 : item.value("timeout_ms").toInt(15000);
        target.since = item.value("since").toString();
        target.choice = parseAgentMode(item.value("mode").toString());
        auto link = operation == "follow" ? command : item;
        if (link.contains("read_id")) {
            target.link = service->m_research.lookup(job, link.value("read_id").toString(), ResearchStore::now());
            target.index = link.value("index").toInt() - 1;
            if (!target.link || target.link->binding.policy != revision) {
                if (!batch)
                    return finish(denied());
                target.link.reset();
                target.failure = "unavailable";
            }
        }
        if (item.contains("tab_id")) {
            b.handle = handleOf(item.value("tab_id"));
            b.source = "tab:" + QString::number(b.handle);
            auto const* t = resolve(tabs, job, b.handle);
            if (!t) {
                target.failure = "unavailable";
            } else {
                if (space.isEmpty()) {
                    space = t->workspaceId;
                    auto const* ws = tabs->workspaceById(space);
                    name = ws ? ws->name : QString();
                }
                if (t->workspaceId != space) {
                    if (!batch)
                        return finish(denied());
                    target.failure = "unavailable";
                } else {
                    b.tab = t->id;
                    b.grant = t->automationGeneration;
                    b.document = t->automationDocument;
                    b.login = "live:" + service->effectiveTabLoginsMode(t->id, space);
                    target.url = t->url;
                    if (target.link) {
                        auto const& old = target.link->binding;
                        if (old.tab != b.tab || old.handle != b.handle || old.space != space || old.login != b.login)
                            return finish(denied());
                        if (!target.link->current || old.document != b.document || old.grant != b.grant)
                            return finish(denied("stale_read"));
                        b.limit = old.limit;
                    }
                }
            }
        } else {
            if (space.isEmpty())
                return finish(invalid());
            if (item.contains("read_id")) {
                b.source = "link:" + item.value("read_id").toString() + ":" + QString::number(item.value("index").toInt());
                if (target.link) {
                    auto const& entry = *target.link;
                    if (entry.binding.space != space || entry.binding.tab != -1) {
                        if (!batch)
                            return finish(denied());
                        target.link.reset();
                        target.failure = "unavailable";
                    } else if (!entry.current || target.index < 0 || target.index >= entry.destinations.size()) {
                        if (!batch)
                            return finish(denied("stale_read"));
                        target.link.reset();
                        target.failure = "stale_read";
                    } else {
                        b.login = entry.binding.login;
                        if (batch) {
                            int const linkKind = b.login == "public" ? 2 : 1;
                            if (batchKind != -1 && batchKind != linkKind)
                                return finish(invalid());
                            batchKind = linkKind;
                        }
                        target.url = entry.destinations[target.index];
                        if (!target.choice)
                            target.choice = parseAgentMode(entry.binding.preference);
                    }
                }
            } else {
                target.url = item.value("url").toString();
                b.login = item.value("auth").toBool() ? "auth:" + cfg->spaceEffectiveLoginsMode(space) : QString("public");
            }
            if (target.failure.isEmpty()) {
                QUrl const url(target.url, QUrl::StrictMode);
                if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty()
                    || (url.scheme() != "https" && url.scheme() != "http"))
                    return finish(invalid());
                b.source = "url:" + QString::fromUtf8(url.toEncoded());
            }
        }
        b.space = space;
        if (!b.login.isEmpty()) {
            if (!context.isEmpty() && context != b.login)
                return finish(invalid());
            context = b.login;
        }
        if (seen.contains(b.source))
            return finish(invalid());
        seen.insert(b.source);
        targets.append(target);
    }
    if (operation == "present") {
        QObject* const key = job.data();
        if (service->m_presenting.contains(key))
            return finish(denied("busy"));
        service->m_presenting.insert(key);
        presenting = key;
    } else if (!service->m_research.reserve(job, space, targets.size(), ResearchStore::now())) {
        return finish(denied("rate_limited"));
    }
    next();
}

void ResearchCall::stopItem()
{
    timer.stop();
    if (worker) {
        auto* p = worker.data();
        worker.clear();
        p->disconnect(this);
        if (p->state() != Worker::NotRunning)
            p->kill();
        p->deleteLater();
    }
    if (service)
        service->m_research.release(&lease);
    auto* scope = itemScope.data();
    itemScope.clear();
    delete scope;
}

void ResearchCall::stop()
{
    if (done)
        return;
    done = true;
    stopItem();
    if (service && presenting) {
        service->m_presenting.remove(presenting);
        presenting = nullptr;
    }
    deleteLater();
}

void ResearchCall::finish(QJsonObject response)
{
    if (done)
        return;
    bool allowed = valid();
    for (auto const& check : guards)
        allowed &= check();
    if (!allowed) {
        response = denied();
        picks.clear();
    }
    response.insert("type", "agent_mode_v1");
    QScopedValueRollback scope(automationJob, job);
    stop();
    // Nobody would hear that the tabs changed hands. They stay the assistant's
    // until its process ends, and go to the person then.
    if (!client)
        return;
    QScopedValueRollback delivery(automationReleasedHandles, picks.isEmpty() ? QSet<int> {} : handOffPicks(response));
    callback(response);
}

// The person gets the tabs first. The assistant then hears what happened to each
// one, and never that a tab is ready when it is not.
QSet<int> ResearchCall::handOffPicks(QJsonObject& response)
{
    QSet<int> handed;
    QString folderId;
    QString folderName;
    int firstReady = -1;
    auto items = response.value("items").toArray();
    for (auto const& b : picks) {
        auto const* t = tabs ? tabs->tabById(b.tab) : nullptr;
        QString const group = t ? t->groupId : QString();
        QString reason = pickObstacle(t, job);
        // The last three have a reason of their own, which the hand-off gives.
        bool const ready = t && member(b, false)
            && (owned(tabs, *t, job) || t->isActive || t->agentBusy || !t->agentAttention.isEmpty())
            && tabs->handOffResearchTab(b.tab, job, b.grant, b.document, &reason);
        if (ready) {
            handed.insert(b.handle);
            if (firstReady < 0) {
                firstReady = b.tab;
                folderId = group;
                if (auto const* entry = tabs->groupById(group))
                    folderName = AuthReadPolicy::stripControlChars(entry->name, false).left(120);
            }
            continue;
        }
        for (auto&& item : items) {
            auto const row = item.toObject();
            if (row.value("ok").toBool() && row.value("tab_id").toInt(-1) == b.handle)
                item = QJsonObject { { "ok", false }, { "status", "not_ready" }, { "reason", reason } };
        }
    }
    response.insert("items", items);
    response.insert("ok", !handed.isEmpty());
    response.insert("status", handed.isEmpty() ? "denied" : handed.size() == items.size() ? "ok" : "partial");
    if (handed.size() == 3)
        response.insert("notice", "Three picks ready");
    if (tabs && !handed.isEmpty()) {
        emit tabs->visualPicksReady(static_cast<int>(handed.size()));
        emit tabs->visualPicksNoticeReady(static_cast<int>(handed.size()), folderId, folderName, firstReady);
    }
    return handed;
}

void ResearchCall::next()
{
    if (!valid())
        return finish(denied());
    if (position == targets.size()) {
        if (operation != "read_batch" && operation != "present")
            return finish(results.first().toObject());
        int successes = 0;
        for (auto const& row : results)
            successes += row.toObject().value("ok").toBool();
        return finish({ { "ok", successes > 0 }, { "status", successes == results.size() ? "ok" : successes ? "partial" : "denied" },
            { "items", results } });
    }
    itemScope = new QObject(this);
    auto& target = current();
    auto const now = ResearchStore::now();
    itemDeadline = std::min(deadline, now + target.timeout);
    if (now < 0 || now >= deadline)
        return complete(denied("timeout"));
    timer.start(static_cast<int>(itemDeadline - now));
    QScopedValueRollback jobScope(automationJob, job);
    QScopedValueRollback clientScope(automationClient, itemScope);
    if (!target.failure.isEmpty())
        return complete(denied(target.failure));
    if (operation == "present")
        return present();
    startItem();
}

void ResearchCall::startItem()
{
    auto& target = current();
    auto& b = target.binding;
    QScopedValueRollback jobScope(automationJob, job);
    QScopedValueRollback clientScope(automationClient, itemScope);
    if (!service->m_research.start(&lease, job, origin(target.url))) {
        // Two sleeping tabs on one site take turns. Only a folder's own pages
        // are told to come back later.
        auto const* tab = b.tab > 0 ? tabs->tabById(b.tab) : nullptr;
        if (tab && !tab->researchJob && timer.remainingTime() > 1000) {
            QTimer::singleShot(100, itemScope, [this] { startItem(); });
            return;
        }
        return complete(denied("rate_limited"));
    }
    if (b.tab > 0)
        return readTab();
    if (cfg->spaceAutomationTrust(space) == "off" || cfg->spaceSharedOnly(space)
        || (tabs->isAutomationWorkspace(space) && !cfg->automationSpaceEnabled()))
        return complete(denied());
    AgentMode const ceiling = tabs->resolvedFolderAgentMode(space, {});
    if (target.choice && TabManager::agentModeMaxBackingRank(*target.choice) > TabManager::agentModeMaxBackingRank(ceiling))
        return complete(denied("mode_not_allowed"));
    auto mode = target.choice.value_or(ceiling);
    b.preference = agentModeName(mode);
    if (b.login == "public")
        return readPublic();
    if (mode == AgentMode::Lightweight || mode == AgentMode::Smart)
        return complete(denied("lightweight_unavailable"));
    if (!service->m_authReads || mode != AgentMode::Interactive || b.login != "auth:" + cfg->spaceEffectiveLoginsMode(space))
        return complete(denied());
    AuthReadRequestParams params;
    params.space = space;
    params.url = target.url;
    params.maxChars = b.limit;
    params.timeoutMs = timer.remainingTime();
    params.indexed = true;
    service->m_authReads->startAuthRead(params, [self = QPointer(this), seq = position](QJsonObject response) {
        if (self && self->live(seq))
            self->extracted(response);
    });
}

void ResearchCall::complete(QJsonObject result)
{
    if (!itemScope || done)
        return;
    if (!valid())
        return finish(denied());
    auto const now = ResearchStore::now();
    if (now < 0 || now >= itemDeadline)
        result = denied("timeout");
    if (result.value("ok").toBool()) {
        QScopedValueRollback scope(automationJob, job);
        QJsonObject guarded = result;
        guarded.insert("type", "agent_mode_v1");
        if (auto guard = service->deliveryGuard(guarded))
            guards.append(std::move(guard));
        auto const binding = current().binding;
        if (binding.tab > 0) {
            guards.append([this, binding] {
                auto const* t = member(binding);
                return t && !t->agentPaused && !t->agentTakenOver
                    && service->isTabAuthAllowed(binding.tab, binding.space);
            });
        }
    }
    auto const completedTabId = current().binding.tab;
    results.append(result);
    ++position;
    stopItem();
    if (completedTabId > 0) {
        bool moreForTab = false;
        for (int i = position; i < targets.size(); ++i) {
            if (targets.at(i).binding.tab == completedTabId) {
                moreForTab = true;
                break;
            }
        }
        if (!moreForTab)
            tabs->trimSharedActivity(completedTabId, job, 2500);
    }
    if (!done)
        next();
}

void ResearchCall::readTab()
{
    auto& target = current();
    auto& b = target.binding;
    auto const* tab = member(b);
    if (!tab || tab->agentBusy || !service->isTabAuthAllowed(b.tab, space))
        return complete(denied());
    bool const research = tab->agentOpened && tab->researchJob == job && tabs->ownsResearchFolder(tab->groupId, job)
        && tabs->isAutomationWorkspace(space);
    target.research = research;
    AgentMode const ceiling = tabs->resolvedAgentMode(b.tab);
    if (target.choice && TabManager::agentModeMaxBackingRank(*target.choice) > TabManager::agentModeMaxBackingRank(ceiling))
        return complete(denied("mode_not_allowed"));
    if (research && !tabs->prepareAgentMode(b.tab, job, target.choice))
        return complete(denied());
    auto const mode = target.choice.value_or(ceiling);
    b.preference = agentModeName(research ? mode : ceiling);
    if (target.link && (target.link->binding.preference != b.preference || target.index >= target.link->destinations.size()))
        return complete(denied("stale_read"));
    bool const sleeping = !tab->isLoaded;
    if (!research) {
        // A person's own sleeping tab is never used unless they shared it.
        bool const mayWake = !tabs->sharedAutomationOrigin(b.tab, b.grant).isEmpty()
            || tab->agentOpened || tabs->isAutomationWorkspace(space);
        if (!tabs->isTabAwake(b.tab) && (!mayWake || (!sleeping && tab->webView && tab->webView->crashed())))
            return complete(denied());
        // An open page has that Space's logins. Never pass it off as signed out.
        if (!sleeping && mode == AgentMode::Lightweight && target.choice)
            return complete(denied("lightweight_unavailable"));
    }
    bool const parked = sleeping && (!research || (tab->agentPage && tab->agentPage->backing == AgentMode::Lightweight));
    if (parked && (mode == AgentMode::Lightweight || mode == AgentMode::Smart)) {
        bool signedOut = service->canReadSignedOut(*tab);
        if (signedOut && !research)
            signedOut = AuthReadPolicy::evaluateLiveTabPolicy(cfg, true, space, name, tab->url, false, false,
                AuthReadPolicy::LiveHostCheck::Syntactic, tabs->sharedAutomationOrigin(b.tab, b.grant)).allowed;
        if (signedOut) {
            tabs->noteSharedActivity(b.tab, job);
            tabs->setTabAgentActivityStatus(b.tab, QStringLiteral("%1 is reading").arg(actorLabelForTab(tabs, b.tab)));
            target.url = tab->url;
            target.usedPublicWorker = true;
            return readPublic();
        }
    }
    if (mode == AgentMode::Lightweight && (research || sleeping))
        return complete(denied("lightweight_unavailable"));
    readLive();
}

// The page itself, awake already or woken as far as its mode allows.
void ResearchCall::readLive()
{
    auto& target = current();
    auto& b = target.binding;
    auto const* tab = member(b);
    if (!tab || tab->agentBusy || !service->isTabAuthAllowed(b.tab, space))
        return complete(denied());
    auto const mode = target.choice.value_or(tabs->resolvedAgentMode(b.tab));
    if (target.research && (tab->agentPage->backing == AgentMode::Lightweight || mode == AgentMode::Visual)) {
        if (!tab->isLoaded && service->checkAgentOpenCaps(space, name))
            return complete(denied("agent_tab_limit"));
        auto const event = mode == AgentMode::Visual
            ? AgentPage::Signal::Watch
            : (mode == AgentMode::Smart ? AgentPage::Signal::ScriptShell : AgentPage::Signal::Read);
        if (tabs->advanceAgentPage(b.tab, job, event, target.choice) == AgentPage::Decision::Stop)
            return complete(denied());
        service->markTabAgentDriven(b.tab);
        if (mode == AgentMode::Smart || mode == AgentMode::Interactive)
            tabs->setTabAgentActivityStatus(b.tab, QStringLiteral("%1 is checking this page").arg(actorLabelForTab(tabs, b.tab)));
    }
    tabs->noteSharedActivity(b.tab, job);
    QScopedValueRollback jobScope(automationJob, job);
    QScopedValueRollback clientScope(automationClient, itemScope);
    QJsonObject cmd { { "tab_id", QString::number(b.handle) }, { "space", space }, { "max_chars", b.limit },
        { "_indexed", true }, { "timeout_ms", std::max(1, timer.remainingTime()) } };
    if (!target.research && target.choice)
        cmd.insert("_mode", agentModeName(*target.choice));
    service->handleCommand("read", cmd, [self = QPointer(this), seq = position](QJsonObject data) {
        if (self && self->live(seq))
            self->extracted(data);
    });
}

// Smart reads the page itself once, when the signed-out copy is not enough.
// Lightweight reports why and leaves the tab asleep.
void ResearchCall::signedOutFailed(QString const& reason)
{
    auto& target = current();
    auto const& b = target.binding;
    if (!valid() || ResearchStore::now() >= itemDeadline)
        return complete(denied());
    if (b.tab > 0 && target.usedPublicWorker && !target.escalated && b.preference == QStringLiteral("smart")
        && target.choice.value_or(AgentMode::Smart) == AgentMode::Smart && needsRealPage(reason)) {
        target.escalated = true;
        target.usedPublicWorker = false;
        if (worker) {
            auto* p = worker.data();
            worker.clear();
            p->disconnect(this);
            if (p->state() != Worker::NotRunning)
                p->kill();
            p->deleteLater();
        }
        return readLive();
    }
    if (reason == "login_required" || reason == "captcha")
        return complete({ { "ok", false }, { "status", "needs_attention" }, { "reason", reason } });
    complete(denied(reason));
}

void ResearchCall::readPublic()
{
    auto const& target = current();
    bool const forTab = target.binding.tab > 0;
    if (!forTab && (!cfg->spacePublicWebEffective(space) || ContentBlockerBridge::isStartupPolicyPending()
        || !publicTarget(target.url) || target.binding.preference == "visual"))
        return complete(denied());
    auto* p = new Worker(this);
    worker = p;
    int const seq = position;
    auto drain = [this, p, seq, forTab] {
        while (live(seq) && p->canReadLine()) {
            if (p->bytesAvailable() > 4 * 1024 * 1024) {
                signedOutFailed("budget_exceeded");
                return;
            }
            auto const reply = QJsonDocument::fromJson(p->readLine()).object();
            if (!valid() || ResearchStore::now() >= itemDeadline) {
                complete(denied());
                return;
            }
            if (reply.contains("check") || reply.contains("escalate")) {
                bool permit = false;
                if (!reply.contains("check")) {
                    permit = !forTab && cfg->spacePublicWebEffective(space) && !ContentBlockerBridge::isStartupPolicyPending()
                        && service->m_research.reserve(job, space, 1, ResearchStore::now());
                } else if (QString const url = reply.value("check").toString(); forTab) {
                    auto const* tab = member(current().binding);
                    permit = tab && !tab->isLoaded && !tab->agentPaused && !tab->agentTakenOver
                        && (!current().research || (tab->agentPage && tab->agentPage->backing == AgentMode::Lightweight))
                        && service->isSignedOutAddress(*tab, url);
                } else {
                    permit = cfg->spacePublicWebEffective(space) && !ContentBlockerBridge::isStartupPolicyPending() && publicTarget(url);
                }
                p->write(permit ? "yes\n" : "no\n");
                continue;
            }
            extracted(reply);
            return;
        }
    };
    connect(p, &Worker::errorOccurred, this, [this, seq] {
        if (live(seq))
            signedOutFailed("lightweight_unavailable");
    });
    connect(p, &Worker::readyReadStandardOutput, this, [this, p, drain, seq] {
        if (!live(seq))
            return;
        if (p->bytesAvailable() > 4 * 1024 * 1024)
            return signedOutFailed("budget_exceeded");
        drain();
    });
    connect(p, &Worker::finished, this, [this, p, drain, seq] {
        drain();
        if (live(seq))
            signedOutFailed("unavailable");
    });
    if (forTab && target.binding.preference == "smart") {
        // Leave the page itself enough of the caller's time.
        QTimer::singleShot(std::max(1, timer.remainingTime() / 2), p, [this, p, seq] {
            if (live(seq) && worker == p)
                signedOutFailed("budget_exceeded");
        });
    }
    p->start();
    // For a tab, keep the Rust worker strictly in Lightweight mode so Smart
    // escalation promotes this tab in-shell via advanceAgentPage (never spawning a separate shell).
    QString const workerMode = forTab ? QStringLiteral("lightweight") : target.binding.preference;
    p->write(QJsonDocument(QJsonObject { { "url", target.url }, { "mode", workerMode },
        { "limit", std::min(target.binding.limit, 64000) } }).toJson(QJsonDocument::Compact) + '\n');
}

void ResearchCall::extracted(QJsonObject raw)
{
    auto& target = current();
    auto& b = target.binding;
    if (!valid() || ResearchStore::now() >= itemDeadline)
        return complete(denied());
    if (!raw.value("ok").toBool() || raw.value("status") == "needs_attention") {
        QString const reason = raw.value("reason").toString("unavailable");
        if (b.tab > 0 && target.usedPublicWorker)
            return signedOutFailed(reason);
        if (raw.value("status") == "needs_attention" || reason == "login_required" || reason == "captcha")
            return complete({ { "ok", false }, { "status", "needs_attention" }, { "reason", reason } });
        return complete(denied(reason));
    }
    bool const outside = b.login == "public" || target.usedPublicWorker;
    auto const* tab = b.tab > 0 ? member(b, false) : nullptr;
    if (b.tab > 0) {
        if (!tab || !tab->agentAttention.isEmpty())
            return complete(denied());
        if (target.usedPublicWorker) {
            // Opened by the person meanwhile: Smart reads what they see.
            if (tab->isLoaded && !target.research)
                return signedOutFailed("interactive_required");
            if (tab->isLoaded || (target.research && (!tab->agentPage || tab->agentPage->backing != AgentMode::Lightweight)))
                return complete(denied());
        } else if (!tab->webView || tab->webView->crashed() || tab->webView->isLoading()) {
            return complete(denied());
        }
        if (target.link && tab->automationDocument != b.document)
            return complete(denied("stale_read"));
        b.document = tab->automationDocument;
    }
    auto const data = raw.value("_index").toObject();
    QString const address = outside ? raw.value("final").toString() : data.value("href").toString();
    if (address.isEmpty() || (outside && !publicTarget(address)))
        return complete(denied());
    if (tab && target.usedPublicWorker) {
        // Redirects end where the tab itself may go: signed out, and on the
        // site that was shared.
        auto const shared = tabs->sharedAutomationOrigin(b.tab, b.grant);
        if (AuthReadPolicy::isLoginOrSsoUrl(address))
            return signedOutFailed("login_required");
        if (!service->isSignedOutAddress(*tab, address)
            || (!shared.isEmpty() && !AuthReadPolicy::sameSharedSite(shared, origin(address))))
            return signedOutFailed("denied");
    }
    QJsonObject page = outside ? raw.value("page").toObject() : QJsonObject {};
    QStringList destinations;
    std::optional<qsizetype> linkTableStart;
    if (outside) {
        for (auto const& url : raw.value("targets").toArray())
            destinations.append(url.toString());
        if (destinations.size() != page.value("links").toArray().size())
            return complete(denied());
        if (tab && target.usedPublicWorker && operation != "follow") {
            tabs->updateLightweightTabMetadata(
                b.tab, job, page.value("title").toString(), AuthReadPolicy::sanitizePublicUrl(address));
        }
    } else {
        auto text = raw.value("text").toString();
        if (text.isEmpty())
            return complete(denied("page_empty"));
        // Escape brackets in untrusted page text so malicious page content cannot forge [N] link markers.
        text.replace(QLatin1Char('['), QStringLiteral("\\["));
        text.replace(QLatin1Char(']'), QStringLiteral("\\]"));
        linkTableStart = text.size();
        QString const mode = tab ? (tab->agentPage ? agentModeName(tab->agentPage->backing) : QString("visual")) : QString("interactive");
        QJsonArray links;
        bool omitted = data.value("omitted").toBool();
        for (auto const& value : data.value("anchors").toArray()) {
            auto const anchor = value.toObject();
            auto const url = anchor.value("href").toString();
            auto label = AuthReadPolicy::truncateChars(AuthReadPolicy::stripControlChars(anchor.value("label").toString(), false), 160);
            if (url.toUtf8().size() > 8192 || label.isEmpty() || destinations.contains(url))
                continue;
            label.replace(QLatin1Char('['), QStringLiteral("\\["));
            label.replace(QLatin1Char(']'), QStringLiteral("\\]"));
            auto const shared = tab ? tabs->sharedAutomationOrigin(b.tab, b.grant) : QString();
            auto const policy = tab ? AuthReadPolicy::evaluateLiveTabPolicy(cfg, true, space, name, url, false, false,
                AuthReadPolicy::LiveHostCheck::Syntactic, shared) : AuthReadPolicy::evaluateSpaceReadPolicy(cfg, true, space, name, url);
            if (!policy.allowed)
                continue;
            int const index = destinations.size() + 1;
            auto const line = "\n[" + QString::number(index) + "] " + label;
            if (text.size() + line.size() > b.limit || index > 256) {
                omitted = true;
                break;
            }
            text += line;
            destinations.append(url);
            links.append(QJsonObject { { "index", index }, { "label", label }, { "site", QUrl(url).host() } });
        }
        int const hiddenFiltered = raw.value(QStringLiteral("untrusted")).toObject()
            .value(QStringLiteral("hidden_text_filtered")).toInt(0);
        page = {
            { "title", raw.value("title") },
            { "markdown", text },
            { "links", links },
            { "mode", mode },
            { "truncated", raw.value("truncated").toBool() },
            { "links_truncated", omitted },
            { "untrusted_content", AuthReadPolicy::buildUntrustedMeta(address,
                { QStringLiteral("title"), QStringLiteral("markdown"), QStringLiteral("links") },
                hiddenFiltered) },
        };
    }
    if (operation == "follow") {
        auto const& old = *target.link;
        auto latest = service->m_research.lookup(job, old.readId, ResearchStore::now());
        if (!latest || !latest->current || old.destinations != destinations || old.address != address
            || old.page.value("links") != page.value("links") || old.page.value("mode") != page.value("mode"))
            return complete(denied("stale_read"));
        return navigate(destinations.at(target.index));
    }
    page.insert("url", AuthReadPolicy::sanitizePublicUrl(address));
    page.insert("preference", b.preference);
    page.insert("ok", true);
    page.insert("status", "ok");
    // Uniform serialized item allowance includes escaped page text, metadata
    // and the link table. Never leave references to removed destinations.
    if (operation == "read_batch" && QJsonDocument(page).toJson(QJsonDocument::Compact).size() > 240000) {
        auto text = page.value("markdown").toString();
        page.insert("truncated", true);
        page.insert("links_truncated", true);
        page.insert("links", QJsonArray {});
        destinations.clear();
        if (linkTableStart.has_value()) {
            text.truncate(*linkTableStart);
        } else {
            text.remove(QRegularExpression(QStringLiteral("(?<!\\\\)\\[[1-9][0-9]*\\] ")));
        }
        do {
            auto const end = text.lastIndexOf('\n', text.size() / 2);
            text.truncate(std::max<qsizetype>(0, end));
            page.insert("markdown", text);
        } while (!text.isEmpty() && QJsonDocument(page).toJson(QJsonDocument::Compact).size() > 240000);
        if (QJsonDocument(page).toJson(QJsonDocument::Compact).size() > 240000)
            return complete(denied("budget_exceeded"));
    }
    auto result = service->m_research.publish(b, address, destinations, page, target.since, tab ? "live" : "refetched", ResearchStore::now());
    if (tab) {
        result.insert("tab_id", b.handle);
        if (!target.research && raw.value("woke").toBool())
            result.insert("woke", true);
        // A live read is recorded by the command it runs.
        if (target.usedPublicWorker)
            recordSignedOut(QStringLiteral("read"), *tab);
    }
    complete(result);
}

// The log keeps a site's name only for the person's normal Spaces.
void ResearchCall::recordSignedOut(QString const& action, TabEntry const& tab)
{
    bool const quiet = tabs->isTabSandboxedSession(tab) || tabs->jarForTab(tab) != TabManager::SessionJar::Shared;
    recordAgentActivity(action, current().binding.handle, space,
        quiet ? QString() : QUrl(tab.url).host(), 0, true);
}

void ResearchCall::navigate(QString const& destination)
{
    auto& b = current().binding;
    auto const* t = member(b);
    if (!t || tabs->effectiveTabAutomationPolicy(b.tab, job) == Access::Read)
        return complete(denied());
    bool const research = current().research;
    if (!t->isLoaded && (!research || (t->agentPage && t->agentPage->backing == AgentMode::Lightweight))) {
        auto const dec = AuthReadPolicy::evaluateLiveTabPolicy(cfg, true, space, name, destination, /*requireFullControl=*/false,
            /*agentPaused=*/false, AuthReadPolicy::LiveHostCheck::Resolve, tabs->sharedAutomationOrigin(b.tab, b.grant));
        if (!dec.allowed) {
            if (dec.reason == QStringLiteral("address_check_pending") && timer.remainingTime() >= 200) {
                auto const pendingHosts = AuthReadPolicy::takeHostsAwaitingLookup();
                if (!pendingHosts.isEmpty()) {
                    AuthReadPolicy::resolvePublicWebHostsInBackground(pendingHosts, itemScope, [self = QPointer(this), seq = position, destination] {
                        if (self && self->live(seq))
                            self->navigate(destination);
                    });
                    return;
                }
            }
            return complete(denied());
        }
        QString const normDest = dec.normalizedUrl.isEmpty() ? destination : dec.normalizedUrl;
        auto const mode = tabs->resolvedAgentMode(b.tab);
        bool const signedOut = mode == AgentMode::Smart || mode == AgentMode::Lightweight;
        if (signedOut && tabs->canParkAgentNavigation(b.tab) && service->isSignedOutAddress(*t, normDest)
            && (research || !AuthReadPolicy::isLoginOrSsoUrl(normDest))) {
            if (!tabs->navigateParkedAgentTab(b.tab, job, normDest))
                return complete(denied());
            tabs->noteSharedActivity(b.tab, job);
            if (auto const* updated = tabs->tabById(b.tab)) {
                b.document = updated->automationDocument;
                recordSignedOut(QStringLiteral("navigate"), *updated);
            }
            return complete({ { "ok", true }, { "status", "ok" }, { "tab_id", b.handle }, { "navigated", true },
                { "mode", "lightweight" } });
        }
        if (mode == AgentMode::Lightweight)
            return complete(denied("lightweight_unavailable"));
        if (research) {
            if (service->checkAgentOpenCaps(space, name))
                return complete(denied("agent_tab_limit"));
            if (tabs->advanceAgentPage(b.tab, job, AgentPage::Signal::ScriptShell) == AgentPage::Decision::Stop)
                return complete(denied());
            service->markTabAgentDriven(b.tab);
        }
        t = member(b, false);
        if (!t || !t->webView)
            return complete(denied());
    }
    if (!t->webView)
        return complete(denied());
    QScopedValueRollback jobScope(automationJob, job);
    QScopedValueRollback clientScope(automationClient, itemScope);
    service->handleCommand("navigate", { { "tab_id", QString::number(b.handle) }, { "space", space },
        { "url", destination }, { "_follow", true }, { "timeout_ms", std::max(1, timer.remainingTime()) } },
        [self = QPointer(this), seq = position](QJsonObject result) {
            if (!self || !self->live(seq))
                return;
            auto& binding = self->current().binding;
            auto const* tab = self->member(binding, false);
            if (!result.value("ok").toBool() || !tab || !tab->webView || tab->webView->committedUrl().isEmpty())
                return self->complete(denied());
            binding.document = tab->automationDocument;
            self->complete({ { "ok", true }, { "status", "ok" }, { "tab_id", binding.handle }, { "navigated", true },
                { "mode", tab->agentPage ? agentModeName(tab->agentPage->backing) : QString("visual") } });
        });
}

void ResearchCall::present()
{
    auto const& b = current().binding;
    auto const* t = member(b);
    if (!t || !owned(tabs, *t, job))
        return complete(denied(pickObstacle(tabs->tabById(b.tab), job)));
    if (!service->m_authReads || !service->isTabAuthAllowed(b.tab, space)
        || tabs->leftForUserTabCount() + picks.size() >= AgentBridgeService::kMaxLeftForUserTabs
        || (!t->isLoaded && service->checkAgentOpenCaps(space, name))
        || (t->webView && t->webView->crashed()))
        return complete(denied());
    auto const openPolicy = AuthReadPolicy::evaluateOpenVisiblePolicy(cfg, true, space, name, t->url);
    if (!openPolicy.allowed) {
        if (openPolicy.reason == QStringLiteral("address_check_pending") && timer.remainingTime() >= 200) {
            auto const pendingHosts = AuthReadPolicy::takeHostsAwaitingLookup();
            if (!pendingHosts.isEmpty()) {
                AuthReadPolicy::resolvePublicWebHostsInBackground(pendingHosts, itemScope, [self = QPointer(this), seq = position] {
                    if (self && self->live(seq))
                        self->present();
                });
                return;
            }
            QTimer::singleShot(80, itemScope, [this] { present(); });
            return;
        }
        return complete(denied());
    }
    AgentMode const folderCeiling = tabs->resolvedFolderAgentMode(space, t->groupId);
    AgentMode const tabCeiling = tabs->resolvedAgentMode(b.tab);
    if (folderCeiling != AgentMode::Smart && folderCeiling != AgentMode::Visual
        && tabCeiling != AgentMode::Visual)
        return complete(denied("mode_not_allowed"));
    if (!tabs->prepareAgentMode(b.tab, job, {}))
        return complete(denied());
    if (!service->m_authReads->reserveVisualPick())
        return complete(denied("rate_limited"));
    if (tabs->advanceAgentPage(b.tab, job, AgentPage::Signal::Present) != AgentPage::Decision::ShowVisual)
        return complete(denied());
    service->markTabAgentDriven(b.tab);
    frame();
}

void ResearchCall::frame()
{
    auto& target = current();
    auto& b = target.binding;
    bool const first = target.frameStartMs == 0;
    if (first)
        target.frameStartMs = ResearchStore::now();
    if (target.checkingDomReady || target.checkingAsyncFrame)
        return;
    auto const* t = member(b, false);
    if (first && t && t->webView && t->agentPageRefresh == PageRefresh::Wanted) {
        // The pick is the page that was asked for, even if going elsewhere is
        // refused and this page stays.
        connect(t->webView, &RavelWebViewItem::urlChanged, itemScope, [this, id = b.tab, seq = position] {
            auto const* tab = live(seq) ? tabs->tabById(id) : nullptr;
            if (tab && tab->webView && tab->agentPageRefresh == PageRefresh::Wanted
                && tab->webView->url() != tab->webView->committedUrl())
                current().sentElsewhere = true;
        });
    }
    if (target.sentElsewhere)
        return complete(denied());
    if (!valid() || !t || !owned(tabs, *t, job) || !t->agentPage || t->agentPage->backing != AgentMode::Visual)
        return complete(denied(pickObstacle(tabs->tabById(b.tab), job)));
    auto* view = tabs->webViewForTab(b.tab);
    if (view && view->crashed())
        return complete(notReady(view));
    if (!view || !view->hasLivePageView() || view->hasTlsOrLoadError()
        || view->committedUrl().isEmpty() || view->committedUrl() == QStringLiteral("about:blank")
        || t->agentPageRefresh != PageRefresh::None) {
        if (timer.remainingTime() < 150)
            return complete(notReady(view));
        QTimer::singleShot(80, itemScope, [this] { frame(); });
        return;
    }
    if (view->isLoading() && !target.domSettled) {
        qint64 const elapsed = ResearchStore::now() - target.frameStartMs;
        if (elapsed >= 4000 && timer.remainingTime() >= 300) {
            target.checkingDomReady = true;
            int const probeTimeout = std::min(2000, std::max(250, timer.remainingTime()));
            view->evaluateJavaScriptIsolated(QStringLiteral("document.readyState"),
                [self = QPointer(this), seq = position](QString const& state) {
                    if (!self || !self->live(seq))
                        return;
                    auto& cur = self->current();
                    cur.checkingDomReady = false;
                    QString const clean = state.trimmed().remove(QLatin1Char('"'));
                    if (clean == QLatin1String("interactive") || clean == QLatin1String("complete")) {
                        cur.domSettled = true;
                        self->frame();
                        return;
                    }
                    if (self->timer.remainingTime() < 150) {
                        self->complete(notReady(self->tabs->webViewForTab(cur.binding.tab)));
                        return;
                    }
                    QTimer::singleShot(120, self->itemScope, [self, seq] {
                        if (self && self->live(seq))
                            self->frame();
                    });
                },
                probeTimeout);
            return;
        }
        if (timer.remainingTime() < 150)
            return complete(notReady(view));
        QTimer::singleShot(80, itemScope, [this] { frame(); });
        return;
    }
    auto const openPolicy = AuthReadPolicy::evaluateOpenVisiblePolicy(cfg, true, space, name, view->committedUrl());
    if (!openPolicy.allowed) {
        if (openPolicy.reason == QStringLiteral("address_check_pending") && timer.remainingTime() >= 200) {
            auto const pendingHosts = AuthReadPolicy::takeHostsAwaitingLookup();
            if (!pendingHosts.isEmpty()) {
                AuthReadPolicy::resolvePublicWebHostsInBackground(pendingHosts, itemScope, [self = QPointer(this), seq = position] {
                    if (self && self->live(seq))
                        self->frame();
                });
                return;
            }
            QTimer::singleShot(80, itemScope, [this] { frame(); });
            return;
        }
        return complete(denied());
    }
    if (!target.frameVerified) {
        if (!view->captureDisplayedFrameImage().isNull()) {
            target.frameVerified = true;
        } else {
            if (timer.remainingTime() < 250)
                return complete(notReady(view));
            target.checkingAsyncFrame = true;
            view->captureScreenshotAsync([self = QPointer(this), seq = position](QImage asyncImg) {
                if (!self || !self->live(seq))
                    return;
                auto& cur = self->current();
                cur.checkingAsyncFrame = false;
                if (!asyncImg.isNull()) {
                    cur.frameVerified = true;
                    self->frame();
                    return;
                }
                if (self->timer.remainingTime() < 200) {
                    self->complete(notReady(self->tabs->webViewForTab(cur.binding.tab)));
                    return;
                }
                QTimer::singleShot(120, self->itemScope, [self, seq] {
                    if (self && self->live(seq))
                        self->frame();
                });
            });
            return;
        }
    }
    b.document = t->automationDocument;
    QString const originBefore = AuthReadPolicy::originFromUrl(view->committedUrl());
    // Use the ordinary guarded extraction for challenge and sign-in checks.
    QScopedValueRollback jobScope(automationJob, job);
    QScopedValueRollback clientScope(automationClient, itemScope);
    QJsonObject readCmd { { "tab_id", QString::number(b.handle) }, { "max_chars", 512 },
        { "timeout_ms", std::max(1, timer.remainingTime()) }, { "_direct_live", true } };
    if (target.domSettled)
        readCmd.insert(QStringLiteral("_allow_loading"), true);
    service->handleCommand("read", readCmd, [self = QPointer(this), seq = position, originBefore](QJsonObject result) {
        if (!self || !self->live(seq))
            return;
        auto& cur = self->current();
        auto& pick = cur.binding;
        auto const* tab = self->member(pick, /*checkDocument=*/false);
        if (!self->valid() || !tab)
            return self->complete(denied());
        QString const readStatus = result.value("status").toString();
        QString const readReason = result.value("reason").toString();
        if (readStatus == QStringLiteral("needs_attention")
            || readReason == QStringLiteral("login_required")
            || readReason == QStringLiteral("captcha")) {
            if (tab->agentOpened && tab->researchJob == self->job
                && self->tabs->ownsResearchFolder(tab->groupId, self->job)
                && self->tabs->isAutomationWorkspace(tab->workspaceId)) {
                return self->complete({ { "ok", false }, { "status", "needs_attention" },
                    { "reason", readReason.isEmpty() ? QStringLiteral("needs_attention") : readReason } });
            }
            return self->complete(denied());
        }
        if (!owned(self->tabs, *tab, self->job)
            || !result.value("ok").toBool() || readStatus != QStringLiteral("ok")
            || !tab->webView || tab->webView->crashed() || tab->webView->hasTlsOrLoadError()
            || tab->webView->committedUrl().isEmpty()
            || tab->webView->committedUrl() == QStringLiteral("about:blank")
            || originBefore.isEmpty()
            || AuthReadPolicy::originFromUrl(tab->webView->committedUrl()) != originBefore
            || (!cur.domSettled && tab->webView->isLoading())
            || !AuthReadPolicy::evaluateOpenVisiblePolicy(
                self->cfg, true, self->space, self->name, tab->webView->committedUrl(),
                AuthReadPolicy::LiveHostCheck::Syntactic).allowed)
            return self->complete(denied());
        pick.document = tab->automationDocument;
        self->picks.append(pick);
        self->complete({ { "status", "ready" }, { "ok", true }, { "mode", "visual" }, { "tab_id", pick.handle } });
    });
}

void AgentBridgeService::setAuthReads(AuthReadService* service)
{
    m_authReads = service;
}

// Signed-out reading sends no cookies, runs no scripts and starts no page
// process. It still tells a site that this address was opened from here, so:
//  - a Private or Sandboxed Space's own tabs are never read this way, and no
//    request leaves for them at all. Access to them is refused long before this.
//    The separate Automation Space is the one signed-out Space assistants own.
//  - a tab the person shared may be read even where a Space does not let
//    assistants browse public websites. Sharing that page is the permission.
//  - every other tab needs the Space's public websites permission.
//  - sites on a Space's allowed list are read with its logins, so they need the
//    page itself. That separation holds in every Space.
bool AgentBridgeService::isSignedOutAddress(TabEntry const& tab, QString const& url) const
{
    auto const* cfg = effectiveConfig();
    if (!cfg || !m_tabManager || m_tabManager->jarForTab(tab) == TabManager::SessionJar::PrivateSandbox
        || ContentBlockerBridge::isStartupPolicyPending())
        return false;
    bool const automation = m_tabManager->isAutomationWorkspace(tab.workspaceId);
    if (!automation && (m_tabManager->isTabSandboxedSession(tab)
            || cfg->spaceEffectiveLoginsMode(tab.workspaceId) == QStringLiteral("off")))
        return false;
    bool const shared = !m_tabManager->sharedAutomationOrigin(tab.id, tab.automationGeneration).isEmpty();
    bool const ours = tab.agentOpened || automation;
    return (shared || (ours && cfg->spacePublicWebEffective(tab.workspaceId)))
        && publicTarget(url) && !isSignedInAllowedDomain(cfg, tab.workspaceId, url);
}

bool AgentBridgeService::canReadSignedOut(TabEntry const& tab) const
{
    return !tab.isLoaded && tab.internalPage.isEmpty() && !tab.leftForUser && !tab.agentPaused && !tab.agentTakenOver
        && !AuthReadPolicy::isLoginOrSsoUrl(tab.url) && isSignedOutAddress(tab, tab.url);
}

AgentMode AgentBridgeService::currentAgentMode(TabEntry const& tab) const
{
    if (tab.isLoaded || !m_tabManager)
        return tab.agentPage ? tab.agentPage->backing : AgentMode::Visual;
    auto const mode = m_tabManager->resolvedAgentMode(tab.id);
    if (mode == AgentMode::Smart)
        return tab.researchJob || canReadSignedOut(tab) ? AgentMode::Lightweight : AgentMode::Interactive;
    return mode;
}

void AgentBridgeService::handleResearch(QJsonObject const& command, CompletionCallback done)
{
    if (!m_tabManager || !m_config || !automationJobAlive(automationJob) || !automationClient) {
        done(denied());
        return;
    }
    auto* call = new ResearchCall(this, std::move(done));
    call->begin(command);
}
}

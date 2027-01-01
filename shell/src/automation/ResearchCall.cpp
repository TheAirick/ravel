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

struct Target {
    Binding binding;
    QString url;
    QString since;
    QString failure;
    int timeout { 15000 };
    std::optional<AgentMode> choice;
    std::optional<ResearchStore::Entry> link;
    int index {};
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
    QString norm, host, message;
    return url.startsWith("https://") && AuthReadPolicy::checkPublicWebUrl(url, norm, host, message) == PublicWebCheck::Ok;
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
    std::optional<QPair<QObject*, qint64>> presenting;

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
    void next();
    void complete(QJsonObject);
    void readTab();
    void readPublic();
    void extracted(QJsonObject);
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
        target.timeout = item.value("timeout_ms").toInt(15000);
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
        QPair<QObject*, qint64> const key { job.data(), automationEnvelopeId };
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
    if (service && presenting)
        service->m_presenting.remove(*presenting);
    deleteLater();
}

void ResearchCall::finish(QJsonObject response)
{
    if (done)
        return;
    bool allowed = valid();
    for (auto const& check : guards)
        allowed &= check();
    for (auto const& b : picks) {
        auto const* t = member(b);
        allowed &= t && owned(tabs, *t, job);
    }
    if (!allowed) {
        response = denied();
        picks.clear();
    }
    if (picks.size() == 3)
        response.insert("notice", "Three picks ready");
    response.insert("type", "agent_mode_v1");
    QScopedValueRollback scope(automationJob, job);
    std::function<void()> delivered;
    if (!picks.isEmpty()) {
        QString folderId;
        QString folderName;
        int firstTabId = -1;
        if (tabs) {
            if (auto const* firstTab = tabs->tabById(picks.first().tab)) {
                firstTabId = firstTab->id;
                folderId = firstTab->groupId;
                if (auto const* grp = tabs->groupById(folderId))
                    folderName = AuthReadPolicy::stripControlChars(grp->name, false).left(120);
            }
        }
        delivered = [job = job, tabs = tabs, picks = picks, folderId, folderName, firstTabId] {
            int count = 0;
            int firstReady = -1;
            for (auto const& b : picks) {
                if (tabs && automationJobAlive(job) && tabs->handOffResearchTab(b.tab, job, b.grant, b.document)) {
                    if (firstReady < 0)
                        firstReady = b.tab;
                    ++count;
                }
            }
            if (tabs && count) {
                emit tabs->visualPicksReady(count);
                emit tabs->visualPicksNoticeReady(count, folderId, folderName, firstReady >= 0 ? firstReady : firstTabId);
            }
        };
    }
    QScopedValueRollback delivery(automationAfterWrite, delivered);
    stop();
    if (client)
        callback(response);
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
    auto& b = target.binding;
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
    if (!service->m_research.start(&lease, job, origin(target.url)))
        return complete(denied("rate_limited"));
    if (b.tab > 0)
        return readTab();
    if (cfg->spaceAutomationTrust(space) == "off" || cfg->spaceSharedOnly(space)
        || (tabs->isAutomationWorkspace(space) && !cfg->automationSpaceEnabled()))
        return complete(denied());
    auto policy = cfg->rawSpaceAutomationPolicy(space);
    auto mode = target.choice.value_or(policy && policy->agentMode ? *policy->agentMode : AgentMode::Smart);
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
    results.append(result);
    ++position;
    stopItem();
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
    if (target.choice && !research && *target.choice != AgentMode::Visual)
        return complete(denied("lightweight_unavailable"));
    if (research) {
        if (!tabs->prepareAgentMode(b.tab, job, target.choice))
            return complete(denied());
        auto const mode = tabs->resolvedAgentMode(b.tab);
        b.preference = agentModeName(mode);
        if (mode == AgentMode::Lightweight || (tab->agentPage->backing == AgentMode::Lightweight && mode == AgentMode::Smart))
            return complete(denied("lightweight_unavailable"));
        if (tab->agentPage->backing == AgentMode::Lightweight || mode == AgentMode::Visual) {
            if (!tab->isLoaded && service->checkAgentOpenCaps(space, name))
                return complete(denied("agent_tab_limit"));
            auto const event = mode == AgentMode::Visual ? AgentPage::Signal::Watch : AgentPage::Signal::Read;
            if (tabs->advanceAgentPage(b.tab, job, event) == AgentPage::Decision::Stop)
                return complete(denied());
        }
    } else {
        b.preference = "visual";
        if (!tab->isLoaded || !tabs->isTabAwake(b.tab))
            return complete(denied());
    }
    if (target.link && (target.link->binding.preference != b.preference || target.index >= target.link->destinations.size()))
        return complete(denied("stale_read"));
    QJsonObject cmd { { "tab_id", QString::number(b.handle) }, { "space", space }, { "max_chars", b.limit },
        { "_indexed", true }, { "timeout_ms", timer.remainingTime() } };
    service->handleCommand("read", cmd, [self = QPointer(this), seq = position](QJsonObject data) {
        if (self && self->live(seq))
            self->extracted(data);
    });
}

void ResearchCall::readPublic()
{
    auto const& target = current();
    if (!cfg->spacePublicWebEffective(space) || ContentBlockerBridge::isStartupPolicyPending()
        || !publicTarget(target.url) || target.binding.preference == "visual")
        return complete(denied());
    auto* p = new Worker(this);
    worker = p;
    int const seq = position;
    auto drain = [this, p, seq] {
        while (live(seq) && p->canReadLine()) {
            if (p->bytesAvailable() > 4 * 1024 * 1024) {
                complete(denied("budget_exceeded"));
                return;
            }
            auto const reply = QJsonDocument::fromJson(p->readLine()).object();
            if (!valid() || ResearchStore::now() >= itemDeadline) {
                complete(denied());
                return;
            }
            if (reply.contains("check") || reply.contains("escalate")) {
                bool permit = cfg->spacePublicWebEffective(space) && !ContentBlockerBridge::isStartupPolicyPending();
                if (reply.contains("check"))
                    permit &= publicTarget(reply.value("check").toString());
                else
                    permit &= service->m_research.reserve(job, space, 1, ResearchStore::now());
                p->write(permit ? "yes\n" : "no\n");
                continue;
            }
            extracted(reply);
            return;
        }
    };
    connect(p, &Worker::errorOccurred, this, [this, seq] {
        if (live(seq))
            complete(denied("lightweight_unavailable"));
    });
    connect(p, &Worker::readyReadStandardOutput, this, [this, p, drain, seq] {
        if (!live(seq))
            return;
        if (p->bytesAvailable() > 4 * 1024 * 1024)
            return complete(denied("budget_exceeded"));
        drain();
    });
    connect(p, &Worker::finished, this, [this, p, drain, seq] {
        drain();
        if (live(seq))
            complete(denied("unavailable"));
    });
    p->start();
    p->write(QJsonDocument(QJsonObject { { "url", target.url }, { "mode", target.binding.preference },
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
        if (raw.value("status") == "needs_attention" || reason == "login_required" || reason == "captcha")
            return complete({ { "ok", false }, { "status", "needs_attention" }, { "reason", reason } });
        return complete(denied(reason));
    }
    bool const outside = b.login == "public";
    auto const* tab = b.tab > 0 ? member(b, false) : nullptr;
    if (b.tab > 0) {
        if (!tab || !tab->webView || tab->webView->crashed() || tab->webView->isLoading()
            || !tab->agentAttention.isEmpty())
            return complete(denied());
        if (target.link && tab->automationDocument != b.document)
            return complete(denied("stale_read"));
        b.document = tab->automationDocument;
    }
    auto const data = raw.value("_index").toObject();
    QString const address = outside ? raw.value("final").toString() : data.value("href").toString();
    if (address.isEmpty() || (outside && !publicTarget(address)))
        return complete(denied());
    QJsonObject page = outside ? raw.value("page").toObject() : QJsonObject {};
    QStringList destinations;
    if (outside) {
        for (auto const& url : raw.value("targets").toArray())
            destinations.append(url.toString());
        if (destinations.size() != page.value("links").toArray().size())
            return complete(denied());
    } else {
        auto text = raw.value("text").toString();
        if (text.isEmpty())
            return complete(denied("page_empty"));
        QString const mode = tab ? (tab->agentPage ? agentModeName(tab->agentPage->backing) : QString("visual")) : QString("interactive");
        QJsonArray links;
        bool omitted = data.value("omitted").toBool();
        for (auto const& value : data.value("anchors").toArray()) {
            auto const anchor = value.toObject();
            auto const url = anchor.value("href").toString();
            auto const label = AuthReadPolicy::truncateChars(AuthReadPolicy::stripControlChars(anchor.value("label").toString(), false), 160);
            if (url.toUtf8().size() > 8192 || label.isEmpty() || destinations.contains(url))
                continue;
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
        page = { { "title", raw.value("title") }, { "markdown", text }, { "links", links }, { "mode", mode },
            { "truncated", raw.value("truncated").toBool() }, { "links_truncated", omitted } };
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
        int const first = text.indexOf(QRegularExpression("(^|\\n)\\[1\\]"));
        if (first >= 0)
            text.truncate(first);
        text.remove(QRegularExpression("\\[[1-9][0-9]*\\] "));
        do {
            auto const end = text.lastIndexOf('\n', text.size() / 2);
            text.truncate(std::max<qsizetype>(0, end));
            page.insert("markdown", text);
        } while (!text.isEmpty() && QJsonDocument(page).toJson(QJsonDocument::Compact).size() > 240000);
        if (QJsonDocument(page).toJson(QJsonDocument::Compact).size() > 240000)
            return complete(denied("budget_exceeded"));
    }
    auto result = service->m_research.publish(b, address, destinations, page, target.since, tab ? "live" : "refetched", ResearchStore::now());
    if (tab)
        result.insert("tab_id", b.handle);
    complete(result);
}

void ResearchCall::navigate(QString const& destination)
{
    auto const& b = current().binding;
    auto const* t = member(b);
    if (!t || !t->webView || tabs->effectiveTabAutomationPolicy(b.tab, job) == Access::Read)
        return complete(denied());
    QScopedValueRollback jobScope(automationJob, job);
    QScopedValueRollback clientScope(automationClient, itemScope);
    service->handleCommand("navigate", { { "tab_id", QString::number(b.handle) }, { "space", space },
        { "url", destination }, { "_follow", true }, { "timeout_ms", timer.remainingTime() } },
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
    if (!t || !owned(tabs, *t, job) || !service->m_authReads || !service->isTabAuthAllowed(b.tab, space)
        || tabs->leftForUserTabCount() + picks.size() >= AgentBridgeService::kMaxLeftForUserTabs
        || !AuthReadPolicy::evaluateOpenVisiblePolicy(cfg, true, space, name, t->url).allowed
        || (!t->isLoaded && service->checkAgentOpenCaps(space, name))
        || (t->webView && t->webView->crashed()))
        return complete(denied());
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
    auto& b = current().binding;
    auto const* t = member(b, false);
    if (!valid() || !t || !owned(tabs, *t, job) || !t->agentPage || t->agentPage->backing != AgentMode::Visual)
        return complete(denied());
    auto* view = tabs->webViewForTab(b.tab);
    if (!view || !view->hasLivePageView() || view->isLoading() || view->hasTlsOrLoadError() || view->committedUrl().isEmpty()
        || view->committedUrl() != view->url() || view->captureDisplayedFrameImage().isNull()) {
        if (timer.remainingTime() < 150 || (view && view->crashed()))
            return complete({ { "ok", false }, { "status", "not_ready" } });
        QTimer::singleShot(80, itemScope, [this] { frame(); });
        return;
    }
    if (!AuthReadPolicy::evaluateOpenVisiblePolicy(cfg, true, space, name, view->committedUrl()).allowed)
        return complete(denied());
    b.document = t->automationDocument;
    // Use the ordinary guarded extraction for challenge and sign-in checks.
    QScopedValueRollback jobScope(automationJob, job);
    QScopedValueRollback clientScope(automationClient, itemScope);
    service->handleCommand("read", { { "tab_id", QString::number(b.handle) }, { "max_chars", 512 },
        { "timeout_ms", timer.remainingTime() } }, [self = QPointer(this), seq = position](QJsonObject result) {
        if (!self || !self->live(seq))
            return;
        auto const& pick = self->current().binding;
        auto const* tab = self->member(pick);
        if (!self->valid() || !tab || !owned(self->tabs, *tab, self->job)
            || !result.value("ok").toBool() || result.value("status") != "ok"
            || !tab->webView || tab->webView->isLoading() || tab->webView->captureDisplayedFrameImage().isNull())
            return self->complete(denied());
        self->picks.append(pick);
        self->complete({ { "status", "ready" }, { "ok", true }, { "mode", "visual" }, { "tab_id", pick.handle } });
    });
}

void AgentBridgeService::setAuthReads(AuthReadService* service)
{
    m_authReads = service;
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

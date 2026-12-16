#include "model/DownloadGate.h"

#include <QHostAddress>
#include <QStringList>
#include <QUrl>

#include <algorithm>

namespace Ravel {

QString autoDownloadPermissionToString(AutoDownloadPermission permission)
{
    switch (permission) {
    case AutoDownloadPermission::Allow:
        return QStringLiteral("allow");
    case AutoDownloadPermission::Block:
        return QStringLiteral("block");
    case AutoDownloadPermission::Ask:
        break;
    }
    return QStringLiteral("ask");
}

AutoDownloadPermission autoDownloadPermissionFromString(QString const& value)
{
    QString const v = value.trimmed().toLower();
    if (v == QStringLiteral("allow"))
        return AutoDownloadPermission::Allow;
    if (v == QStringLiteral("block"))
        return AutoDownloadPermission::Block;
    return AutoDownloadPermission::Ask;
}

namespace {

QString hostOf(QString const& rawUrl)
{
    QUrl url(rawUrl.trimmed());
    if (!url.isValid())
        return {};
    // blob:https://example.com/<uuid> belongs to https://example.com.
    if (url.scheme().compare(QStringLiteral("blob"), Qt::CaseInsensitive) == 0)
        url = QUrl(url.path());
    QString host = url.host().toLower();
    while (host.endsWith(QLatin1Char('.')))
        host.chop(1);
    return host;
}

}

QString DownloadGate::siteKeyForUrl(QString const& url)
{
    QString host = hostOf(url);
    if (host.startsWith(QStringLiteral("www.")))
        host = host.mid(4);
    return host;
}

QString DownloadGate::registrableDomain(QString const& rawHost)
{
    QString host = rawHost.trimmed().toLower();
    while (host.endsWith(QLatin1Char('.')))
        host.chop(1);
    if (host.isEmpty())
        return {};
    QHostAddress address;
    if (host.contains(QLatin1Char(':')) || address.setAddress(host))
        return host;
    QStringList const labels = host.split(QLatin1Char('.'), Qt::SkipEmptyParts);
    if (labels.size() <= 2)
        return labels.join(QLatin1Char('.'));
    // Common two-level public suffixes (example.co.uk, example.com.au, ...).
    static QStringList const kSecondLevel = {
        QStringLiteral("co"), QStringLiteral("com"), QStringLiteral("net"), QStringLiteral("org"),
        QStringLiteral("gov"), QStringLiteral("edu"), QStringLiteral("ac"), QStringLiteral("or"),
        QStringLiteral("ne"), QStringLiteral("go"), QStringLiteral("gob"), QStringLiteral("nic"),
        QStringLiteral("ltd"), QStringLiteral("plc"), QStringLiteral("sch"), QStringLiteral("mil"),
    };
    qsizetype const n = labels.size();
    bool const twoLevelSuffix = labels.at(n - 1).size() == 2 && kSecondLevel.contains(labels.at(n - 2));
    qsizetype const keep = twoLevelSuffix ? 3 : 2;
    return labels.mid(n - keep).join(QLatin1Char('.'));
}

void DownloadGate::addView(int viewKey, qint64 nowMs)
{
    if (m_views.contains(viewKey))
        return;
    ViewState view;
    view.lastActivityMs = nowMs;
    m_views.insert(viewKey, view);
}

QVector<DownloadGate::HeldDownload> DownloadGate::removeView(int viewKey)
{
    auto it = m_views.find(viewKey);
    if (it == m_views.end())
        return {};
    QVector<HeldDownload> dropped = it->held;
    m_views.erase(it);
    return dropped;
}

void DownloadGate::setViewTabId(int viewKey, int tabId)
{
    auto it = m_views.find(viewKey);
    if (it != m_views.end())
        it->tabId = tabId;
}

void DownloadGate::setViewPrivate(int viewKey, bool isPrivate)
{
    auto it = m_views.find(viewKey);
    if (it != m_views.end())
        it->isPrivate = isPrivate;
}

void DownloadGate::setViewAgentForTesting(int viewKey, bool isAgent)
{
    auto it = m_views.find(viewKey);
    if (it != m_views.end())
        it->agentForTesting = isAgent;
}

bool DownloadGate::isAgent(ViewState const& view) const
{
    if (view.agentForTesting)
        return true;
    return m_agentLookup && view.tabId >= 0 && m_agentLookup(view.tabId);
}

bool DownloadGate::isViewAgent(int viewKey) const
{
    auto it = m_views.constFind(viewKey);
    return it != m_views.constEnd() && isAgent(*it);
}

QVector<DownloadGate::HeldDownload> DownloadGate::resetPage(ViewState& view)
{
    QVector<HeldDownload> dropped = view.held;
    view.held.clear();
    view.count = 0;
    view.allowedTimes.clear();
    view.overCap = false;
    view.agentBlocked = 0;
    return dropped;
}

QVector<DownloadGate::HeldDownload> DownloadGate::notePageUrl(int viewKey, QString const& url, qint64 nowMs)
{
    auto it = m_views.find(viewKey);
    if (it == m_views.end())
        return {};
    QString const site = siteKeyForUrl(url);
    QVector<HeldDownload> dropped;
    if (site != it->site)
        dropped = resetPage(*it);
    it->site = site;
    it->pageUrl = url;
    it->lastActivityMs = std::max(it->lastActivityMs, nowMs);
    return dropped;
}

QVector<DownloadGate::HeldDownload> DownloadGate::noteUserNavigation(int viewKey, qint64 nowMs)
{
    auto it = m_views.find(viewKey);
    if (it == m_views.end())
        return {};
    it->lastActivityMs = std::max(it->lastActivityMs, nowMs);
    return resetPage(*it);
}

QVector<DownloadGate::HeldDownload> DownloadGate::noteLoadStarted(int viewKey, qint64 nowMs)
{
    auto it = m_views.find(viewKey);
    if (it == m_views.end())
        return {};
    it->lastActivityMs = std::max(it->lastActivityMs, nowMs);
    // A load right after a gesture is the user leaving the page (a link click). One reset per
    // gesture, so a page can't reset its count over and over with scripted navigations.
    if (it->lastGestureMs < 0 || nowMs - it->lastGestureMs > kGestureWindowMs || it->gestureNavUsed || isAgent(*it))
        return {};
    it->gestureNavUsed = true;
    return resetPage(*it);
}

void DownloadGate::noteUserGesture(int viewKey, qint64 nowMs)
{
    auto it = m_views.find(viewKey);
    if (it == m_views.end())
        return;
    it->lastActivityMs = std::max(it->lastActivityMs, nowMs);
    if (isAgent(*it))
        return;
    it->lastGestureMs = nowMs;
    it->gestureConsumed = false;
    it->gestureNavUsed = false;
}

void DownloadGate::noteActivity(int viewKey, qint64 nowMs)
{
    auto it = m_views.find(viewKey);
    if (it != m_views.end())
        it->lastActivityMs = std::max(it->lastActivityMs, nowMs);
}

void DownloadGate::recordAllowed(ViewState& view, qint64 nowMs)
{
    view.allowedTimes.append(nowMs);
}

bool DownloadGate::capReached(ViewState& view, qint64 nowMs)
{
    auto const firstInWindow = std::find_if(view.allowedTimes.begin(), view.allowedTimes.end(), [nowMs](qint64 t) {
        return nowMs - t < kCapWindowMs;
    });
    view.allowedTimes.erase(view.allowedTimes.begin(), firstInWindow);
    return view.allowedTimes.size() >= kCapCount;
}

AutoDownloadPermission DownloadGate::permissionFor(ViewState const& view) const
{
    if (view.site.isEmpty() || !m_permissionLookup)
        return AutoDownloadPermission::Ask;
    return m_permissionLookup(view.site, view.isPrivate);
}

int DownloadGate::attribute(QString const& url, bool isPrivate, bool& siteMatched) const
{
    siteMatched = false;
    QString const domain = registrableDomain(hostOf(url));
    int bestMatch = -1;
    qint64 bestMatchActivity = -1;
    int bestAny = -1;
    qint64 bestAnyActivity = -1;
    for (auto it = m_views.constBegin(); it != m_views.constEnd(); ++it) {
        if (it->isPrivate != isPrivate)
            continue;
        // Ties go to the lower key, so the choice never depends on hash order.
        auto better = [&](qint64 activity, int key, qint64 bestActivity, int bestKey) {
            return activity > bestActivity || (activity == bestActivity && (bestKey < 0 || key < bestKey));
        };
        if (better(it->lastActivityMs, it.key(), bestAnyActivity, bestAny)) {
            bestAny = it.key();
            bestAnyActivity = it->lastActivityMs;
        }
        if (!domain.isEmpty() && registrableDomain(hostOf(it->pageUrl)) == domain
            && better(it->lastActivityMs, it.key(), bestMatchActivity, bestMatch)) {
            bestMatch = it.key();
            bestMatchActivity = it->lastActivityMs;
        }
    }
    if (bestMatch >= 0) {
        siteMatched = true;
        return bestMatch;
    }
    return bestAny;
}

DownloadGate::StartDecision DownloadGate::decideAtStart(qint64 nowMs, int explicitViewKey)
{
    if (explicitViewKey >= 0) {
        auto it = m_views.find(explicitViewKey);
        if (it != m_views.end()) {
            it->count = 1;
            recordAllowed(*it, nowMs);
            it->lastActivityMs = std::max(it->lastActivityMs, nowMs);
        }
        return { StartKind::Explicit, explicitViewKey };
    }

    int gestureKey = -1;
    qint64 gestureAt = -1;
    bool allQuiet = true;
    for (auto it = m_views.constBegin(); it != m_views.constEnd(); ++it) {
        if (it->count > 0 || !it->held.isEmpty())
            allQuiet = false;
        if (it->gestureConsumed || it->lastGestureMs < 0 || nowMs - it->lastGestureMs > kGestureWindowMs || isAgent(*it))
            continue;
        if (it->lastGestureMs > gestureAt || (it->lastGestureMs == gestureAt && it.key() < gestureKey)) {
            gestureKey = it.key();
            gestureAt = it->lastGestureMs;
        }
    }
    if (gestureKey >= 0) {
        ViewState& view = m_views[gestureKey];
        view.gestureConsumed = true;
        view.count = 1;
        recordAllowed(view, nowMs);
        return { StartKind::Gesture, gestureKey };
    }
    if (allQuiet)
        return { StartKind::QuickFirst, -1 };
    return { StartKind::Defer, -1 };
}

void DownloadGate::noteStarted(StartDecision const& decision, QString const& url, bool isPrivate, qint64 nowMs)
{
    if (decision.kind != StartKind::QuickFirst)
        return;
    bool matched = false;
    int const key = attribute(url, isPrivate, matched);
    auto it = m_views.find(key);
    if (it == m_views.end())
        return;
    it->count += 1;
    recordAllowed(*it, nowMs);
}

DownloadGate::Classification DownloadGate::classifyDeferred(QString const& url, QString const& filename, bool isPrivate, qint64 nowMs)
{
    Classification result;
    bool siteMatched = false;
    int const key = attribute(url, isPrivate, siteMatched);
    auto it = m_views.find(key);
    if (it == m_views.end())
        return result;
    result.viewKey = key;
    ViewState& view = *it;

    if (isAgent(view)) {
        if (view.count == 0) {
            view.count = 1;
            recordAllowed(view, nowMs);
            result.verdict = Verdict::Allow;
            return result;
        }
        view.agentBlocked += 1;
        result.verdict = Verdict::AgentBlock;
        return result;
    }

    auto hold = [&](bool overCap) {
        view.held.append(HeldDownload { m_nextHeldSeq++, url, filename, isPrivate, nowMs });
        view.overCap = view.overCap || overCap;
        result.verdict = Verdict::Hold;
        result.promptChanged = true;
        return result;
    };

    // A prompt is showing: everything else joins it, so the answer covers the whole burst.
    if (!view.held.isEmpty())
        return hold(false);

    if (view.count == 0) {
        view.count = 1;
        recordAllowed(view, nowMs);
        result.verdict = Verdict::Allow;
        return result;
    }

    AutoDownloadPermission permission = permissionFor(view);
    // A remembered Allow covers downloads from the page's own site only (see the class comment).
    if (permission == AutoDownloadPermission::Allow && !siteMatched)
        permission = AutoDownloadPermission::Ask;

    switch (permission) {
    case AutoDownloadPermission::Block:
        view.count += 1;
        result.verdict = Verdict::Block;
        return result;
    case AutoDownloadPermission::Allow:
        if (capReached(view, nowMs))
            return hold(true);
        view.count += 1;
        recordAllowed(view, nowMs);
        result.verdict = Verdict::Allow;
        return result;
    case AutoDownloadPermission::Ask:
        break;
    }
    return hold(false);
}

DownloadGate::PromptState DownloadGate::prompt(int viewKey) const
{
    PromptState state;
    auto it = m_views.constFind(viewKey);
    if (it == m_views.constEnd() || it->held.isEmpty())
        return state;
    state.pending = true;
    state.site = it->site;
    state.count = static_cast<int>(it->held.size());
    state.overCap = it->overCap;
    return state;
}

DownloadGate::Answer DownloadGate::answerPrompt(int viewKey, bool allow, qint64 nowMs)
{
    Answer answer;
    auto it = m_views.find(viewKey);
    if (it == m_views.end() || it->held.isEmpty())
        return answer;
    answer.ok = true;
    answer.site = it->site;
    answer.isPrivate = it->isPrivate;
    QVector<HeldDownload> held = it->held;
    it->held.clear();
    it->overCap = false;
    it->lastActivityMs = std::max(it->lastActivityMs, nowMs);
    if (allow) {
        answer.remembered = AutoDownloadPermission::Allow;
        answer.released = held;
        it->count += static_cast<int>(held.size());
        // The user allowed this many: the cap's window starts again from here.
        it->allowedTimes.clear();
    } else {
        answer.remembered = AutoDownloadPermission::Block;
        answer.dropped = held;
    }
    return answer;
}

int DownloadGate::agentBlockedCount(int viewKey) const
{
    auto it = m_views.constFind(viewKey);
    return it == m_views.constEnd() ? 0 : it->agentBlocked;
}

int DownloadGate::agentBlockedCountForTab(int tabId) const
{
    if (tabId < 0)
        return 0;
    int total = 0;
    for (auto const& view : m_views) {
        if (view.tabId == tabId)
            total += view.agentBlocked;
    }
    return total;
}

int DownloadGate::viewKeyForTab(int tabId) const
{
    int best = -1;
    for (auto it = m_views.constBegin(); it != m_views.constEnd(); ++it) {
        if (it->tabId == tabId && tabId >= 0 && (best < 0 || it.key() < best))
            best = it.key();
    }
    return best;
}

QVector<int> DownloadGate::viewKeysForTab(int tabId) const
{
    QVector<int> keys;
    if (tabId < 0)
        return keys;
    for (auto it = m_views.constBegin(); it != m_views.constEnd(); ++it) {
        if (it->tabId == tabId)
            keys.append(it.key());
    }
    std::sort(keys.begin(), keys.end());
    return keys;
}

int DownloadGate::downloadCount(int viewKey) const
{
    auto it = m_views.constFind(viewKey);
    return it == m_views.constEnd() ? 0 : it->count;
}

QString DownloadGate::viewSite(int viewKey) const
{
    auto it = m_views.constFind(viewKey);
    return it == m_views.constEnd() ? QString() : it->site;
}

bool DownloadGate::viewIsPrivate(int viewKey) const
{
    auto it = m_views.constFind(viewKey);
    return it != m_views.constEnd() && it->isPrivate;
}

}

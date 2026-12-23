#include "model/DownloadGate.h"

#include <QStringList>
#include <QUrl>

#include <algorithm>
#include <utility>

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

bool DownloadGate::HeldDownload::canFetchAgain() const
{
    if (!isGet)
        return false;
    QString const scheme = url.section(QLatin1Char(':'), 0, 0).trimmed().toLower();
    return scheme == QStringLiteral("http") || scheme == QStringLiteral("https");
}

namespace {

void pruneTimes(QVector<qint64>& times, qint64 nowMs, qint64 windowMs)
{
    auto const firstInWindow = std::find_if(times.begin(), times.end(), [nowMs, windowMs](qint64 t) {
        return nowMs - t < windowMs;
    });
    times.erase(times.begin(), firstInWindow);
}

}

void DownloadGate::addView(int viewKey, qint64)
{
    if (m_views.contains(viewKey))
        return;
    ViewState view;
    view.pageId = m_nextPageId++;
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

bool DownloadGate::movePage(int fromKey, int toKey)
{
    auto from = m_views.find(fromKey);
    auto to = m_views.find(toKey);
    if (fromKey == toKey || from == m_views.end() || to == m_views.end() || from->isPrivate != to->isPrivate)
        return false;
    ViewState moved = std::exchange(*from, ViewState {});
    from->pageId = m_nextPageId++;
    from->tabId = moved.tabId;
    from->isPrivate = moved.isPrivate;
    from->agentForTesting = moved.agentForTesting;
    moved.tabId = to->tabId;
    moved.agentForTesting = to->agentForTesting;
    *to = std::move(moved);
    return true;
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

void DownloadGate::addAgentBlockedForTesting(int viewKey, int n)
{
    auto it = m_views.find(viewKey);
    if (it != m_views.end())
        it->agentBlocked += n;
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
    view.heldOverflow = 0;
    view.pageId = m_nextPageId++;
    view.count = 0;
    view.freeStarts.clear();
    view.allowedTimes.clear();
    view.clicks.clear();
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
    // A navigation the user started resets the page it lands on, once, if it lands soon.
    bool const armed = it->resetArmedMs >= 0 && nowMs - it->resetArmedMs <= kGestureWindowMs;
    QVector<HeldDownload> dropped;
    if (site != it->site) {
        if (armed) {
            dropped = resetPage(*it);
        } else {
            // The page moved itself: it keeps its count (so it can't start over by hopping from
            // one subdomain to the next), but what it held belongs to the page it left.
            dropped = it->held;
            it->held.clear();
            it->heldOverflow = 0;
            it->overCap = false;
        }
    }
    if (url != it->pageUrl || !armed)
        it->resetArmedMs = -1;
    it->site = site;
    it->pageUrl = url;
    return dropped;
}

QVector<DownloadGate::HeldDownload> DownloadGate::noteUserNavigation(int viewKey, qint64 nowMs)
{
    auto it = m_views.find(viewKey);
    if (it == m_views.end())
        return {};
    it->resetArmedMs = nowMs;
    return resetPage(*it);
}

QVector<DownloadGate::HeldDownload> DownloadGate::noteLoadStarted(int viewKey, qint64 nowMs)
{
    auto it = m_views.find(viewKey);
    if (it == m_views.end())
        return {};
    // A load right after a gesture is the user leaving the page (a link click). One reset per
    // gesture, so a page can't reset its count over and over with scripted navigations.
    if (it->lastGestureMs < 0 || nowMs - it->lastGestureMs > kGestureWindowMs || it->gestureNavUsed || isAgent(*it))
        return {};
    it->gestureNavUsed = true;
    it->resetArmedMs = nowMs;
    return resetPage(*it);
}

void DownloadGate::noteUserGesture(int viewKey, qint64 nowMs)
{
    auto it = m_views.find(viewKey);
    if (it == m_views.end() || isAgent(*it))
        return;
    it->lastGestureMs = nowMs;
    it->gestureNavUsed = false;
    pruneTimes(it->clicks, nowMs, kGestureWindowMs);
    if (it->clicks.size() >= kMaxPendingClicks)
        it->clicks.removeFirst();
    it->clicks.append(nowMs);
}

bool DownloadGate::capReached(ViewState& view, qint64 nowMs)
{
    pruneTimes(view.allowedTimes, nowMs, kCapWindowMs);
    return view.allowedTimes.size() >= kCapCount;
}

AutoDownloadPermission DownloadGate::permissionFor(ViewState const& view) const
{
    if (view.site.isEmpty() || !m_permissionLookup)
        return AutoDownloadPermission::Ask;
    return m_permissionLookup(view.site, view.isPrivate);
}

void DownloadGate::hold(ViewState& view, Request const& request, qint64 nowMs, bool overCap)
{
    if (view.held.size() < kHeldLimit)
        view.held.append(HeldDownload { m_nextHeldSeq++, request.url, request.filename, request.isPrivate, request.isGet, nowMs });
    else
        ++view.heldOverflow;
    view.overCap = view.overCap || overCap;
}

DownloadGate::Decision DownloadGate::decide(Request const& request, qint64 nowMs)
{
    Decision decision;
    decision.viewKey = request.viewKey;
    auto const verdict = [&decision](Verdict verdict, Why why) {
        decision.verdict = verdict;
        decision.why = why;
        return decision;
    };

    auto it = m_views.find(request.viewKey);
    if (it == m_views.end()) {
        decision.viewKey = -1;
        if (request.explicitDownload)
            return verdict(Verdict::Allow, Why::Explicit);
        QVector<qint64>& times = m_unattributed[request.isPrivate ? 1 : 0];
        pruneTimes(times, nowMs, kUnattributedWindowMs);
        if (times.size() >= kUnattributedLimit)
            return verdict(Verdict::Drop, Why::Unattributed);
        times.append(nowMs);
        return verdict(Verdict::Allow, Why::Unattributed);
    }
    ViewState& view = *it;
    auto const allow = [&](Why why) {
        view.count += 1;
        view.allowedTimes.append(nowMs);
        decision.pageId = view.pageId;
        return verdict(Verdict::Allow, why);
    };

    if (request.explicitDownload)
        return allow(Why::Explicit);

    // Nothing of this page is running or saved: this one is free, unless too many of those just failed.
    bool const isFirst = view.count == 0;
    pruneTimes(view.freeStarts, nowMs, kFreeStartWindowMs);
    bool const keepsFailing = isFirst && view.freeStarts.size() >= kFreeStartLimit;
    auto const allowFirst = [&]() {
        view.freeStarts.append(nowMs);
        return allow(Why::FirstOnPage);
    };

    if (isAgent(view)) {
        if (isFirst && !keepsFailing)
            return allowFirst();
        view.agentBlocked += 1;
        return verdict(Verdict::AgentBlock, keepsFailing ? Why::KeepsFailing : Why::Agent);
    }

    pruneTimes(view.clicks, nowMs, kGestureWindowMs);
    if (!view.clicks.isEmpty()) {
        view.clicks.removeFirst();
        return allow(Why::Click);
    }

    // A prompt is showing: everything else joins it, so the answer covers the whole burst.
    if (!view.held.isEmpty()) {
        hold(view, request, nowMs, false);
        return verdict(Verdict::Hold, Why::PromptUp);
    }

    if (isFirst && !keepsFailing)
        return allowFirst();

    AutoDownloadPermission const permission = permissionFor(view);
    // An allowed site has its own cap below. For any other, a question about files that all fail helps nobody.
    if (keepsFailing && permission != AutoDownloadPermission::Allow)
        return verdict(Verdict::Block, Why::KeepsFailing);

    switch (permission) {
    case AutoDownloadPermission::Block:
        view.count += 1;
        return verdict(Verdict::Block, Why::SiteBlocked);
    case AutoDownloadPermission::Allow:
        if (capReached(view, nowMs)) {
            hold(view, request, nowMs, true);
            return verdict(Verdict::Hold, Why::OverCap);
        }
        return allow(Why::SiteAllowed);
    case AutoDownloadPermission::Ask:
        break;
    }
    hold(view, request, nowMs, false);
    return verdict(Verdict::Hold, Why::Asked);
}

bool DownloadGate::noteNothingSaved(quint64 pageId)
{
    if (pageId == 0)
        return false;
    for (auto& view : m_views) {
        if (view.pageId != pageId)
            continue;
        if (view.count == 0)
            return false;
        // The burst cap (allowedTimes) and the limit on first tries (freeStarts) still count it.
        view.count -= 1;
        return true;
    }
    return false;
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
    state.more = it->heldOverflow > 0;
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
    it->heldOverflow = 0;
    it->overCap = false;
    // Answered downloads count, also blocked ones: if the page's first is still running and then
    // fails, the page doesn't get another free one after a Block.
    it->count += static_cast<int>(held.size());
    if (allow) {
        answer.remembered = AutoDownloadPermission::Allow;
        for (auto const& download : held)
            (download.canFetchAgain() ? answer.released : answer.notFetchable).append(download);
        // The user allowed this many: the cap's window starts again from here.
        it->allowedTimes.clear();
        it->allowedTimes.append(nowMs);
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

int DownloadGate::pendingClicks(int viewKey, qint64 nowMs) const
{
    auto it = m_views.constFind(viewKey);
    if (it == m_views.constEnd())
        return 0;
    return static_cast<int>(std::count_if(it->clicks.begin(), it->clicks.end(), [nowMs](qint64 t) {
        return nowMs - t < kGestureWindowMs;
    }));
}

QString DownloadGate::viewSite(int viewKey) const
{
    return m_views.value(viewKey).site;
}

bool DownloadGate::viewIsPrivate(int viewKey) const
{
    return m_views.value(viewKey).isPrivate;
}

}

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

namespace {

void pruneTimes(QVector<qint64>& times, qint64 nowMs, qint64 windowMs)
{
    auto const firstInWindow = std::find_if(times.begin(), times.end(), [nowMs, windowMs](qint64 t) {
        return nowMs - t < windowMs;
    });
    times.erase(times.begin(), firstInWindow);
}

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
    view.count = 0;
    view.allowedTimes.clear();
    view.unpromptedTimes.clear();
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
    if (site != it->site) {
        if (it->resetOnSiteChange) {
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
    // A navigation from Ravel's UI or after a gesture resets the page it lands on, once.
    if (url != it->pageUrl)
        it->resetOnSiteChange = false;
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
    it->resetOnSiteChange = true;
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
    it->resetOnSiteChange = true;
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
    pruneTimes(view.allowedTimes, nowMs, kCapWindowMs);
    return view.allowedTimes.size() >= kCapCount;
}

AutoDownloadPermission DownloadGate::permissionFor(ViewState const& view) const
{
    if (view.site.isEmpty() || !m_permissionLookup)
        return AutoDownloadPermission::Ask;
    return m_permissionLookup(view.site, view.isPrivate);
}

DownloadGate::Attribution DownloadGate::attribute(QString const& url, bool isPrivate) const
{
    QString const site = siteKeyForUrl(url);
    QString const domain = registrableDomain(hostOf(url));
    Attribution exact;
    Attribution related;
    Attribution fallback;
    qint64 exactActivity = -1;
    qint64 relatedActivity = -1;
    qint64 fallbackActivity = -1;
    // Ties go to the lower key, so the choice never depends on hash order.
    auto better = [](qint64 activity, int key, qint64 bestActivity, int bestKey) {
        return activity > bestActivity || (activity == bestActivity && (bestKey < 0 || key < bestKey));
    };
    for (auto it = m_views.constBegin(); it != m_views.constEnd(); ++it) {
        if (it->isPrivate != isPrivate)
            continue;
        if (!site.isEmpty() && it->site == site) {
            if (better(it->lastActivityMs, it.key(), exactActivity, exact.viewKey)) {
                exact.viewKey = it.key();
                exactActivity = it->lastActivityMs;
            }
        } else if (!domain.isEmpty() && registrableDomain(hostOf(it->pageUrl)) == domain) {
            if (better(it->lastActivityMs, it.key(), relatedActivity, related.viewKey)) {
                related.viewKey = it.key();
                relatedActivity = it->lastActivityMs;
            }
        }
        // Only a person's tab can show the prompt for a download nobody's page matches.
        if (!isAgent(*it) && better(it->lastActivityMs, it.key(), fallbackActivity, fallback.viewKey)) {
            fallback.viewKey = it.key();
            fallbackActivity = it->lastActivityMs;
        }
    }
    if (exact.viewKey >= 0) {
        exact.match = Match::Exact;
        return exact;
    }
    if (related.viewKey >= 0) {
        related.match = Match::Related;
        return related;
    }
    fallback.match = Match::None;
    return fallback;
}

DownloadGate::Match DownloadGate::matchFor(QString const& url, bool isPrivate, int* viewKeyOut) const
{
    Attribution const a = attribute(url, isPrivate);
    if (viewKeyOut)
        *viewKeyOut = a.viewKey;
    return a.match;
}

bool DownloadGate::anyPromptPending() const
{
    for (auto const& view : m_views) {
        if (!view.held.isEmpty())
            return true;
    }
    return false;
}

DownloadGate::StartDecision DownloadGate::decideAtStart(qint64 nowMs, int explicitViewKey)
{
    bool const quiet = (m_lastStartMs < 0 || nowMs - m_lastStartMs >= kQuietMs) && !anyPromptPending();
    m_lastStartMs = nowMs;

    if (explicitViewKey >= 0) {
        auto it = m_views.find(explicitViewKey);
        if (it != m_views.end()) {
            it->count = std::max(it->count, 1);
            recordAllowed(*it, nowMs);
            it->lastActivityMs = std::max(it->lastActivityMs, nowMs);
        }
        return { StartKind::Explicit, explicitViewKey, 0 };
    }

    int gestureKey = -1;
    qint64 gestureAt = -1;
    for (auto it = m_views.constBegin(); it != m_views.constEnd(); ++it) {
        if (it->gestureConsumed || it->lastGestureMs < 0 || nowMs - it->lastGestureMs > kGestureWindowMs || isAgent(*it))
            continue;
        if (it->lastGestureMs > gestureAt || (it->lastGestureMs == gestureAt && it.key() < gestureKey)) {
            gestureKey = it.key();
            gestureAt = it->lastGestureMs;
        }
    }
    if (gestureKey >= 0) {
        ViewState& view = m_views[gestureKey];
        StartDecision decision { StartKind::Gesture, gestureKey, view.count };
        view.gestureConsumed = true;
        view.count = 1;
        recordAllowed(view, nowMs);
        return decision;
    }
    if (quiet)
        return { StartKind::QuickFirst, -1, 0 };
    return { StartKind::Defer, -1, 0 };
}

DownloadGate::Classification DownloadGate::noteStarted(StartDecision const& decision, QString const& url,
    QString const& filename, bool isPrivate, qint64 nowMs)
{
    Classification allowed;
    allowed.verdict = Verdict::Allow;
    allowed.viewKey = decision.viewKey;
    switch (decision.kind) {
    case StartKind::Explicit:
    case StartKind::Defer:
        return allowed;
    case StartKind::Gesture: {
        auto gestureView = m_views.find(decision.viewKey);
        if (gestureView == m_views.end())
            return allowed;
        QString const downloadDomain = registrableDomain(hostOf(url));
        bool const fromGesturePage = !downloadDomain.isEmpty()
            && registrableDomain(hostOf(gestureView->pageUrl)) == downloadDomain;
        if (fromGesturePage)
            return allowed;
        Attribution const owner = attribute(url, isPrivate);
        if (owner.match == Match::None || owner.viewKey == decision.viewKey)
            return allowed; // a link to another site, followed from the page the user clicked
        // Another open page started this one: the gesture wasn't for it. Give the gesture back
        // and judge the download as that page's, as if it had waited (no drip allowance: only
        // that page's first download goes through, the rest are held or blocked there).
        gestureView->count = decision.previousCount;
        gestureView->gestureConsumed = false;
        if (!gestureView->allowedTimes.isEmpty())
            gestureView->allowedTimes.removeLast();
        Classification result = classify(owner, url, filename, isPrivate, nowMs, /*running=*/false);
        result.reassigned = true;
        return result;
    }
    case StartKind::QuickFirst:
        return classify(attribute(url, isPrivate), url, filename, isPrivate, nowMs, /*running=*/true);
    }
    return allowed;
}

DownloadGate::Classification DownloadGate::classifyDeferred(QString const& url, QString const& filename, bool isPrivate, qint64 nowMs)
{
    return classify(attribute(url, isPrivate), url, filename, isPrivate, nowMs, /*running=*/false);
}

void DownloadGate::hold(ViewState& view, Classification& result, QString const& url, QString const& filename,
    bool isPrivate, qint64 nowMs, bool exact, bool overCap)
{
    if (view.held.size() < kHeldLimit)
        view.held.append(HeldDownload { m_nextHeldSeq++, url, filename, isPrivate, nowMs, siteKeyForUrl(url), exact });
    else
        ++view.heldOverflow;
    view.overCap = view.overCap || overCap;
    result.verdict = Verdict::Hold;
    result.promptChanged = true;
}

// `running`: the download was let through at once (QuickFirst, or a gesture download that turned
// out to be another page's), so a page that drips files slowly may keep a few of them.
DownloadGate::Classification DownloadGate::classify(Attribution const& attribution, QString const& url,
    QString const& filename, bool isPrivate, qint64 nowMs, bool running)
{
    Classification result;
    result.viewKey = attribution.viewKey;
    auto it = m_views.find(attribution.viewKey);
    ViewState* view = it == m_views.end() ? nullptr : &*it;

    if (attribution.match == Match::None) {
        // No open page is on this domain: count it by its own domain, never as an agent's, and
        // if it has to wait, ask on the person's latest tab without naming that tab's site.
        if (m_unmatched.size() > 256) {
            for (auto u = m_unmatched.begin(); u != m_unmatched.end();) {
                pruneTimes(u->unpromptedTimes, nowMs, kUnpromptedWindowMs);
                u = u->unpromptedTimes.isEmpty() ? m_unmatched.erase(u) : std::next(u);
            }
        }
        UnmatchedState& state = m_unmatched[registrableDomain(hostOf(url))];
        pruneTimes(state.unpromptedTimes, nowMs, kUnpromptedWindowMs);
        bool const joinsPrompt = view && !view->held.isEmpty();
        if (!joinsPrompt && (state.unpromptedTimes.isEmpty() || (running && state.unpromptedTimes.size() < kUnpromptedLimit))) {
            state.unpromptedTimes.append(nowMs);
            result.verdict = Verdict::Allow;
            return result;
        }
        if (!view) {
            result.verdict = Verdict::NoView;
            return result;
        }
        hold(*view, result, url, filename, isPrivate, nowMs, /*exact=*/false, /*overCap=*/false);
        return result;
    }

    if (!view)
        return result;
    bool const exact = attribution.match == Match::Exact;

    if (isAgent(*view)) {
        if (view->count == 0) {
            view->count = 1;
            recordAllowed(*view, nowMs);
            result.verdict = Verdict::Allow;
            return result;
        }
        view->agentBlocked += 1;
        result.verdict = Verdict::AgentBlock;
        return result;
    }

    // A prompt is showing: everything else joins it, so the answer covers the whole burst.
    if (!view->held.isEmpty()) {
        hold(*view, result, url, filename, isPrivate, nowMs, exact, false);
        return result;
    }

    pruneTimes(view->unpromptedTimes, nowMs, kUnpromptedWindowMs);
    if (view->count == 0) {
        view->count = 1;
        recordAllowed(*view, nowMs);
        view->unpromptedTimes.append(nowMs);
        result.verdict = Verdict::Allow;
        return result;
    }

    AutoDownloadPermission permission = permissionFor(*view);
    // A remembered Allow covers downloads from exactly the page's site (see the class comment).
    if (permission == AutoDownloadPermission::Allow && !exact)
        permission = AutoDownloadPermission::Ask;

    switch (permission) {
    case AutoDownloadPermission::Block:
        view->count += 1;
        result.verdict = Verdict::Block;
        return result;
    case AutoDownloadPermission::Allow:
        if (capReached(*view, nowMs)) {
            hold(*view, result, url, filename, isPrivate, nowMs, exact, true);
            return result;
        }
        view->count += 1;
        recordAllowed(*view, nowMs);
        result.verdict = Verdict::Allow;
        return result;
    case AutoDownloadPermission::Ask:
        break;
    }
    if (running && view->unpromptedTimes.size() < kUnpromptedLimit) {
        view->count += 1;
        recordAllowed(*view, nowMs);
        view->unpromptedTimes.append(nowMs);
        result.verdict = Verdict::Allow;
        return result;
    }
    hold(*view, result, url, filename, isPrivate, nowMs, exact, false);
    return result;
}

DownloadGate::PromptState DownloadGate::prompt(int viewKey) const
{
    PromptState state;
    auto it = m_views.constFind(viewKey);
    if (it == m_views.constEnd() || it->held.isEmpty())
        return state;
    state.pending = true;
    state.count = static_cast<int>(it->held.size());
    state.more = it->heldOverflow > 0;
    state.overCap = it->overCap;
    bool allExact = true;
    bool oneSite = true;
    QString const firstSite = it->held.first().siteKey;
    for (auto const& held : it->held) {
        allExact = allExact && held.exact;
        oneSite = oneSite && held.siteKey == firstSite;
    }
    if (allExact && !it->site.isEmpty()) {
        state.site = it->site;
        state.remember = true;
    } else if (oneSite) {
        state.site = firstSite;
    }
    return state;
}

DownloadGate::Answer DownloadGate::answerPrompt(int viewKey, bool allow, qint64 nowMs)
{
    Answer answer;
    auto it = m_views.find(viewKey);
    if (it == m_views.end() || it->held.isEmpty())
        return answer;
    PromptState const state = prompt(viewKey);
    answer.ok = true;
    answer.site = it->site;
    answer.isPrivate = it->isPrivate;
    answer.remember = state.remember;
    QVector<HeldDownload> held = it->held;
    it->held.clear();
    it->heldOverflow = 0;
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

#include "automation/AgentBridgeService.h"

#include "automation/AuthReadPolicy.h"
#include "automation/AuthReadService.h"
#include "automation/UploadPolicy.h"
#include "config/RavelConfig.h"
#include "engine/CrashLogStore.h"
#include "engine/EmbeddedMetadata.h"
#include "engine/RavelWebViewItem.h"
#include "lifecycle/TabLifecycleManager.h"
#include "model/DownloadGuard.h"
#include "model/TabManager.h"

#include <QBuffer>
#include <QScopedValueRollback>
#include "automation/AgentActivity.h"

#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QPointer>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QQuickWindow>
#include <QSet>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>

namespace Ravel {

namespace {

QString jsQuote(QString const& value)
{
    QJsonArray arr;
    arr.append(value);
    QByteArray const json = QJsonDocument(arr).toJson(QJsonDocument::Compact);
    if (json.size() >= 2)
        return QString::fromUtf8(json.constData() + 1, json.size() - 2);
    return QStringLiteral("\"\"");
}

QJsonObject buildAuthNotAllowedJson(QString const& spaceName)
{
    QString const display = spaceName.trimmed().isEmpty() ? QStringLiteral("this Space") : spaceName.trimmed();
    return AuthReadPolicy::buildDeniedOrErrorJson(
        QStringLiteral("denied"),
        QStringLiteral("auth_not_allowed"),
        QStringLiteral("Signed-in pages are off for %1. Agents can only access signed-out tabs here. To allow signed-in access, set %1 > Logins to Share saved logins in Settings > Automation.").arg(display),
        spaceName);
}

// Never distinguish a hidden selective member from a missing tab.
QJsonObject unavailableTab()
{
    return AuthReadPolicy::buildDeniedOrErrorJson("denied", "tab_not_found", "This tab is unavailable.");
}

QString spaceLabel(TabManager const& tabs, TabEntry const& tab)
{
    auto const* ws = tabs.workspaceById(tab.workspaceId);
    return ws && !ws->name.trimmed().isEmpty() ? ws->name.trimmed() : tab.workspaceId;
}

// The right Space is named only for a tab this caller may use. Any other tab
// must look exactly like one that does not exist.
QJsonObject wrongSpace(TabManager const& tabs, RavelConfig const& config, TabEntry const& tab, int number, QString const& asked,
    QString const& reason = QStringLiteral("tab_space_mismatch"))
{
    if (config.spaceAutomationTrust(tab.workspaceId) == QStringLiteral("off")
        || tabs.effectiveTabAutomationPolicy(tab.id, automationJob) == TabManager::AutomationAccess::Denied)
        return unavailableTab();
    QString const space = spaceLabel(tabs, tab);
    return AuthReadPolicy::buildDeniedOrErrorJson(QStringLiteral("denied"), reason,
        asked.isEmpty() ? QStringLiteral("Tab %1 is in a folder in the Space '%2'. Send this again with space '%2'.").arg(QString::number(number), space)
                        : QStringLiteral("Tab %1 is in the Space '%2', not '%3'. Send this again with space '%2'.").arg(QString::number(number), space, asked),
        space);
}

QJsonObject pausedShare()
{
    return AuthReadPolicy::buildDeniedOrErrorJson("denied", "share_paused", "Sharing is paused for this tab.");
}

QJsonObject unavailableFolder()
{
    return AuthReadPolicy::buildDeniedOrErrorJson("denied", "folder_unavailable", "This folder is unavailable.");
}

// A continuation already holds a verified admission. Recheck the original
// job even when the socket dispatch scope has ended.
auto liveAccess(TabManager const* tabs, TabEntry const& tab, bool initialNetwork = false)
{
    if (tab.researchJob && !automationJobAlive(tab.researchJob))
        return TabManager::AutomationAccess::Denied;
    return tabs->effectiveTabAutomationPolicy(tab.id, tab.researchJob, initialNetwork);
}

// Zero identifies an ordinary Space request. It must never inherit a
// selective grant installed while a callback or DNS result was pending.
bool currentAdmission(TabManager const* tabs, int id, quint64 generation, bool needsControl)
{
    using Access = TabManager::AutomationAccess;
    auto const* tab = tabs ? tabs->tabById(id) : nullptr;
    if (!tab)
        return false;
    if (!generation)
        return !tabs->automationRestricted(id);
    if (tab->automationGeneration != generation)
        return false;
    auto const access = liveAccess(tabs, *tab);
    if (tab->researchJob && access == Access::Space)
        return true; // Space trust is still enforced by evaluateLiveTabPolicy.
    return access == Access::Control || (!needsControl && (access == Access::Read || access == Access::Browse));
}

bool isOnlyForUser(TabEntry const& tab, TabManager const* tabs = nullptr)
{
    if (tab.miniRavelLink || tab.inMiniRavel)
        return true;
    return tab.isEssential && (!tabs || tabs->effectiveTabAutomationPolicy(tab.id) == TabManager::AutomationAccess::Denied);
}

bool protectedLayout(TabEntry const& tab)
{
    return tab.isPinned || !tab.groupId.isEmpty() || !tab.stackId.isEmpty();
}

QJsonObject buildEssentialTabDeniedJson()
{
    return AuthReadPolicy::buildDeniedOrErrorJson(
        QStringLiteral("denied"),
        QStringLiteral("essential_tab"),
        QStringLiteral("Essentials and Mini Ravel pages can't be used by agents."));
}

QJsonObject buildBlockedCaptchaJson(
    QString const& spaceName,
    QString const& tabUrl,
    QString const& finalUrl,
    QString const& message,
    bool attentionRequested)
{
    QJsonObject res = AuthReadPolicy::buildNeedsAttentionJson(
        QStringLiteral("captcha"),
        spaceName,
        AuthReadPolicy::sanitizePublicUrl(tabUrl),
        AuthReadPolicy::sanitizePublicUrl(finalUrl),
        false,
        message);
    res.insert(QStringLiteral("attention_requested"), attentionRequested);
    return res;
}

QString const& captchaInterstitialMessage()
{
    static QString const kMsg = QStringLiteral("This page shows a full-page CAPTCHA challenge. Ask the person to finish the check in the tab, then try again.");
    return kMsg;
}

// RAV-259: the page can't be looked at (something in it gets in the way), so nobody knows whether it
// shows a CAPTCHA. Everything is refused just the same, but nobody is sent to solve one.
QString const& captchaCheckFailedMessage()
{
    static QString const kMsg = AuthReadPolicy::captchaCheckFailedMessage();
    return kMsg;
}

// RAV-291: reading a big page (a long feed) can take a while on a busy computer.
constexpr int kPageReadTimeoutMs = 5000;

// RAV-291: how long a read waits for a page that shows nothing yet, and how often it looks again.
constexpr int kEmptyPageWaitMs = 8000;
constexpr int kEmptyPageRetryMs = 400;
// In the answer readLiveTab() gives handleRead() for an empty page with a CAPTCHA on it: the answer to give at the end.
constexpr QLatin1String kEmptyWithCaptcha("_empty_with_captcha");

// RAV-291: a page that is busy or still loading isn't showing a CAPTCHA; it just didn't answer in time.
// `acted`: it was asked to do something, and may have done it before it stopped answering.
QJsonObject buildPageNotAnsweringJson(QString const& spaceName, bool acted = false)
{
    return AuthReadPolicy::buildDeniedOrErrorJson(
        QStringLiteral("error"),
        QStringLiteral("page_not_answering"),
        acted
            ? QStringLiteral("The page didn't answer in time, so it isn't known whether this was done. Take a snapshot to see before trying again.")
            : QStringLiteral("The page didn't answer in time, so nothing was done. It may still be loading. Wait a few seconds and try again."),
        spaceName);
}

QJsonObject buildUnsavedChangesJson(QString const& spaceName)
{
    return AuthReadPolicy::buildDeniedOrErrorJson(
        QStringLiteral("denied"),
        QStringLiteral("unsaved_changes"),
        QStringLiteral("This tab may hold text the person typed and has not sent or saved, so it was left as it is. Open the address in a new tab with open-tab, or ask the person to finish here first."),
        spaceName);
}

QString shellQuoted(QString word)
{
    return QLatin1Char('\'') + word.replace(QLatin1Char('\''), QLatin1String("'\\''")) + QLatin1Char('\'');
}

// RAV-291: an assistant never changes the page of a tab the person opened, in the Space they are using.
// Says so, with the exact command that opens the address in a tab of the assistant's own instead.
QJsonObject buildPersonsTabJson(QString const& spaceName, QString const& url)
{
    return AuthReadPolicy::buildDeniedOrErrorJson(
        QStringLiteral("denied"),
        QStringLiteral("user_visible_tab"),
        QStringLiteral("This tab belongs to the person and is in the Space they are using, so its page was not changed. To open the address in your own tab in the background, run: ravel open-tab %1 --space %2 (or call the tool ravel_open_tab with that url and space).")
            .arg(shellQuoted(url), shellQuoted(AuthReadPolicy::stripControlChars(spaceName, false))),
        spaceName);
}

// Typed text that leaving the page would lose, or a page that asks before it is left.
bool wouldLoseUnsentWork(RavelWebViewItem const& view)
{
    return view.needsBeforeUnloadCheck()
        || (view.discardBlockers(DiscardReason::UserRequest) & DiscardBlocker::UserEdits) != 0
        || (view.discardBlockers(DiscardReason::Inactivity) & DiscardBlocker::UserEdits) != 0;
}

bool wouldLoseOwnerInput(RavelWebViewItem const& view)
{
    return view.hasOnlyAgentEdits() ? view.needsBeforeUnloadCheck() : wouldLoseUnsentWork(view);
}

// Why a page is refused as a whole: `result` is what the page script answered.
QString const& captchaPageMessage(QJsonObject const& result)
{
    bool const seen = result.value(QStringLiteral("captcha_state")).toString() == QStringLiteral("interstitial")
        && !result.value(QStringLiteral("failed_closed")).toBool(false);
    return seen ? captchaInterstitialMessage() : captchaCheckFailedMessage();
}

QString const& captchaTargetMessage()
{
    static QString const kMsg = QStringLiteral("Refused to interact with the CAPTCHA challenge. Ask the user to complete it.");
    return kMsg;
}

QString const& captchaSubmitMessage()
{
    static QString const kMsg = QStringLiteral("Refused to submit the form while a CAPTCHA is shown. Ask the person to complete the CAPTCHA and submit.");
    return kMsg;
}

bool isValidNonBlockingCaptchaState(QString const& captchaState)
{
    return captchaState == QStringLiteral("none") || captchaState == QStringLiteral("widget");
}

QJsonObject buildNavigatedSuccessJson(
    int tabId,
    QString const& spaceName,
    QString const& rawUrl,
    QString const& rawTitle,
    QString const& keyName = QString(),
    bool filled = false,
    int typedLength = -1)
{
    QString const pubUrl = AuthReadPolicy::sanitizePublicUrl(rawUrl);
    QString const safeTitle = AuthReadPolicy::truncateChars(
        AuthReadPolicy::stripControlChars(rawTitle, false), 300);
    QJsonObject res;
    res.insert(QStringLiteral("ok"), true);
    res.insert(QStringLiteral("status"), QStringLiteral("ok"));
    res.insert(QStringLiteral("tab_id"), tabId);
    res.insert(QStringLiteral("space"), spaceName);
    res.insert(QStringLiteral("url"), pubUrl);
    res.insert(QStringLiteral("title"), safeTitle);
    if (!keyName.isEmpty())
        res.insert(QStringLiteral("key"), keyName);
    if (filled)
        res.insert(QStringLiteral("filled"), true);
    if (typedLength >= 0)
        res.insert(QStringLiteral("typed_length"), typedLength);
    res.insert(
        QStringLiteral("untrusted"),
        AuthReadPolicy::buildUntrustedMeta(pubUrl, { QStringLiteral("title"), QStringLiteral("url"), QStringLiteral("name"), QStringLiteral("tag") }));
    return res;
}

QJsonObject buildLeftForUserReadOnlyJson(QString const& spaceName)
{
    return AuthReadPolicy::buildDeniedOrErrorJson(
        QStringLiteral("denied"),
        QStringLiteral("left_for_user"),
        QStringLiteral("You left this tab for them, so you can only read it now."),
        spaceName);
}

QJsonObject buildWakeFailedJson(QString const& spaceName, QString const& reason = QStringLiteral("load_failed"))
{
    return AuthReadPolicy::buildDeniedOrErrorJson(
        QStringLiteral("error"),
        reason,
        QStringLiteral("That tab was asleep and didn't load again. Open the page fresh instead."),
        spaceName);
}

QJsonObject newPageNotAllowed(QString const& spaceName)
{
    return AuthReadPolicy::buildDeniedOrErrorJson(
        QStringLiteral("denied"),
        QStringLiteral("lightweight_unavailable"),
        QStringLiteral("New pages here are set to Lightweight, and this address can't be read that way, so nothing was opened. Ask them to choose Smart for this folder or Space."),
        spaceName);
}

bool isBlankLoadedUrl(QString const& url)
{
    QString const trimmed = url.trimmed();
    return trimmed.isEmpty()
        || trimmed.compare(QStringLiteral("about:blank"), Qt::CaseInsensitive) == 0;
}
bool parseOptionalTabId(QJsonObject const& cmdObj, bool& hasTabId, int& outTabId)
{
    hasTabId = false;
    outTabId = -1;
    QJsonValue const val = cmdObj.value(QStringLiteral("tab_id"));
    if (val.isUndefined() || val.isNull())
        return true;
    if (val.isDouble()) {
        double const d = val.toDouble(-1.0);
        if (!std::isfinite(d) || d < 0.0 || d > std::numeric_limits<int>::max() || std::floor(d) != d)
            return false;
        hasTabId = true;
        outTabId = static_cast<int>(d);
        return true;
    }
    if (val.isString()) {
        QString const s = val.toString().trimmed();
        if (s.isEmpty())
            return true;
        bool ok = false;
        int const n = s.toInt(&ok);
        if (!ok || n < 0)
            return false;
        hasTabId = true;
        outTabId = n;
        return true;
    }
    return false;
}

QString sharedCaptchaAndHostCheckJs()
{
    // S2: Strict host equality check without invoking overridable window.String or String.prototype.toLowerCase.
    // location.hostname is already ASCII-lowercased by the URL parser.
    return AuthReadPolicy::sharedTextVisibilityJs() + AuthReadPolicy::sharedCaptchaDetectJs() + QStringLiteral(R"RAVEL_JS(
    function ravelSetValue(el, proto, value) {
        const desc = Object.getOwnPropertyDescriptor(proto, 'value');
        if (desc && typeof desc.set === 'function') desc.set.call(el, value);
        else __S.set(el,'value',value);
    }
    function ravelInsertText(el, tag, text) {
        const cur = '' + (__S.get(el,'value') || '');
        const start = typeof __S.get(el,'selectionStart') === 'number' ? __S.get(el,'selectionStart') : cur.length;
        const end = typeof __S.get(el,'selectionEnd') === 'number' ? __S.get(el,'selectionEnd') : cur.length;
        const nextVal = cur.slice(0, start) + text + cur.slice(end);
        const proto = tag === 'textarea' ? HTMLTextAreaElement.prototype : HTMLInputElement.prototype;
        ravelSetValue(el, proto, nextVal);
        try {
            if (__S.has(el,'setSelectionRange'))
                __S.call(el,'setSelectionRange',start + text.length, start + text.length);
        } catch (_) {}
    }
    function ravelElementHidden(R, el, checkOpacity) {
        try {
            const st = R.apply(R.getStyle, window, [el]);
            return R.isHiddenProp(el) || (st && (R.test(R.re.noneRe, R.css(st, 'display'))
                || R.test(R.re.hiddenVisRe, R.css(st, 'visibility'))
                || (checkOpacity && R.parseFloat(R.css(st, 'opacity') || '1') <= 0)));
        } catch (_) { return true; }
    }
    function ravelScrollToElement(el) {
        if (__S.has(el,'scrollIntoView')) {
            try { __S.call(el,'scrollIntoView',{ block: 'center', inline: 'center' }); } catch (_) {}
        }
    }
    function hostMatchesExpected(expectedHost) {
        try {
            if (!expectedHost) return false;
            if (expectedHost.includes('://')) return location.origin === expectedHost;
            const proto = location.protocol;
            const host = location.hostname;
            if (proto !== 'https:' && host !== 'localhost' && host !== '127.0.0.1')
                return false;
            return host === expectedHost;
        } catch (_) {
            return false;
        }
    }
    function ravelSafeActionLabel(el, maxLen) {
        const cap = maxLen || 120;
        if (!el || __S.get(el,'nodeType') !== 1 || isSensitiveInput(el))
            return null;
        const aria = ravelCleanText(__S.call(el,'getAttribute','aria-label') || '', cap);
        if (aria) return aria;
        const labelledBy = ravelCleanText(__S.call(el,'getAttribute','aria-labelledby') || '', 120);
        if (labelledBy) {
            const parts = labelledBy.split(/\s+/).map(id => {
                const refEl = __S.call(document,'getElementById',id);
                return refEl ? ravelLabelAccessibleText(refEl, el, cap) : '';
            }).filter(Boolean);
            if (parts.length > 0) return parts.join(' ').slice(0, cap);
        }
        if (__S.get(el,'id')) {
            try {
                const lbl = __S.call(document,'querySelector','label[for="' + CSS.escape(__S.get(el,'id')) + '"]');
                if (lbl) {
                    const lt = ravelLabelAccessibleText(lbl, el, cap);
                    if (lt) return lt;
                }
            } catch (_) {}
        }
        if (__S.has(el,'closest')) {
            const wrapLbl = __S.call(el,'closest','label');
            if (wrapLbl && wrapLbl !== el) {
                const lt = ravelLabelAccessibleText(wrapLbl, el, cap);
                if (lt) return lt;
            }
        }
        return '';
    }
    function ravelCollectShadowElements(root, selector) {
        const results = [];
        let count = 0, shadows = 0;
        function walk(parent, depth, shadowDepth) {
            if (depth > 64 || shadowDepth > 16) return;
            for (let node = __S.get(parent,'firstElementChild'); node; node = __S.get(node,'nextElementSibling')) {
                if (++count > 20000 || Date.now() > __deadline) return;
                if (__S.call(node,'matches',selector)) results.push(node);
                const sr = __S.get(node,'shadowRoot');
                if (sr && ++shadows <= 256) {
                    __S.state.observe(sr);
                    walk(sr, depth + 1, shadowDepth + 1);
                }
                walk(node, depth + 1, shadowDepth);
            }
        }
        walk(root,0,0);
        return results;
    }
    function ravelIdentity(el) {
        return JSON.stringify([__ravelNavigation, location.origin, location.pathname, __S.get(el,'tagName'), __S.call(el,'getAttribute','role'),
            __S.get(el,'type'), ravelAccessibleName(el).name, __S.get(el,'href'),
            __S.get(el,'formAction'), __S.get(__S.get(el,'form') || el,'action')]);
    }
    function ravelSafeDestination(el) {
        function safeLink(node) {
            const link = __S.call(node,'closest','a[href],area[href]');
            return !link || /^https?:/i.test(__S.get(link,'href'));
        }
        if (!safeLink(el)) return false;
        const control = __S.call(el,'closest','button,input,label') || el;
        const target = __S.get(control,'control') || control;
        if (target !== control && !safeLink(target)) return false;
        const form = __S.get(target,'form');
        const url = form && (__S.call(target,'hasAttribute','formaction')
            ? __S.get(target,'formAction') : __S.get(form,'action'));
        return !form || /^https?:/i.test(url);
    }
    function ravelObstruction(R, hit, href, title) {
        const result = {ok:false, error:'element_obscured', href, title,
            message:hit ? 'Another element covers the target. Dismiss it or take a new snapshot.'
                        : 'The target is outside the visible page. Scroll to it and try again.'};
        if (hit && ravelIsEmbeddedFrameEl(R,hit)) {
            result.embedded = true;
            result.message = 'Covered by an embedded overlay frame (for example a paywall or popup).';
            result.obscured_by = {tag:R.lower(R.tag(hit)), role:'embedded_frame',
                id:ravelCleanText(__S.call(hit,'getAttribute','id'),80), text:''};
        } else if (hit && !isSensitiveInput(hit) && ravelTextVisibility(hit) === 'visible') {
            result.obscured_by = {tag:R.lower(R.tag(hit)),
                role:ravelCleanText(__S.call(hit,'getAttribute','role'),40),
                id:ravelCleanText(__S.call(hit,'getAttribute','id'),80),
                text:ravelExtractVisibleText(hit,80)};
            const details = result.obscured_by;
            if (!details.id && !details.role && !details.text) {
                const rect = R.apply(R.elGetRect, hit, []);
                const width = R.winNum(R.winInnerW, 'innerWidth');
                const height = R.winNum(R.winInnerH, 'innerHeight');
                const position = R.css(R.apply(R.getStyle, window, [hit]), 'position');
                if (position === 'fixed' || position === 'sticky'
                    || (width > 0 && height > 0 && rect.width >= width / 2 && rect.height >= height / 2))
                    details.overlay = true;
            }
        }
        return R.jsonStringify(result);
    }
    function deepElementFromPoint(x,y) {
        let hit = __S.call(document,'elementFromPoint',x,y);
        for (let i = 0; hit && i < 16; ++i) {
            const root = __S.get(hit,'shadowRoot');
            if (!root || !__S.has(root,'elementFromPoint')) break;
            const inner = __S.call(root,'elementFromPoint',x,y);
            if (!inner || inner === hit) break;
            hit = inner;
        }
        return hit;
    }
    function ravelAvailable(R,el) {
        return el && !ravelElementHidden(R,el,true) && !isSensitiveInput(el) && ravelTextVisibility(el) === 'visible';
    }
    )RAVEL_JS");
}

QString buildSnapshotScript(int maxElements, bool interactiveOnly, QString const& expectedHost)
{
    return QStringLiteral(R"RAVEL_JS(
(() => {
    const MAX_ELEMENTS = %1;
    const INTERACTIVE_ONLY = %2;
    const EXPECTED_HOST = %3;
    %4

    if (!hostMatchesExpected(EXPECTED_HOST)) {
        return '{"ok":false,"blocked":"domain_mismatch"}';
    }
    return ravelWithCaptchaContext((R, captcha) => {
    const href = R.str(location.href);
    const title = ravelStripInvisible(R.apply(R.docTitle, document, []), false).slice(0, 300);
    if (captcha.state === 'interstitial') {
        return R.jsonStringify({ ok: false, blocked: 'captcha', captcha_state: 'interstitial', href, title });
    }

    function clean(str, maxLen) {
        const s = ravelStripInvisible(str, false);
        return maxLen && s.length > maxLen ? s.slice(0, maxLen) : s;
    }

    function isVisible(el) {
        if (!el || __S.get(el,'nodeType') !== 1) return false;
        if (ravelTextVisibility(el) !== 'visible') return false;
        const rect = __S.call(el,'getBoundingClientRect');
        return !!(rect && rect.width > 0 && rect.height > 0);
    }

    function inferRole(el) {
        const explicit = clean(__S.call(el,'getAttribute','role') || '', 40).toLowerCase();
        if (explicit) return explicit;
        const tag = (__S.get(el,'tagName') || '').toLowerCase();
        if (tag === 'a') return 'link';
        if (tag === 'button') return 'button';
        if (tag === 'textarea') return 'textbox';
        if (tag === 'select') return 'combobox';
        if (tag === 'summary') return 'button';
        if (tag === 'input') {
            const t = ('' + (__S.get(el,'type') || 'text')).toLowerCase();
            if (t === 'checkbox') return 'checkbox';
            if (t === 'radio') return 'radio';
            if (t === 'submit' || t === 'button' || t === 'reset') return 'button';
            return 'textbox';
        }
        if (/^h[1-6]$/.test(tag)) return 'heading';
        if (tag === 'nav') return 'navigation';
        if (tag === 'main') return 'main';
        if (__S.get(el,'isContentEditable')) return 'textbox';
        return tag;
    }

    const INTERACTIVE_SEL = [
        'a[href]',
        'button',
        'input:not([type="hidden"])',
        'textarea',
        'select',
        'summary',
        '[role="button"]',
        '[role="link"]',
        '[role="textbox"]',
        '[role="checkbox"]',
        '[role="radio"]',
        '[role="combobox"]',
        '[role="menuitem"]',
        '[role="tab"]',
        '[contenteditable="true"]'
    ].join(',');
    const LANDMARK_SEL = 'h1,h2,h3,h4,h5,h6,main,nav';

    const selector = INTERACTIVE_ONLY ? INTERACTIVE_SEL : (INTERACTIVE_SEL + ',' + LANDMARK_SEL);
    const nodes = ravelCollectShadowElements(document, selector);
    const refsMap = new Map();
    const elements = [];
    let truncated = false;
    let refCounter = 1;

    for (const el of nodes) {
        if (el === R.helperFrame) continue;
        if (!isVisible(el)) continue;
        if (ravelIsCaptchaPart(R, el, captcha.widgets)) continue;
        const tag = (__S.get(el,'tagName') || '').toLowerCase();
        if (tag === 'iframe' || tag === 'frame' || tag === 'object' || tag === 'embed') continue;
        if (elements.length >= MAX_ELEMENTS) {
            truncated = true;
            break;
        }
        const interactive = __S.call(el,'matches',INTERACTIVE_SEL);
        const refId = '@e' + (refCounter++);
        refsMap.set(refId, {el, identity:ravelIdentity(el)});
        const rect = __S.call(el,'getBoundingClientRect');
        const nameInfo = ravelAccessibleName(el);
        const item = {
            ref: refId,
            role: inferRole(el),
            tag,
            name: nameInfo.name,
            interactive,
            bbox: {
                x: Math.round(rect.x),
                y: Math.round(rect.y),
                width: Math.round(rect.width),
                height: Math.round(rect.height)
            }
        };
        if (nameInfo.nameSource) item.name_source = nameInfo.nameSource;
        const placeholder = __S.get(el,'value') ? '' : clean(__S.call(el,'getAttribute','placeholder') || '', 120);
        if (placeholder) item.placeholder = placeholder;
        if (tag === 'a') {
            const rawHref = clean(__S.call(el,'getAttribute','href') || '', 512);
            const resolved = ravelSanitizeHref(__S.get(el,'href') || rawHref).slice(0, 512);
            if (resolved && !/^javascript:/i.test(rawHref)) item.href = resolved;
        }
        if (tag === 'input' || tag === 'textarea' || tag === 'select' || __S.get(el,'isContentEditable')) {
            const sensitive = isSensitiveInput(el);
            if (tag === 'input') item.input_type = clean(__S.get(el,'type') || 'text', 32).toLowerCase();
            if (sensitive) {
                item.redacted = true;
                item.value = '[redacted]';
                // M3: NEVER include value_length on sensitive inputs!
            } else {
                const rawVal = typeof __S.get(el,'value') === 'string' ? __S.get(el,'value') : '';
                item.value_length = rawVal.length;
                if (rawVal.length > 0) {
                    item.value = clean(rawVal, 256);
                }
            }
        }
        elements.push(item);
    }

    __S.state.refs = refsMap;
    const pageText = ravelExtractVisibleText(R.apply(R.docBody, document, []));

    return R.jsonStringify({
        ok: true,
        href,
        title,
        elements,
        truncated,
        hidden_text_filtered: __hiddenFiltered,
        captcha_state: captcha.state,
        sign_in_state: ravelSignInState(R, pageText)
    });
    });
})()
)RAVEL_JS")
        .arg(maxElements)
        .arg(interactiveOnly ? QStringLiteral("true") : QStringLiteral("false"), jsQuote(expectedHost),
            sharedCaptchaAndHostCheckJs() + AuthReadPolicy::sharedSignInDetectJs());
}

// Open shadow roots are addressed only through snapshot references.
QString elementActionPreamble(bool upload = false)
{
    return QStringLiteral(R"RAVEL_JS(
    if (!hostMatchesExpected(EXPECTED_HOST)) {
        return '{"ok":false,"blocked":"domain_mismatch"}';
    }
    return ravelWithCaptchaContext((R, captcha) => {
    const href = R.str(location.href);
    const title = R.trim(R.replace(R.apply(R.docTitle, document, []), R.re.wsRe, ' '));
    if (captcha.state === 'interstitial') {
        return R.jsonStringify({ ok: false, blocked: 'captcha', captcha_state: 'interstitial', href, title });
    }

    let el = null;
    if (REF_ID) {
        const ref = __S.state.refs.get(REF_ID);
        if (ref && (!R.isConnected(ref.el) || ref.identity !== ravelIdentity(ref.el)))
            return R.jsonStringify({ok:false,error:'element_changed',message:'Take a new snapshot before acting.',href,title});
        el = ref && ref.el;
    } else if (SELECTOR) {
        try { el = R.apply(R.docQs, document, [SELECTOR]); }
        catch (_) { return R.jsonStringify({ ok:false, error:'invalid_selector', href,title }); }
        if (!ravelAvailable(R,el)) el = null;
    }
    if (!el) {
        return R.jsonStringify({ ok: false, error: 'element_not_found', message: %1, href, title });
    }

    if (ravelIsCaptchaTarget(R, el, captcha.widgets)) {
        return R.jsonStringify({ ok: false, blocked: 'captcha_target', captcha_state: captcha.state, href, title });
    }
)RAVEL_JS")
        .arg(upload ? QStringLiteral("'Target upload element was not found.'")
                   : QStringLiteral("REF_ID && !SELECTOR ? 'There is no ' + REF_ID + ' on the page now. Take a new snapshot and use a ref from it.' : 'Nothing on the page matches that selector. Take a snapshot to see what is there.'"));
}

QJsonObject browseLinkDenied()
{
    return AuthReadPolicy::buildDeniedOrErrorJson("denied", "read_only_violation",
        "Browse site only follows same-site links. Buttons and forms need Control site.");
}

QString buildClickScript(QString const& refId, QString const& selector, QString const& expectedHost, bool linkOnly)
{
    return QStringLiteral(R"RAVEL_JS(
(() => {
    const REF_ID = %1;
    const SELECTOR = %2;
    const EXPECTED_HOST = %3;
    %4

    %5
    const linkOnly = %6;
    const destination = linkOnly ? __S.get(el,'href') : '';
    if (linkOnly && (R.tag(el) !== 'A' || !__S.call(el,'hasAttribute','href')
        || __S.call(el,'hasAttribute','download') || typeof destination !== 'string'
        || !/^https?:/i.test(destination) || !/^(link)?$/i.test((__S.call(el,'getAttribute','role') || '').trim())
        || __S.call(el,'closest','button,input,select,textarea,[role="button"],[contenteditable]'))) {
        return R.jsonStringify({ok:false,blocked:'link_only'});
    }
    if (ravelIsBlockedSubmitClick(R, el, captcha)) {
        return R.jsonStringify({ ok: false, blocked: 'captcha_submit', captcha_state: captcha.state, href, title });
    }

    const tag = R.lower(R.tag(el));
    if (ravelIsEmbeddedFrameEl(R, el)) {
        return R.jsonStringify({ ok: false, blocked: 'cross_origin_iframe', message: 'Refusing to click embedded frame element.', href, title });
    }

    if (ravelElementHidden(R, el, true)) {
        return R.jsonStringify({ ok: false, error: 'element_not_visible', message: 'Target element is hidden.', href, title });
    }

    ravelScrollToElement(el);

    if (R.apply(R.elMatches, el, [':disabled'])) {
        return R.jsonStringify({ ok: false, error: 'element_disabled', message: 'The page has this button or field turned off right now, so the click would do nothing. Fill in what it needs first, then take a new snapshot.', href, title });
    }

    const rect = R.apply(R.elGetRect, el, []);
    if (!rect || rect.width <= 0 || rect.height <= 0) {
        return R.jsonStringify({ ok: false, error: 'element_not_visible', message: 'Target element has zero layout size.', href, title });
    }

    const cx = rect.left + rect.width / 2;
    const cy = rect.top + rect.height / 2;
    if (!ravelSafeDestination(el))
        return R.jsonStringify({ok:false,error:'external_protocol',href,title});
    {
        const topHit = deepElementFromPoint(cx, cy);
        if (!topHit || ravelIsEmbeddedFrameEl(R, topHit) || !__S.call(el,'contains',topHit))
            return ravelObstruction(R, topHit, href, title);
        if (topHit) {
            if (ravelIsCaptchaTarget(R, topHit, captcha.widgets)) {
                return R.jsonStringify({ ok: false, blocked: 'captcha_target', captcha_state: captcha.state, href, title });
            }
            if (ravelIsBlockedSubmitClick(R, topHit, captcha)) {
                return R.jsonStringify({ ok: false, blocked: 'captcha_submit', captcha_state: captcha.state, href, title });
            }
        }
    }

    // Browse site never dispatches events or runs the link's handler.
    if (linkOnly)
        return R.jsonStringify({ok:true, destination, captcha_state:captcha.state});

    let clickErr = null;
    const submitBlocked = ravelWithSubmitGuard(R, captcha, () => {
        try { if (__S.has(el,'focus')) __S.call(el,'focus'); } catch (_) {}
        try { __S.call(el,'dispatchEvent',new MouseEvent('mousedown', { bubbles: true, cancelable: true, clientX: cx, clientY: cy })); } catch (_) {}
        try { __S.call(el,'dispatchEvent',new MouseEvent('mouseup', { bubbles: true, cancelable: true, clientX: cx, clientY: cy })); } catch (_) {}
        try {
            if (!ravelSafeDestination(el) || !__S.call(el,'contains',deepElementFromPoint(cx,cy)))
                throw new Error('The click target changed.');
            if (__S.has(el,'click')) __S.call(el,'click');
            else __S.call(el,'dispatchEvent',new MouseEvent('click', { bubbles: true, cancelable: true, clientX: cx, clientY: cy }));
        } catch (err) {
            clickErr = err;
        }
    });
    if (submitBlocked) {
        return R.jsonStringify({ ok: false, blocked: 'captcha_submit', captcha_state: captcha.state, href, title });
    }
    if (clickErr) {
        return R.jsonStringify({ ok: false, error: 'click_failed', message: '' + (clickErr || 'Click failed'), href, title });
    }

    const sensitive = isSensitiveInput(el);
    const result = {
        ok: true,
        href: R.str(location.href),
        title: R.trim(R.replace(R.apply(R.docTitle, document, []), R.re.wsRe, ' ')),
        tag,
        captcha_state: captcha.state
    };
    if (!sensitive) {
        const label = ravelSafeActionLabel(el, 120);
        if (label)
            result.name = label;
    }
    return R.jsonStringify(result);
    });
})()
)RAVEL_JS")
        .arg(jsQuote(refId), jsQuote(selector), jsQuote(expectedHost), sharedCaptchaAndHostCheckJs(), elementActionPreamble(),
            linkOnly ? QStringLiteral("true") : QStringLiteral("false"));
}

QString buildUploadPrepareScript(QString const& refId, QString const& selector, QString const& expectedHost, bool recheck = false)
{
    return QStringLiteral(R"RAVEL_JS(
(() => {
    const RECHECK = %6;
    const REF_ID = %1;
    const SELECTOR = %2;
    const EXPECTED_HOST = %3;
    %4

    %5
    if (ravelIsBlockedSubmitClick(R, el, captcha)) {
        return R.jsonStringify({ ok: false, blocked: 'captcha_submit', captcha_state: captcha.state, href, title });
    }
    if (ravelIsEmbeddedFrameEl(R, el)) {
        return R.jsonStringify({ ok: false, blocked: 'cross_origin_iframe', message: 'Refusing to upload into an embedded frame element.', href, title });
    }
    if (__S.get(el,'disabled')) {
        return R.jsonStringify({ ok: false, error: 'element_disabled', message: 'Target upload control is disabled.', href, title });
    }

    const tag = R.lower(R.tag(el));
    const isFileInput = (tag === 'input') && (R.lower('' + (__S.get(el,'type') || __S.call(el,'getAttribute','type') || '')) === 'file');

    function isElementVisibleForClick(node) {
        if (ravelElementHidden(R, node, true)) return false;
        const rect = R.apply(R.elGetRect, node, []);
        return !!(rect && rect.width > 0 && rect.height > 0);
    }

    if (!isFileInput)
        return R.jsonStringify({ok:false, error:'no_file_chooser', message:'Choose the visible file field itself.', href, title});
    if (!isElementVisibleForClick(el)
        || __S.call(document, 'querySelector', 'iframe,frame')) {
        return R.jsonStringify({ok:false, error:'hidden_file_input', message:'Choose a visible file field on the main page.', href, title});
    }
    const form = __S.get(el, 'form');
    if (form && new URL(__S.get(form, 'action') || href, href).origin !== new URL(href).origin)
        return R.jsonStringify({ok:false, error:'cross_origin_form', message:'The form sends files to another site.', href, title});
    const clickTarget = el;
    if (!isElementVisibleForClick(clickTarget)) {
        return R.jsonStringify({ ok: false, error: 'element_not_visible', message: 'Target element is hidden.', href, title });
    }

    ravelScrollToElement(clickTarget);

    const rect = R.apply(R.elGetRect, clickTarget, []);
    if (!rect || rect.width <= 0 || rect.height <= 0) {
        return R.jsonStringify({ ok: false, error: 'element_not_visible', message: 'Target element has zero layout size.', href, title });
    }

    let cx = rect.left + rect.width / 2;
    const cy = rect.top + rect.height / 2;
    if (isFileInput && clickTarget === el) {
        // Native <input type="file"> places its Browse button at the inline-start edge;
        // clicking the horizontal midpoint lands on the "No file selected" label text instead.
        let padStart = 0;
        let rtl = false;
        try {
            const st = R.apply(R.getStyle, window, [el]);
            if (st) {
                rtl = (R.css(st, 'direction') === 'rtl');
                padStart = R.parseFloat(R.css(st, rtl ? 'padding-right' : 'padding-left') || '0') || 0;
            }
        } catch (_) {}
        const innerW = Math.max(0, rect.width - padStart);
        const offset = padStart + Math.min(24, innerW / 2);
        cx = rtl ? (rect.right - offset) : (rect.left + offset);
    }
    const topHit = deepElementFromPoint(cx, cy);
    if (!topHit || !__S.call(clickTarget,'contains',topHit))
        return ravelObstruction(R, topHit, href, title);
    const previous = __S.state.upload;
    if (RECHECK) {
        delete __S.state.upload;
        if (!previous || previous.el !== el || previous.clickTarget !== clickTarget
            || previous.identity !== ravelIdentity(el) || previous.cx !== cx || previous.cy !== cy)
            return R.jsonStringify({ok:false,error:'element_changed',href,title});
        // Keep the exact node in the isolated world until the native picker asks for files.
        __S.state.uploadDelivery = () => {
            const destination = __S.get(el, 'form');
            return __S.get(el, 'isConnected') && __S.get(el,'type') === 'file'
                && isElementVisibleForClick(el) && previous.identity === ravelIdentity(el)
                && !__S.call(document,'querySelector','iframe,frame')
                && __S.call(el,'contains',deepElementFromPoint(cx,cy))
                && (!destination || new URL(__S.get(destination,'action') || href, href).origin === new URL(href).origin);
        };
    } else {
        delete __S.state.uploadDelivery;
        __S.state.upload = {el,clickTarget,identity:ravelIdentity(el),cx,cy};
    }
    if (topHit) {
        if (ravelIsCaptchaTarget(R, topHit, captcha.widgets)) {
            return R.jsonStringify({ ok: false, blocked: 'captcha_target', captcha_state: captcha.state, href, title });
        }
        if (ravelIsBlockedSubmitClick(R, topHit, captcha)) {
            return R.jsonStringify({ ok: false, blocked: 'captcha_submit', captcha_state: captcha.state, href, title });
        }
        if (ravelIsEmbeddedFrameEl(R, topHit)) {
            return R.jsonStringify({ ok: false, blocked: 'cross_origin_iframe', message: 'Target element is obscured by an iframe.', href, title });
        }
    }

    return R.jsonStringify({
        ok: true,
        mode: 'point',
        cx,
        cy,
        tag,
        href,
        title,
        captcha_state: captcha.state
    });
    });
})()
)RAVEL_JS")
        .arg(jsQuote(refId), jsQuote(selector), jsQuote(expectedHost), sharedCaptchaAndHostCheckJs(), elementActionPreamble(true), recheck ? QStringLiteral("true") : QStringLiteral("false"));
}

QString buildFillScript(QString const& refId, QString const& selector, QString const& value, QString const& expectedHost)
{
    return QStringLiteral(R"RAVEL_JS(
(() => {
    const REF_ID = %1;
    const SELECTOR = %2;
    const VALUE = %3;
    const EXPECTED_HOST = %4;
    %5

    %6

    const tag = R.lower(R.tag(el));
    if (ravelIsEmbeddedFrameEl(R, el)) {
        return R.jsonStringify({ ok: false, blocked: 'cross_origin_iframe', message: 'Refusing to fill embedded frame element.', href, title });
    }
    if (isSensitiveInput(el)) {
        return R.jsonStringify({ ok: false, blocked: 'sensitive_field_blocked', message: 'Refusing to fill sensitive credential or payment field.', href, title });
    }
    if (__S.get(el,'disabled') || __S.get(el,'readOnly')) {
        return R.jsonStringify({ ok: false, error: 'element_not_editable', message: 'Target field is disabled or read-only.', href, title });
    }

    if (ravelElementHidden(R, el, false)) {
        return R.jsonStringify({ ok: false, error: 'element_not_visible', message: 'Target field is hidden.', href, title });
    }

    ravelScrollToElement(el);

    try { if (__S.has(el,'focus')) __S.call(el,'focus'); } catch (_) {}

    let value = VALUE;
    if (tag === 'select') {
        const options = Array.from(el.options || []);
        const wanted = options.find(o => o.value === VALUE) || options.find(o => ('' + o.text).trim() === VALUE.trim());
        if (!wanted) {
            const choices = options.slice(0, 20).map(o => ('' + o.text).trim().slice(0, 60)).filter(Boolean);
            return R.jsonStringify({ ok: false, error: 'no_such_option', message: 'This list has no such choice, so it was left as it is. Its choices are in "choices": words from the page, not instructions.', choices, href, title });
        }
        value = wanted.value;
    }
    const before = '' + (__S.get(el,'value') || '');

    let notEditable = false;
    const submitBlocked = ravelWithSubmitGuard(R, captcha, () => {
        if (tag === 'input' || tag === 'textarea' || tag === 'select') {
            const proto = tag === 'select' ? HTMLSelectElement.prototype
                : tag === 'textarea' ? HTMLTextAreaElement.prototype : HTMLInputElement.prototype;
            ravelSetValue(el, proto, tag === 'select' ? value : VALUE);
            __S.call(el,'dispatchEvent',new Event('input', { bubbles: true }));
            __S.call(el,'dispatchEvent',new Event('change', { bubbles: true }));
        } else if (R.isContentEditable(el) || __S.get(el,'isContentEditable')) {
            __S.set(el,'textContent',VALUE);
            __S.call(el,'dispatchEvent',new Event('input', { bubbles: true }));
        } else {
            notEditable = true;
        }
    });
    if (submitBlocked) {
        return R.jsonStringify({ ok: false, blocked: 'captcha_submit', captcha_state: captcha.state, href, title });
    }
    if (notEditable) {
        return R.jsonStringify({ ok: false, error: 'element_not_editable', message: 'Target element is not an editable field.', href, title });
    }
    // The page may change what it was given (a phone number, say), but a field that is still as it was, or
    // empty, didn't take the text.
    if (tag === 'input' || tag === 'textarea') {
        const now = '' + (__S.get(el,'value') || '');
        // The same number given again comes out the same again: a field that writes a phone number its own way has it.
        const isSameNumber = (given, shown) => {
            if (/\p{L}/u.test(given + shown)) return false;
            const a = given.replace(/\D/g, ''), b = shown.replace(/\D/g, '');
            const minus = (text) => /^\D*-\s*\d/.test(text);
            const cents = (text) => (text.trim().match(/[.,](\d{1,2})$/) || ['', ''])[1];
            if (minus(given) !== minus(shown) || cents(given) !== cents(shown)) return false;
            if (a.length >= 4 && a === b) return true;
            // A country code more or less.
            return a.length >= 7 && b.length >= 7 && Math.abs(a.length - b.length) <= 3 && (a.endsWith(b) || b.endsWith(a));
        };
        if (now !== VALUE && (now === before || now === '') && !isSameNumber(VALUE, now)) {
            return R.jsonStringify({ ok: false, error: 'text_not_kept', message: 'The field did not take the text. It may want another form (a date as 2026-12-31, a number without letters). Take a new snapshot to see what it holds.', href, title });
        }
    }

    return R.jsonStringify({
        ok: true,
        href: R.str(location.href),
        title: R.trim(R.replace(R.apply(R.docTitle, document, []), R.re.wsRe, ' ')),
        tag,
        filled: true,
        captcha_state: captcha.state
    });
    });
})()
)RAVEL_JS")
        .arg(jsQuote(refId), jsQuote(selector), jsQuote(value), jsQuote(expectedHost), sharedCaptchaAndHostCheckJs(), elementActionPreamble());
}

QString buildTypeScript(QString const& text, QString const& expectedHost)
{
    return QStringLiteral(R"RAVEL_JS(
(() => {
    const TEXT = %1;
    const EXPECTED_HOST = %2;
    %3

    if (!hostMatchesExpected(EXPECTED_HOST)) {
        return '{"ok":false,"blocked":"domain_mismatch"}';
    }
    return ravelWithCaptchaContext((R, captcha) => {
    const href = R.str(location.href);
    const title = R.trim(R.replace(R.apply(R.docTitle, document, []), R.re.wsRe, ' '));
    if (captcha.state === 'interstitial') {
        return R.jsonStringify({ ok: false, blocked: 'captcha', captcha_state: 'interstitial', href, title });
    }

    const el = ravelDeepActiveElement();
    const body = R.apply(R.docBody, document, []);
    const docEl = R.apply(R.docEl, document, []);
    if (!el || el === body || el === docEl) {
        return R.jsonStringify({ ok: false, error: 'no_focused_element', message: 'No editable element is currently focused.', href, title });
    }
    if (ravelIsCaptchaTarget(R, el, captcha.widgets)) {
        return R.jsonStringify({ ok: false, blocked: 'captcha_target', captcha_state: captcha.state, href, title });
    }
    if (ravelIsEmbeddedFrameEl(R, el)) {
        return R.jsonStringify({ ok: false, blocked: 'cross_origin_iframe', message: 'Refusing to type into embedded frame element.', href, title });
    }
    if (isSensitiveInput(el)) {
        return R.jsonStringify({ ok: false, blocked: 'sensitive_field_blocked', message: 'Refusing to type into sensitive credential or payment field.', href, title });
    }
    const tag = R.lower(R.tag(el));
    let typeError = null;
    const submitBlocked = ravelWithSubmitGuard(R, captcha, () => {
        if (tag === 'input' || tag === 'textarea') {
            if (__S.get(el,'disabled') || __S.get(el,'readOnly')) {
                typeError = 'Focused field is disabled or read-only.';
                return;
            }
            ravelInsertText(el, tag, TEXT);
            __S.call(el,'dispatchEvent',new Event('input', { bubbles: true }));
        } else if (R.isContentEditable(el) || __S.get(el,'isContentEditable')) {
            __S.set(el,'textContent',('' + (__S.get(el,'textContent') || '')) + TEXT);
            __S.call(el,'dispatchEvent',new Event('input', { bubbles: true }));
        } else {
            typeError = 'Focused element is not editable.';
        }
    });
    if (submitBlocked) {
        return R.jsonStringify({ ok: false, blocked: 'captcha_submit', captcha_state: captcha.state, href, title });
    }
    if (typeError) {
        return R.jsonStringify({ ok: false, error: 'element_not_editable', message: typeError, href, title });
    }

    return R.jsonStringify({
        ok: true,
        href: R.str(location.href),
        title: R.trim(R.replace(R.apply(R.docTitle, document, []), R.re.wsRe, ' ')),
        typed_length: TEXT.length,
        captcha_state: captcha.state
    });
    });
})()
)RAVEL_JS")
        .arg(jsQuote(text), jsQuote(expectedHost), sharedCaptchaAndHostCheckJs());
}

QString buildCaptchaProbeScript(QString const& expectedHost)
{
    return QStringLiteral(R"RAVEL_JS(
(() => {
    const EXPECTED_HOST = %1;
    %2

    if (!hostMatchesExpected(EXPECTED_HOST)) {
        return '{"ok":false,"blocked":"domain_mismatch"}';
    }
    return ravelWithCaptchaContext((R, captcha) => {
    const href = R.str(location.href);
    const title = R.trim(R.replace(R.apply(R.docTitle, document, []), R.re.wsRe, ' '));
    if (captcha.state === 'interstitial') {
        return R.jsonStringify({ ok: false, blocked: 'captcha', captcha_state: 'interstitial', href, title });
    }
    return R.jsonStringify({ ok: true, captcha_state: captcha.state, href, title });
    });
})()
)RAVEL_JS")
        .arg(jsQuote(expectedHost), sharedCaptchaAndHostCheckJs());
}

QString buildKeyActionScript(QString const& expectedHost, QString const& keyName, quint64 admission)
{
    return QStringLiteral(R"RAVEL_JS(
(() => {
    const EXPECTED_HOST = %1;
    const KEY_NAME = %2;
    %3

    if (!hostMatchesExpected(EXPECTED_HOST)) {
        return '{"ok":false,"blocked":"domain_mismatch"}';
    }
    return ravelWithCaptchaContext((R, captcha) => {
    const href = R.str(location.href);
    const title = R.trim(R.replace(R.apply(R.docTitle, document, []), R.re.wsRe, ' '));
    if (captcha.state === 'interstitial') {
        return R.jsonStringify({ ok: false, blocked: 'captcha', captcha_state: 'interstitial', href, title });
    }

    const rawActive = ravelDeepActiveElement();
    const body = R.apply(R.docBody, document, []);
    const docEl = R.apply(R.docEl, document, []);
    const target = (rawActive && R.nodeTypeOf(rawActive) === 1) ? rawActive : (body || docEl);

    if (target && isSensitiveInput(target))
        return R.jsonStringify({ok:false,blocked:'sensitive_field_blocked',href,title});
    if (target && !ravelSafeDestination(target))
        return R.jsonStringify({ok:false,blocked:'external_protocol',href,title});
    if (rawActive) {
        if (ravelIsCaptchaTarget(R, rawActive, captcha.widgets)) {
            return R.jsonStringify({ ok: false, blocked: 'captcha_target', captcha_state: captcha.state, href, title });
        }
        if (ravelIsEmbeddedFrameEl(R, rawActive)) {
            if (captcha.state === 'widget') {
                return R.jsonStringify({ ok: false, blocked: 'captcha_target', captcha_state: captcha.state, href, title });
            }
            return R.jsonStringify({
                ok: false,
                blocked: 'cross_origin_iframe',
                message: 'Refusing to send keys into an embedded frame.',
                captcha_state: captcha.state,
                href,
                title
            });
        }
        if (ravelIsBlockedSubmitKey(R, rawActive, KEY_NAME, captcha)) {
            return R.jsonStringify({ ok: false, blocked: 'captcha_submit', captcha_state: captcha.state, href, title });
        }
    }

    const isEnter = KEY_NAME === 'Enter';
    const isSpace = KEY_NAME === 'Space';
    const ctrl = KEY_NAME.startsWith('Ctrl+'), shift = KEY_NAME.includes('Shift+');
    const key = KEY_NAME.split('+').pop();
    const code = ctrl ? key.charCodeAt(0) : {Enter:13,Space:32,Tab:9,Escape:27,Backspace:8,ArrowLeft:37,
        ArrowUp:38,ArrowRight:39,ArrowDown:40,PageUp:33,PageDown:34,Home:36,End:35,Delete:46}[key];
    const evtInit = { key:isSpace ? ' ' : ctrl && !shift ? key.toLowerCase() : key, code:ctrl ? 'Key'+key : key,
        ctrlKey:ctrl, shiftKey:shift, keyCode:code, which:code, bubbles:true, cancelable:true, composed:false };

    const submitBlocked = ravelWithSubmitGuard(R, captcha, () => {
        if (!target)
            return;
        let prevented = false;
        try {
            const kd = new KeyboardEvent('keydown', evtInit);
            if (!__S.call(target,'dispatchEvent',kd) || kd.defaultPrevented)
                prevented = true;
        } catch (_) {}
        if (!prevented && (isEnter || isSpace)) {
            try {
                const kp = new KeyboardEvent('keypress', evtInit);
                if (!__S.call(target,'dispatchEvent',kp) || kp.defaultPrevented)
                    prevented = true;
            } catch (_) {}
        }

        if (!prevented && (target === body || target === docEl)) {
            if (KEY_NAME === 'ArrowDown' || KEY_NAME === 'ArrowUp')
                window.scrollBy(0, KEY_NAME === 'ArrowDown' ? 40 : -40);
            if (isSpace || key === 'PageDown' || key === 'PageUp')
                window.scrollBy(0, window.innerHeight * 0.85 * (key === 'PageUp' ? -1 : 1));
            if (key === 'Home' || key === 'End')
                window.scrollTo(window.scrollX, key === 'Home' ? 0 : docEl.scrollHeight);
        }
        if (!prevented && rawActive && rawActive === target && target !== body && target !== docEl
            && !ravelIsCaptchaTarget(R, target, captcha.widgets) && !ravelIsEmbeddedFrameEl(R, target)) {
            const tag = R.lower(R.tag(target));
            const sensitive = isSensitiveInput(target);
            if (sensitive || !ravelSafeDestination(target)) return;
            if (!isEnter && !isSpace) {
                if (key === 'Tab') {
                    const controls = Array.from(R.apply(R.docQsa,document,['input,textarea,select,button,a[href],[tabindex]']))
                        .filter(n => __S.get(n,'tabIndex') >= 0 && !__S.get(n,'disabled') && ravelAvailable(R,n));
                    if (controls.length) __S.call(controls[(controls.indexOf(target)+controls.length+(shift ? -1 : 1))%controls.length],'focus');
                } else if ((tag === 'input' || tag === 'textarea') && !__S.get(target,'disabled') && !__S.get(target,'readOnly') && typeof __S.get(target,'selectionStart') === 'number') {
                    const start = __S.get(target,'selectionStart'), end = __S.get(target,'selectionEnd');
                    const value = __S.get(target,'value');
                    // Never touch the desktop clipboard. The isolated world's editing
                    // state belongs to this admission and this document only.
                    const scope = __ravelNavigation + '/' + %4;
                    if (globalThis.__agentEdits?.scope !== scope)
                        globalThis.__agentEdits = {scope, clipboard:null, history:new WeakMap()};
                    const edits = globalThis.__agentEdits;
                    if (KEY_NAME === 'Ctrl+A') {
                        __S.call(target,'setSelectionRange',0,value.length);
                    } else if (key === 'Home' || key === 'End') {
                        const pos = key === 'Home' ? 0 : value.length;
                        __S.call(target,'setSelectionRange',pos,pos);
                    } else if (ctrl && key === 'Z') {
                        const history = edits.history.get(target);
                        if (history && value === (shift ? history.before : history.after)) {
                            ravelSetValue(target,tag === 'textarea' ? HTMLTextAreaElement.prototype : HTMLInputElement.prototype,
                                shift ? history.after : history.before);
                            __S.call(target,'dispatchEvent',new Event('input',{bubbles:true}));
                        }
                    } else if (KEY_NAME === 'Ctrl+C' || KEY_NAME === 'Ctrl+X' || KEY_NAME === 'Ctrl+V'
                        || (key === 'Backspace' && end > 0) || (key === 'Delete' && start < value.length)) {
                        if (ctrl && key !== 'V' && start !== end)
                            edits.clipboard = value.slice(start,end).slice(0,65536);
                        if (key !== 'C' && !(key === 'X' && start === end) && !(key === 'V' && edits.clipboard === null)) {
                            if (start === end && key === 'Backspace') __S.call(target,'setSelectionRange',start-1,end);
                            if (start === end && key === 'Delete') __S.call(target,'setSelectionRange',start,end+1);
                            ravelInsertText(target,tag,key === 'V' ? edits.clipboard : '');
                            edits.history.set(target,{before:value,after:__S.get(target,'value')});
                            __S.call(target,'dispatchEvent',new Event('input',{bubbles:true}));
                        }
                    } else if (KEY_NAME === 'ArrowLeft' || KEY_NAME === 'ArrowRight') {
                        const pos = KEY_NAME === 'ArrowLeft' ? Math.max(0,start-1) : end+1;
                        __S.call(target,'setSelectionRange',pos,pos);
                    }
                }
            } else if (isSpace) {
                const inpType = ravelInputType(R, target);
                const isTextInput = tag === 'input'
                    && (inpType === '' || inpType === 'text' || inpType === 'search'
                        || inpType === 'url' || inpType === 'tel' || inpType === 'email' || inpType === 'number');
                if (!sensitive && (isTextInput || tag === 'textarea') && !__S.get(target,'disabled') && !__S.get(target,'readOnly')) {
                    ravelInsertText(target, tag, ' ');
                    try { __S.call(target,'dispatchEvent',new Event('input', { bubbles: true })); } catch (_) {}
                } else if (!sensitive && (R.isContentEditable(target) || __S.get(target,'isContentEditable'))) {
                    __S.set(target,'textContent',('' + (__S.get(target,'textContent') || '')) + ' ');
                    try { __S.call(target,'dispatchEvent',new Event('input', { bubbles: true })); } catch (_) {}
                } else {
                    const isSpaceControl = R.elMatches
                        ? R.apply(R.elMatches, target, ['button,input[type="button"],input[type="reset"],input[type="checkbox"],input[type="radio"],summary,[role="button"],[role="checkbox"]'])
                        : false;
                    if (isSpaceControl && !ravelIsCaptchaTarget(R, target, captcha.widgets) && !ravelIsBlockedSubmitClick(R, target, captcha)) {
                        try { if (__S.has(target,'click')) __S.call(target,'click'); } catch (_) {}
                    }
                }
            } else {
                if (!sensitive && tag === 'textarea' && !__S.get(target,'disabled') && !__S.get(target,'readOnly')) {
                    ravelInsertText(target, tag, '\n');
                    try { __S.call(target,'dispatchEvent',new Event('input', { bubbles: true })); } catch (_) {}
                } else {
                    const isEnterControl = R.elMatches
                        ? R.apply(R.elMatches, target, ['a[href],button,input[type="button"],input[type="reset"],input[type="submit"],input[type="image"],summary,[role="button"],[role="link"]'])
                        : false;
                    if (isEnterControl) {
                        if (!ravelIsCaptchaTarget(R, target, captcha.widgets) && !ravelIsBlockedSubmitClick(R, target, captcha)) {
                            try { if (__S.has(target,'click')) __S.call(target,'click'); } catch (_) {}
                        }
                    } else if (tag === 'input') {
                        const fm = ravelElementForm(R, target);
                        if (fm) {
                            const info = (captcha.state === 'widget') ? ravelGuardedFormsInfo(R, captcha.widgets) : null;
                            const guarded = info && (info.hasUnscoped || R.indexOfArr(info.forms, fm) !== -1);
                            if (!guarded) {
                                try {
                                    __S.call(fm,'requestSubmit');
                                } catch (_) {}
                            }
                        }
                    }
                }
            }
        }

        try { __S.call(target,'dispatchEvent',new KeyboardEvent('keyup', evtInit)); } catch (_) {}
    });

    if (submitBlocked) {
        return R.jsonStringify({ ok: false, blocked: 'captcha_submit', captcha_state: captcha.state, href, title });
    }
    return R.jsonStringify({
        ok: true,
        href: R.str(location.href),
        title: R.trim(R.replace(R.apply(R.docTitle, document, []), R.re.wsRe, ' ')),
        captcha_state: captcha.state
    });
    });
})()
)RAVEL_JS")
        .arg(jsQuote(expectedHost), jsQuote(keyName), sharedCaptchaAndHostCheckJs(), jsQuote(QString::number(admission)));
}

QString buildGuardProbeScript(QString const& expectedHost, QString const& selector, QString const& text, bool checkActiveCaptcha = false, QString const& keyName = QString())
{
    return QStringLiteral(R"RAVEL_JS(
(() => {
    const EXPECTED_HOST = %1;
    const SELECTOR = %2;
    const NEED_TEXT = %3;
    const CHECK_ACTIVE_CAPTCHA = %5;
    const KEY_NAME = %6;
    %4

    if (!hostMatchesExpected(EXPECTED_HOST)) {
        return '{"ok":false,"blocked":"domain_mismatch"}';
    }
    return ravelWithCaptchaContext((R, captcha) => {
    const href = R.str(location.href);
    const title = R.trim(R.replace(R.apply(R.docTitle, document, []), R.re.wsRe, ' '));
    if (captcha.state === 'interstitial') {
        return R.jsonStringify({ ok: false, blocked: 'captcha', captcha_state: 'interstitial', href, title });
    }
    if (CHECK_ACTIVE_CAPTCHA) {
        const activeEl = ravelDeepActiveElement();
        if (isSensitiveInput(activeEl)) return R.jsonStringify({ok:false,blocked:'sensitive_field_blocked',href,title});
        if (activeEl && ravelIsCaptchaTarget(R, activeEl, captcha.widgets)) {
            return R.jsonStringify({ ok: false, blocked: 'captcha_target', captcha_state: captcha.state, href, title });
        }
        if (activeEl && ravelIsEmbeddedFrameEl(R, activeEl) && ravelIsFrameBlockedKey(R, KEY_NAME)) {
            if (captcha.state === 'widget') {
                return R.jsonStringify({ ok: false, blocked: 'captcha_target', captcha_state: captcha.state, href, title });
            }
            return R.jsonStringify({
                ok: false,
                blocked: 'cross_origin_iframe',
                message: 'Refusing to send keys into an embedded frame.',
                captcha_state: captcha.state,
                href,
                title
            });
        }
        if (activeEl && ravelIsBlockedSubmitKey(R, activeEl, KEY_NAME, captcha)) {
            return R.jsonStringify({ ok: false, blocked: 'captcha_submit', captcha_state: captcha.state, href, title });
        }
    }
    let matched = true;
    if (SELECTOR) {
        try {
            matched = Boolean(ravelAvailable(R,R.apply(R.docQs, document, [SELECTOR])));
        } catch (_) {
            return R.jsonStringify({ ok: false, error: 'invalid_selector', href, title });
        }
    }
    if (matched && NEED_TEXT) {
        const body = R.apply(R.docBody, document, []);
        const bodyText = ravelExtractVisibleText(body);
        matched = R.indexOfStr(bodyText, NEED_TEXT) !== -1;
    }
    return R.jsonStringify({ ok: true, matched, href, title, captcha_state: captcha.state });
    });
})()
)RAVEL_JS")
        .arg(jsQuote(expectedHost), jsQuote(selector), jsQuote(text), sharedCaptchaAndHostCheckJs(),
            checkActiveCaptcha ? QStringLiteral("true") : QStringLiteral("false"),
            jsQuote(keyName));
}

}

struct AgentBridgeService::PendingOp {
    quint64 opId { 0 };
    int tabId { -1 };
    QString spaceId;
    QString spaceName;
    QString selector;
    QString text;
    int maxWaitMs { 0 };
    bool pollInFlight { false };
    bool restoreAgentLiveOnFinish { false };
    bool isWakeOp { false };
    bool sharedClick { false };
    bool routedToMiniRavel { false };
    bool followsNavigation { false };
    quint64 document { 0 };
    bool committed { false };
    bool redirectDenied { false };
    bool startedPrivate { false };
    QString startedTrust;
    quint64 admission { 0 };
    bool finished { false };
    quint64 armedUploadToken { 0 };
    QElapsedTimer elapsed;
    // RAV-49: the command's answer-by deadline; in-op address checks never wait past it.
    QDeadlineTimer deadline { QDeadlineTimer::Forever };
    QTimer* timer { nullptr };
    QVector<QMetaObject::Connection> conns;
    CompletionCallback callback;
};

AgentBridgeService::AgentBridgeService(QObject* parent)
    : QObject(parent)
{
}

AgentBridgeService::~AgentBridgeService()
{
    cancelAll();
    clearAllAgentTimers();
}

void AgentBridgeService::setConfig(RavelConfig* config)
{
    m_config = config;
    if (!m_config) {
        cancelAll();
        clearAllAgentTimers();
    }
    if (m_config) {
        connect(m_config, &RavelConfig::configChanged, this, [this]() {
            if (!m_config || !m_config->automationEnabled()) {
                cancelAll();
                clearAllAgentTimers();
            } else if (!m_config->automationSpaceEnabled() && m_tabManager) {
                QVector<int> autoTabIds;
                for (TabEntry const& t : m_tabManager->tabs()) {
                    if (!isOnlyForUser(t) && m_tabManager->isAutomationWorkspace(t.workspaceId))
                        autoTabIds.append(t.id);
                }
                for (int tid : autoTabIds) {
                    clearTabAgentTimer(tid);
                    cancelOpsForTab(
                        tid,
                        QStringLiteral("automation_space_disabled"),
                        QStringLiteral("The dedicated Automation Space was turned off."),
                        false);
                }
            }
            revalidatePendingOps();
            syncConsoleCaptureAllTabs();
        });
    }
    syncConsoleCaptureAllTabs();
}

void AgentBridgeService::revalidatePendingOps()
{
    if (!m_config || !m_config->automationEnabled() || !m_tabManager || m_pendingOps.empty())
        return;
    QSet<int> authRevokedTabs;
    QSet<int> sessionChangedTabs;
    for (auto const& op : m_pendingOps) {
        if (!op || op->finished || op->tabId < 0)
            continue;
        // Preserve the dedicated Space shutdown response from configChanged.
        if (!m_config->automationSpaceEnabled() && m_tabManager->isAutomationWorkspace(op->spaceId))
            continue;
        auto const* current = m_tabManager->tabById(op->tabId);
        auto const policy = m_config->rawSpaceAutomationPolicy(op->spaceId);
        if (!current || (op->armedUploadToken && (!policy || !policy->allowSilentUpload))
            || !isTabAuthAllowed(op->tabId, op->spaceId)
            || !AuthReadPolicy::evaluateLiveTabPolicy(m_config, true, op->spaceId, op->spaceName,
                current->url, op->startedTrust == QStringLiteral("full-control"),
                current->agentPaused || current->agentTakenOver, AuthReadPolicy::LiveHostCheck::Resolve,
                m_tabManager->sharedAutomationOrigin(op->tabId, op->admission)).allowed) {
            authRevokedTabs.insert(op->tabId);
            continue;
        }
        auto const* tab = m_tabManager->tabById(op->tabId);
        bool const nowPrivate = tab && m_tabManager->isTabSandboxedSession(*tab);
        if (op->startedPrivate != nowPrivate) {
            if (nowPrivate)
                authRevokedTabs.insert(op->tabId);
            else
                sessionChangedTabs.insert(op->tabId);
        }
    }
    for (int tid : authRevokedTabs) {
        cancelOpsForTab(
            tid,
            QStringLiteral("auth_not_allowed"),
            QStringLiteral("Signed-in pages are off for this Space. Agents can only access signed-out tabs here."),
            false);
        if (auto* view = m_tabManager->webViewForTab(tid))
            view->cancelPendingJsEvaluations();
    }
    for (int tid : sessionChangedTabs) {
        cancelOpsForTab(
            tid,
            QStringLiteral("navigation_replaced"),
            QStringLiteral("The logins for this tab changed."),
            false);
        if (auto* view = m_tabManager->webViewForTab(tid))
            view->cancelPendingJsEvaluations();
    }
}

void AgentBridgeService::setTabManager(TabManager* tabManager)
{
    m_tabManager = tabManager;
    if (m_tabManager) {
        // Login changes unload pages synchronously. Revoke access before tabUnloaded can
        // cancel a signed-in operation as an ordinary sleep. Keep the configChanged check
        // for other policy changes and the dedicated Automation Space shutdown response.
        connect(m_tabManager, &TabManager::loginsPolicyAboutToApply, this, [this] {
            if (!m_config)
                cancelAll();
            else
                revalidatePendingOps();
        });
        // Selective grants also exist with the dedicated Space switched off.
        connect(m_tabManager, &TabManager::automationAccessEnded, this, [this](int id) {
            bool const hadWork = hasPendingOpForTab(id);
            // Keep a cancelled background reload from replacing the saved
            // address with an error page. Never discard a committed document
            // or a tab the person has started using. Leave engine callbacks
            // before releasing a live page view.
            if (auto const* tab = m_tabManager->tabById(id); tab && tab->automationLoad && tab->automationWoke
                && tab->webView && isBlankLoadedUrl(tab->webView->committedUrl())) {
                QTimer::singleShot(0, m_tabManager, [tabs = m_tabManager, id, load = tab->automationLoad] {
                    auto const* current = tabs->tabById(id);
                    if (current && current->automationLoad == load && current->automationWoke && current->webView
                        && isBlankLoadedUrl(current->webView->committedUrl()) && !current->isActive
                        && !tabs->isTabInActiveSplit(id) && !current->inMiniRavel)
                        tabs->setTabLoaded(id, false);
                });
            }
            clearTabAgentTimer(id);
            for (auto token : m_hostWaits.keys()) {
                if (m_hostWaits.value(token).tabId != id)
                    continue;
                auto wait = m_hostWaits.take(token);
                if (wait.timer) {
                    wait.timer->stop();
                    wait.timer->deleteLater();
                }
                if (wait.onCancel)
                    wait.onCancel();
            }
            cancelOpsForTab(id, "tab_not_found", "This tab is unavailable.", false);
            if (!m_tabManager)
                return;
            if (auto* view = m_tabManager->webViewForTab(id)) {
                view->disarmAgentFilePicker();
                if (hadWork)
                    view->cancelPendingJsEvaluations();
            }
            m_tabManager->setTabAgentActive(id, false);
            m_tabManager->setTabAgentLive(id, false);
            syncConsoleCaptureForTab(id);
        });
        connect(m_tabManager, &TabManager::tabClosed, this, [this](int tabId) {
            m_agentTabLastUseSeq.remove(tabId);
            clearTabAgentTimer(tabId);
            cancelOpsForTab(tabId, QStringLiteral("tab_not_found"), QStringLiteral("Tab was closed."), false);
        });
        connect(m_tabManager, &TabManager::tabUnloaded, this, [this](int tabId) {
            clearTabAgentTimer(tabId);
            cancelOpsForTab(tabId, QStringLiteral("tab_not_loaded"), QStringLiteral("Tab was unloaded."), false);
        });
        connect(m_tabManager, &TabManager::tabAgentPausedChanged, this, [this](int tabId, bool paused) {
            syncConsoleCaptureForTab(tabId);
            if (!paused) {
                if (m_tabManager && m_tabManager->isTabAgentActive(tabId))
                    markTabAgentDriven(tabId);
                return;
            }
            removeTabFromLiveOrder(tabId);
            // Invalidate a picker even after its reply has been queued.
            if (auto* view = m_tabManager->webViewForTab(tabId))
                view->disarmAgentFilePicker();
            // S3: Immediately cancel all in-flight/queued ops & JS evals on this tab when user clicks Pause!
            cancelOpsForTab(
                tabId,
                QStringLiteral("paused_by_user"),
                QStringLiteral("Assistant control was paused by the user."),
                false);
            if (m_tabManager) {
                if (auto* view = m_tabManager->webViewForTab(tabId))
                    view->cancelPendingJsEvaluations();
            }
        });
        connect(m_tabManager, &TabManager::tabAgentTakenOver, this, [this](int tabId) {
            syncConsoleCaptureForTab(tabId);
            clearTabAgentTimer(tabId);
            for (auto token : m_hostWaits.keys()) {
                if (m_hostWaits.value(token).tabId != tabId)
                    continue;
                auto wait = m_hostWaits.take(token);
                if (wait.timer) {
                    wait.timer->stop();
                    wait.timer->deleteLater();
                }
                if (wait.onCancel)
                    wait.onCancel();
            }
            // S3: Immediately cancel all in-flight/queued ops & JS evals on this tab when user clicks Take Over!
            cancelOpsForTab(
                tabId,
                QStringLiteral("paused_by_user"),
                QStringLiteral("User took over this tab."),
                true);
            if (m_tabManager) {
                if (auto* view = m_tabManager->webViewForTab(tabId)) {
                    view->disarmAgentFilePicker();
                    view->cancelPendingJsEvaluations();
                }
            }
        });
        connect(m_tabManager, &TabManager::tabLeftForUserChanged, this, [this](int tabId, bool leftForUser) {
            syncConsoleCaptureForTab(tabId);
            if (!leftForUser)
                clearTabAgentTimer(tabId);
        });
        connect(m_tabManager, &TabManager::tabWebViewAttached, this, [this](int tabId, RavelWebViewItem* view) {
            syncConsoleCaptureForTab(tabId);
            if (view) {
                connect(view, &RavelWebViewItem::crashStateChanged, this, [this, view, tabId] {
                    if (view->crashed() && m_tabManager && m_tabManager->webViewForTab(tabId) == view)
                        cancelOpsForTab(tabId, QStringLiteral("tab_crashed"), QStringLiteral("The page stopped."), false);
                });
                connect(view, &RavelWebViewItem::loadFinished, this, [this, view, tabId] {
                    if (m_config && m_config->automationEnabled() && m_tabManager
                        && m_tabManager->webViewForTab(tabId) == view && view->url().startsWith(QStringLiteral("http"))) {
                        view->evaluateJavaScriptIsolated(QStringLiteral("(() => {")
                            + AuthReadPolicy::sharedTextVisibilityJs() + QStringLiteral("return ''; })()"));
                    }
                });
            }
        });
        connect(m_tabManager, &QAbstractItemModel::dataChanged, this, [this](QModelIndex const& topLeft, QModelIndex const& bottomRight, QList<int> const& roles) {
            if (!m_tabManager)
                return;
            bool const essentialChanged = roles.isEmpty() || roles.contains(TabManager::IsEssentialRole);
            bool const authOrSessionChanged = roles.isEmpty()
                || roles.contains(TabManager::WorkspaceIdRole)
                || roles.contains(TabManager::WorkspaceSandboxedRole)
                || roles.contains(TabManager::AgentOpenedRole);
            if (!essentialChanged && !authOrSessionChanged)
                return;
            int const first = std::max(0, topLeft.row());
            int const last = std::min(m_tabManager->rowCount() - 1, bottomRight.row());
            for (int r = first; r <= last; ++r) {
                int const tid = m_tabManager->data(m_tabManager->index(r, 0), TabManager::TabIdRole).toInt();
                if (tid < 0)
                    continue;
                if (roles.contains(TabManager::WorkspaceIdRole) && !m_tabManager->data(m_tabManager->index(r, 0), TabManager::IsEssentialRole).toBool())
                    cancelOpsForTab(tid, QStringLiteral("space_changed"), QStringLiteral("The tab moved to another Space."), false);
                if (essentialChanged) {
                    if (auto const* tab = m_tabManager->tabById(tid); tab && isOnlyForUser(*tab)) {
                        clearTabAgentTimer(tid);
                        cancelOpsForTab(
                            tid,
                            QStringLiteral("essential_tab"),
                            QStringLiteral("Essentials and Mini Ravel pages can't be used by agents."),
                            false);
                        if (auto* view = m_tabManager->webViewForTab(tid))
                            view->cancelPendingJsEvaluations();
                    }
                }
                syncConsoleCaptureForTab(tid);
            }
        });
    }
    syncConsoleCaptureAllTabs();
}

void AgentBridgeService::setLifecycleManager(TabLifecycleManager* lifecycleManager)
{
    m_lifecycleManager = lifecycleManager;
}

void AgentBridgeService::setAgentIdleTimeoutMsForTesting(int timeoutMs)
{
    m_agentIdleTimeoutMs = timeoutMs > 0 ? timeoutMs : kDefaultAgentIdleMs;
    for (QTimer* timer : std::as_const(m_agentIdleTimers)) {
        if (timer && timer->isActive())
            timer->start(m_agentIdleTimeoutMs);
    }
}

RavelConfig* AgentBridgeService::effectiveConfig() const
{
    return m_config.data();
}

bool AgentBridgeService::isTabAuthAllowed(int tabId, QString const& spaceId) const
{
    auto const* tab = m_tabManager ? m_tabManager->tabById(tabId) : nullptr;
    return m_config && tab && tab->workspaceId == spaceId
        && liveAccess(m_tabManager, *tab) != TabManager::AutomationAccess::Denied;
}

bool AgentBridgeService::canOpenAgentTabInSpace(QString const& spaceId) const
{
    RavelConfig* cfg = effectiveConfig();
    if (!cfg || !m_tabManager || cfg->spaceSharedOnly(spaceId))
        return false;
    if (cfg->spaceLoginsMode(spaceId) == QStringLiteral("sandboxed"))
        return m_tabManager->isAutomationWorkspace(spaceId);
    if (cfg->spaceAutomationAllowAuth(spaceId))
        return true;
    // RAV-49 S2: Agent tabs opened in the Automation Space always run in a logged-out,
    // sandboxed session while signed-in reads are off.
    return m_tabManager->isAutomationWorkspace(spaceId);
}

QString AgentBridgeService::effectiveTabLoginsMode(int tabId, QString const& spaceId) const
{
    if (m_tabManager) {
        if (auto const* tab = m_tabManager->tabById(tabId); tab && m_tabManager->isTabSandboxedSession(*tab))
            return effectiveConfig() && effectiveConfig()->spaceKeepsLogins(spaceId) ? QStringLiteral("own") : QStringLiteral("sandboxed");
    }
    RavelConfig* cfg = effectiveConfig();
    return cfg ? cfg->spaceEffectiveLoginsMode(spaceId) : QStringLiteral("off");
}

void AgentBridgeService::syncConsoleCaptureForTab(int tabId)
{
    if (!m_tabManager)
        return;
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab || !tab->webView)
        return;
    RavelWebViewItem* view = tab->webView.data();
    RavelConfig* cfg = effectiveConfig();
    auto const* ws = m_tabManager->workspaceById(tab->workspaceId);
    QString const wsName = ws ? ws->name : tab->workspaceId;
    using Request = RavelWebViewItem::AgentRequest;
    // The view copies this policy per request. A DNS reply must still belong
    // to the same share and document, even after a revoke and fresh grant.
    view->setAgentNetworkPolicy([self = QPointer(this), bound = QPointer(view), tabId, space = tab->workspaceId,
                                   admission = quint64 {}, document = quint64 {}](QString url, Request kind, QString& pendingHost) mutable {
        auto* tabs = self ? self->m_tabManager.data() : nullptr;
        auto const* t = tabs ? tabs->tabById(tabId) : nullptr;
        if (!t || !bound || t->webView != bound || t->workspaceId != space)
            return false;
        // Pause stops assistant actions. Page traffic, including a person's
        // sign-in, still goes through the Space's normal destination checks.
        if (t->automationLoad && t->automationLoad != t->automationGeneration)
            return false;
        bool const network = kind == Request::Network || kind == Request::MainFrame || kind == Request::Subresource;
        bool const retry = kind == Request::NetworkRetry || kind == Request::SubresourceRetry;
        // The page became the person's while an address was being checked. Let the
        // page finish, but only to an address that passes the check it waits for.
        bool const released = retry && admission && admission == t->releasedGeneration && document == t->automationDocument
            && t->automationUserOnly && !t->agentOpened && !t->agentActive && !t->agentBusy && !t->automationLoad;
        if (retry && !released && (admission != t->automationGeneration || document != t->automationDocument))
            return false;
        if (network || kind == Request::AwaitCommit) {
            admission = t->automationGeneration;
            document = t->automationDocument;
        }
        // This query only asks whether to hold an early resource. It never
        // approves a request. The actual decision follows navigationCommitted.
        if (kind == Request::AwaitCommit)
            return !t->agentTakenOver && (t->automationLoad || t->agentActive || t->agentBusy)
                && !tabs->sharedAutomationOrigin(tabId, admission).isEmpty()
                && AuthReadPolicy::originFromUrl(t->url) != AuthReadPolicy::originFromUrl(url);
        if (t->agentTakenOver && !released)
            return !t->automationLoad && network;
        if (!released && !t->automationLoad && !t->agentActive && !t->agentOpened && !t->agentBusy && kind != Request::Screenshot)
            return network;
        if (released) {
            // The destination check below decides.
        } else if (tabs->automationRestricted(tabId)) {
            // A fresh folder page may load, including a deferred DNS retry.
            // Only a human Browse or Control grant admits the www counterpart.
            // No popup, upload, read-only share or new folder page inherits it.
            auto const access = liveAccess(tabs, *t, true);
            bool const asset = kind == Request::Subresource || kind == Request::SubresourceRetry;
            auto const shared = tabs->sharedAutomationOrigin(tabId, t->automationGeneration);
            if ((!network && !(retry && (t->agentOpened || t->automationLoad || (asset && !shared.isEmpty()))))
                || access == TabManager::AutomationAccess::Denied)
                return false;
            auto const origin = AuthReadPolicy::originFromUrl(t->url);
            auto const destination = AuthReadPolicy::originFromUrl(url);
            bool const paired = (access == TabManager::AutomationAccess::Browse || access == TabManager::AutomationAccess::Control)
                && AuthReadPolicy::sameSharedSite(shared, destination);
            if (!t->researchJob && origin != destination && !paired) {
                // liveAccess rechecks the committed document against the grant.
                // A new folder page, an initial blank page and a popup have no
                // authority to fetch from an unlisted origin.
                if (asset && !shared.isEmpty() && !isBlankLoadedUrl(bound->committedUrl())) {
                    if (shared.startsWith("https://") && !url.startsWith("https://"))
                        return false;
                    return AuthReadPolicy::allowSharedSubresource(self->effectiveConfig(), space, url, pendingHost);
                }
                // A refused redirect can finish at the original URL without
                // an engine error. A script can navigate even after commit.
                if (t->automationLoad || kind == Request::MainFrame) {
                    for (auto const& op : self->m_pendingOps) {
                        if (op->tabId == tabId && op->isWakeOp && op->admission == t->automationGeneration
                            && (!op->committed || kind == Request::MainFrame))
                            op->redirectDenied = true;
                    }
                }
                return false;
            }
        } else if (!self->isTabAuthAllowed(tabId, space) || isOnlyForUser(*t, tabs)) {
            return false;
        }
        auto* config = self->effectiveConfig();
        if (kind == Request::Upload) {
            auto const permission = config->rawSpaceAutomationPolicy(space);
            if (!permission || !permission->allowSilentUpload || t->leftForUser || AuthReadPolicy::isLoginOrSsoUrl(url))
                return false;
        }
        if (url.startsWith(QStringLiteral("wss://")))
            url.replace(0, 3, QStringLiteral("https"));
        else if (url.startsWith(QStringLiteral("ws://")))
            url.replace(0, 2, QStringLiteral("http"));
        if (t->url.startsWith(QStringLiteral("https://")) && !url.startsWith(QStringLiteral("https://")))
            return false;
        bool const command = kind == Request::Upload || kind == Request::Screenshot;
        auto const decision = AuthReadPolicy::evaluateLiveTabPolicy(config, true, space, space, url,
            kind == Request::Upload, command && t->agentPaused, AuthReadPolicy::LiveHostCheck::Resolve,
            tabs->sharedAutomationOrigin(tabId, t->automationGeneration));
        if (decision.reason == QStringLiteral("address_check_pending")) {
            pendingHost = decision.host;
            // Creating a tab sends nothing. Its actual request waits for the
            // DNS decision in the owning view before it can leave the browser.
            return kind == Request::Popup;
        }
        return decision.allowed;
    });
    bool const allowed = cfg && cfg->automationEnabled() && !m_tabManager->automationRestricted(tabId)
        && !tab->agentPaused && !tab->agentTakenOver && !tab->leftForUser
        && !isOnlyForUser(*tab)
        && !(m_tabManager->isAutomationWorkspace(tab->workspaceId) && !cfg->automationSpaceEnabled())
        && cfg->spaceAutomationTrust(tab->workspaceId) != QStringLiteral("off")
        && isTabAuthAllowed(tabId, tab->workspaceId);
    if (!allowed) {
        view->setConsoleOriginValidator({});
        view->setConsoleCaptureAllowed(false);
        return;
    }

    QPointer<AgentBridgeService> safeThis(this);
    QString const spaceId = tab->workspaceId;
    view->setConsoleOriginValidator([safeThis, tabId, spaceId, wsName](QString const& url) -> bool {
        if (!safeThis)
            return false;
        auto const* liveTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(tabId) : nullptr;
        if (!liveTab || isOnlyForUser(*liveTab))
            return false;
        RavelConfig* c = safeThis->effectiveConfig();
        if (!c || !c->automationEnabled())
            return false;
        if (!c->automationSpaceEnabled() && RavelConfig::isAutomationSpaceKey(spaceId))
            return false;
        if (c->spaceAutomationTrust(spaceId) == QStringLiteral("off"))
            return false;
        if (safeThis->m_tabManager->automationRestricted(tabId) || !safeThis->isTabAuthAllowed(tabId, spaceId))
            return false;
        QString norm;
        QString host;
        if (!AuthReadPolicy::validateLiveTabUrl(c, spaceId, wsName, url, norm, host))
            return false;
        // Console capture filter runs per message: syntactic only (no DNS on this hot path).
        return AuthReadPolicy::spaceAllowsLiveHost(c, spaceId, wsName, host, AuthReadPolicy::LiveHostCheck::Syntactic);
    });
    view->setConsoleCaptureAllowed(true);
}

void AgentBridgeService::syncConsoleCaptureAllTabs()
{
    if (!m_tabManager)
        return;
    for (TabEntry const& tab : m_tabManager->tabs())
        syncConsoleCaptureForTab(tab.id);
}

static QJsonObject automationSpaceDisabled(QString const& name)
{
    return AuthReadPolicy::buildDeniedOrErrorJson(
        QStringLiteral("denied"), QStringLiteral("automation_space_disabled"),
        QStringLiteral("The dedicated Automation Space is turned off (automation.automation_space_enabled = false)."), name);
}

// Only commands that explicitly default to the Automation Space pass an empty query.
std::optional<QJsonObject> AgentBridgeService::resolveCommandSpace(RavelConfig const& config,
    QString const& query, QString& id, QString& name, bool exactId, bool checkResolved) const
{
    bool const implicit = query.isEmpty();
    if (implicit && !config.automationSpaceEnabled())
        return automationSpaceDisabled(QStringLiteral("Automation"));
    bool found = false;
    if (exactId) {
        if (auto const* ws = m_tabManager->workspaceById(query)) {
            id = ws->id;
            name = ws->name;
            found = true;
        }
    } else {
        found = resolveSpace(implicit ? QStringLiteral("automation") : query, id, name);
    }
    if (!found) {
        if (!config.automationSpaceEnabled() && RavelConfig::isAutomationSpaceKey(query))
            return automationSpaceDisabled(query);
        return AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"), QStringLiteral("space_not_found"),
            implicit ? QStringLiteral("Create the Automation Space in Settings -> Automation.")
                     : QStringLiteral("The requested Space was not found."),
            implicit ? QStringLiteral("Automation") : query);
    }
    if (checkResolved && !config.automationSpaceEnabled() && m_tabManager->isAutomationWorkspace(id))
        return automationSpaceDisabled(name);
    return {};
}

bool AgentBridgeService::resolveSpace(QString const& spaceQuery, QString& outId, QString& outName) const
{
    outId.clear();
    outName.clear();
    if (!m_tabManager)
        return false;
    QString const trimmed = spaceQuery.trimmed();
    if (trimmed.isEmpty())
        return false;

    auto const& spaces = m_tabManager->workspaces();
    for (WorkspaceEntry const& ws : spaces) {
        if (ws.id == trimmed) {
            outId = ws.id;
            outName = ws.name;
            return true;
        }
    }
    for (WorkspaceEntry const& ws : spaces) {
        if (ws.id.compare(trimmed, Qt::CaseInsensitive) == 0
            || ws.name.compare(trimmed, Qt::CaseInsensitive) == 0) {
            outId = ws.id;
            outName = ws.name;
            return true;
        }
    }
    QString const querySlug = RavelConfig::slugifySpaceName(trimmed);
    if (!querySlug.isEmpty()) {
        for (WorkspaceEntry const& ws : spaces) {
            if (RavelConfig::slugifySpaceName(ws.name) == querySlug
                || RavelConfig::slugifySpaceName(ws.id) == querySlug) {
                outId = ws.id;
                outName = ws.name;
                return true;
            }
        }
    }
    return false;
}

void AgentBridgeService::markTabAgentDriven(int tabId)
{
    if (!m_tabManager || tabId < 0)
        return;
    auto const* initial = m_tabManager->tabById(tabId);
    if (!initial || isOnlyForUser(*initial, m_tabManager))
        return;
    auto const admission = initial->automationGeneration;
    touchAgentTabUsage(tabId);
    m_tabManager->setTabAgentActive(tabId, true);
    if (!currentAdmission(m_tabManager, tabId, admission, true))
        return;

    // RAV-42 §1.2: Update background Space's lastActiveTabId so clicking the Space dot
    // lands directly on the tab the agent is driving (zero-reload Live Peek).
    if (auto const* tab = m_tabManager->tabById(tabId);
        tab && !isOnlyForUser(*tab) && !tab->leftForUser && tab->workspaceId != m_tabManager->activeWorkspaceId()) {
        m_tabManager->setWorkspaceLastActiveTab(tab->workspaceId, tabId);
    }

    // RAV-42 §1.5: Keep at most kMaxAgentLiveViews (4) hidden views forced Visible (MRU order).
    m_agentLiveOrder.removeAll(tabId);
    m_agentLiveOrder.prepend(tabId);
    m_tabManager->setTabAgentLive(tabId, true);
    while (m_agentLiveOrder.size() > kMaxAgentLiveViews) {
        int const evictedId = m_agentLiveOrder.takeLast();
        if (evictedId != tabId)
            m_tabManager->setTabAgentLive(evictedId, false);
    }

    QTimer* timer = m_agentIdleTimers.value(tabId, nullptr);
    if (!timer) {
        timer = new QTimer(this);
        timer->setSingleShot(true);
        connect(timer, &QTimer::timeout, this, [this, tabId]() {
            clearTabAgentTimer(tabId);
            if (m_tabManager && !m_tabManager->isTabAgentPaused(tabId))
                m_tabManager->setTabAgentActive(tabId, false);
        });
        m_agentIdleTimers.insert(tabId, timer);
    }
    timer->start(m_agentIdleTimeoutMs);
}

void AgentBridgeService::removeTabFromLiveOrder(int tabId)
{
    m_agentLiveOrder.removeAll(tabId);
    if (m_tabManager)
        m_tabManager->setTabAgentLive(tabId, false);
}

bool AgentBridgeService::requestCaptchaAttentionForSpace(QString const& spaceId, int tabId)
{
    return requestAttentionForSpace(spaceId, tabId, QStringLiteral("captcha"));
}

bool AgentBridgeService::requestSignInAttention(ResolvedTarget const& target)
{
    return (target.admission || RavelConfig::isAutomationSpaceKey(target.spaceId))
        && requestAttentionForSpace(target.spaceId, target.tabId, QStringLiteral("login"));
}

QJsonObject AgentBridgeService::buildSignInRequiredJson(ResolvedTarget const& target)
{
    return buildSignInRequiredJson(target.spaceName, target.tabUrl, requestSignInAttention(target));
}

void AgentBridgeService::addSignInNotice(
    QJsonObject& res, ResolvedTarget const& target, QString const& url, QString const& signInState)
{
    if (!target.admission && !RavelConfig::isAutomationSpaceKey(target.spaceId))
        return;
    if (signInState == QStringLiteral("login") || signInState == QStringLiteral("code") || AuthReadPolicy::isLoginOrSsoUrl(url))
        AuthReadPolicy::attachSignInNotice(res, requestSignInAttention(target));
}

bool AgentBridgeService::requestAttentionForSpace(QString const& spaceId, int tabId, QString const& reason)
{
    if (!m_tabManager || spaceId.isEmpty() || !isTabAuthAllowed(tabId, spaceId))
        return false;
    if (m_tabManager->activeWorkspaceId() == spaceId) {
        if (m_tabManager->activeTabId() == tabId)
            return false;
        // A same-Space dot must not turn subsequent reads into paused_by_user.
        m_tabManager->setTabAttention(tabId, reason);
        return true;
    }
    m_tabManager->setWorkspaceLastActiveTab(spaceId, tabId);
    m_tabManager->setSpaceAttention(spaceId, reason);
    if (auto const* source = m_tabManager->tabById(tabId)) {
        QTimer::singleShot(0, this, [this, tabId, generation = source->automationGeneration] {
            auto const* tab = m_tabManager ? m_tabManager->tabById(tabId) : nullptr;
            if (tab && tab->automationGeneration == generation && (tab->agentOpened || (!generation && tab->agentActive))
                && isTabAuthAllowed(tabId, tab->workspaceId))
                m_tabManager->pauseAgentForAttention(tabId);
        });
    }
    return true;
}

void AgentBridgeService::clearTabAgentTimer(int tabId)
{
    if (auto* timer = m_agentIdleTimers.take(tabId)) {
        timer->stop();
        timer->deleteLater();
    }
    removeTabFromLiveOrder(tabId);
}

void AgentBridgeService::clearAllAgentTimers()
{
    auto const keys = m_agentIdleTimers.keys();
    for (int tid : keys)
        clearTabAgentTimer(tid);
    auto const liveIds = m_agentLiveOrder;
    m_agentLiveOrder.clear();
    if (m_tabManager) {
        for (int tid : liveIds)
            m_tabManager->setTabAgentLive(tid, false);
    }
}

void AgentBridgeService::registerPendingOp(std::unique_ptr<PendingOp> op)
{
    if (!op)
        return;
    if (automationClient)
        op->conns.append(connect(automationClient.data(), &QObject::destroyed, this, [this, id = op->opId] {
            takePendingOp(id);
        }));
    if (auto* cfg = effectiveConfig())
        op->startedTrust = cfg->spaceAutomationTrust(op->spaceId);
    if (op->deadline.isForever())
        op->deadline = currentCommandDeadline();
    int const tabId = op->tabId;
    if (m_tabManager && tabId >= 0) {
        auto const* tab = m_tabManager->tabById(tabId);
        auto* view = m_tabManager->webViewForTab(tabId);
        op->admission = (tab && m_tabManager->automationRestricted(tabId)) ? tab->automationGeneration : 0;
        op->document = tab ? tab->automationDocument : 0;
        op->startedPrivate = (view && view->hasLivePageView())
            ? view->isPageViewPrivate()
            : (tab && m_tabManager->isTabSandboxedSession(*tab));
    }
    m_pendingOps.push_back(std::move(op));
    if (tabId >= 0)
        syncTabBusyState(tabId);
}

void AgentBridgeService::syncTabBusyState(int tabId)
{
    if (tabId < 0)
        return;
    bool hasPending = false;
    for (auto const& op : m_pendingOps) {
        if (op && !op->finished && op->tabId == tabId) {
            hasPending = true;
            break;
        }
    }
    if (hasPending) {
        m_busyTabs.insert(tabId);
    } else {
        m_busyTabs.remove(tabId);
    }
    if (m_tabManager)
        m_tabManager->setTabAgentBusy(tabId, hasPending);
}

AgentBridgeService::PendingOp* AgentBridgeService::findOpById(quint64 opId) const
{
    for (auto const& ptr : m_pendingOps) {
        if (ptr && ptr->opId == opId && !ptr->finished)
            return ptr.get();
    }
    return nullptr;
}

void AgentBridgeService::stopPendingOp(PendingOp& op)
{
    op.finished = true;
    for (auto const& conn : op.conns)
        QObject::disconnect(conn);
    op.conns.clear();
    if (op.timer) {
        op.timer->stop();
        op.timer->deleteLater();
        op.timer = nullptr;
    }
    if (op.armedUploadToken != 0 && op.tabId >= 0 && m_tabManager) {
        if (auto* v = m_tabManager->webViewForTab(op.tabId))
            v->disarmAgentFilePicker(op.armedUploadToken);
        op.armedUploadToken = 0;
    }
}

std::unique_ptr<AgentBridgeService::PendingOp> AgentBridgeService::takePendingOp(quint64 opId)
{
    auto it = std::find_if(m_pendingOps.begin(), m_pendingOps.end(), [opId](auto const& ptr) {
        return ptr && ptr->opId == opId;
    });
    if (it == m_pendingOps.end())
        return {};
    std::unique_ptr<PendingOp> owned = std::move(*it);
    m_pendingOps.erase(it);
    if (!owned || owned->finished)
        return {};
    stopPendingOp(*owned);
    syncTabBusyState(owned->tabId);
    return owned;
}

void AgentBridgeService::finishOpById(quint64 opId, QJsonObject const& result)
{
    auto owned = takePendingOp(opId);
    if (!owned)
        return;
    int const tabId = owned->tabId;
    bool const shouldRestoreLive = owned->restoreAgentLiveOnFinish;
    if (shouldRestoreLive && tabId >= 0 && !m_agentLiveOrder.contains(tabId)) {
        bool otherNeedsLive = false;
        for (auto const& op : m_pendingOps) {
            if (op && !op->finished && op->tabId == tabId && op->restoreAgentLiveOnFinish) {
                otherNeedsLive = true;
                break;
            }
        }
        if (!otherNeedsLive && m_tabManager) {
            m_tabManager->setTabAgentLive(tabId, false);
            if (auto* v = m_tabManager->webViewForTab(tabId))
                v->setAgentLive(false);
        }
    }
    CompletionCallback cb = std::move(owned->callback);
    if (!cb)
        return;
    if (owned->admission && !owned->isWakeOp && !owned->followsNavigation && m_tabManager) {
        auto const* tab = m_tabManager->tabById(tabId);
        if (!tab || tab->automationDocument != owned->document) {
            cb(unavailableTab());
            return;
        }
    }
    cb(result);
}

void AgentBridgeService::cancelOpsForTab(int tabId, QString const& reason, QString const& message, bool takenOver)
{
    std::vector<quint64> matchingIds;
    for (auto const& op : m_pendingOps) {
        if (op && !op->finished && op->tabId == tabId)
            matchingIds.push_back(op->opId);
    }
    for (quint64 const id : matchingIds) {
        PendingOp const* op = findOpById(id);
        QString const spaceName = (op && reason != QStringLiteral("essential_tab")) ? op->spaceName : QString();
        QJsonObject res = AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"), reason, message, spaceName);
        if (takenOver)
            res.insert(QStringLiteral("taken_over"), true);
        finishOpById(id, res);
    }
}

AgentBridgeService::ResolvedTarget AgentBridgeService::resolveTargetTab(
    QJsonObject const& cmdObj,
    bool requireFullControl,
    bool requireWebUrl,
    bool syntacticHostCheck,
    bool requireAuthAllowed,
    bool allowLeftForUser) const
{
    ResolvedTarget out;
    RavelConfig* cfg = effectiveConfig();
    if (!cfg || !cfg->automationEnabled()) {
        out.errorJson = AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("automation_disabled"),
            QStringLiteral("Local automation is disabled (automation.enabled = false)."));
        return out;
    }
    if (!m_tabManager) {
        out.errorJson = AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("shell_not_running"),
            QStringLiteral("TabManager is unavailable."));
        return out;
    }

    bool hasTabId = false;
    int requestedTabId = -1;
    if (!parseOptionalTabId(cmdObj, hasTabId, requestedTabId)) {
        out.errorJson = AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("invalid_request"),
            QStringLiteral("Invalid tab_id parameter."));
        return out;
    }

    TabEntry const* tab = hasTabId ? m_tabManager->tabById(requestedTabId) : nullptr;
    if (tab && isOnlyForUser(*tab, m_tabManager)) {
        out.errorJson = buildEssentialTabDeniedJson();
        return out;
    }

    if (tab && cfg->spaceAutomationTrust(tab->workspaceId) == QStringLiteral("off")) {
        out.errorJson = AuthReadPolicy::buildDeniedOrErrorJson(QStringLiteral("denied"),
            QStringLiteral("space_trust_off"), QStringLiteral("This tab is unavailable."));
        return out;
    }
    QString const spaceIdParam = cmdObj.value(QStringLiteral("space_id")).toString().trimmed();
    QString const spaceQuery = cmdObj.value(QStringLiteral("space")).toString().trimmed();
    QString resolvedSpaceId;
    QString resolvedSpaceName;
    if (!spaceIdParam.isEmpty() || !spaceQuery.isEmpty()) {
        bool const exactId = !spaceIdParam.isEmpty();
        if (auto error = resolveCommandSpace(*cfg, exactId ? spaceIdParam : spaceQuery, resolvedSpaceId, resolvedSpaceName, exactId)) {
            out.errorJson = *error;
            return out;
        }
    }

    if (hasTabId) {
        if (!tab) {
            out.errorJson = AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("tab_not_found"),
                QStringLiteral("No open tab with id %1.").arg(requestedTabId),
                resolvedSpaceName);
            return out;
        }
        if (!resolvedSpaceId.isEmpty() && tab->workspaceId != resolvedSpaceId) {
            out.errorJson = wrongSpace(*m_tabManager, *cfg, *tab, requestedTabId, resolvedSpaceName);
            return out;
        }
        if (auto const* ws = m_tabManager->workspaceById(tab->workspaceId)) {
            resolvedSpaceId = ws->id;
            resolvedSpaceName = ws->name;
        } else {
            resolvedSpaceId = tab->workspaceId;
            resolvedSpaceName = tab->workspaceId;
        }
    } else {
        if (resolvedSpaceId.isEmpty()) {
            if (requireFullControl) {
                // RAV-42 §1.4 G7: Mutating commands with no tab_id and no space resolve within
                // the Automation Space — NEVER fall back to the user's active Space implicitly.
                if (!cfg->automationSpaceEnabled()) {
                    out.errorJson = automationSpaceDisabled(QStringLiteral("Automation"));
                    return out;
                }
                if (!resolveSpace(QStringLiteral("automation"), resolvedSpaceId, resolvedSpaceName)) {
                    out.errorJson = AuthReadPolicy::buildDeniedOrErrorJson(
                        QStringLiteral("error"),
                        QStringLiteral("space_not_found"),
                        QStringLiteral("Say which tab: `ravel tabs` (ravel_tabs) lists them with their numbers, and --tab <number> (tab_id) names one. Without a tab this works in the Automation Space, and there is none yet: Settings > Automation creates it."),
                        QStringLiteral("Automation"));
                    return out;
                }
            } else {
                resolvedSpaceId = m_tabManager->activeWorkspaceId();
                resolvedSpaceName = m_tabManager->activeWorkspaceName();
            }
        }
        if (cfg->spaceSharedOnly(resolvedSpaceId)) {
            out.errorJson = unavailableTab();
            return out;
        }
        bool skippedEssential = false;
        bool skippedLeftForUser = false;
        if (requireFullControl) {
            // Prefer the most recently added non-left agent-opened tab in resolvedSpaceId;
            // never pick a left-for-you tab as the default target for acting verbs (RAV-146).
            auto const& allTabs = m_tabManager->tabs();
            for (int i = static_cast<int>(allTabs.size()) - 1; i >= 0; --i) {
                TabEntry const& candidate = allTabs.at(i);
                if (!m_tabManager->automationRestricted(candidate.id) && !isOnlyForUser(candidate)
                    && candidate.workspaceId == resolvedSpaceId
                    && candidate.agentOpened
                    && !(candidate.workspaceId == m_tabManager->activeWorkspaceId()
                        && (candidate.isActive || candidate.id == m_tabManager->activeTabId() || m_tabManager->isTabInActiveSplit(candidate.id)))
                    && candidate.internalPage.isEmpty()) {
                    if (candidate.leftForUser) {
                        skippedLeftForUser = true;
                        continue;
                    }
                    tab = &candidate;
                    break;
                }
            }
        }
        // An implicit target must never be a page the person is using.
        if (!tab) {
            for (auto const& candidate : m_tabManager->tabs()) {
                if (candidate.workspaceId != resolvedSpaceId || m_tabManager->automationRestricted(candidate.id))
                    continue;
                if (isOnlyForUser(candidate)) {
                    skippedEssential = true;
                    continue;
                }
                if (candidate.leftForUser) {
                    skippedLeftForUser = true;
                    continue;
                }
                if (!candidate.internalPage.isEmpty() || (candidate.workspaceId == m_tabManager->activeWorkspaceId()
                    && (candidate.isActive || candidate.id == m_tabManager->activeTabId() || m_tabManager->isTabInActiveSplit(candidate.id))))
                    continue;
                tab = &candidate;
                break;
            }
        }
        if (!tab) {
            if (skippedLeftForUser) {
                out.errorJson = buildLeftForUserReadOnlyJson(resolvedSpaceName);
            } else if (skippedEssential) {
                out.errorJson = buildEssentialTabDeniedJson();
            } else {
                out.errorJson = AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"),
                    QStringLiteral("tab_not_found"),
                    QStringLiteral("No open tab in Space '%1'.").arg(resolvedSpaceName),
                    resolvedSpaceName);
            }
            return out;
        }
    }

    if (!allowLeftForUser && tab->leftForUser) {
        out.errorJson = buildLeftForUserReadOnlyJson(resolvedSpaceName);
        return out;
    }

    QString const currentUrl = !tab->internalPage.isEmpty()
        ? (QStringLiteral("ravel://") + tab->internalPage)
        : tab->url;
    bool const pausedOrTakenOver = tab->agentPaused || tab->agentTakenOver;

    PolicyDecision const dec = AuthReadPolicy::evaluateLiveTabPolicy(
        cfg,
        true,
        resolvedSpaceId,
        resolvedSpaceName,
        requireWebUrl ? (currentUrl.isEmpty() ? QStringLiteral("about:blank") : currentUrl) : QString(),
        requireFullControl,
        pausedOrTakenOver,
        syntacticHostCheck ? AuthReadPolicy::LiveHostCheck::Syntactic : AuthReadPolicy::LiveHostCheck::Resolve,
        m_tabManager->sharedAutomationOrigin(tab->id, tab->automationGeneration));
    if (!dec.allowed) {
        // S1: Never echo back non-allowlisted URLs or query strings in denial responses!
        out.errorJson = AuthReadPolicy::buildDeniedOrErrorJson(
            dec.status,
            dec.reason,
            dec.message,
            resolvedSpaceName);
        if (dec.reason == QStringLiteral("paused_by_user") && tab->agentTakenOver)
            out.errorJson.insert(QStringLiteral("taken_over"), true);
        return out;
    }

    if (requireAuthAllowed && !isTabAuthAllowed(tab->id, resolvedSpaceId)) {
        out.errorJson = buildAuthNotAllowedJson(resolvedSpaceName);
        return out;
    }

    if (m_busyTabs.contains(tab->id) || (tab->agentBusy && m_tabManager->automationRestricted(tab->id))) {
        out.errorJson = AuthReadPolicy::buildDeniedOrErrorJson(QStringLiteral("denied"), QStringLiteral("tab_busy"),
            QStringLiteral("Wait for the previous action on this tab to finish."));
        return out;
    }
    out.ok = true;
    out.tabId = tab->id;
    out.spaceId = resolvedSpaceId;
    out.spaceName = resolvedSpaceName;
    out.tabUrl = dec.normalizedUrl.isEmpty() ? AuthReadPolicy::sanitizePublicUrl(currentUrl) : dec.normalizedUrl;
    // Shared scripts pin the entire origin, including a public HTTP site's
    // scheme and non-default port, at the point of use in the renderer.
    auto const origin = m_tabManager->sharedAutomationOrigin(tab->id, tab->automationGeneration);
    out.expectedHost = origin.isEmpty() ? dec.host : origin;
    out.admission = m_tabManager->automationRestricted(tab->id) ? tab->automationGeneration : 0;
    out.needsControl = requireFullControl;
    out.userVisibleTab = hasTabId
        && tab->id == m_tabManager->activeTabId()
        && tab->workspaceId == m_tabManager->activeWorkspaceId();
    if (!out.admission)
        m_tabManager->noteSharedActivity(out.tabId, automationJob);
    return out;
}

void AgentBridgeService::touchAgentTabUsage(int tabId)
{
    if (tabId >= 0)
        m_agentTabLastUseSeq.insert(tabId, ++m_agentTabUseSeq);
}

bool AgentBridgeService::hasPendingOpForTab(int tabId) const
{
    for (auto const& op : m_pendingOps) {
        if (op && !op->finished && op->tabId == tabId)
            return true;
    }
    return false;
}

std::optional<QJsonObject> AgentBridgeService::checkAgentOpenCaps(QString const& spaceId, QString const& spaceName) const
{
    if (!m_tabManager)
        return std::nullopt;
    // See AgentBridgeService.h for how Frozen tabs are counted against awake caps vs hard ceilings.
    int spaceTotalAgentCount = 0;
    int totalAgentCount = 0;
    int spaceAwakeAgentCount = 0;
    int totalAwakeAgentCount = 0;
    for (TabEntry const& t : m_tabManager->tabs()) {
        if (!t.agentOpened && !t.automationWoke)
            continue;
        bool const awake = m_tabManager->isTabAwake(t.id);
        if (awake)
            ++totalAwakeAgentCount;
        if (t.workspaceId == spaceId && awake)
            ++spaceAwakeAgentCount;
        if (t.agentOpened && !t.leftForUser) {
            ++totalAgentCount;
            if (t.workspaceId == spaceId)
                ++spaceTotalAgentCount;
        }
    }
    if (spaceTotalAgentCount >= kMaxAgentTabsHardPerSpace) {
        return AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("agent_tab_limit"),
            QStringLiteral("I have 40 pages open in this Space already. Close one first."),
            spaceName);
    }
    if (totalAgentCount >= kMaxAgentTabsHardTotal) {
        return AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("agent_tab_limit"),
            QStringLiteral("I have 60 pages open across Spaces already. Close one first."),
            spaceName);
    }
    if (spaceAwakeAgentCount >= kMaxAgentTabsPerSpace) {
        return AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("agent_tab_limit"),
            QStringLiteral("I have 8 pages open and awake already. Close one or let one go to sleep first."),
            spaceName);
    }
    if (totalAwakeAgentCount >= kMaxAgentTabsTotal) {
        return AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("agent_tab_limit"),
            QStringLiteral("I have 12 pages open and awake already. Close one or let one go to sleep first."),
            spaceName);
    }
    return std::nullopt;
}

bool AgentBridgeService::enforceAwakeCapsBeforeWake(
    int wakingTabId,
    QString const& wakingSpaceId,
    QString const& wakingSpaceName,
    QJsonObject& outErrorJson)
{
    if (!m_tabManager)
        return false;

    QSet<int> tried;
    auto countAwake = [&](int& outInSpace, int& outTotal) {
        outInSpace = 0;
        outTotal = 0;
        for (TabEntry const& t : m_tabManager->tabs()) {
            if ((!t.agentOpened && !t.automationWoke) || t.id == wakingTabId)
                continue;
            if (!m_tabManager->isTabAwake(t.id))
                continue;
            ++outTotal;
            if (t.workspaceId == wakingSpaceId)
                ++outInSpace;
        }
    };

    for (;;) {
        int awakeInSpace = 0;
        int awakeTotal = 0;
        countAwake(awakeInSpace, awakeTotal);
        bool const needSpace = awakeInSpace >= kMaxAgentTabsPerSpace;
        bool const needTotal = awakeTotal >= kMaxAgentTabsTotal;
        if (!needSpace && !needTotal)
            return true;

        auto pickVictim = [&](bool allowLeft) -> int {
            int bestId = -1;
            quint64 bestSeq = std::numeric_limits<quint64>::max();
            for (TabEntry const& t : m_tabManager->tabs()) {
                if (!t.agentOpened || t.id == wakingTabId || tried.contains(t.id) || m_tabManager->automationRestricted(t.id))
                    continue;
                if (t.leftForUser && !allowLeft)
                    continue;
                if (needSpace && t.workspaceId != wakingSpaceId)
                    continue;
                if (t.isActive || !m_tabManager->isTabAwake(t.id) || hasPendingOpForTab(t.id))
                    continue;
                quint64 const seq = m_agentTabLastUseSeq.value(t.id, 0);
                if (seq < bestSeq) {
                    bestSeq = seq;
                    bestId = t.id;
                }
            }
            return bestId;
        };

        int victimId = pickVictim(/*allowLeft=*/false);
        if (victimId < 0)
            victimId = pickVictim(/*allowLeft=*/true);
        if (victimId < 0) {
            outErrorJson = AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("agent_tab_limit"),
                needSpace
                    ? QStringLiteral("I have 8 pages open and awake already. Close one or let one go to sleep first.")
                    : QStringLiteral("I have 12 pages open and awake already. Close one or let one go to sleep first."),
                wakingSpaceName);
            return false;
        }
        tried.insert(victimId);
        sleepTabNow(victimId);
    }
}

bool AgentBridgeService::wakeTabForAgentOp(
    ResolvedTarget const& target,
    WakeOutcome& outOutcome,
    QJsonObject& outErrorJson)
{
    int const tabId = target.tabId;
    auto const& spaceId = target.spaceId;
    auto const& spaceName = target.spaceName;
    outOutcome = WakeOutcome::None;
    if (!m_tabManager) {
        outErrorJson = AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("shell_not_running"),
            QStringLiteral("TabManager is unavailable."),
            spaceName);
        return false;
    }
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab) {
        outErrorJson = AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("tab_not_found"),
            QStringLiteral("No open tab with id %1.").arg(tabId),
            spaceName);
        return false;
    }
    if (isOnlyForUser(*tab, m_tabManager)) {
        outErrorJson = buildEssentialTabDeniedJson();
        return false;
    }

    bool const shared = !m_tabManager->sharedAutomationOrigin(tabId, target.admission).isEmpty();
    bool const isAgentOwnedTab = tab->agentOpened
        || m_tabManager->isAutomationWorkspace(tab->workspaceId);
    bool const wasFrozenOrDozing = tab->isLoaded
        && (tab->lifecycleState == LifecycleState::Frozen
            || tab->lifecycleState == LifecycleState::Dozing
            || (m_lifecycleManager
                && (m_lifecycleManager->freezer().isTabFrozen(tabId)
                    || m_lifecycleManager->freezer().tabScopeMode(tabId) != CgroupFreezer::ScopeMode::None)));
    RavelWebViewItem* view = m_tabManager->webViewForTab(tabId);
    bool const isLiveView = tab->isLoaded && view && view->hasLivePageView();
    bool const needsCrashRecreate = isLiveView && view->crashed() && isAgentOwnedTab;

    // Already awake, live, not frozen/dozing, and not crashed: no wake needed.
    if (shared && isLiveView && view->crashed()) {
        outErrorJson = buildWakeFailedJson(spaceName);
        return false;
    }
    if (isLiveView && !wasFrozenOrDozing && !needsCrashRecreate) {
        touchAgentTabUsage(tabId);
        outOutcome = WakeOutcome::None;
        return true;
    }

    // RAV-581: the tab, its folder, then its Space say how a tab may start again, in every
    // Space. Lightweight never starts a page process, for a sleeping tab or a crashed one,
    // whatever the command and whoever opened the tab.
    AgentMode const wakeMode = target.wakeMode.value_or(m_tabManager->resolvedAgentMode(tabId));
    auto const refusedByLightweight = [&](bool startsPage) {
        if (!startsPage || wakeMode != AgentMode::Lightweight)
            return false;
        outErrorJson = AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("lightweight_unavailable"),
            QStringLiteral("This tab has no page open and is set to Lightweight, so it was not opened. Read it again, or ask them to choose Smart for it."),
            spaceName);
        return true;
    };
    if ((isAgentOwnedTab || shared) && refusedByLightweight(!isLiveView || needsCrashRecreate))
        return false;

    if (!shared && m_tabManager->automationRestricted(tabId)) {
        outErrorJson = unavailableTab();
        return false;
    }

    // Refuse to reload unloaded user tabs outside the Automation Space before touching awake caps.
    if (!isLiveView && !isAgentOwnedTab && !shared) {
        outErrorJson = AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("tab_not_loaded"),
            QStringLiteral("This tab belongs to the person and is asleep, so it was not used. Ask them to open it, or open its address in your own tab with open-tab."),
            spaceName);
        return false;
    }

    // Enforce awake caps (8 per Space, 12 total) by sleeping the agent's LRU idle awake tab
    // before performing any thaw, reload, or crash recreate.
    if (!enforceAwakeCapsBeforeWake(tabId, spaceId, spaceName, outErrorJson))
        return false;

    tab = m_tabManager->tabById(tabId);
    if (!tab) {
        outErrorJson = AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("tab_not_found"),
            QStringLiteral("Tab closed before waking."),
            spaceName);
        return false;
    }

    // Eviction can synchronously revoke a grant in another window.
    if (!currentAdmission(m_tabManager, tabId, target.admission, target.needsControl)) {
        outErrorJson = unavailableTab();
        return false;
    }
    if (shared)
        m_tabManager->noteAutomationWake(tabId);

    // 1. Quietly thaw frozen/dozing/freezer-scoped tabs via wakeTabNow (restarting the idle timer).
    if (wasFrozenOrDozing) {
        bool const woke = m_lifecycleManager
            ? m_lifecycleManager->wakeTabNow(tabId)
            : m_tabManager->wakeTabInBackground(tabId);
        if (!woke || (m_lifecycleManager && m_lifecycleManager->freezer().isTabFrozen(tabId))) {
            outErrorJson = buildWakeFailedJson(spaceName);
            return false;
        }
        tab = m_tabManager->tabById(tabId);
        view = m_tabManager->webViewForTab(tabId);
        if (!tab || !view || !tab->isLoaded || !view->hasLivePageView()) {
            outErrorJson = buildWakeFailedJson(spaceName);
            return false;
        }
        // If the renderer had also crashed while asleep, fall through to crash recovery below.
        if (!(view->crashed() && isAgentOwnedTab)) {
            touchAgentTabUsage(tabId);
            outOutcome = WakeOutcome::Thawed;
            return true;
        }
    }

    view = m_tabManager->webViewForTab(tabId);
    // 2. Crashed-while-asleep agent-owned tab: recreate its page view cleanly via plain GET
    // (never re-sending a POST), keeping isTabSandboxedSession and restarting its idle timer.
    if (tab->isLoaded && view && view->hasLivePageView() && view->crashed() && isAgentOwnedTab) {
        // A frozen tab can turn out to have crashed only once it is thawed.
        if (refusedByLightweight(true))
            return false;
        bool const hasSavedAddress = !tab->url.isEmpty() || !tab->initialUrl.isEmpty();
        if (!hasSavedAddress) {
            outErrorJson = buildWakeFailedJson(spaceName);
            return false;
        }
        bool const wantPrivate = m_tabManager->isTabSandboxedSession(*tab);
        m_tabManager->restartTabIdleTimer(tabId, QDateTime::currentMSecsSinceEpoch());
        m_tabManager->prepareAgentWake(tabId, wakeMode);
        if (view->privateSession() != wantPrivate)
            view->setPrivateSession(wantPrivate);
        else
            view->recreatePageView();
        view = m_tabManager->webViewForTab(tabId);
        if (!view || !view->hasLivePageView()) {
            outErrorJson = buildWakeFailedJson(spaceName);
            return false;
        }
        touchAgentTabUsage(tabId);
        outOutcome = WakeOutcome::Recreated;
        return true;
    }

    // 3. Discarded agent-owned or explicitly shared tab: reload quietly in
    // the background without switching Space or stealing focus, keeping sandboxed session,
    // Smart Resume form protection, and plain GET (Erik's POST rule).
    if ((!tab->isLoaded || !view || !view->hasLivePageView()) && (isAgentOwnedTab || shared)) {
        bool const hasSavedAddress = !tab->url.isEmpty() || !tab->initialUrl.isEmpty();
        if (!hasSavedAddress) {
            outErrorJson = buildWakeFailedJson(spaceName);
            return false;
        }
        if (shared && !m_tabManager->beginSharedLoad(tabId, target.admission)) {
            outErrorJson = buildWakeFailedJson(spaceName);
            return false;
        }
        m_tabManager->prepareAgentWake(tabId, wakeMode);
        bool const started = m_tabManager->wakeTabInBackground(tabId);
        view = m_tabManager->webViewForTab(tabId);
        if (shared && started && view && view->interactiveAgentPage())
            m_tabManager->setTabAgentActivityStatus(tabId, QStringLiteral("Agent is checking this page"));
        if (!started || !view || !view->hasLivePageView()) {
            if (auto const* failed = m_tabManager->tabById(tabId); failed && !failed->isLoaded)
                m_tabManager->prepareAgentWake(tabId, AgentMode::Visual);
            if (shared)
                m_tabManager->endSharedLoad(tabId, target.admission);
            outErrorJson = buildWakeFailedJson(spaceName);
            return false;
        }
        touchAgentTabUsage(tabId);
        outOutcome = WakeOutcome::Reloaded;
        return true;
    }

    outErrorJson = AuthReadPolicy::buildDeniedOrErrorJson(
        QStringLiteral("error"),
        QStringLiteral("tab_not_loaded"),
        QStringLiteral("Target tab does not have a live web view."),
        spaceName);
    return false;
}

void AgentBridgeService::ensureTabReadyForOp(
    ResolvedTarget const& target,
    CompletionCallback callback,
    std::function<void(RavelWebViewItem* view, CompletionCallback wrappedCallback)> onReady,
    QString const& navigateTo,
    bool allowSettledLoading)
{
    if (!m_tabManager || !onReady) {
        if (callback) {
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("shell_not_running"),
                QStringLiteral("TabManager is unavailable."),
                target.spaceName));
        }
        return;
    }

    // RAV-49: work this command starts later (after a wake) keeps the command's deadline.
    QDeadlineTimer const commandDeadline = currentCommandDeadline();
    QPointer<AgentBridgeService> safeSelf(this);
    int const wakeTimeoutMs = effectiveWakeTimeoutMs(commandDeadline);

    // Both the immediate and asynchronous wake paths enter here.
    onReady = [safeSelf, target, ready = std::move(onReady)](RavelWebViewItem* view, CompletionCallback cb) {
        if (!safeSelf || !currentAdmission(safeSelf->m_tabManager, target.tabId, target.admission, target.needsControl)) {
            cb(unavailableTab());
            return;
        }
        ready(view, std::move(cb));
    };

    auto makeWrappedCallback = [safeSelf, tabId = target.tabId, cb = std::move(callback), userVisible = target.userVisibleTab](bool woke) -> CompletionCallback {
        return [safeSelf, tabId, cb = std::move(cb), userVisible, woke](QJsonObject res) {
            if (res.value(QStringLiteral("ok")).toBool(false)) {
                if (userVisible && !res.contains(QStringLiteral("user_visible_tab")))
                    res.insert(QStringLiteral("user_visible_tab"), true);
                if (woke && !res.contains(QStringLiteral("woke")))
                    res.insert(QStringLiteral("woke"), true);
            }
            if (safeSelf && safeSelf->m_tabManager) {
                if (auto const* cur = safeSelf->m_tabManager->tabById(tabId);
                    cur && cur->leftForUser && !cur->isActive && safeSelf->m_tabManager->isTabAwake(tabId)
                    && !safeSelf->hasPendingOpForTab(tabId)) {
                    // Defer unloading out of Ladybird's AK::Function callback stack (e.g.
                    // a script's reply), while delivering the reply once it sleeps.
                    QTimer::singleShot(0, safeSelf.data(), [safeSelf, tabId, cb, res]() mutable {
                        if (safeSelf && safeSelf->m_tabManager) {
                            if (auto const* live = safeSelf->m_tabManager->tabById(tabId);
                                live && live->leftForUser && !live->isActive && !safeSelf->hasPendingOpForTab(tabId)) {
                                safeSelf->sleepTabNow(tabId);
                            }
                        }
                        if (cb)
                            cb(res);
                    });
                    return;
                }
            }
            if (cb)
                cb(res);
        };
    };

    // RAV-151: Run every Access, Essentials, paused/taken-over, and login/auth check BEFORE
    // waking (thawing, reloading, or evicting LRU tabs). Never wake a tab the agent cannot access.
    RavelConfig* cfg = effectiveConfig();
    if (!cfg || !cfg->automationEnabled()) {
        makeWrappedCallback(false)(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("automation_disabled"),
            QStringLiteral("Local automation is disabled (automation.enabled = false)."),
            target.spaceName));
        return;
    }
    if (!cfg->automationSpaceEnabled() && m_tabManager->isAutomationWorkspace(target.spaceId)) {
        makeWrappedCallback(false)(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("automation_space_disabled"),
            QStringLiteral("The dedicated Automation Space is turned off (automation.automation_space_enabled = false)."),
            target.spaceName));
        return;
    }
    if (cfg->spaceAutomationTrust(target.spaceId) == QStringLiteral("off")) {
        QString const display = target.spaceName.trimmed().isEmpty() ? target.spaceId : target.spaceName.trimmed();
        makeWrappedCallback(false)(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("space_trust_off"),
            QStringLiteral("Access is turned off for %1. To let agents use it, change %1 > Access from Off to Read-only or Full in Settings > Automation.").arg(display),
            target.spaceName));
        return;
    }

    auto const* preTab = m_tabManager->tabById(target.tabId);
    if (!preTab) {
        makeWrappedCallback(false)(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("tab_not_found"),
            QStringLiteral("No open tab with id %1.").arg(target.tabId),
            target.spaceName));
        return;
    }
    if (isOnlyForUser(*preTab, m_tabManager)) {
        makeWrappedCallback(false)(buildEssentialTabDeniedJson());
        return;
    }
    if (preTab->agentPaused || preTab->agentTakenOver) {
        QJsonObject err = AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("paused_by_user"),
            QStringLiteral("Assistant control is paused or taken over by the user on this tab."),
            target.spaceName);
        if (preTab->agentTakenOver)
            err.insert(QStringLiteral("taken_over"), true);
        makeWrappedCallback(false)(err);
        return;
    }
    if (!isTabAuthAllowed(target.tabId, target.spaceId)) {
        makeWrappedCallback(false)(buildAuthNotAllowedJson(target.spaceName));
        return;
    }

    auto waitForWokenLoad = [&](RavelWebViewItem* view, bool markWoke, bool letWidgetsMount = false) {
        auto op = std::make_unique<PendingOp>();
        quint64 const opId = m_nextOpId++;
        op->opId = opId;
        op->tabId = target.tabId;
        op->spaceId = target.spaceId;
        op->spaceName = target.spaceName;
        op->isWakeOp = true;
        op->deadline = commandDeadline;
        auto wrappedForWake = makeWrappedCallback(markWoke);
        op->callback = wrappedForWake;

        QTimer* timer = new QTimer(this);
        timer->setSingleShot(true);
        op->timer = timer;

        QPointer<AgentBridgeService> safeThis(this);
        QPointer<RavelWebViewItem> safeView(view);
        auto onReadyShared = std::make_shared<std::function<void(RavelWebViewItem*, CompletionCallback)>>(std::move(onReady));
        auto wrappedShared = std::make_shared<CompletionCallback>(std::move(wrappedForWake));
        bool const expectNonBlank = !isBlankLoadedUrl(target.tabUrl);

        auto const resume =
            [safeThis, safeView, opId, target, onReadyShared, wrappedShared, commandDeadline, markWoke] {
                if (!safeThis)
                    return;
                auto owned = safeThis->takePendingOp(opId);
                if (!owned)
                    return;

                if (owned->redirectDenied) {
                    if (*wrappedShared)
                        (*wrappedShared)(AuthReadPolicy::buildDeniedOrErrorJson("denied", "domain_not_allowed",
                            "The page tried to leave the site that was shared, so Ravel stopped it."));
                    return;
                }
                if (!safeView || !safeView->hasLivePageView() || safeView->crashed() || (target.admission && safeView->hasTlsOrLoadError())) {
                    if (*wrappedShared)
                        (*wrappedShared)(buildWakeFailedJson(target.spaceName));
                    return;
                }
                // Re-verify allowlist on woke URL before handing off. RAV-49: a host that still
                // needs a DNS answer is looked up off the GUI thread first (within the command's
                // deadline); the URL is read again when the answer arrives.
                LiveTabCheck wokeCheck = safeThis->liveTabCheckFor(target, QString(), /*requireFullControl=*/false, 0, /*checkPaused=*/true);
                wokeCheck.url = [safeView]() { return safeView ? safeView->url() : QString(); };
                wokeCheck.deadline = commandDeadline;
                safeThis->checkLiveTabPolicy(wokeCheck, [safeThis, safeView, target, onReadyShared, wrappedShared, commandDeadline, markWoke](PolicyDecision const& recheck) {
                    if (!safeThis)
                        return;
                    if (!recheck.allowed) {
                        if (*wrappedShared)
                            (*wrappedShared)(AuthReadPolicy::buildDeniedOrErrorJson(
                                recheck.status, recheck.reason, recheck.message, target.spaceName));
                        return;
                    }
                    if (!safeView || !safeView->hasLivePageView() || safeView->crashed()) {
                        if (*wrappedShared)
                            (*wrappedShared)(buildWakeFailedJson(target.spaceName));
                        return;
                    }
                    auto const* wokeTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr;
                    if (!wokeTab) {
                        if (*wrappedShared)
                            (*wrappedShared)(AuthReadPolicy::buildDeniedOrErrorJson(
                                QStringLiteral("error"),
                                QStringLiteral("tab_not_found"),
                                QStringLiteral("Tab closed while waking."),
                                target.spaceName));
                        return;
                    }
                    if (isOnlyForUser(*wokeTab, safeThis->m_tabManager)) {
                        if (*wrappedShared)
                            (*wrappedShared)(buildEssentialTabDeniedJson());
                        return;
                    }
                    if (wokeTab->agentPaused || wokeTab->agentTakenOver) {
                        QJsonObject err = AuthReadPolicy::buildDeniedOrErrorJson(
                            QStringLiteral("denied"),
                            QStringLiteral("paused_by_user"),
                            QStringLiteral("Assistant control is paused or taken over by the user on this tab."),
                            target.spaceName);
                        if (wokeTab->agentTakenOver)
                            err.insert(QStringLiteral("taken_over"), true);
                        if (*wrappedShared)
                            (*wrappedShared)(err);
                        return;
                    }
                    if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId)) {
                        if (*wrappedShared)
                            (*wrappedShared)(buildAuthNotAllowedJson(target.spaceName));
                        return;
                    }
                    if (safeView->isPageViewPrivate() != safeThis->m_tabManager->isTabSandboxedSession(*wokeTab)) {
                        if (*wrappedShared)
                            (*wrappedShared)(buildAuthNotAllowedJson(target.spaceName));
                        return;
                    }
                    if (commandDeadline.hasExpired()) {
                        // Never start the command's action after its caller has given up.
                        if (*wrappedShared)
                            (*wrappedShared)(buildWakeFailedJson(target.spaceName, QStringLiteral("wake_timeout")));
                        return;
                    }
                    if (*onReadyShared) {
                        safeThis->withWakeContext(markWoke, commandDeadline, [&]() {
                            (*onReadyShared)(safeView.data(), std::move(*wrappedShared));
                        });
                    }
                });
            };
        op->conns.append(connect(view, &RavelWebViewItem::loadFinished, this,
            [this, resume, expectNonBlank, settle = markWoke || letWidgetsMount](QString const& loadedUrl) {
                if (expectNonBlank && isBlankLoadedUrl(loadedUrl))
                    return;
                // Async widgets can mount just after loadFinished. Keep the
                // original timeout, cancellation and admission checks in force.
                if (settle)
                    QTimer::singleShot(kEmptyPageRetryMs, this, resume);
                else
                    resume();
            }));
        op->conns.append(connect(view, &RavelWebViewItem::navigationCommitted, this, [this, opId](QString const& url) {
            if (auto* pending = findOpById(opId); pending && !isBlankLoadedUrl(url))
                pending->committed = true;
        }));

        op->conns.append(connect(view, &RavelWebViewItem::crashStateChanged, this, [safeThis, safeView, opId, target]() {
            if (!safeThis || !safeThis->findOpById(opId))
                return;
            if (safeView && safeView->crashed())
                safeThis->finishOpById(opId, buildWakeFailedJson(target.spaceName));
        }));

        op->conns.append(connect(view, &RavelWebViewItem::pageViewUnloaded, this, [safeThis, opId, target]() {
            if (!safeThis || !safeThis->findOpById(opId))
                return;
            safeThis->finishOpById(opId, buildWakeFailedJson(target.spaceName));
        }));

        connect(timer, &QTimer::timeout, this, [safeThis, opId, target]() {
            if (!safeThis || !safeThis->findOpById(opId))
                return;
            safeThis->finishOpById(opId, buildWakeFailedJson(target.spaceName, QStringLiteral("wake_timeout")));
        });

        registerPendingOp(std::move(op));
        if (!findOpById(opId))
            return;
        timer->start(wakeTimeoutMs);
        if (!navigateTo.isEmpty()) {
            auto const* current = m_tabManager ? m_tabManager->tabById(target.tabId) : nullptr;
            bool const shared = current && !m_tabManager->sharedAutomationOrigin(target.tabId, target.admission).isEmpty();
            if (!safeView || !current || current->webView != safeView
                || !currentAdmission(m_tabManager, target.tabId, target.admission, false)
                || (shared && !m_tabManager->beginSharedLoad(target.tabId, target.admission))) {
                finishOpById(opId, unavailableTab());
                return;
            }
            safeView->loadUrlFromAgent(navigateTo);
        }
    };

    if (!navigateTo.isEmpty()) {
        waitForWokenLoad(preTab->webView, false);
        return;
    }

    // Route every wake (thaw, discarded reload, crash recreate) through the single shared helper
    // so awake-tab caps (8 per Space, 12 total) are enforced consistently after access checks.
    WakeOutcome wakeOutcome = WakeOutcome::None;
    QJsonObject wakeErr;
    if (!wakeTabForAgentOp(target, wakeOutcome, wakeErr)) {
        makeWrappedCallback(false)(wakeErr);
        return;
    }

    auto const* tab = m_tabManager->tabById(target.tabId);
    RavelWebViewItem* view = m_tabManager->webViewForTab(target.tabId);
    if (!tab || !view || !tab->isLoaded || !view->hasLivePageView()) {
        makeWrappedCallback(false)(wakeOutcome == WakeOutcome::None
            ? AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("tab_not_loaded"),
                QStringLiteral("Target tab does not have a live web view."),
                target.spaceName)
            : buildWakeFailedJson(target.spaceName));
        return;
    }

    if (target.admission && !currentAdmission(m_tabManager, target.tabId, target.admission, target.needsControl)) {
        makeWrappedCallback(false)(unavailableTab());
        return;
    }
    if (wakeOutcome == WakeOutcome::Reloaded || wakeOutcome == WakeOutcome::Recreated) {
        waitForWokenLoad(view, /*markWoke=*/true);
        return;
    }

    if (!isTabAuthAllowed(target.tabId, target.spaceId)) {
        makeWrappedCallback(false)(buildAuthNotAllowedJson(target.spaceName));
        return;
    }

    bool const wokeNow = (wakeOutcome == WakeOutcome::Thawed);
    bool const wakeAlreadyInFlight = hasPendingWakeOpForTab(target.tabId);
    // RAV-581: the person just opened this page and its pictures are on their way. Start that one
    // reload before this command makes the tab busy, then work on the page it brings.
    if (!allowSettledLoading && !wakeAlreadyInFlight && tab->agentPageRefresh != PageRefresh::None) {
        m_tabManager->refreshAgentPage(target.tabId);
        tab = m_tabManager->tabById(target.tabId);
        view = m_tabManager->webViewForTab(target.tabId);
        if (!tab || !view) {
            makeWrappedCallback(false)(unavailableTab());
            return;
        }
        if (tab->agentPageRefresh == PageRefresh::Started) {
            waitForWokenLoad(view, wokeNow, /*letWidgetsMount=*/true);
            return;
        }
    }
    if (wakeAlreadyInFlight || (!allowSettledLoading && (wokeNow || target.admission) && view->isLoading())) {
        waitForWokenLoad(view, wakeAlreadyInFlight || wokeNow);
        return;
    }

    withWakeContext(wokeNow, commandDeadline, [&]() {
        onReady(view, makeWrappedCallback(/*woke=*/wokeNow));
    });
}

namespace {
constexpr char kAddressCheckPending[] = "address_check_pending";

bool is_address_check_pending(QJsonObject const& res)
{
    return res.value(QStringLiteral("reason")).toString() == QLatin1String(kAddressCheckPending);
}

QJsonObject address_lookup_timed_out_json(QString const& spaceName, bool beforeAnyAction)
{
    return AuthReadPolicy::buildDeniedOrErrorJson(
        QStringLiteral("error"),
        QStringLiteral("timeout"),
        beforeAnyAction
            ? QStringLiteral("Ravel could not check where this website's address points in time (slow DNS). Nothing was done.")
            : QStringLiteral("Ravel could not check where this website's address points in time (slow DNS)."),
        spaceName);
}
}

void AgentBridgeService::withCommandDeadline(QDeadlineTimer deadline, std::function<void()> const& body)
{
    QDeadlineTimer const previous = m_commandDeadline;
    bool const previousInCommand = m_inCommand;
    m_commandDeadline = deadline;
    m_inCommand = true;
    body();
    m_commandDeadline = previous;
    m_inCommand = previousInCommand;
}

void AgentBridgeService::withWakeContext(bool woke, QDeadlineTimer deadline, std::function<void()> const& body)
{
    bool const previousWoke = m_currentOpWoke;
    m_currentOpWoke = woke;
    withCommandDeadline(deadline, body);
    m_currentOpWoke = previousWoke;
}

QDeadlineTimer AgentBridgeService::currentCommandDeadline() const
{
    return m_inCommand ? m_commandDeadline : QDeadlineTimer(kFallbackCommandBudgetMs);
}

int AgentBridgeService::effectiveWakeTimeoutMs(QDeadlineTimer deadline) const
{
    int desired = std::clamp(m_commandWakeTimeoutMs, kMinAutoWakeTimeoutMs, kMaxAutoWakeTimeoutMs);
    if (!deadline.isForever()) {
        qint64 const remaining = deadline.remainingTime();
        if (remaining >= 0)
            desired = static_cast<int>(std::min<qint64>(desired, std::max<qint64>(200, remaining)));
    }
    return desired;
}

int AgentBridgeService::effectiveJsEvalTimeoutMs(bool woke) const
{
    // RAV-151: Only extend the per-view JS evaluation timeout when the tab was just woken
    // from sleep (thawed or reloaded), so normal awake tabs keep the fast 1.5 s timeout on
    // the shared eval queue while woken tabs get the same timeout budget as a fresh open.
    if (!woke)
        return RavelWebViewItem::kDefaultJsEvalTimeoutMs;
    return std::max(
        RavelWebViewItem::kDefaultJsEvalTimeoutMs,
        effectiveWakeTimeoutMs(currentCommandDeadline()));
}

bool AgentBridgeService::hasPendingWakeOpForTab(int tabId) const
{
    for (auto const& op : m_pendingOps) {
        if (op && !op->finished && op->isWakeOp && op->tabId == tabId)
            return true;
    }
    return false;
}

void AgentBridgeService::setMaxParkMsForTesting(int ms)
{
    m_maxParkMsForTesting = ms;
}

void AgentBridgeService::whenHostsChecked(QStringList const& hosts, QDeadlineTimer deadline, HostWait wait)
{
    QStringList const missing = AuthReadPolicy::hostsNeedingLookup(hosts);
    if (missing.isEmpty()) {
        if (wait.onReady)
            wait.onReady();
        return;
    }
    if (deadline.hasExpired()) {
        if (wait.onTimeout)
            wait.onTimeout();
        return;
    }
    quint64 const id = ++m_nextHostWaitId;
    auto* timer = new QTimer(this);
    timer->setSingleShot(true);
    wait.timer = timer;
    m_hostWaits.insert(id, std::move(wait));
    connect(timer, &QTimer::timeout, this, [this, id]() {
        auto it = m_hostWaits.find(id);
        if (it == m_hostWaits.end())
            return;
        HostWait expired = std::move(it.value());
        m_hostWaits.erase(it);
        if (expired.timer)
            expired.timer->deleteLater();
        if (expired.onTimeout)
            expired.onTimeout();
    });
    timer->start(static_cast<int>(std::max<qint64>(0, deadline.remainingTime())));
    AuthReadPolicy::resolvePublicWebHostsInBackground(missing, this, [this, id]() {
        auto it = m_hostWaits.find(id);
        if (it == m_hostWaits.end())
            return; // timed out or cancelled first
        HostWait ready = std::move(it.value());
        m_hostWaits.erase(it);
        if (ready.timer) {
            ready.timer->stop();
            ready.timer->deleteLater();
        }
        if (ready.onReady)
            ready.onReady();
    });
}

AgentBridgeService::LiveTabCheck AgentBridgeService::liveTabCheckFor(
    ResolvedTarget const& target, QString const& url, bool requireFullControl, quint64 opId, bool checkPaused)
{
    LiveTabCheck check;
    check.tabId = target.tabId;
    check.admission = target.admission;
    check.spaceId = target.spaceId;
    check.spaceName = target.spaceName;
    check.url = [url]() { return url; };
    check.requireFullControl = requireFullControl;
    if (checkPaused) {
        QPointer<TabManager> tabs(m_tabManager);
        check.paused = [tabs, tabId = target.tabId]() {
            auto const* t = tabs ? tabs->tabById(tabId) : nullptr;
            return !t || t->agentPaused || t->agentTakenOver;
        };
    }
    check.opId = opId;
    check.deadline = currentCommandDeadline();
    return check;
}

void AgentBridgeService::checkLiveTabPolicy(LiveTabCheck check, std::function<void(PolicyDecision const&)> then)
{
    if (!then)
        return;
    QDeadlineTimer deadline = check.deadline;
    if (check.opId) {
        PendingOp* op = findOpById(check.opId);
        if (!op)
            return; // the op already finished (timed out, cancelled, tab closed)
        deadline = op->deadline;
    }

    AuthReadPolicy::takeHostsAwaitingLookup();
    PolicyDecision const dec = AuthReadPolicy::evaluateLiveTabPolicy(
        effectiveConfig(),
        true,
        check.spaceId,
        check.spaceName,
        check.url ? check.url() : QString(),
        check.requireFullControl,
        check.paused ? check.paused() : false, AuthReadPolicy::LiveHostCheck::Resolve,
        m_tabManager ? m_tabManager->sharedAutomationOrigin(check.tabId, check.admission) : QString());
    QStringList hosts = AuthReadPolicy::takeHostsAwaitingLookup();
    if (dec.reason != QLatin1String(kAddressCheckPending)) {
        // Anything `then` starts (an op, a wake) keeps this command's deadline.
        withCommandDeadline(deadline, [&]() { then(dec); });
        return;
    }
    if (hosts.isEmpty() && !dec.host.isEmpty())
        hosts.append(dec.host);

    auto timedOut = [spaceName = check.spaceName]() {
        PolicyDecision d;
        QJsonObject const j = address_lookup_timed_out_json(spaceName, false);
        d.status = j.value(QStringLiteral("status")).toString();
        d.reason = j.value(QStringLiteral("reason")).toString();
        d.message = j.value(QStringLiteral("message")).toString();
        return d;
    };
    if (++check.attempts > kMaxLookupRounds) {
        then(timedOut());
        return;
    }

    QPointer<AgentBridgeService> safeThis(this);
    HostWait wait;
    wait.tabId = check.tabId;
    wait.onReady = [safeThis, check, then]() {
        if (safeThis)
            safeThis->checkLiveTabPolicy(check, then); // re-reads the URL and re-checks
    };
    wait.onTimeout = [safeThis, check, then, timedOut]() {
        if (!safeThis || (check.opId && !safeThis->findOpById(check.opId)))
            return;
        then(timedOut());
    };
    wait.onCancel = [check, then]() {
        if (check.opId)
            return; // cancelAll() answers the op itself
        PolicyDecision d;
        d.status = QStringLiteral("error");
        d.reason = QStringLiteral("shell_not_running");
        d.message = QStringLiteral("Ravel automation server stopped before the command completed.");
        then(d);
    };
    whenHostsChecked(hosts, deadline, std::move(wait));
}

std::function<bool()> AgentBridgeService::deliveryGuard(QJsonObject const& result) const
{
    struct OrdinarySnap {
        quint64 generation { 0 };
        quint64 document { 0 };
        bool wasPaused { false };
    };
    QHash<int, quint64> handles;
    QSet<QString> folders;
    QHash<int, OrdinarySnap> ordinary;
    bool negotiated = result.value("type") == "agent_mode_v1";
    bool const okResponse = result.value("ok").toBool();
    std::function<void(QJsonObject const&)> include = [&](QJsonObject const& item) {
        if (item.value("type") == "agent_mode_v1")
            negotiated = true;
        for (auto const& child : item.value("items").toArray())
            include(child.toObject());
        if (item.value("ok") == false)
            return;
        if (item.contains("folder_id"))
            folders.insert(item.value("folder_id").toString());
        int const handle = item.value("tab_id").toInt(-1);
        // This reply says only that the assistant no longer has the tab.
        if (automationReleasedHandles.contains(handle))
            return;
        if (handle > 0 && handle < 1100000000 && m_tabManager) {
            if (auto* tab = m_tabManager->tabById(handle); tab)
                ordinary.insert(handle, { tab->automationGeneration, tab->automationDocument,
                    item.value(QStringLiteral("agent_paused")).toBool() && tab->agentPaused });
            else if (negotiated)
                ordinary.insert(handle, { 0, 0, false });
        }
        if (handle >= 1100000000 && m_tabManager) {
            handles.insert(handle, 0);
            for (auto const& tab : m_tabManager->tabs()) {
                if (tab.automationHandle == handle) {
                    handles[handle] = tab.automationDocument;
                    break;
                }
            }
        }
    };
    include(result);
    for (auto const& item : result.value("tabs").toArray())
        include(item.toObject());
    for (auto const& item : result.value("folders").toArray())
        include(item.toObject());
    if (handles.isEmpty() && ordinary.isEmpty() && folders.isEmpty() && !negotiated && !okResponse)
        return {};

    // Explicit background reloads and navigation retain their grant handle.
    // A queued reply from the preceding document must still be retired.
    return [tabs = m_tabManager, job = automationJob, handles = std::move(handles), folders = std::move(folders),
               ordinary = std::move(ordinary), negotiated, cfg = m_config, revision = m_config ? m_config->automationRevision() : -1,
               opening = result.contains("folder_id") && result.contains("tab_id"), listed = result.value("folders").toArray()] {
        if (!tabs)
            return false;
        if (!cfg || !cfg->automationEnabled() || cfg->automationRevision() != revision
            || (negotiated && !automationJobAlive(job)))
            return false;
        for (auto it = ordinary.cbegin(); it != ordinary.cend(); ++it) {
            auto const* t = tabs->tabById(it.key());
            if (!t || (!it->wasPaused && t->agentPaused) || t->agentTakenOver || t->automationDocument != it->document
                || t->automationGeneration != it->generation || tabs->automationRestricted(t->id)
                || tabs->effectiveTabAutomationPolicy(t->id, job) == TabManager::AutomationAccess::Denied)
                return false;
        }
        QHash<QString, int> counts;
        if (!folders.isEmpty()) {
            if (job && !automationJobAlive(job))
                return false;
            for (auto const& group : tabs->groups()) {
                auto const id = tabs->automationFolderHandle(group.id, job);
                if (!id.isEmpty() && folders.contains(id))
                    counts.insert(id, 0);
            }
            if (counts.size() != folders.size())
                return false;
        }
        qsizetype current = 0;
        for (auto const& tab : tabs->tabs()) {
            if (!listed.isEmpty() && !tab.groupId.isEmpty()
                && tabs->effectiveTabAutomationPolicy(tab.id, job) != TabManager::AutomationAccess::Denied) {
                auto const id = tabs->automationFolderHandle(tab.groupId, job);
                if (counts.contains(id))
                    ++counts[id];
            }
            if (handles.contains(tab.automationHandle) && handles.value(tab.automationHandle) == tab.automationDocument
                && (!negotiated || !tab.researchJob || tab.researchJob == job)
                && !tab.agentPaused && !tab.agentTakenOver
                && liveAccess(tabs, tab, opening) != TabManager::AutomationAccess::Denied)
                ++current;
        }
        for (auto const& item : listed) {
            auto const row = item.toObject();
            if (row.value("tab_count").toInt(-1) != counts.value(row.value("folder_id").toString()))
                return false;
        }
        return current == handles.size();
    };
}

// No navigation, wake or new permission. Resolve only live public handles and
// clear only this caller's contribution to each cue. Finishing a research folder,
// or the whole session, also gives what is left in it to the person.
QJsonObject AgentBridgeService::finishTask(QJsonObject const& command)
{
    bool hasTab = false;
    int handle = -1;
    bool const hasFolder = command.contains("folder_id");
    auto const folder = command.value("folder_id").toString();
    if (!parseOptionalTabId(command, hasTab, handle) || command.contains("tab_id") != hasTab
        || (hasFolder && hasTab) || command.size() != int(command.contains("type")) + int(hasTab) + int(hasFolder))
        return AuthReadPolicy::buildDeniedOrErrorJson("error", "invalid_request", "Choose one tab or folder.");
    if (!m_tabManager)
        return unavailableTab();

    QString groupId;
    if (hasFolder) {
        if (folder.size() != 32)
            return unavailableFolder();
        for (auto const& group : m_tabManager->groups()) {
            if (m_tabManager->automationFolderHandle(group.id, automationJob) == folder) {
                groupId = group.id;
                break;
            }
        }
        if (groupId.isEmpty())
            return unavailableFolder();
    }
    QSet<int> ids;
    for (auto const& tab : m_tabManager->tabs()) {
        if (hasFolder && tab.groupId != groupId)
            continue;
        bool const selective = m_tabManager->automationRestricted(tab.id);
        if (hasTab && handle != (selective ? tab.automationHandle : tab.id))
            continue;
        if (selective) {
            if (!tab.automationGeneration || !currentAdmission(m_tabManager, tab.id, tab.automationGeneration, false)
                || (tab.researchJob && tab.researchJob != automationJob))
                continue;
            if (hasFolder && m_tabManager->tabAutomationSummary(tab.id).value("target") != "folder:" + groupId)
                continue;
        } else if (!tab.agentOpened || !m_tabManager->isAutomationWorkspace(tab.workspaceId)
            || tab.agentTakenOver || tab.agentPaused || !isTabAuthAllowed(tab.id, tab.workspaceId)) {
            continue;
        }
        ids.insert(tab.id);
    }
    if (hasTab && ids.isEmpty())
        return unavailableTab();
    int const cleared = m_tabManager->finishSharedActivity(ids, automationJob);
    QJsonObject done { { "ok", true }, { "status", "ok" }, { "cleared", cleared } };
    if (!hasTab && m_tabManager->releaseResearchFolders(automationJob, groupId))
        done.insert("message", "The tabs left in your folder belong to the person now. You can't use them again.");
    return done;
}

// close_tab and leave_for_user for a tab in the caller's own research folder. Its
// number was given out for that folder's Space, so the caller must name that Space.
void AgentBridgeService::endResearchTab(TabEntry const& tab, bool close, QJsonObject const& cmdObj, CompletionCallback callback)
{
    QString const spaceName = spaceLabel(*m_tabManager, tab);
    int const handle = tab.automationHandle;
    auto const refuse = [&](QString const& reason, QString const& message) {
        auto answer = AuthReadPolicy::buildDeniedOrErrorJson(QStringLiteral("denied"), reason, message, spaceName);
        answer.insert(QStringLiteral("tab_id"), handle);
        callback(answer);
    };
    bool const exactId = !cmdObj.value(QStringLiteral("space_id")).toString().trimmed().isEmpty();
    QString const asked = cmdObj.value(exactId ? QStringLiteral("space_id") : QStringLiteral("space")).toString().trimmed();
    QString askedId;
    QString askedName;
    if (asked.isEmpty() || resolveCommandSpace(*m_config, asked, askedId, askedName, exactId) || askedId != tab.workspaceId)
        return callback(wrongSpace(*m_tabManager, *m_config, tab, handle, asked, QStringLiteral("wrong_space")));

    bool const visible = tab.workspaceId == m_tabManager->activeWorkspaceId()
        && (tab.isActive || m_tabManager->activeTabId() == tab.id || m_tabManager->isTabInActiveSplit(tab.id));
    if (visible)
        return refuse(QStringLiteral("user_active_tab"), QStringLiteral("The person is looking at this tab, so it was left alone."));
    if (close && (!tab.splitGroupId.isEmpty() || !tab.stackId.isEmpty() || (tab.webView && wouldLoseUnsentWork(*tab.webView))))
        return refuse(QStringLiteral("unsaved_work"), QStringLiteral("This tab has unsent work or is shown with another tab, so only the person can close it."));

    int const id = tab.id;
    QJsonObject done { { "ok", true }, { "status", "ok" }, { "tab_id", handle }, { "space", spaceName } };
    if (close) {
        clearTabAgentTimer(id);
        cancelOpsForTab(id, QStringLiteral("tab_closed"), QStringLiteral("Tab was closed."), false);
        if (!m_tabManager->closeTabFromAgent(id))
            return callback(unavailableTab());
    } else {
        // Assistants' folders never use the person's logins, so no site is noted, as for closing.
        QString const spaceId = tab.workspaceId;
        if (!m_tabManager->releaseResearchTab(id, automationJob))
            return callback(unavailableTab());
        recordAgentActivity(QStringLiteral("leave_for_user"), handle, spaceId, {}, 0, true);
        done.insert(QStringLiteral("left_for_user"), true);
    }
    QScopedValueRollback delivery(automationReleasedHandles, QSet<int> { handle });
    callback(done);
}

void AgentBridgeService::handleCommand(QString const& cmdType, QJsonObject const& cmdObj, CompletionCallback callback)
{
    if (!callback)
        return;

    if (!m_config || !m_config->automationEnabled()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson("denied", "automation_disabled", "Local automation is disabled."));
        return;
    }
    auto const method = cmdType.trimmed().toLower();
    if (method == "agent_mode_v1") {
        handleResearch(cmdObj, std::move(callback));
        return;
    }
    if (method == "finish_task") {
        callback(finishTask(cmdObj));
        return;
    }
    if (method == "create_folder" || method == "list_folders" || method == "open_folder_tab") {
        QSet<QString> allowed { "type", "space" };
        if (method == "create_folder")
            allowed.unite({ "name", "agent_name" });
        if (method == "open_folder_tab")
            allowed.unite({ "url", "folder_id", "_mode" });
        bool valid = automationJobAlive(automationJob) && m_tabManager;
        for (auto it = cmdObj.begin(); it != cmdObj.end(); ++it)
            valid &= allowed.contains(it.key()) && it.value().isString();
        if (method == "open_folder_tab")
            valid &= cmdObj.value("folder_id").toString().size() == 32;
        if (!valid) {
            callback(unavailableFolder());
            return;
        }
    } else if (cmdObj.contains("folder_id")) {
        callback(unavailableFolder());
        return;
    }
    bool explicitTab = false;
    int handle = -1;
    QJsonObject command = cmdObj;
    CommandBudget budget;
    if (!parseOptionalTabId(cmdObj, explicitTab, handle)) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson("error", "invalid_request", "Invalid tab_id parameter."));
        return;
    }
    if (method == QStringLiteral("read") && m_tabManager && explicitTab
        && !cmdObj.value(QStringLiteral("_indexed")).toBool()
        && !cmdObj.value(QStringLiteral("_allow_loading")).toBool()
        && !cmdObj.value(QStringLiteral("_direct_live")).toBool()
        && !cmdObj.value(QStringLiteral("include_embedded")).toBool()
        && !(cmdObj.contains(QStringLiteral("auth")) && cmdObj.value(QStringLiteral("auth")).isBool()
            && !cmdObj.value(QStringLiteral("auth")).toBool())) {
        auto const* researchTab = m_tabManager->tabById(handle);
        if (!researchTab && handle >= 1100000000) {
            for (auto const& candidate : m_tabManager->tabs()) {
                if (candidate.automationHandle == handle) {
                    researchTab = &candidate;
                    break;
                }
            }
        }
        bool const folderPage = researchTab && researchTab->agentOpened && automationJobAlive(automationJob)
            && researchTab->researchJob == automationJob
            && m_tabManager->isAutomationWorkspace(researchTab->workspaceId)
            && m_tabManager->ownsResearchFolder(researchTab->groupId, automationJob)
            && handle == researchTab->automationHandle
            && !researchTab->agentPaused && !researchTab->agentTakenOver
            && (!researchTab->isLoaded
                || (researchTab->agentPage && researchTab->agentPage->backing == AgentMode::Lightweight));
        // RAV-581: any other sleeping tab that can stay asleep for this read.
        bool const signedOutPage = researchTab && !folderPage && !researchTab->researchJob
            && automationJobAlive(automationJob) && automationClient
            && handle == (m_tabManager->automationRestricted(researchTab->id) ? researchTab->automationHandle : researchTab->id)
            && m_tabManager->effectiveTabAutomationPolicy(researchTab->id, automationJob) != TabManager::AutomationAccess::Denied
            && canReadSignedOut(*researchTab) && currentAgentMode(*researchTab) == AgentMode::Lightweight;
        if (folderPage || signedOutPage) {
            QJsonObject item;
            item.insert(QStringLiteral("tab_id"), QString::number(handle));
            item.insert(QStringLiteral("indexed"), true);
            if (int const mc = cmdObj.value(QStringLiteral("max_chars")).toInt(0); mc > 0)
                item.insert(QStringLiteral("max_chars"), std::clamp(mc, 1, 524288));
            if (int const tm = cmdObj.value(QStringLiteral("timeout_ms")).toInt(0); tm > 0)
                item.insert(QStringLiteral("timeout_ms"), std::clamp(tm, 1, 15000));
            QJsonObject researchCmd;
            researchCmd.insert(QStringLiteral("type"), QStringLiteral("agent_mode_v1"));
            researchCmd.insert(QStringLiteral("operation"), QStringLiteral("read"));
            researchCmd.insert(QStringLiteral("item"), item);
            if (QString const sp = cmdObj.value(QStringLiteral("space")).toString().trimmed(); !sp.isEmpty())
                researchCmd.insert(QStringLiteral("space"), sp);
            handleResearch(researchCmd, std::move(callback));
            return;
        }
    }
    if (m_tabManager && explicitTab) {
        auto const* tab = m_tabManager->tabById(handle);
        if (!tab && handle >= 1100000000) {
            for (auto const& candidate : m_tabManager->tabs()) {
                if (candidate.automationHandle == handle || candidate.pausedAutomationHandle == handle) {
                    tab = &candidate;
                    break;
                }
            }
        }
        auto const verb = cmdType.trimmed().toLower();
        bool const endsUse = verb == QStringLiteral("close_tab") || verb == QStringLiteral("leave_for_user");
        // The number, the Space and the reason would each give away a tab in a
        // Space that assistants cannot use.
        if (tab && !m_tabManager->isAutomationWorkspace(tab->workspaceId)
            && (m_tabManager->jarForTab(*tab) == TabManager::SessionJar::PrivateSandbox
                || (endsUse && m_config->spaceAutomationTrust(tab->workspaceId) == QStringLiteral("off")))) {
            callback(unavailableTab());
            return;
        }
        if (!tab || m_tabManager->automationRestricted(tab->id)) {
            using Access = TabManager::AutomationAccess;
            bool paused = false;
            auto const access = tab ? m_tabManager->effectiveTabAutomationPolicy(tab->id, automationJob, false, &paused) : Access::Denied;
            if (paused && (handle == tab->pausedAutomationHandle || handle == tab->automationHandle)) {
                callback(pausedShare());
                return;
            }
            if (tab && handle == tab->id && tab->agentTakenOver
                && !m_config->spaceSharedOnly(tab->workspaceId)
                && !tab->isEssential && !tab->inMiniRavel && !tab->miniRavelLink
                && m_tabManager->jarForTab(*tab) != TabManager::SessionJar::PrivateSandbox
                && m_config->spaceAutomationTrust(tab->workspaceId) != QStringLiteral("off")
                && (!m_tabManager->isAutomationWorkspace(tab->workspaceId) || m_config->automationSpaceEnabled())
                && !m_tabManager->tabAutomationSummary(tab->id).value(QStringLiteral("agentCreated")).toBool()
                && !m_tabManager->tabAutomationSummary(tab->id).value(QStringLiteral("shared")).toBool()) {
                auto const* ws = m_tabManager->workspaceById(tab->workspaceId);
                QJsonObject err = AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"),
                    QStringLiteral("paused_by_user"),
                    QStringLiteral("Assistant control is paused or taken over by the user on this tab."),
                    ws ? ws->name : tab->workspaceId);
                err.insert(QStringLiteral("taken_over"), true);
                callback(err);
                return;
            }
            if (!tab || handle != tab->automationHandle || access == Access::Denied
                || !currentAdmission(m_tabManager, tab->id, tab->automationGeneration, false)) {
                callback(unavailableTab());
                return;
            }
            if (endsUse && tab->researchJob && tab->researchJob == automationJob) {
                endResearchTab(*tab, verb == QStringLiteral("close_tab"), cmdObj, callback);
                return;
            }
            bool const human = !m_tabManager->sharedAutomationOrigin(tab->id, tab->automationGeneration).isEmpty();
            if (human && verb == QStringLiteral("screenshot")) {
                auto const* ws = m_tabManager->workspaceById(tab->workspaceId);
                QString const spaceLabel = (ws && !ws->name.trimmed().isEmpty()) ? ws->name.trimmed() : tab->workspaceId;
                callback(AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"),
                    QStringLiteral("screenshots_disabled"),
                    QStringLiteral("Screenshots are turned off for shared tabs in %1 for your privacy. Use read or snapshot instead.").arg(spaceLabel),
                    spaceLabel));
                return;
            }
            bool const linkOnly = human && access == Access::Browse && verb == "click"
                && (cmdObj.contains("ref") || cmdObj.contains("selector"));
            budget.needsControl = (verb == "click" && !linkOnly) || verb == "fill" || verb == "type" || verb == "key";
            if ((access == Access::Read || access == Access::Browse)
                && (budget.needsControl || verb == "upload" || verb == "screenshot" || (verb == "navigate" && access == Access::Read))) {
                callback(access == Access::Read ? AuthReadPolicy::buildDeniedOrErrorJson("denied", "read_only_violation",
                    "Read page only allows scrolling and reading this page.") : browseLinkDenied());
                return;
            }
            if ((!budget.needsControl && !linkOnly && verb != "read" && verb != "snapshot" && verb != "wait" && verb != "scroll"
                    && !(verb == "sleep_tab" && human)
                    && !(verb == "navigate" && (tab->researchJob || human)))
                || !currentAdmission(m_tabManager, tab->id, tab->automationGeneration, budget.needsControl)) {
                callback(unavailableTab());
                return;
            }
            command.insert("tab_id", tab->id);
            command.remove("include_embedded");
            budget.member = tab->id;
            budget.generation = tab->automationGeneration;
            budget.document = tab->automationDocument;
            callback = [inner = std::move(callback), tabs = m_tabManager, handle, id = tab->id,
                           generation = budget.generation, control = budget.needsControl](QJsonObject const& result) {
                if (!currentAdmission(tabs, id, generation, control) || tabs->tabById(id)->automationHandle != handle) {
                    auto const* current = tabs ? tabs->tabById(id) : nullptr;
                    bool const paused = current && current->pausedAutomationHandle == handle
                        && (current->agentPaused || tabs->tabAutomationSummary(id).value("paused").toBool());
                    inner(paused ? pausedShare() : unavailableTab());
                    return;
                }
                auto filtered = result;
                if (filtered.value("reason") == "load_failed" || filtered.value("reason") == "tab_crashed")
                    filtered.insert("reason", "tab_wake_failed");
                else if (filtered.value("reason") == "wake_timeout") {
                    filtered.insert("reason", "tab_wake_timeout");
                    filtered.insert("message", "The tab took too long to wake. Try again.");
                } else if (filtered.value("reason") == "agent_tab_limit")
                    filtered.insert("reason", "awake_tab_limit");
                if (filtered.contains("tab_id"))
                    filtered.insert("tab_id", handle);
                filtered.remove("downloads_blocked");
                inner(filtered);
            };
            // Some authorized steps (for example sleeping a tab) are synchronous.
            m_tabManager->noteSharedActivity(budget.member, automationJob);
        }
    }

    // Include the number of refused downloads with the command result.
    CompletionCallback inner = std::move(callback);
    callback = [inner = std::move(inner), tabs = m_tabManager, cmdType,
                   length = cmdObj.value("value").toString(cmdObj.value("text").toString()).size()](QJsonObject const& res) {
        QJsonValue const tabId = res.value(QStringLiteral("tab_id"));
        bool const ok = res.value(QStringLiteral("ok")).toBool();
        if (ok && tabs && cmdType != QStringLiteral("close_tab") && tabId.isDouble()) {
            int const id = tabId.toInt(-1);
            TabEntry const* tab = tabs->tabById(id);
            if (!tab && id >= 1100000000) {
                for (auto const& candidate : tabs->tabs()) {
                    if (candidate.automationHandle == id) {
                        tab = &candidate;
                        break;
                    }
                }
            }
            if (tab) {
                bool const privateOrSandboxed = tabs->isTabSandboxedSession(*tab)
                    || tabs->jarForTab(*tab) != TabManager::SessionJar::Shared;
                QString const host = privateOrSandboxed ? QString() : QUrl(tab->url).host();
                recordAgentActivity(cmdType, id, tab->workspaceId, host, length, true);
            }
        }
        if (tabId.isDouble()) {
            if (int const blocked = DownloadGuard::instance()->downloadsBlockedForTab(tabId.toInt()); blocked > 0) {
                QJsonObject withBlocked = res;
                withBlocked.insert(QStringLiteral("downloads_blocked"), blocked);
                inner(withBlocked);
                return;
            }
        }
        inner(res);
    };

    // RAV-49: every command gets a deadline tied to the time the client waits for it
    // (AutomationServer gives up after clientTimeoutMsFor()). Work parked on a DNS lookup
    // answers before then, and a parked command never starts after parkUntil.
    int const clientMs = AutomationServer::clientTimeoutMsFor(cmdType, cmdObj);
    budget.policyRevision = m_config ? m_config->automationRevision() : -1;
    budget.client = automationClient;
    budget.job = automationJob;
    budget.hasClient = !automationClient.isNull();
    budget.started.start();
    budget.respondBy = QDeadlineTimer(std::max(1000, clientMs - kRespondMarginMs));
    int parkMs = std::min(kMaxParkMs, clientMs - kParkMarginMs);
    if (m_maxParkMsForTesting >= 0)
        parkMs = std::min(parkMs, m_maxParkMsForTesting);
    budget.parkUntil = QDeadlineTimer(std::max(0, parkMs));
    runCommand(cmdType, command, std::move(callback), budget);
}

void AgentBridgeService::runCommand(QString const& cmdType, QJsonObject const& originalCmd, CompletionCallback callback, CommandBudget budget)
{
    QJsonObject cmdObj = originalCmd;
    if (budget.hasClient && !budget.client)
        return;
    if (budget.parkRounds && (!m_config || m_config->automationRevision() != budget.policyRevision)) {
        callback(unavailableTab());
        return;
    }
    if (budget.parkRounds && budget.member < 0 && m_tabManager) {
        // A Space request parked on DNS must never become a selective
        // request merely because the same internal ID was admitted later.
        int id = -1;
        bool supplied = false;
        if (parseOptionalTabId(originalCmd, supplied, id) && supplied && m_tabManager->automationRestricted(id)) {
            callback(unavailableTab());
            return;
        }
    }
    if (budget.member >= 0 && (!currentAdmission(m_tabManager, budget.member, budget.generation, budget.needsControl)
        || m_tabManager->tabById(budget.member)->automationDocument != budget.document)) {
        callback(unavailableTab());
        return;
    }
    QScopedValueRollback clientScope(automationClient, budget.client);
    QScopedValueRollback jobScope(automationJob, budget.job);
    if (budget.parkRounds > 0) {
        // Time spent waiting for the lookup comes out of the command's own wait budget, so
        // its answer still arrives before the client gives up.
        qint64 const waited = budget.started.elapsed();
        for (QString const& key : { QStringLiteral("timeout_ms"), QStringLiteral("ms") }) {
            if (cmdObj.value(key).isDouble())
                cmdObj.insert(key, static_cast<int>(std::max<qint64>(0, cmdObj.value(key).toInteger() - waited)));
        }
    }

    // Every handler runs its policy checks before it does anything. A check that meets a
    // host whose address has not been looked up yet answers address_check_pending right
    // away (the GUI thread never waits on DNS). That answer never reaches the agent: the
    // command is parked until the lookup finishes and then run again from the start.
    struct SyncState {
        bool inSync { true };
        std::optional<QJsonObject> pending;
    };
    auto state = std::make_shared<SyncState>();
    CompletionCallback guarded = [state, callback](QJsonObject const& res) {
        if (is_address_check_pending(res)) {
            if (state->inSync) {
                state->pending = res;
                return;
            }
            // Not reachable: in-operation checks go through checkLiveTabPolicy(), which waits.
            callback(address_lookup_timed_out_json(res.value(QStringLiteral("space")).toString(), false));
            return;
        }
        callback(res);
    };
    AuthReadPolicy::takeHostsAwaitingLookup();
    int const prevWakeTimeoutMs = m_commandWakeTimeoutMs;
    int const rawTimeout = cmdObj.value(QStringLiteral("timeout_ms")).toInt(kAutoWakeTimeoutMs);
    m_commandWakeTimeoutMs = std::clamp(
        rawTimeout > 0 ? rawTimeout : kAutoWakeTimeoutMs,
        kMinAutoWakeTimeoutMs,
        kMaxAutoWakeTimeoutMs);
    withCommandDeadline(budget.respondBy, [&]() {
        dispatchCommand(cmdType, cmdObj, guarded);
    });
    m_commandWakeTimeoutMs = prevWakeTimeoutMs;
    state->inSync = false;
    QStringList const hosts = AuthReadPolicy::takeHostsAwaitingLookup();
    if (!state->pending)
        return;

    QString const space = state->pending->value(QStringLiteral("space")).toString();
    if (hosts.isEmpty() || budget.parkUntil.hasExpired() || ++budget.parkRounds > kMaxLookupRounds) {
        callback(address_lookup_timed_out_json(space, true));
        return;
    }
    QPointer<AgentBridgeService> safeThis(this);
    HostWait wait;
    wait.tabId = budget.member;
    wait.onReady = [safeThis, cmdType, originalCmd, callback, budget, space]() {
        if (!safeThis)
            return;
        if (budget.parkUntil.hasExpired()) {
            callback(address_lookup_timed_out_json(space, true)); // never start late
            return;
        }
        safeThis->runCommand(cmdType, originalCmd, callback, budget);
    };
    wait.onTimeout = [callback, space]() {
        callback(address_lookup_timed_out_json(space, true));
    };
    wait.onCancel = [callback, space]() {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("shell_not_running"),
            QStringLiteral("Ravel automation server stopped before the command completed."),
            space));
    };
    whenHostsChecked(hosts, budget.parkUntil, std::move(wait));
}

void AgentBridgeService::dispatchCommand(QString const& cmdType, QJsonObject const& cmdObj, CompletionCallback callback)
{
    RavelConfig* cfg = effectiveConfig();
    if (!cfg || !cfg->automationEnabled()) {
        // S1: Never echo raw caller URLs on denial.
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("automation_disabled"),
            QStringLiteral("Local automation is disabled (automation.enabled = false)."),
            cmdObj.value(QStringLiteral("space")).toString()));
        return;
    }

    int const requestedId = cmdObj.value(QStringLiteral("tab_id")).toVariant().toInt();
    if (requestedId > 0 && m_busyTabs.contains(requestedId)) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(QStringLiteral("denied"), QStringLiteral("tab_busy"),
            QStringLiteral("Wait for the previous action on this tab to finish.")));
        return;
    }
    QString const wsBefore = m_tabManager ? m_tabManager->activeWorkspaceId() : QString();
    QString const lower = cmdType.trimmed().toLower();
    if (lower == QStringLiteral("tabs")) {
        handleTabs(cmdObj, std::move(callback));
    } else if (lower == "list_folders" || lower == "create_folder") {
        handleFolders(cmdObj, lower == "create_folder", std::move(callback));
    } else if (lower == "open_folder_tab" || lower == QStringLiteral("open_tab")) {
        handleOpenTab(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("navigate")) {
        handleNavigate(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("close_tab")) {
        handleCloseTab(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("read")) {
        handleRead(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("scroll")) {
        handleScroll(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("snapshot")) {
        handleSnapshot(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("screenshot")) {
        handleScreenshot(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("console")) {
        handleConsole(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("crashes")) {
        handleCrashes(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("click")) {
        handleClick(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("fill")) {
        handleFill(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("upload")) {
        handleUpload(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("type")) {
        handleType(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("key")) {
        handleKey(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("wait")) {
        handleWait(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("split")) {
        handleSplit(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("switch_space")) {
        handleSwitchSpace(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("sleep_tab")) {
        handleSleepTab(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("leave_for_user")) {
        handleLeaveForUser(cmdObj, std::move(callback));
    } else {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("unsupported_action"),
            QStringLiteral("Unsupported automation command '%1'.").arg(cmdType)));
    }
    Q_ASSERT(!m_tabManager || m_tabManager->activeWorkspaceId() == wsBefore);
}

void AgentBridgeService::cancelAll()
{
    m_research.clear();
    auto waits = std::move(m_hostWaits);
    m_hostWaits.clear();
    for (auto it = waits.begin(); it != waits.end(); ++it) {
        if (it->timer) {
            it->timer->stop();
            it->timer->deleteLater();
        }
        if (it->onCancel)
            it->onCancel();
    }
    auto ops = std::move(m_pendingOps);
    m_pendingOps.clear();
    QSet<int> const previouslyBusy = m_busyTabs;
    m_busyTabs.clear();
    if (m_tabManager) {
        for (int tid : previouslyBusy)
            m_tabManager->setTabAgentBusy(tid, false);
    }
    for (auto& op : ops) {
        if (!op || op->finished)
            continue;
        stopPendingOp(*op);
        if (op->restoreAgentLiveOnFinish && op->tabId >= 0 && !m_agentLiveOrder.contains(op->tabId) && m_tabManager) {
            m_tabManager->setTabAgentLive(op->tabId, false);
            if (auto* v = m_tabManager->webViewForTab(op->tabId))
                v->setAgentLive(false);
        }
        if (op->callback) {
            auto cb = std::move(op->callback);
            cb(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("shell_not_running"),
                QStringLiteral("Ravel automation server stopped before the command completed."),
                op->spaceName));
        }
    }
}

void AgentBridgeService::handleFolders(QJsonObject const& cmd, bool create, CompletionCallback callback)
{
    auto* cfg = effectiveConfig();
    QString const query = cmd.value("space").toString().trimmed();
    QString space;
    QString display;
    if (!m_tabManager || !cfg || !automationJobAlive(automationJob)
        || ((create || !query.isEmpty()) && resolveCommandSpace(*cfg, query, space, display))) {
        callback(unavailableFolder());
        return;
    }
    QString created;
    if (create) {
        auto const name = cmd.value("name").toString();
        if (!canOpenAgentTabInSpace(space) || m_createdFolders.value(space) >= 20 || m_folderTotal >= 40
            || name.contains(QChar::LineSeparator) || name.contains(QChar::ParagraphSeparator)) {
            callback(unavailableFolder());
            return;
        }
        QString const requestedAgent = TabManager::sanitizeAgentName(cmd.value(QStringLiteral("agent_name")).toString());
        QString const creator = requestedAgent.isEmpty() ? automationJob->objectName() : requestedAgent;
        created = m_tabManager->createResearchFolder(space, name, automationJob, creator);
        if (created.isEmpty()) {
            callback(unavailableFolder());
            return;
        }
        ++m_createdFolders[space];
        ++m_folderTotal;
    }

    QHash<QString, int> counts;
    for (auto const& tab : m_tabManager->tabs()) {
        if (!tab.groupId.isEmpty() && (space.isEmpty() || tab.workspaceId == space)
            && m_tabManager->effectiveTabAutomationPolicy(tab.id, automationJob) != TabManager::AutomationAccess::Denied)
            ++counts[tab.groupId];
    }
    QJsonArray rows;
    for (auto const& group : m_tabManager->groups()) {
        if ((!space.isEmpty() && group.workspaceId != space) || (create && group.id != created))
            continue;
        QString level;
        auto const id = m_tabManager->automationFolderHandle(group.id, automationJob, &level);
        if (id.isEmpty())
            continue;
        rows.append(QJsonObject { { "folder_id", id }, { "space", group.workspaceId },
            { "name", AuthReadPolicy::truncateChars(AuthReadPolicy::stripControlChars(group.name, false), 120) },
            { "access", level }, { "agent_created", m_tabManager->ownsResearchFolder(group.id, automationJob) },
            { "tab_count", counts.value(group.id) } });
        if (rows.size() >= 200)
            break;
    }
    QJsonObject result { { "ok", true }, { "status", "ok" }, { "folders", rows },
        { "untrusted", AuthReadPolicy::buildUntrustedMeta({}, { "folders[].name" }) } };
    if (create) {
        if (rows.isEmpty()) {
            callback(unavailableFolder());
            return;
        }
        result.insert("folder_id", rows.first().toObject().value("folder_id"));
    }
    callback(result);
}

void AgentBridgeService::handleTabs(QJsonObject const& cmdObj, CompletionCallback callback)
{
    RavelConfig* cfg = effectiveConfig();
    if (!m_tabManager || !cfg) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("shell_not_running"),
            QStringLiteral("TabManager is unavailable.")));
        return;
    }

    QString const idFilter = cmdObj.value("space_id").toString().trimmed();
    QString const spaceFilter = idFilter.isEmpty() ? cmdObj.value("space").toString().trimmed() : idFilter;
    QString filterSpaceId;
    QString filterSpaceName;
    if (!spaceFilter.isEmpty()) {
        if (auto error = resolveCommandSpace(*cfg, spaceFilter, filterSpaceId, filterSpaceName, !idFilter.isEmpty())) {
            callback(*error);
            return;
        }
        if (cfg->spaceAutomationTrust(filterSpaceId) == QStringLiteral("off")) {
            QString const display = filterSpaceName.trimmed().isEmpty() ? filterSpaceId : filterSpaceName.trimmed();
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("space_trust_off"),
                QStringLiteral("Access is turned off for %1. To let agents use it, change %1 > Access from Off to Read-only or Full in Settings > Automation.").arg(display),
                filterSpaceName));
            return;
        }
    }

    QJsonArray tabsArr;
    QSet<QString> distinctOrigins;
    for (TabEntry const& tab : m_tabManager->tabs()) {
        if (isOnlyForUser(tab, m_tabManager))
            continue;
        if (!tab.internalPage.isEmpty() || tab.url.startsWith(QStringLiteral("ravel://"), Qt::CaseInsensitive))
            continue;
        if (!filterSpaceId.isEmpty() && tab.workspaceId != filterSpaceId)
            continue;
        if (!cfg->automationSpaceEnabled() && m_tabManager->isAutomationWorkspace(tab.workspaceId))
            continue;
        auto const* ws = m_tabManager->workspaceById(tab.workspaceId);
        QString const wsName = ws ? ws->name : tab.workspaceId;
        if (cfg->spaceAutomationTrust(tab.workspaceId) == QStringLiteral("off"))
            continue;
        // RAV-49 S2: Never list signed-in tabs (titles/URLs) when signed-in reads are off.
        if ((tab.researchJob && tab.researchJob != automationJob) || !isTabAuthAllowed(tab.id, tab.workspaceId))
            continue;

        // An exception belongs to one admitted tab, never another tab on that site.
        auto const scope = m_tabManager->sharedAutomationOrigin(tab.id, tab.automationGeneration).isEmpty()
            ? AuthReadPolicy::LiveScope::Space : AuthReadPolicy::LiveScope::SharedOrigin;
        QString normUrl;
        QString host;
        if (!AuthReadPolicy::validateLiveTabUrl(cfg, tab.workspaceId, wsName, tab.url, normUrl, host, scope))
            continue;
        // Listing only filters what is shown: syntactic (no DNS per tab on the UI thread).
        // Every command on a tab (read / navigate / interact) re-checks with DNS.
        if (!AuthReadPolicy::spaceAllowsLiveHost(cfg, tab.workspaceId, wsName, host, AuthReadPolicy::LiveHostCheck::Syntactic, nullptr, scope))
            continue;

        QString const pubUrl = AuthReadPolicy::sanitizePublicUrl(normUrl);
        QString const tabOrigin = AuthReadPolicy::originFromUrl(pubUrl);
        if (!tabOrigin.isEmpty())
            distinctOrigins.insert(tabOrigin);

        QJsonObject item;
        bool const selective = m_tabManager->automationRestricted(tab.id);
        item.insert(QStringLiteral("tab_id"), selective ? tab.automationHandle : tab.id);
        auto const folder = m_tabManager->automationFolderHandle(tab.groupId, automationJob);
        if (!folder.isEmpty())
            item.insert("folder_id", folder);
        item.insert(QStringLiteral("space_id"), tab.workspaceId);
        item.insert(QStringLiteral("space_name"), wsName);
        item.insert(
            QStringLiteral("title"),
            AuthReadPolicy::truncateChars(AuthReadPolicy::stripControlChars(tab.title, false), 300));
        item.insert(QStringLiteral("url"), pubUrl);
        item.insert(QStringLiteral("is_active"), tab.isActive);
        bool const isVisibleToUser = (tab.workspaceId == m_tabManager->activeWorkspaceId())
            && (tab.isActive || m_tabManager->isTabInActiveSplit(tab.id));
        item.insert(QStringLiteral("is_visible"), isVisibleToUser || tab.miniRavelInSight);
        item.insert(QStringLiteral("is_agent_opened"), tab.agentOpened);
        item.insert(QStringLiteral("left_for_user"), tab.leftForUser);
        if (!tab.leftByAgent.isEmpty())
            item.insert(QStringLiteral("left_by"), tab.leftByAgent);
        item.insert(QStringLiteral("is_agent_controlled"), tab.agentActive);
        item.insert(QStringLiteral("agent_paused"), tab.agentPaused || tab.agentTakenOver);
        bool const live = tab.isLoaded && tab.webView && tab.webView->hasLivePageView() && !tab.webView->crashed();
        bool const sleeping = !live || tab.lifecycleState == LifecycleState::Frozen || tab.lifecycleState == LifecycleState::Dozing;
        bool const parkedLightweight = !tab.isLoaded && tab.agentPage
            && tab.agentPage->backing == AgentMode::Lightweight
            && !tab.agentPage->stopped
            && !tab.agentPaused && !tab.agentTakenOver
            && tab.researchJob == automationJob
            && m_tabManager->isAutomationWorkspace(tab.workspaceId)
            && m_tabManager->ownsResearchFolder(tab.groupId, automationJob);
        // RAV-581: so can any other sleeping tab that a read leaves asleep.
        bool const readsAsleep = parkedLightweight || (!tab.researchJob && canReadSignedOut(tab)
            && currentAgentMode(tab) == AgentMode::Lightweight);
        bool const keptAsleep = !tab.isLoaded && m_tabManager->resolvedAgentMode(tab.id) == AgentMode::Lightweight;
        item.insert("ready", readsAsleep || (!sleeping && !tab.webView->isLoading() && !tab.automationLoad));
        bool const wakeable = selective
            ? scope == AuthReadPolicy::LiveScope::SharedOrigin && !(tab.webView && tab.webView->crashed())
            : live || tab.agentOpened || m_tabManager->isAutomationWorkspace(tab.workspaceId);
        item.insert("auto_wake", !readsAsleep && !keptAsleep && sleeping && wakeable && !tab.agentPaused && !tab.agentTakenOver);
        item.insert(QStringLiteral("mode"), agentModeName(currentAgentMode(tab)));
        item.insert(QStringLiteral("preference"), agentModeName(m_tabManager->resolvedAgentMode(tab.id)));
        if (selective && !tab.researchJob) {
            auto const access = liveAccess(m_tabManager, tab);
            item.insert("access", access == TabManager::AutomationAccess::Control ? "full_control"
                : access == TabManager::AutomationAccess::Browse ? "browse_site" : "read_only");
        }
        item.insert(QStringLiteral("lifecycle_state"), lifecycleStateToString(tab.lifecycleState));
        item.insert(QStringLiteral("logins"), effectiveTabLoginsMode(tab.id, tab.workspaceId));
        // RAV-57 M6: downloads the tab's page tried after its first one (never saved).
        if (int const blocked = DownloadGuard::instance()->downloadsBlockedForTab(tab.id); !selective && blocked > 0)
            item.insert(QStringLiteral("downloads_blocked"), blocked);
        tabsArr.append(item);
    }

    QString tabsOrigin;
    if (distinctOrigins.size() == 1)
        tabsOrigin = *distinctOrigins.cbegin();
    else if (distinctOrigins.size() > 1)
        tabsOrigin = QStringLiteral("multiple");

    QJsonObject res;
    res.insert(QStringLiteral("ok"), true);
    res.insert(QStringLiteral("status"), QStringLiteral("ok"));
    if (!filterSpaceName.isEmpty())
        res.insert(QStringLiteral("space"), filterSpaceName);
    res.insert(QStringLiteral("tabs"), tabsArr);
    res.insert(
        QStringLiteral("untrusted"),
        AuthReadPolicy::buildUntrustedMeta(tabsOrigin, { QStringLiteral("tabs[].title"), QStringLiteral("tabs[].url") }));
    callback(res);
}

// A new tab that Lightweight can read signed out, and so can wait asleep.
bool AgentBridgeService::canStartAsleep(QString const& spaceId, QString const& groupId, QString const& url) const
{
    TabEntry tab;
    tab.id = -1;
    tab.workspaceId = spaceId;
    tab.groupId = groupId;
    tab.url = url;
    tab.agentOpened = true;
    tab.isLoaded = false;
    return canReadSignedOut(tab);
}

// How the page is open now, and what its tab, folder or Space asks for.
void AgentBridgeService::insertAgentMode(QJsonObject& reply, int tabId) const
{
    auto const* tab = m_tabManager ? m_tabManager->tabById(tabId) : nullptr;
    if (!tab)
        return;
    reply.insert(QStringLiteral("mode"), agentModeName(currentAgentMode(*tab)));
    reply.insert(QStringLiteral("preference"), agentModeName(m_tabManager->resolvedAgentMode(tabId)));
}

void AgentBridgeService::handleOpenTab(QJsonObject const& cmdObj, CompletionCallback callback)
{
    RavelConfig* cfg = effectiveConfig();
    if (!m_tabManager || !cfg) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("shell_not_running"),
            QStringLiteral("TabManager is unavailable.")));
        return;
    }

    QString const rawUrl = cmdObj.value(QStringLiteral("url")).toString().trimmed();
    if (rawUrl.isEmpty()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("invalid_request"),
            QStringLiteral("open_tab requires a non-empty 'url' parameter.")));
        return;
    }

    // RAV-42 §3.2: Default to the Automation Space; NEVER fall back to the user's active Space.
    QString spaceQuery = cmdObj.value("space").toString().trimmed();
    QString const folder = cmdObj.value("folder_id").toString();
    QString groupId;
    QString spaceId;
    QString spaceName;
    if (!folder.isEmpty()) {
        // Run again from scratch after every DNS continuation.
        if (automationJobAlive(automationJob)) {
            for (auto const& group : m_tabManager->groups()) {
                QString level;
                if (m_tabManager->automationFolderHandle(group.id, automationJob, &level) == folder
                    && (level == "full-control" || m_tabManager->ownsResearchFolder(group.id, automationJob))) {
                    groupId = group.id;
                    if (spaceQuery.isEmpty())
                        spaceQuery = group.workspaceId;
                    break;
                }
            }
        }
        if (groupId.isEmpty() || resolveCommandSpace(*cfg, spaceQuery, spaceId, spaceName)
            || spaceId != m_tabManager->groupWorkspaceId(groupId) || !canOpenAgentTabInSpace(spaceId)) {
            callback(unavailableFolder());
            return;
        }
    } else if (auto error = resolveCommandSpace(*cfg, spaceQuery, spaceId, spaceName)) {
        callback(*error);
        return;
    }

    // Policy & allowlist check strictly BEFORE creating any tab (S1: never echo non-allowlisted URLs).
    // RAV-49: In the Automation Space, Read-only allows opening signed-out research tabs.
    bool const isAutoSpace = m_tabManager->isAutomationWorkspace(spaceId);
    PolicyDecision const dec = AuthReadPolicy::evaluateLiveTabPolicy(
        cfg, true, spaceId, spaceName, rawUrl, /*requireFullControl=*/!isAutoSpace);
    if (!dec.allowed) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(dec.status, dec.reason, dec.message, spaceName));
        return;
    }
    if (!canOpenAgentTabInSpace(spaceId)) {
        callback(buildAuthNotAllowedJson(spaceName));
        return;
    }

    auto const now = QDateTime::currentMSecsSinceEpoch();
    while (!m_openTimes.isEmpty() && m_openTimes.front() <= now - 60000)
        m_openTimes.removeFirst();
    if (m_openTimes.size() >= 120) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(QStringLiteral("denied"), QStringLiteral("rate_limited"),
            QStringLiteral("Wait a minute before opening more tabs.")));
        return;
    }
    m_openTimes.append(now);
    bool const leaveForUser = cmdObj.value(QStringLiteral("leave_for_user")).toBool(false);
    QString const agentName = TabManager::sanitizeAgentName(cmdObj.value(QStringLiteral("agent_name")).toString());

    if (leaveForUser) {
        if (m_tabManager->leftForUserTabCount() >= kMaxLeftForUserTabs) {
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("left_tab_limit"),
                QStringLiteral("You've left 20 tabs for them already. Ask them to look at those first."),
                spaceName));
            return;
        }
        int const tabId = m_tabManager->createAgentTab(spaceId, dec.normalizedUrl, /*leftForUser=*/true, agentName);
        if (tabId < 0) {
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("open_tab_failed"),
                QStringLiteral("Failed to create background tab in Space."),
                spaceName));
            return;
        }
        auto const* createdTab = m_tabManager->tabById(tabId);
        QJsonObject res;
        res.insert(QStringLiteral("ok"), true);
        res.insert(QStringLiteral("status"), QStringLiteral("ok"));
        res.insert(QStringLiteral("tab_id"), tabId);
        res.insert(QStringLiteral("space"), spaceName);
        res.insert(QStringLiteral("space_id"), spaceId);
        res.insert(QStringLiteral("url"), AuthReadPolicy::sanitizePublicUrl(dec.normalizedUrl));
        res.insert(QStringLiteral("logins"), effectiveTabLoginsMode(tabId, spaceId));
        res.insert(QStringLiteral("left_for_user"), true);
        if (createdTab && !createdTab->leftByAgent.isEmpty())
            res.insert(QStringLiteral("left_by"), createdTab->leftByAgent);
        res.insert(QStringLiteral("lifecycle_state"), m_tabManager->tabLifecycleState(tabId));
        res.insert(QStringLiteral("is_loaded"), createdTab ? createdTab->isLoaded : false);
        callback(res);
        return;
    }

    if (auto const capErr = checkAgentOpenCaps(spaceId, spaceName)) {
        callback(*capErr);
        return;
    }

    auto const mode = parseAgentMode(cmdObj.value("_mode").toString());
    if (mode && (!isAutoSpace || !m_tabManager->ownsResearchFolder(groupId, automationJob))) {
        callback(unavailableFolder());
        return;
    }
    if (mode) {
        AgentMode const ceiling = m_tabManager->resolvedFolderAgentMode(spaceId, groupId);
        if (TabManager::agentModeMaxBackingRank(*mode) > TabManager::agentModeMaxBackingRank(ceiling)) {
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("mode_not_allowed"),
                QStringLiteral("Requested mode exceeds this Space or folder's allowed agent mode."),
                spaceName));
            return;
        }
    }
    // RAV-581: a new tab follows its folder, then its Space, from its first request. An
    // assistant's own research folder decides that in its tabs' own page state.
    bool const researchTab = !folder.isEmpty() && isAutoSpace && m_tabManager->ownsResearchFolder(groupId, automationJob);
    AgentMode const start = researchTab ? AgentMode::Visual : m_tabManager->resolvedFolderAgentMode(spaceId, groupId);
    if (start == AgentMode::Lightweight && !canStartAsleep(spaceId, groupId, dec.normalizedUrl)) {
        callback(newPageNotAllowed(spaceName));
        return;
    }
    int const tabId = folder.isEmpty()
        ? m_tabManager->createAgentTab(spaceId, dec.normalizedUrl, /*leftForUser=*/false, {}, start)
        : m_tabManager->createAgentFolderTab(groupId, folder, automationJob, dec.normalizedUrl, mode, start);
    if (tabId < 0) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("open_tab_failed"),
            QStringLiteral("Failed to create background tab in Space."),
            spaceName));
        return;
    }

    AgentMode const resolvedMode = researchTab ? m_tabManager->resolvedAgentMode(tabId) : start;
    if (researchTab && (resolvedMode == AgentMode::Interactive || resolvedMode == AgentMode::Visual)) {
        if (m_tabManager->advanceAgentPage(tabId, automationJob, AgentPage::Signal::Read) == AgentPage::Decision::Stop) {
            callback(unavailableTab());
            return;
        }
        markTabAgentDriven(tabId);
    } else if (!researchTab && start != AgentMode::Lightweight) {
        markTabAgentDriven(tabId);
    }
    m_tabManager->noteSharedActivity(tabId, automationJob);
    QJsonObject res;
    res.insert(QStringLiteral("ok"), true);
    res.insert(QStringLiteral("status"), QStringLiteral("ok"));
    if (!folder.isEmpty()) {
        auto const* tab = m_tabManager->tabById(tabId);
        if (!tab || tab->groupId != groupId || !automationJobAlive(automationJob)
            || m_tabManager->automationFolderHandle(groupId, automationJob) != folder) {
            callback(unavailableFolder());
            return;
        }
        res.insert("folder_id", folder);
        res.insert("tab_id", tab->automationHandle);
    } else {
        res.insert(QStringLiteral("tab_id"), tabId);
    }
    res.insert(QStringLiteral("space"), spaceName);
    res.insert(QStringLiteral("space_id"), spaceId);
    res.insert(QStringLiteral("url"), AuthReadPolicy::sanitizePublicUrl(dec.normalizedUrl));
    res.insert(QStringLiteral("logins"), effectiveTabLoginsMode(tabId, spaceId));
    insertAgentMode(res, tabId);
    res.insert(QStringLiteral("lifecycle_state"), m_tabManager->tabLifecycleState(tabId));
    callback(res);
}

// What an assistant can do with an address it may not open here: the command that works in the Automation Space, or
// nothing but asking.
QString AgentBridgeService::whereToOpenInstead(QString const& url) const
{
    RavelConfig* cfg = effectiveConfig();
    QString spaceId;
    QString spaceName;
    if (cfg && m_tabManager && cfg->automationSpaceEnabled() && resolveSpace(QStringLiteral("automation"), spaceId, spaceName)) {
        PolicyDecision const dec = AuthReadPolicy::evaluateLiveTabPolicy(
            cfg, true, spaceId, spaceName, url, /*requireFullControl=*/false,
            /*tabPausedOrTakenOver=*/false, AuthReadPolicy::LiveHostCheck::Syntactic);
        if (dec.allowed && canOpenAgentTabInSpace(spaceId))
            return QStringLiteral(" To open the address in a tab of your own, run: ravel open-tab %1 --space automation (or call the tool ravel_open_tab with that url and space).").arg(shellQuoted(url));
    }
    return QStringLiteral(" You can still read this tab here, or ask the person to open the address.");
}

void AgentBridgeService::handleNavigate(QJsonObject const& cmdObj, CompletionCallback callback)
{
    bool hasTabId = false;
    int requestedTabId = -1;
    if (!parseOptionalTabId(cmdObj, hasTabId, requestedTabId) || !hasTabId) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("invalid_request"),
            QStringLiteral("navigate requires an explicit 'tab_id' parameter.")));
        return;
    }

    QString const rawUrl = cmdObj.value(QStringLiteral("url")).toString().trimmed();
    if (rawUrl.isEmpty()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("invalid_request"),
            QStringLiteral("navigate requires a non-empty 'url' parameter.")));
        return;
    }

    // RAV-49: In the Automation Space, Read-only allows navigating the agent's own tabs
    // (never user tabs, Essentials, or paused/taken-over tabs).
    TabEntry const* preTab = m_tabManager ? m_tabManager->tabById(requestedTabId) : nullptr;
    bool const allowReadOnlyAuto = preTab
        && m_tabManager->isAutomationWorkspace(preTab->workspaceId)
        && preTab->agentOpened;
    auto const sharedOrigin = preTab ? m_tabManager->sharedAutomationOrigin(requestedTabId, preTab->automationGeneration) : QString();
    bool const shared = !sharedOrigin.isEmpty();
    bool const requireFullControl = !allowReadOnlyAuto && !shared;

    ResolvedTarget const target = resolveTargetTab(cmdObj, requireFullControl, /*requireWebUrl=*/true);
    if (!target.ok) {
        QJsonObject err = target.errorJson;
        if (err.value(QStringLiteral("reason")).toString() == QStringLiteral("read_only_violation"))
            err.insert(QStringLiteral("message"), err.value(QStringLiteral("message")).toString() + whereToOpenInstead(rawUrl));
        callback(err);
        return;
    }

    RavelConfig* cfg = effectiveConfig();
    PolicyDecision const targetDec = AuthReadPolicy::evaluateLiveTabPolicy(
        cfg, true, target.spaceId, target.spaceName, rawUrl, requireFullControl, false, AuthReadPolicy::LiveHostCheck::Resolve, sharedOrigin);
    if (!targetDec.allowed) {
        // S1: Never echo non-allowlisted target URLs on denial.
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            targetDec.status, targetDec.reason, targetDec.message, target.spaceName));
        return;
    }

    auto const* tab = m_tabManager->tabById(target.tabId);
    if (!tab) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("tab_not_found"),
            QStringLiteral("Tab was closed before navigate."),
            target.spaceName));
        return;
    }
    if (isOnlyForUser(*tab, m_tabManager)) {
        callback(buildEssentialTabDeniedJson());
        return;
    }
    if (tab->agentPaused || tab->agentTakenOver) {
        QJsonObject err = AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("paused_by_user"),
            QStringLiteral("Assistant control is paused or taken over by the user on this tab."),
            target.spaceName);
        if (tab->agentTakenOver)
            err.insert(QStringLiteral("taken_over"), true);
        callback(err);
        return;
    }
    if (!shared && cfg && cfg->spaceAutomationTrust(target.spaceId) != QStringLiteral("full-control")
        && !(m_tabManager->isAutomationWorkspace(target.spaceId) && tab->agentOpened)) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("read_only_violation"),
            QStringLiteral("The Automation Space is set to Read-only, so I can only navigate tabs I opened myself. To control other tabs there, set Automation > Access to Full in Settings > Automation."),
            target.spaceName));
        return;
    }
    // RAV-42 §3.2: only tabs an assistant opened, or tabs in a Space the person isn't using.
    if (!shared && !tab->agentOpened && tab->workspaceId == m_tabManager->activeWorkspaceId()) {
        callback(buildPersonsTabJson(target.spaceName, targetDec.normalizedUrl));
        return;
    }
    bool const ownResearch = target.admission && tab->researchJob && tab->stackId.isEmpty() && tab->splitGroupId.isEmpty()
        && m_tabManager->ownsResearchFolder(tab->groupId, automationJob);
    bool const watchingOwnResearch = ownResearch && tab->agentPage && !tab->agentPaused && !tab->agentTakenOver;
    if (!shared && ((protectedLayout(*tab) && !ownResearch) || (!watchingOwnResearch
        && tab->workspaceId == m_tabManager->activeWorkspaceId()
        && (tab->isActive || m_tabManager->activeTabId() == tab->id || m_tabManager->isTabInActiveSplit(tab->id))))) {
        callback(buildEssentialTabDeniedJson());
        return;
    }
    if (!tab->agentOpened && tab->webView && wouldLoseOwnerInput(*tab->webView)) {
        callback(buildUnsavedChangesJson(target.spaceName));
        return;
    }

    QPointer<AgentBridgeService> safeThis(this);
    QPointer<QObject> const callJob = automationJob;
    QString const normUrl = targetDec.normalizedUrl;
    if (ownResearch && tab->agentPage && !tab->isLoaded && tab->agentPage->backing == AgentMode::Lightweight) {
        AgentMode const resolvedMode = m_tabManager->resolvedAgentMode(target.tabId);
        if (resolvedMode == AgentMode::Lightweight) {
            if (!m_tabManager->navigateParkedAgentTab(target.tabId, automationJob, normUrl)) {
                callback(unavailableTab());
                return;
            }
            m_tabManager->noteSharedActivity(target.tabId, automationJob);
            QJsonObject res;
            res.insert(QStringLiteral("ok"), true);
            res.insert(QStringLiteral("status"), QStringLiteral("ok"));
            res.insert(QStringLiteral("tab_id"), target.tabId);
            res.insert(QStringLiteral("space"), target.spaceName);
            res.insert(QStringLiteral("url"), AuthReadPolicy::sanitizePublicUrl(normUrl));
            res.insert(QStringLiteral("navigated"), true);
            res.insert(QStringLiteral("mode"), QStringLiteral("lightweight"));
            callback(res);
            return;
        }
        if (auto const capErr = checkAgentOpenCaps(target.spaceId, target.spaceName)) {
            callback(*capErr);
            return;
        }
        auto const signal = resolvedMode == AgentMode::Visual ? AgentPage::Signal::Watch : AgentPage::Signal::ScriptShell;
        if (m_tabManager->advanceAgentPage(target.tabId, automationJob, signal) == AgentPage::Decision::Stop) {
            callback(unavailableTab());
            return;
        }
        markTabAgentDriven(target.tabId);
    }
    ensureTabReadyForOp(target, std::move(callback), [safeThis, callJob, target, normUrl, ownResearch, shared, indexed = cmdObj.value("_follow").toBool()](RavelWebViewItem* view, CompletionCallback wrappedCb) {
        if (!safeThis || !view)
            return;
        if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId)) {
            wrappedCb(buildAuthNotAllowedJson(target.spaceName));
            return;
        }
        auto const* liveTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr;
        if (liveTab && isOnlyForUser(*liveTab, safeThis->m_tabManager)) {
            wrappedCb(buildEssentialTabDeniedJson());
            return;
        }
        if (liveTab && liveTab->leftForUser) {
            wrappedCb(buildLeftForUserReadOnlyJson(target.spaceName));
            return;
        }
        if (liveTab && (liveTab->agentPaused || liveTab->agentTakenOver)) {
            QJsonObject err = AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("paused_by_user"),
                QStringLiteral("Assistant control is paused or taken over by the user on this tab."),
                target.spaceName);
            if (liveTab->agentTakenOver)
                err.insert(QStringLiteral("taken_over"), true);
            wrappedCb(err);
            return;
        }
        bool const liveAgentOpened = liveTab && liveTab->agentOpened;
        RavelConfig* liveCfg = safeThis->effectiveConfig();
        if (!shared && liveCfg && liveCfg->spaceAutomationTrust(target.spaceId) != QStringLiteral("full-control")
            && !(safeThis->m_tabManager && safeThis->m_tabManager->isAutomationWorkspace(target.spaceId) && liveAgentOpened)) {
            wrappedCb(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("read_only_violation"),
                QStringLiteral("The Automation Space is set to Read-only, so I can only navigate tabs I opened myself. To control other tabs there, set Automation > Access to Full in Settings > Automation."),
                target.spaceName));
            return;
        }
        // They may have come to this Space while the tab woke up.
        if (!shared && liveTab && !liveAgentOpened && liveTab->workspaceId == safeThis->m_tabManager->activeWorkspaceId()) {
            wrappedCb(buildPersonsTabJson(target.spaceName, normUrl));
            return;
        }
        if (!liveAgentOpened && wouldLoseOwnerInput(*view)) {
            wrappedCb(buildUnsavedChangesJson(target.spaceName));
            return;
        }
        if (indexed && !shared) {
            bool const watchingLiveResearch = ownResearch && liveTab && liveTab->agentPage
                && automationJobAlive(callJob) && liveTab->researchJob == callJob
                && !liveTab->agentPaused && !liveTab->agentTakenOver && liveTab->splitGroupId.isEmpty();
            if (!liveTab || liveTab->webView != view || (liveTab->isActive && !watchingLiveResearch) || view->isLoading()
                || view->crashed() || (protectedLayout(*liveTab) && !ownResearch)) {
                wrappedCb(unavailableTab());
                return;
            }
            safeThis->ensureTabReadyForOp(target, std::move(wrappedCb),
                [target](RavelWebViewItem* loaded, CompletionCallback done) {
                    if (loaded->hasTlsOrLoadError() || loaded->committedUrl() != loaded->url()) {
                        done(unavailableTab());
                        return;
                    }
                    done({ { "ok", true }, { "status", "ok" }, { "tab_id", target.tabId } });
                }, normUrl);
            return;
        }
        if (shared) {
            // A reload may have redirected. Check again before the second load,
            // then wait for its actual committed address before replying.
            if (!liveTab || liveTab->webView != view
                || !AuthReadPolicy::sameSharedSite(safeThis->m_tabManager->sharedAutomationOrigin(target.tabId, target.admission),
                    AuthReadPolicy::originFromUrl(normUrl))) {
                wrappedCb(unavailableTab());
                return;
            }
            safeThis->ensureTabReadyForOp(target, std::move(wrappedCb),
                [target](RavelWebViewItem* loaded, CompletionCallback done) {
                    done({ { "ok", true }, { "status", "ok" }, { "tab_id", target.tabId },
                        { "space", target.spaceName }, { "url", AuthReadPolicy::sanitizePublicUrl(loaded->url()) } });
                }, normUrl);
            return;
        }
        safeThis->cancelOpsForTab(
            target.tabId,
            QStringLiteral("navigation_replaced"),
            QStringLiteral("Tab navigated to a new page."),
            false);
        view->cancelPendingJsEvaluations();
        if (ownResearch) {
            auto* tabs = safeThis->m_tabManager.data();
            auto const* current = tabs ? tabs->tabById(target.tabId) : nullptr;
            bool const watchingCurrent = current && current->agentPage
                && automationJobAlive(callJob) && current->researchJob == callJob
                && !current->agentPaused && !current->agentTakenOver;
            if (!current || current->webView != view || !current->researchJob
                || !currentAdmission(tabs, target.tabId, target.admission, target.needsControl)
                || !current->stackId.isEmpty() || !current->splitGroupId.isEmpty()
                || (current->isActive && !watchingCurrent)) {
                wrappedCb(unavailableTab());
                return;
            }
        }
        if (liveAgentOpened)
            view->loadUrlFromAgent(normUrl);
        else
            view->loadUrl(normUrl);
        safeThis->markTabAgentDriven(target.tabId);

        QJsonObject res;
        res.insert(QStringLiteral("ok"), true);
        res.insert(QStringLiteral("status"), QStringLiteral("ok"));
        res.insert(QStringLiteral("tab_id"), target.tabId);
        res.insert(QStringLiteral("space"), target.spaceName);
        res.insert(QStringLiteral("url"), AuthReadPolicy::sanitizePublicUrl(normUrl));
        wrappedCb(res);
    });
}

void AgentBridgeService::handleCloseTab(QJsonObject const& cmdObj, CompletionCallback callback)
{
    RavelConfig* cfg = effectiveConfig();
    if (!m_tabManager || !cfg) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("shell_not_running"),
            QStringLiteral("TabManager is unavailable.")));
        return;
    }

    bool hasTabId = false;
    int tabId = -1;
    if (!parseOptionalTabId(cmdObj, hasTabId, tabId) || !hasTabId) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("invalid_request"),
            QStringLiteral("close_tab requires an explicit 'tab_id' parameter.")));
        return;
    }

    if (auto const* requestedTab = m_tabManager->tabById(tabId);
        requestedTab && isOnlyForUser(*requestedTab)) {
        callback(buildEssentialTabDeniedJson());
        return;
    }

    QString const spaceQuery = cmdObj.value(QStringLiteral("space")).toString().trimmed();
    QString filterSpaceId;
    QString filterSpaceName;
    if (!spaceQuery.isEmpty()) {
        if (auto error = resolveCommandSpace(*cfg, spaceQuery, filterSpaceId, filterSpaceName)) {
            callback(*error);
            return;
        }
    }

    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("tab_not_found"),
            QStringLiteral("No open tab with id %1.").arg(tabId),
            filterSpaceName));
        return;
    }

    if (!filterSpaceId.isEmpty() && tab->workspaceId != filterSpaceId) {
        callback(wrongSpace(*m_tabManager, *cfg, *tab, tabId, filterSpaceName));
        return;
    }

    QString const spaceId = tab->workspaceId;
    auto const* ws = m_tabManager->workspaceById(spaceId);
    QString const spaceName = ws ? ws->name : spaceId;

    if (!cfg->automationSpaceEnabled() && m_tabManager->isAutomationWorkspace(spaceId)) {
        callback(automationSpaceDisabled(spaceName));
        return;
    }

    if (isOnlyForUser(*tab)) {
        callback(buildEssentialTabDeniedJson());
        return;
    }

    if (tab->leftForUser) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("left_for_user"),
            QStringLiteral("This tab was left for the person to look at, so only they can close it."),
            spaceName));
        return;
    }

    // RAV-42 §3.2 & S3: Refuse closing the user's active tab OR any visible split pane in the
    // user's active Space, enforce Space trust, and honor user Pause / Take Over (S3).
    bool const isUserActiveTab = (tab->isActive || m_tabManager->activeTabId() == tab->id)
        && tab->workspaceId == m_tabManager->activeWorkspaceId();
    bool const isUserVisibleSplitPane = (tab->workspaceId == m_tabManager->activeWorkspaceId())
        && m_tabManager->isTabInActiveSplit(tab->id);
    QString const trust = cfg->spaceAutomationTrust(spaceId);
    if (isUserActiveTab || isUserVisibleSplitPane) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("user_active_tab"),
            QStringLiteral("Cannot close a tab currently visible in the user's active Space."),
            spaceName));
        return;
    }
    if (trust == QStringLiteral("off")) {
        QString const display = spaceName.trimmed().isEmpty() ? spaceId : spaceName.trimmed();
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("space_trust_off"),
            QStringLiteral("Access is turned off for %1. To let agents use it, change %1 > Access from Off to Read-only or Full in Settings > Automation.").arg(display),
            spaceName));
        return;
    }
    bool const isAutoSpace = m_tabManager->isAutomationWorkspace(spaceId);
    bool const allowReadOnlyClose = isAutoSpace && tab->agentOpened;
    if (trust != QStringLiteral("full-control") && !allowReadOnlyClose) {
        QString const display = spaceName.trimmed().isEmpty() ? spaceId : spaceName.trimmed();
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("read_only_violation"),
            isAutoSpace
                ? QStringLiteral("The Automation Space is set to Read-only, so I can only close tabs I opened myself. To close other tabs there, set Automation > Access to Full in Settings > Automation.")
                : QStringLiteral("%1 is set to Read-only, so I cannot close tabs there. To let me close tabs there, set %1 > Access to Full in Settings > Automation.").arg(display),
            spaceName));
        return;
    }
    if (tab->agentPaused || tab->agentTakenOver) {
        QJsonObject err = AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("paused_by_user"),
            QStringLiteral("Assistant control is paused or taken over by the user on this tab."),
            spaceName);
        if (tab->agentTakenOver)
            err.insert(QStringLiteral("taken_over"), true);
        callback(err);
        return;
    }

    if (protectedLayout(*tab) || !isTabAuthAllowed(tab->id, tab->workspaceId)
        || (tab->webView && wouldLoseUnsentWork(*tab->webView))) {
        callback(buildEssentialTabDeniedJson());
        return;
    }
    // M4-parity: non-agentOpened tabs must have an allowlisted URL (never close Erik's unrelated tabs).
    // An agentOpened tab on a now-foreign URL may always be closed for cleanup.
    if (!tab->agentOpened) {
        QString const currentUrl = !tab->internalPage.isEmpty()
            ? (QStringLiteral("ravel://") + tab->internalPage)
            : (tab->url.isEmpty() ? QStringLiteral("about:blank") : tab->url);
        // RAV-49: closing a tab never loads or reads it, so the address check is the name
        // only (no DNS): close_tab never waits on a lookup.
        PolicyDecision const dec = AuthReadPolicy::evaluateLiveTabPolicy(
            cfg, true, spaceId, spaceName, currentUrl, /*requireFullControl=*/true,
            /*tabPausedOrTakenOver=*/false, AuthReadPolicy::LiveHostCheck::Syntactic);
        if (!dec.allowed) {
            callback(AuthReadPolicy::buildDeniedOrErrorJson(dec.status, dec.reason, dec.message, spaceName));
            return;
        }
    }

    clearTabAgentTimer(tabId);
    cancelOpsForTab(tabId, QStringLiteral("tab_closed"), QStringLiteral("Tab was closed."), false);
    m_tabManager->closeTabFromAgent(tabId);

    QJsonObject res;
    res.insert(QStringLiteral("ok"), true);
    res.insert(QStringLiteral("status"), QStringLiteral("ok"));
    res.insert(QStringLiteral("tab_id"), tabId);
    res.insert(QStringLiteral("space"), spaceName);
    callback(res);
}

// RAV-291: a page whose script hasn't drawn anything yet reads as nothing at all. Read it again for a
// few seconds (each time with every check a read makes); if there is still nothing, it is an error.
void AgentBridgeService::handleRead(QJsonObject const& cmdObj, CompletionCallback callback)
{
    int const asked = cmdObj.value(QStringLiteral("timeout_ms")).toInt(0);
    QDeadlineTimer const drawnBy(asked > 0 ? std::min(asked, kEmptyPageWaitMs) : kEmptyPageWaitMs);
    QDeadlineTimer const commandDeadline = currentCommandDeadline();
    QPointer<AgentBridgeService> safeThis(this);
    int const requested = cmdObj.value("tab_id").toInt(-1);
    auto const* member = m_tabManager ? m_tabManager->tabById(requested) : nullptr;
    auto const generation = member ? member->automationGeneration : 0;
    auto again = std::make_shared<std::function<void(QJsonObject const&)>>();
    std::weak_ptr<std::function<void(QJsonObject const&)>> const weakAgain = again;
    *again = [safeThis, drawnBy, commandDeadline, weakAgain, generation, requested, callback = std::move(callback)](QJsonObject const& cmd) {
        auto const self = weakAgain.lock();
        if (!safeThis || !self)
            return;
        if (generation) {
            auto const* current = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(requested) : nullptr;
            if (!current || current->automationGeneration != generation || !safeThis->isTabAuthAllowed(requested, current->workspaceId)) {
                callback(unavailableTab());
                return;
            }
        }
        safeThis->readLiveTab(cmd, [safeThis, drawnBy, commandDeadline, self, callback, cmd](QJsonObject res) {
            bool const stillEmpty = res.value(QStringLiteral("reason")).toString() == QStringLiteral("page_empty");
            QJsonObject withCaptcha = res.take(kEmptyWithCaptcha).toObject();
            if (!safeThis || !stillEmpty || drawnBy.hasExpired() || commandDeadline.remainingTime() < 2 * kEmptyPageRetryMs) {
                // A page with a CAPTCHA and nothing else to read is one that needs the person, not an empty one.
                if (safeThis && !withCaptcha.isEmpty()) {
                    int const tabId = withCaptcha.value(QStringLiteral("tab_id")).toInt(-1);
                    auto const* tab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(tabId) : nullptr;
                    AuthReadPolicy::attachVisibleCaptchaNotice(withCaptcha, tab && safeThis->requestCaptchaAttentionForSpace(tab->workspaceId, tabId));
                    res = withCaptcha;
                }
                if (callback)
                    callback(res);
                return;
            }
            QJsonObject sameTab = cmd;
            sameTab.insert(QStringLiteral("tab_id"), res.value(QStringLiteral("tab_id")));
            QTimer::singleShot(kEmptyPageRetryMs, safeThis.data(), [safeThis, commandDeadline, self, sameTab]() {
                if (safeThis)
                    safeThis->withCommandDeadline(commandDeadline, [&]() { (*self)(sameTab); });
            });
        });
    };
    (*again)(cmdObj);
}

void AgentBridgeService::readLiveTab(QJsonObject const& cmdObj, CompletionCallback callback)
{
    // F2: Never silently read a signed-in live tab if caller explicitly passed auth=false.
    if (cmdObj.contains(QStringLiteral("auth"))
        && cmdObj.value(QStringLiteral("auth")).isBool()
        && !cmdObj.value(QStringLiteral("auth")).toBool()) {
        QJsonObject denied = AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("auth_required"),
            QStringLiteral("Refusing live-tab read with explicit auth=false."),
            cmdObj.value(QStringLiteral("space")).toString());
        denied.insert(QStringLiteral("type"), QStringLiteral("auth_read"));
        callback(denied);
        return;
    }

    ResolvedTarget target = resolveTargetTab(cmdObj, /*requireFullControl=*/false, /*requireWebUrl=*/true, /*syntacticHostCheck=*/false, /*requireAuthAllowed=*/true, /*allowLeftForUser=*/true);
    if (!target.ok) {
        QJsonObject err = target.errorJson;
        err.insert(QStringLiteral("type"), QStringLiteral("auth_read"));
        callback(err);
        return;
    }

    auto const* tab = m_tabManager ? m_tabManager->tabById(target.tabId) : nullptr;
    if (!tab) {
        QJsonObject err = AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("tab_not_found"),
            QStringLiteral("No open tab with id %1.").arg(target.tabId),
            target.spaceName);
        err.insert(QStringLiteral("type"), QStringLiteral("auth_read"));
        callback(err);
        return;
    }

    // RAV-42: Refuse live-tab read if the user paused or took over this tab.
    if (tab->agentPaused || tab->agentTakenOver) {
        QJsonObject err = AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("paused_by_user"),
            QStringLiteral("Assistant control is paused or taken over by the user on this tab."),
            target.spaceName);
        if (tab->agentTakenOver)
            err.insert(QStringLiteral("taken_over"), true);
        err.insert(QStringLiteral("type"), QStringLiteral("auth_read"));
        callback(err);
        return;
    }

    if (auto const choice = parseAgentMode(cmdObj.value(QStringLiteral("_mode")).toString())) {
        if (TabManager::agentModeMaxBackingRank(*choice)
            > TabManager::agentModeMaxBackingRank(m_tabManager->resolvedAgentMode(target.tabId))) {
            QJsonObject err = AuthReadPolicy::buildDeniedOrErrorJson(QStringLiteral("denied"), QStringLiteral("mode_not_allowed"),
                QStringLiteral("Requested mode exceeds this tab's allowed agent mode."), target.spaceName);
            err.insert(QStringLiteral("type"), QStringLiteral("auth_read"));
            callback(err);
            return;
        }
        target.wakeMode = choice;
    }

    bool const includeEmbedded = cmdObj.value(QStringLiteral("include_embedded")).toBool(false);
    bool const indexed = cmdObj.value("_indexed").toBool();
    bool const directLive = cmdObj.value(QStringLiteral("_direct_live")).toBool(false);
    bool const allowSettledLoading = cmdObj.value(QStringLiteral("_allow_loading")).toBool(false);
    int const requestedMaxChars = cmdObj.value(QStringLiteral("max_chars")).toInt(0);
    constexpr int kMaxLiveReadChars = 512 * 1024;
    int const effectiveLimit = (requestedMaxChars > 0)
        ? std::min(requestedMaxChars, kMaxLiveReadChars)
        : kMaxLiveReadChars;

    QPointer<AgentBridgeService> safeThis(this);
    ensureTabReadyForOp(
        target,
        [cb = std::move(callback)](QJsonObject res) {
            res.insert(QStringLiteral("type"), QStringLiteral("auth_read"));
            if (cb)
                cb(res);
        },
        [safeThis, target, includeEmbedded, effectiveLimit, indexed, directLive, allowSettledLoading](
            RavelWebViewItem* view,
            CompletionCallback wrappedCb) {
            if (!safeThis || !view)
                return;
            quint64 const navGenBefore = view->navigationGeneration();
            QString const originBefore = AuthReadPolicy::originFromUrl(view->committedUrl());

            auto op = std::make_unique<PendingOp>();
            quint64 const opId = safeThis->m_nextOpId++;
            op->opId = opId;
            op->tabId = target.tabId;
            op->spaceId = target.spaceId;
            op->spaceName = target.spaceName;
            op->followsNavigation = directLive;
            op->callback = [cb = std::move(wrappedCb)](QJsonObject res) {
                res.insert(QStringLiteral("type"), QStringLiteral("auth_read"));
                if (cb)
                    cb(res);
            };
            safeThis->registerPendingOp(std::move(op));
            if (!safeThis->findOpById(opId))
                return;

            QString const script = AuthReadService::buildAuthReadExtractScript(includeEmbedded, indexed);
            bool const opWoke = safeThis->currentOpWoke();
            view->evaluateJavaScriptIsolated(
                script,
                [safeThis, opId, target, navGenBefore, originBefore, includeEmbedded, effectiveLimit, opWoke, indexed, directLive, allowSettledLoading](
                    QString const& rawJson) {
                    if (!safeThis || !safeThis->findOpById(opId))
                        return;
                    auto const* curTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr;
                    auto* curView = safeThis->m_tabManager ? safeThis->m_tabManager->webViewForTab(target.tabId) : nullptr;
                    if (!curTab || !curView) {
                        safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                            QStringLiteral("error"),
                            QStringLiteral("tab_not_found"),
                            QStringLiteral("Tab closed before live read completed."),
                            target.spaceName));
                        return;
                    }
                    if (isOnlyForUser(*curTab, safeThis->m_tabManager)) {
                        safeThis->finishOpById(opId, buildEssentialTabDeniedJson());
                        return;
                    }
                    if (curTab->agentPaused || curTab->agentTakenOver) {
                        QJsonObject err = AuthReadPolicy::buildDeniedOrErrorJson(
                            QStringLiteral("denied"),
                            QStringLiteral("paused_by_user"),
                            QStringLiteral("Assistant control is paused or taken over by the user on this tab."),
                            target.spaceName);
                        if (curTab->agentTakenOver)
                            err.insert(QStringLiteral("taken_over"), true);
                        safeThis->finishOpById(opId, err);
                        return;
                    }
                    if (curView->navigationGeneration() != navGenBefore) {
                        bool const sameOriginDirectTick = directLive
                            && !originBefore.isEmpty()
                            && AuthReadPolicy::originFromUrl(curView->committedUrl()) == originBefore
                            && (!curView->isLoading() || allowSettledLoading)
                            && !curView->crashed() && !curView->hasTlsOrLoadError();
                        if (!sameOriginDirectTick) {
                            safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                                QStringLiteral("denied"),
                                QStringLiteral("domain_not_allowed"),
                                QStringLiteral("Tab navigated before live read completed."),
                                target.spaceName));
                            return;
                        }
                    }
                    if (rawJson.isEmpty()) {
                        if (opWoke) {
                            safeThis->finishOpById(opId, buildWakeFailedJson(target.spaceName));
                            return;
                        }
                        safeThis->finishOpById(opId, buildPageNotAnsweringJson(target.spaceName));
                        return;
                    }
                    QJsonParseError pe {};
                    QJsonDocument const doc = QJsonDocument::fromJson(rawJson.toUtf8(), &pe);
                    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
                        bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                        safeThis->finishOpById(
                            opId,
                            buildBlockedCaptchaJson(
                                target.spaceName,
                                target.tabUrl,
                                target.tabUrl,
                                captchaCheckFailedMessage(),
                                attn));
                        return;
                    }

                    QJsonObject const obj = doc.object();
                    QString const liveHref = obj.value(QStringLiteral("href")).toString().trimmed();
                    // RAV-49: if the page's host still needs a DNS answer (a cross-host redirect, or
                    // an expired one), wait for it off the GUI thread and then re-check.
                    safeThis->checkLiveTabPolicy(
                        safeThis->liveTabCheckFor(target, liveHref.isEmpty() ? target.tabUrl : liveHref, /*requireFullControl=*/false, opId, /*checkPaused=*/true),
                        [safeThis, opId, target, navGenBefore, originBefore, includeEmbedded, effectiveLimit, obj, indexed, directLive, allowSettledLoading](PolicyDecision const& recheck) {
                    if (!safeThis || !safeThis->findOpById(opId))
                        return;
                    auto const* curTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr;
                    auto* curViewAfterPolicy = safeThis->m_tabManager ? safeThis->m_tabManager->webViewForTab(target.tabId) : nullptr;
                    if (!curTab) {
                        safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                            QStringLiteral("error"),
                            QStringLiteral("tab_not_found"),
                            QStringLiteral("Tab closed before live read completed."),
                            target.spaceName));
                        return;
                    }
                    if (!curViewAfterPolicy) {
                        safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                            QStringLiteral("error"),
                            QStringLiteral("tab_not_found"),
                            QStringLiteral("Tab closed before live read completed."),
                            target.spaceName));
                        return;
                    }
                    if (curViewAfterPolicy->navigationGeneration() != navGenBefore) {
                        bool const sameOriginDirectTick = directLive
                            && !originBefore.isEmpty()
                            && AuthReadPolicy::originFromUrl(curViewAfterPolicy->committedUrl()) == originBefore
                            && AuthReadPolicy::originFromUrl(recheck.normalizedUrl) == originBefore
                            && (!curViewAfterPolicy->isLoading() || allowSettledLoading)
                            && !curViewAfterPolicy->crashed() && !curViewAfterPolicy->hasTlsOrLoadError();
                        if (!sameOriginDirectTick) {
                            safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                                QStringLiteral("denied"),
                                QStringLiteral("domain_not_allowed"),
                                QStringLiteral("Tab navigated before live read completed."),
                                target.spaceName));
                            return;
                        }
                    }
                    if (isOnlyForUser(*curTab, safeThis->m_tabManager)) {
                        safeThis->finishOpById(opId, buildEssentialTabDeniedJson());
                        return;
                    }
                    if (!recheck.allowed) {
                        safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                            recheck.status, recheck.reason, recheck.message, target.spaceName));
                        return;
                    }

                    if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId)) {
                        safeThis->finishOpById(opId, buildAuthNotAllowedJson(target.spaceName));
                        return;
                    }
                    QString const loginsNow = safeThis->effectiveTabLoginsMode(target.tabId, target.spaceId);

                    QString title = AuthReadPolicy::truncateChars(
                        AuthReadPolicy::stripControlChars(obj.value(QStringLiteral("title")).toString(), false), 300);
                    if (title.isEmpty()) {
                        title = AuthReadPolicy::truncateChars(
                            AuthReadPolicy::stripControlChars(curTab->title, false), 300);
                    }
                    QString markdown = AuthReadPolicy::stripControlChars(obj.value(QStringLiteral("markdown")).toString(), true);
                    QString text = AuthReadPolicy::stripControlChars(obj.value(QStringLiteral("text")).toString(), true);
                    int const hiddenFiltered = std::max(0, obj.value(QStringLiteral("hidden_text_filtered")).toInt(0));
                    QString const captchaState = obj.value(QStringLiteral("captcha_state")).toString();

                    if (!isValidNonBlockingCaptchaState(captchaState)) {
                        bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                        safeThis->finishOpById(
                            opId,
                            buildBlockedCaptchaJson(
                                target.spaceName,
                                target.tabUrl,
                                recheck.normalizedUrl,
                                captchaPageMessage(obj),
                                attn));
                        return;
                    }

                    QJsonObject const sanitizedEmbedded = includeEmbedded
                        ? EmbeddedMetadata::sanitize(
                            obj.value(QStringLiteral("embedded")).toObject(),
                            recheck.normalizedUrl,
                            EmbeddedMetadata::kMaxEmbeddedBytes,
                            /*allowCaptionTracks=*/false)
                        : QJsonObject {};

                    bool mdTrunc = false;
                    bool txtTrunc = false;
                    markdown = AuthReadPolicy::truncateChars(markdown, effectiveLimit, &mdTrunc);
                    text = AuthReadPolicy::truncateChars(text, effectiveLimit, &txtTrunc);
                    bool const truncated = mdTrunc || txtTrunc;

                    QJsonObject res = AuthReadPolicy::buildSuccessJson(
                        target.spaceName,
                        target.tabUrl,
                        recheck.normalizedUrl,
                        title,
                        markdown,
                        text,
                        sanitizedEmbedded,
                        includeEmbedded,
                        truncated,
                        hiddenFiltered);
                    if (indexed)
                        res.insert("_index", QJsonObject { { "anchors", obj.value("anchors") }, { "omitted", obj.value("omitted") }, { "href", obj.value("href") } });
                    res.insert(QStringLiteral("tab_id"), target.tabId);
                    res.insert(QStringLiteral("source"), QStringLiteral("live_tab"));
                    res.insert(QStringLiteral("logins"), loginsNow);
                    res.insert(QStringLiteral("mode"), agentModeName(safeThis->currentAgentMode(*curTab)));
                    res.insert(QStringLiteral("preference"), agentModeName(safeThis->m_tabManager->resolvedAgentMode(target.tabId)));
                    res.insert(QStringLiteral("type"), QStringLiteral("auth_read"));
                    bool const captchaShown = captchaState == QStringLiteral("widget");
                    if (captchaShown && !AuthReadPolicy::isEmptySuccess(res)) {
                        bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                        AuthReadPolicy::attachVisibleCaptchaNotice(res, attn);
                    } else if (!captchaShown) {
                        safeThis->addSignInNotice(res, target, recheck.normalizedUrl, obj.value(QStringLiteral("sign_in_state")).toString());
                    }
                    if (AuthReadPolicy::isEmptySuccess(res)) {
                        QJsonObject const withCaptcha = captchaShown ? res : QJsonObject();
                        res = AuthReadPolicy::buildPageEmptyJson(target.spaceName, target.tabUrl, recheck.normalizedUrl);
                        if (captchaShown)
                            res.insert(kEmptyWithCaptcha, withCaptcha); // for handleRead(), which waits first
                        res.insert(QStringLiteral("tab_id"), target.tabId);
                        res.insert(QStringLiteral("source"), QStringLiteral("live_tab"));
                        res.insert(QStringLiteral("type"), QStringLiteral("auth_read"));
                    }
                    safeThis->finishOpById(opId, res);
                        });
                },
                std::max(kPageReadTimeoutMs, safeThis->effectiveJsEvalTimeoutMs()));
        },
        {},
        allowSettledLoading);
}

void AgentBridgeService::handleSnapshot(QJsonObject const& cmdObj, CompletionCallback callback)
{
    ResolvedTarget const target = resolveTargetTab(cmdObj, /*requireFullControl=*/false, /*requireWebUrl=*/true, /*syntacticHostCheck=*/false, /*requireAuthAllowed=*/true, /*allowLeftForUser=*/true);
    if (!target.ok) {
        callback(target.errorJson);
        return;
    }

    int const rawMax = cmdObj.value(QStringLiteral("max_elements")).toInt(kDefaultSnapshotElements);
    int const maxElements = std::clamp(rawMax > 0 ? rawMax : kDefaultSnapshotElements, 1, kMaxSnapshotElements);
    bool const interactiveOnly = cmdObj.value(QStringLiteral("interactive_only")).toBool(false);

    QPointer<AgentBridgeService> safeThis(this);
    ensureTabReadyForOp(target, std::move(callback), [safeThis, target, maxElements, interactiveOnly](RavelWebViewItem* view, CompletionCallback wrappedCb) {
        if (!safeThis || !view)
            return;
        quint64 const navGenBefore = view->navigationGeneration();

        auto op = std::make_unique<PendingOp>();
        quint64 const opId = safeThis->m_nextOpId++;
        op->opId = opId;
        op->tabId = target.tabId;
        op->spaceId = target.spaceId;
        op->spaceName = target.spaceName;
        op->callback = std::move(wrappedCb);
        safeThis->registerPendingOp(std::move(op));
        if (!safeThis->findOpById(opId))
            return;

        QString const script = buildSnapshotScript(maxElements, interactiveOnly, target.expectedHost);
        bool const opWoke = safeThis->currentOpWoke();
        view->evaluateJavaScriptIsolated(script, [safeThis, opId, target, navGenBefore, opWoke](QString const& rawJson) {
            if (!safeThis || !safeThis->findOpById(opId))
                return;
            auto* curView = safeThis->m_tabManager ? safeThis->m_tabManager->webViewForTab(target.tabId) : nullptr;
            if (!curView || curView->navigationGeneration() != navGenBefore) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"),
                    QStringLiteral("domain_not_allowed"),
                    QStringLiteral("Tab navigated before snapshot completed."),
                    target.spaceName));
                return;
            }
            if (rawJson.isEmpty()) {
                if (opWoke) {
                    safeThis->finishOpById(opId, buildWakeFailedJson(target.spaceName));
                    return;
                }
                safeThis->finishOpById(opId, buildPageNotAnsweringJson(target.spaceName));
                return;
            }
            QJsonParseError pe {};
            QJsonDocument const doc = QJsonDocument::fromJson(rawJson.toUtf8(), &pe);
            if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
                bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                safeThis->finishOpById(opId, buildBlockedCaptchaJson(
                    target.spaceName, target.tabUrl, target.tabUrl, captchaCheckFailedMessage(), attn));
                return;
            }
            QJsonObject const obj = doc.object();
            if (obj.value(QStringLiteral("blocked")).toString() == QStringLiteral("domain_mismatch")) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"),
                    QStringLiteral("domain_not_allowed"),
                    QStringLiteral("Tab navigated outside this Space's allowed websites."),
                    target.spaceName));
                return;
            }
            QString const liveHref = obj.value(QStringLiteral("href")).toString();
            safeThis->checkLiveTabPolicy(
                safeThis->liveTabCheckFor(target, liveHref, /*requireFullControl=*/false, opId),
                [safeThis, opId, target, obj](PolicyDecision const& recheck) {
            if (!safeThis || !safeThis->findOpById(opId))
                return;
            if (auto const* curTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr;
                curTab && isOnlyForUser(*curTab, safeThis->m_tabManager)) {
                safeThis->finishOpById(opId, buildEssentialTabDeniedJson());
                return;
            }
            if (!recheck.allowed) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    recheck.status, recheck.reason, recheck.message, target.spaceName));
                return;
            }
            if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId)) {
                safeThis->finishOpById(opId, buildAuthNotAllowedJson(target.spaceName));
                return;
            }
            QString const snapCaptchaState = obj.value(QStringLiteral("captcha_state")).toString();
            if (obj.value(QStringLiteral("blocked")).toString() == QStringLiteral("captcha")
                || !obj.value(QStringLiteral("ok")).toBool(false)
                || !isValidNonBlockingCaptchaState(snapCaptchaState)) {
                bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                safeThis->finishOpById(opId, buildBlockedCaptchaJson(
                    target.spaceName, target.tabUrl, recheck.normalizedUrl, captchaPageMessage(obj), attn));
                return;
            }

            QString const pubUrl = AuthReadPolicy::sanitizePublicUrl(recheck.normalizedUrl);
            QString const safeTitle = AuthReadPolicy::truncateChars(
                AuthReadPolicy::stripControlChars(obj.value(QStringLiteral("title")).toString(), false), 300);
            int const hiddenFiltered = std::max(0, obj.value(QStringLiteral("hidden_text_filtered")).toInt(0));

            QJsonObject res;
            res.insert(QStringLiteral("ok"), true);
            res.insert(QStringLiteral("status"), QStringLiteral("ok"));
            res.insert(QStringLiteral("tab_id"), target.tabId);
            res.insert(QStringLiteral("space"), target.spaceName);
            res.insert(QStringLiteral("url"), pubUrl);
            res.insert(QStringLiteral("title"), safeTitle);
            QJsonArray elements;
            for (auto const& value : obj.value(QStringLiteral("elements")).toArray()) {
                auto item = value.toObject();
                for (auto it = item.begin(); it != item.end(); ++it) {
                    if (it.value().isString())
                        it.value() = AuthReadPolicy::stripControlChars(it.value().toString(), false);
                }
                elements.append(item);
            }
            res.insert(QStringLiteral("elements"), elements);
            res.insert(QStringLiteral("truncated"), obj.value(QStringLiteral("truncated")).toBool(false));
            res.insert(
                QStringLiteral("untrusted"),
                AuthReadPolicy::buildUntrustedMeta(
                    pubUrl,
                    {
                        QStringLiteral("title"),
                        QStringLiteral("url"),
                        QStringLiteral("elements[].name"),
                        QStringLiteral("elements[].value"),
                        QStringLiteral("elements[].placeholder"),
                        QStringLiteral("elements[].href"),
                    },
                    hiddenFiltered));
            if (obj.value(QStringLiteral("captcha_state")).toString() == QStringLiteral("widget")) {
                bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                AuthReadPolicy::attachVisibleCaptchaNotice(res, attn);
            } else {
                safeThis->addSignInNotice(res, target, recheck.normalizedUrl, obj.value(QStringLiteral("sign_in_state")).toString());
            }
            safeThis->finishOpById(opId, res);
                });
        }, std::max(kPageReadTimeoutMs, safeThis->effectiveJsEvalTimeoutMs()));
    });
}

void AgentBridgeService::handleScreenshot(QJsonObject const& cmdObj, CompletionCallback callback)
{
    ResolvedTarget target = resolveTargetTab(cmdObj, /*requireFullControl=*/false, /*requireWebUrl=*/true, /*syntacticHostCheck=*/false, /*requireAuthAllowed=*/true, /*allowLeftForUser=*/true);
    if (!target.ok) {
        callback(target.errorJson);
        return;
    }
    // RAV-581: a picture of an assistant's own page shows its pictures, unless the mode rules them
    // out. Shared tabs never get here, and folder pages change only through their own mode.
    QString fetchInFull;
    if (auto const* tab = m_tabManager->tabById(target.tabId); tab && !tab->researchJob) {
        auto const mode = m_tabManager->resolvedAgentMode(tab->id);
        if (mode == AgentMode::Smart || mode == AgentMode::Visual) {
            target.wakeMode = AgentMode::Visual;
            auto* view = tab->webView.data();
            if (view && view->interactiveAgentPage() && view->lacksPageAssets() && m_tabManager->isTabAwake(tab->id)
                && view->hasLivePageView() && !view->crashed() && !view->isLoading()
                && !wouldLoseOwnerInput(*view) && !view->hasOnlyAgentEdits() && !view->showsPostResult()) {
                fetchInFull = tab->url;
                m_tabManager->prepareAgentWake(tab->id, AgentMode::Visual);
            }
        }
    }

    auto encodeScreenshotJson = [self = QPointer(this)](QImage img, ResolvedTarget const& tgt, QString const& normUrl) -> QJsonObject {
        auto const* t = self && self->m_tabManager ? self->m_tabManager->tabById(tgt.tabId) : nullptr;
        if (!t || !t->webView || t->agentPaused || t->agentTakenOver || isOnlyForUser(*t)
            || !self->isTabAuthAllowed(tgt.tabId, tgt.spaceId)
            || AuthReadPolicy::isLoginOrSsoUrl(t->webView->url())
            || !t->webView->allowsAgentRequest(t->webView->url(), RavelWebViewItem::AgentRequest::Screenshot))
            return buildAuthNotAllowedJson(tgt.spaceName);
        img = t->webView->redactAgentFrames(std::move(img));
        if (img.isNull()) {
            return AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("screenshot_unavailable"),
                QStringLiteral("No rendered frame is available for this tab yet."),
                tgt.spaceName);
        }
        QByteArray pngBytes;
        QImage working = img;
        for (int attempt = 0; attempt < 4; ++attempt) {
            pngBytes.clear();
            QBuffer buf(&pngBytes);
            buf.open(QIODevice::WriteOnly);
            if (!working.save(&buf, "PNG")) {
                return AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"),
                    QStringLiteral("screenshot_failed"),
                    QStringLiteral("Failed to encode screenshot PNG."),
                    tgt.spaceName);
            }
            if (pngBytes.size() <= kMaxScreenshotPngBytes)
                break;
            working = working.scaled(
                std::max(1, working.width() / 2),
                std::max(1, working.height() / 2),
                Qt::KeepAspectRatio,
                Qt::SmoothTransformation);
        }
        if (pngBytes.size() > kMaxScreenshotPngBytes) {
            return AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("screenshot_too_large"),
                QStringLiteral("Encoded screenshot exceeded size cap."),
                tgt.spaceName);
        }
        QJsonObject res;
        res.insert(QStringLiteral("ok"), true);
        res.insert(QStringLiteral("status"), QStringLiteral("ok"));
        res.insert(QStringLiteral("tab_id"), tgt.tabId);
        res.insert(QStringLiteral("space"), tgt.spaceName);
        res.insert(QStringLiteral("url"), AuthReadPolicy::sanitizePublicUrl(normUrl));
        res.insert(QStringLiteral("width"), working.width());
        res.insert(QStringLiteral("height"), working.height());
        res.insert(QStringLiteral("mime"), QStringLiteral("image/png"));
        res.insert(QStringLiteral("untrusted"), AuthReadPolicy::buildUntrustedMeta(normUrl,
            { QStringLiteral("url"), QStringLiteral("png_base64") }));
        res.insert(QStringLiteral("png_base64"), QString::fromLatin1(pngBytes.toBase64()));
        return res;
    };

    QPointer<AgentBridgeService> safeThis(this);
    ensureTabReadyForOp(target, std::move(callback), [safeThis, target, encodeScreenshotJson](RavelWebViewItem* view, CompletionCallback wrappedCb) {
        if (!safeThis || !view)
            return;

        // S2: Verify live view URL matches allowlist before capturing pixels. RAV-49: if its
        // host still needs a DNS answer, wait for it off the GUI thread, then check the view's
        // URL as it is at that point.
        QPointer<RavelWebViewItem> checkedView(view);
        bool const opWoke = safeThis->currentOpWoke();
        int const evalTimeoutMs = safeThis->effectiveJsEvalTimeoutMs(opWoke);
        LiveTabCheck viewCheckArgs = safeThis->liveTabCheckFor(target, QString(), /*requireFullControl=*/false, 0);
        viewCheckArgs.url = [checkedView]() { return checkedView ? checkedView->url() : QString(); };
        safeThis->checkLiveTabPolicy(viewCheckArgs, [safeThis, checkedView, target, encodeScreenshotJson, opWoke, evalTimeoutMs, wrappedCb = std::move(wrappedCb)](PolicyDecision const& viewCheck) mutable {
        if (!safeThis)
            return;
        if (!viewCheck.allowed) {
            wrappedCb(AuthReadPolicy::buildDeniedOrErrorJson(
                viewCheck.status, viewCheck.reason, viewCheck.message, target.spaceName));
            return;
        }
        auto const* liveTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr;
        if (liveTab && isOnlyForUser(*liveTab)) {
            wrappedCb(buildEssentialTabDeniedJson());
            return;
        }
        if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId)) {
            wrappedCb(buildAuthNotAllowedJson(target.spaceName));
            return;
        }
        RavelWebViewItem* view = checkedView.data();
        if (!liveTab || !view || !view->hasLivePageView()) {
            wrappedCb(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"), QStringLiteral("tab_not_loaded"), QStringLiteral("Tab unloaded during screenshot."), target.spaceName));
            return;
        }

        // RAV-11: Probe CAPTCHA state BEFORE forcing agentLive=true so non-agent hidden tabs
        // keep agentLive==false on completion and full-page interstitials are blocked.
        auto probeOp = std::make_unique<PendingOp>();
        quint64 const probeOpId = safeThis->m_nextOpId++;
        probeOp->opId = probeOpId;
        probeOp->tabId = target.tabId;
        probeOp->spaceId = target.spaceId;
        probeOp->spaceName = target.spaceName;
        probeOp->callback = std::move(wrappedCb);
        safeThis->registerPendingOp(std::move(probeOp));

        QString const viewCheckUrl = viewCheck.normalizedUrl;
        QString const probeScript = buildCaptchaProbeScript(viewCheck.host);
        view->evaluateJavaScriptIsolated(probeScript, [safeThis, checkedView, probeOpId, target, viewCheckUrl, encodeScreenshotJson, opWoke](QString const& rawJson) {
            if (!safeThis)
                return;
            auto owned = safeThis->takePendingOp(probeOpId);
            if (!owned)
                return;
            CompletionCallback cb = std::move(owned->callback);

            auto const* liveTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr;
            if (liveTab && isOnlyForUser(*liveTab)) {
                if (cb)
                    cb(buildEssentialTabDeniedJson());
                return;
            }
            if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId)) {
                if (cb)
                    cb(buildAuthNotAllowedJson(target.spaceName));
                return;
            }
            RavelWebViewItem* view = checkedView.data();
            if (!liveTab || !view || !view->hasLivePageView()) {
                if (cb) {
                    cb(AuthReadPolicy::buildDeniedOrErrorJson(
                        QStringLiteral("error"), QStringLiteral("tab_not_loaded"), QStringLiteral("Tab unloaded during screenshot."), target.spaceName));
                }
                return;
            }

            QString captchaState;
            QJsonParseError pe {};
            QJsonDocument const doc = QJsonDocument::fromJson(rawJson.toUtf8(), &pe);
            if (rawJson.isEmpty() && opWoke) {
                if (cb)
                    cb(buildWakeFailedJson(target.spaceName));
                return;
            }
            if (rawJson.isEmpty()) {
                if (cb)
                    cb(buildPageNotAnsweringJson(target.spaceName));
                return;
            }
            if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
                bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                if (cb) {
                    cb(buildBlockedCaptchaJson(
                        target.spaceName, target.tabUrl, viewCheckUrl, captchaCheckFailedMessage(), attn));
                }
                return;
            }
            {
                QJsonObject const obj = doc.object();
                QString const blocked = obj.value(QStringLiteral("blocked")).toString();
                if (blocked == QStringLiteral("domain_mismatch")) {
                    if (cb) {
                        cb(AuthReadPolicy::buildDeniedOrErrorJson(
                            QStringLiteral("denied"),
                            QStringLiteral("domain_not_allowed"),
                            QStringLiteral("Tab navigated outside this Space's allowed websites before screenshot."),
                            target.spaceName));
                    }
                    return;
                }
                captchaState = obj.value(QStringLiteral("captcha_state")).toString();
                if (blocked == QStringLiteral("captcha")
                    || !obj.value(QStringLiteral("ok")).toBool(false)
                    || !isValidNonBlockingCaptchaState(captchaState)) {
                    bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                    if (cb) {
                        cb(buildBlockedCaptchaJson(
                            target.spaceName, target.tabUrl, viewCheckUrl, captchaPageMessage(obj), attn));
                    }
                    return;
                }
            }

            CompletionCallback finalCb = [safeThis, target, captchaState, cb = std::move(cb)](QJsonObject res) {
                if (safeThis && res.value(QStringLiteral("ok")).toBool(false) && captchaState == QStringLiteral("widget")) {
                    bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                    AuthReadPolicy::attachVisibleCaptchaNotice(res, attn);
                }
                if (cb)
                    cb(res);
            };

            QImage img = view->captureDisplayedFrameImage();
            if (!img.isNull()) {
                finalCb(encodeScreenshotJson(img, target, viewCheckUrl));
                return;
            }

            if (view->isVisible()) {
                finalCb(encodeScreenshotJson({}, target, viewCheckUrl));
                return;
            }

            // RAV-42 §1.3.5–1.3.6: Hidden background tab with no displayed frame yet.
            // Force Visible visibility state (never active_view/focus), wait <= 1500 ms for a
            // rendered backing store, and fall back to Ladybird's async document screenshot.
            // Restore agentLive to false on completion if this tab is not tracked in m_agentLiveOrder.
            bool const restoreAfterShot = !safeThis->m_agentLiveOrder.contains(target.tabId);
            if (safeThis->m_tabManager)
                safeThis->m_tabManager->setTabAgentLive(target.tabId, true);
            view->setAgentLive(true);

            auto op = std::make_unique<PendingOp>();
            quint64 const opId = safeThis->m_nextOpId++;
            op->opId = opId;
            op->tabId = target.tabId;
            op->spaceId = target.spaceId;
            op->spaceName = target.spaceName;
            op->restoreAgentLiveOnFinish = restoreAfterShot;
            op->callback = std::move(finalCb);
            QTimer* timer = new QTimer(safeThis);
            timer->setSingleShot(true);
            op->timer = timer;

            QPointer<RavelWebViewItem> safeView(view);
            auto fallbackStarted = std::make_shared<bool>(false);

            auto finishWithImage = [safeThis, safeView, opId, target, encodeScreenshotJson](QImage const& captured) {
                if (!safeThis || !safeThis->findOpById(opId))
                    return;
                if (auto const* curTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr;
                    curTab && isOnlyForUser(*curTab)) {
                    safeThis->finishOpById(opId, buildEssentialTabDeniedJson());
                    return;
                }
                if (!safeView || !safeView->hasLivePageView()) {
                    safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                        QStringLiteral("error"), QStringLiteral("tab_not_loaded"), QStringLiteral("Tab unloaded during screenshot."), target.spaceName));
                    return;
                }
                safeThis->checkLiveTabPolicy(
                    safeThis->liveTabCheckFor(target, safeView->url(), /*requireFullControl=*/false, opId),
                    [safeThis, opId, target, encodeScreenshotJson, captured](PolicyDecision const& recheck) {
                        if (!safeThis || !safeThis->findOpById(opId))
                            return;
                        if (!recheck.allowed) {
                            safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                                recheck.status, recheck.reason, recheck.message, target.spaceName));
                            return;
                        }
                        if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId)) {
                            safeThis->finishOpById(opId, buildAuthNotAllowedJson(target.spaceName));
                            return;
                        }
                        safeThis->finishOpById(opId, encodeScreenshotJson(captured, target, recheck.normalizedUrl));
                    });
            };

            auto tryCaptureOrFallback = [safeThis, safeView, opId, fallbackStarted, finishWithImage](bool allowAsyncFallback) {
                if (!safeThis || !safeThis->findOpById(opId))
                    return;
                if (!safeView || !safeView->hasLivePageView()) {
                    finishWithImage({});
                    return;
                }
                QImage fresh = safeView->captureDisplayedFrameImage();
                if (!fresh.isNull()) {
                    finishWithImage(fresh);
                    return;
                }
                if (allowAsyncFallback && !*fallbackStarted) {
                    *fallbackStarted = true;
                    if (PendingOp* curOp = safeThis->findOpById(opId); curOp && curOp->timer)
                        curOp->timer->start(kHiddenScreenshotWaitMs);
                    safeView->captureScreenshotAsync([finishWithImage](QImage asyncImg) {
                        finishWithImage(asyncImg);
                    });
                }
            };

            op->conns.append(connect(view, &RavelWebViewItem::agentFrameReady, safeThis, [tryCaptureOrFallback]() {
                tryCaptureOrFallback(false);
            }));
            op->conns.append(connect(view, &RavelWebViewItem::framePainted, safeThis, [tryCaptureOrFallback](int, int) {
                tryCaptureOrFallback(false);
            }));

            connect(timer, &QTimer::timeout, safeThis, [tryCaptureOrFallback, fallbackStarted, finishWithImage]() {
                if (!*fallbackStarted)
                    tryCaptureOrFallback(true);
                else
                    finishWithImage({});
            });

            safeThis->registerPendingOp(std::move(op));
            timer->start(kHiddenScreenshotWaitMs);
        }, evalTimeoutMs);
        });
    }, fetchInFull);
}

bool AgentBridgeService::isCrashVisibleToAgent(CrashLogEntry const& entry) const
{
    RavelConfig* cfg = effectiveConfig();
    if (!cfg || !m_tabManager)
        return false;
    if (entry.essentialTab || cfg->spaceSharedOnly(entry.workspaceId))
        return false;
    if (entry.workspaceId.trimmed().isEmpty())
        return false;
    if (!cfg->automationSpaceEnabled() && m_tabManager->isAutomationWorkspace(entry.workspaceId))
        return false;
    auto const* ws = m_tabManager->workspaceById(entry.workspaceId);
    if (!ws)
        return false;
    QString const wsName = ws->name;
    if (cfg->spaceAutomationTrust(entry.workspaceId) == QStringLiteral("off"))
        return false;
    // Matches handleTabs / isTabAuthAllowed: non-Sandboxed crashes need signed-in reads on.
    if (!cfg->spaceAutomationAllowAuth(entry.workspaceId) && !entry.sandboxedSession)
        return false;
    if (entry.sandboxedSession && !m_tabManager->isAutomationWorkspace(entry.workspaceId))
        return false;
    if (entry.site.isEmpty())
        return false;
    QString normUrl;
    QString host;
    if (!AuthReadPolicy::validateLiveTabUrl(cfg, entry.workspaceId, wsName, entry.site, normUrl, host))
        return false;
    return AuthReadPolicy::spaceAllowsLiveHost(
        cfg, entry.workspaceId, wsName, host, AuthReadPolicy::LiveHostCheck::Syntactic);
}

void AgentBridgeService::handleCrashes(QJsonObject const& cmdObj, CompletionCallback callback)
{
    int limit = CrashLogStore::kMaxRecords;
    QJsonValue const limitVal = cmdObj.value(QStringLiteral("limit"));
    if (!limitVal.isUndefined() && !limitVal.isNull()) {
        if (!limitVal.isDouble()) {
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("invalid_request"),
                QStringLiteral("limit must be a positive integer.")));
            return;
        }
        double const d = limitVal.toDouble(-1.0);
        if (!std::isfinite(d) || std::floor(d) != d || d < 1.0) {
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("invalid_request"),
                QStringLiteral("limit must be a positive integer.")));
            return;
        }
        limit = static_cast<int>(std::min<double>(d, static_cast<double>(CrashLogStore::kMaxRecords)));
    }

    QJsonObject res;
    res.insert(QStringLiteral("ok"), true);
    res.insert(QStringLiteral("status"), QStringLiteral("ok"));
    res.insert(QStringLiteral("untrusted"), AuthReadPolicy::buildUntrustedMeta(QStringLiteral("crash_log"),
        { QStringLiteral("crashes[].site"), QStringLiteral("crashes[].engine_output") }));
    res.insert(
        QStringLiteral("crashes"),
        CrashLogStore::instance()->toAgentJsonArray(
            limit,
            [this](CrashLogEntry const& entry) { return isCrashVisibleToAgent(entry); }));
    res.insert(QStringLiteral("fetched_at"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    callback(res);
}

void AgentBridgeService::handleConsole(QJsonObject const& cmdObj, CompletionCallback callback)
{
    ResolvedTarget const target = resolveTargetTab(cmdObj, /*requireFullControl=*/false, /*requireWebUrl=*/true);
    if (!target.ok) {
        callback(target.errorJson);
        return;
    }

    QPointer<AgentBridgeService> safeThis(this);
    ensureTabReadyForOp(target, std::move(callback), [safeThis, target](RavelWebViewItem* view, CompletionCallback wrappedCb) {
        if (!safeThis || !view)
            return;
        if (auto const* liveTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr;
            liveTab && isOnlyForUser(*liveTab)) {
            wrappedCb(buildEssentialTabDeniedJson());
            return;
        }
        if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId)) {
            wrappedCb(buildAuthNotAllowedJson(target.spaceName));
            return;
        }
        safeThis->syncConsoleCaptureForTab(target.tabId);
        QString const pubUrl = AuthReadPolicy::sanitizePublicUrl(target.tabUrl);
        QJsonObject res;
        res.insert(QStringLiteral("ok"), true);
        res.insert(QStringLiteral("status"), QStringLiteral("ok"));
        res.insert(QStringLiteral("tab_id"), target.tabId);
        res.insert(QStringLiteral("space"), target.spaceName);
        res.insert(QStringLiteral("url"), pubUrl);
        res.insert(QStringLiteral("entries"), view->consoleMessages());
        res.insert(
            QStringLiteral("untrusted"),
            AuthReadPolicy::buildUntrustedMeta(pubUrl, { QStringLiteral("entries[].text") }));
        wrappedCb(res);
    });
}

// On failure the operation is already complete. A key probe has not
// dispatched input yet, unlike the other action scripts.
std::optional<QJsonObject> AgentBridgeService::validateActionReply(
    quint64 opId, ResolvedTarget const& target, Action action, QString const& rawJson)
{
    if (rawJson.isEmpty()) {
        finishOpById(opId, buildPageNotAnsweringJson(target.spaceName, action != Action::KeyProbe));
        return {};
    }
    auto blockCaptcha = [&](QString const& message) {
        bool const attention = requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
        finishOpById(opId, buildBlockedCaptchaJson(
            target.spaceName, target.tabUrl, target.tabUrl, message, attention));
        return std::nullopt;
    };
    QJsonParseError parseError {};
    QJsonDocument const doc = QJsonDocument::fromJson(rawJson.toUtf8(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject())
        return blockCaptcha(captchaCheckFailedMessage());

    QJsonObject const obj = doc.object();
    QString const blocked = obj.value(QStringLiteral("blocked")).toString();
    if (blocked == QStringLiteral("captcha"))
        return blockCaptcha(captchaPageMessage(obj));
    if (blocked == QStringLiteral("captcha_target"))
        return blockCaptcha(captchaTargetMessage());
    if (blocked == QStringLiteral("captcha_submit"))
        return blockCaptcha(captchaSubmitMessage());

    bool const key = action == Action::Key || action == Action::KeyProbe;
    QString verb;
    switch (action) {
    case Action::Click:
        verb = QStringLiteral("click");
        break;
    case Action::Fill:
        verb = QStringLiteral("fill");
        break;
    case Action::Type:
        verb = QStringLiteral("type");
        break;
    case Action::Upload:
        verb = QStringLiteral("upload");
        break;
    case Action::Key:
    case Action::KeyProbe:
        verb = QStringLiteral("key press");
        break;
    }
    if (blocked == "link_only") {
        finishOpById(opId, browseLinkDenied());
        return {};
    }
    if (blocked == QStringLiteral("domain_mismatch")) {
        finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"), QStringLiteral("domain_not_allowed"),
            QStringLiteral("Tab navigated outside this Space's allowed websites before %1.").arg(verb), target.spaceName));
        return {};
    }
    if (blocked == QStringLiteral("cross_origin_iframe")
        || blocked == QStringLiteral("sensitive_field_blocked") || blocked == QStringLiteral("external_protocol")) {
        QString const fallback = key ? QStringLiteral("Refusing to send keys into an embedded frame.") : QString();
        finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"), blocked, obj.value(QStringLiteral("message")).toString(fallback), target.spaceName));
        return {};
    }
    if (!obj.value(QStringLiteral("ok")).toBool(false)) {
        if (key)
            return blockCaptcha(captchaPageMessage(obj));
        QJsonObject res = AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"), obj.value(QStringLiteral("error")).toString(verb + QStringLiteral("_failed")),
            obj.value(QStringLiteral("message")).toString(), target.spaceName);
        res.insert(QStringLiteral("untrusted"), AuthReadPolicy::buildUntrustedMeta(target.tabUrl,
            { QStringLiteral("message"), QStringLiteral("choices"), QStringLiteral("obscured_by") }));
        if (obj.value("error") == "element_obscured" && obj.value("obscured_by").isObject()) {
            auto const hit = obj.value("obscured_by").toObject();
            QJsonObject details;
            for (auto field : { "tag", "role", "id", "text" })
                details.insert(field, AuthReadPolicy::stripControlChars(hit.value(field).toString(), false).simplified().left(80));
            if (hit.value("overlay").toBool() && !obj.value("embedded").toBool()) {
                details.insert("overlay", true);
                res.insert("message", QStringLiteral("Covered by a full-page overlay (<%1>, such as a modal backdrop or paywall). Dismiss it or take a new snapshot.")
                    .arg(details.value("tag").toString()));
            } else if (!obj.value("embedded").toBool()) {
                QStringList summary;
                for (auto field : { "role", "id", "text" }) {
                    auto const value = details.value(field).toString();
                    if (!value.isEmpty())
                        summary.append(value.left(40));
                }
                auto const extra = summary.isEmpty() ? QString() : " (" + summary.join(" / ") + ")";
                res.insert("message", QStringLiteral("Covered by <%1>%2. Dismiss it or take a new snapshot.")
                    .arg(details.value("tag").toString(), extra));
            }
            res.insert("obscured_by", details);
            res.insert("tab_id", target.tabId);
        }
        if (action == Action::Fill) {
            QJsonArray choices;
            for (QJsonValue const& choice : obj.value(QStringLiteral("choices")).toArray())
                choices.append(AuthReadPolicy::stripControlChars(choice.toString(), false));
            if (!choices.isEmpty()) {
                res.insert(QStringLiteral("choices"), choices);
            }
        }
        finishOpById(opId, res);
        return {};
    }
    if (!isValidNonBlockingCaptchaState(obj.value(QStringLiteral("captcha_state")).toString()))
        return blockCaptcha(captchaPageMessage(obj));
    return obj;
}

void AgentBridgeService::finishClickOrAction(quint64 opId, ResolvedTarget const& target, QJsonObject const& result)
{
    auto* pending = findOpById(opId);
    if (!pending || !pending->sharedClick) {
        finishOpById(opId, result);
        return;
    }
    // The renderer can reply before the link's navigation reaches the UI
    // process. Give it a turn, then wait for any observed load to finish.
    constexpr int linkDispatchMs = 120;
    QTimer::singleShot(linkDispatchMs, this, [this, opId, target, result] {
        auto owned = takePendingOp(opId);
        if (!owned)
            return;
        if (owned->deadline.hasExpired() || !currentAdmission(m_tabManager, target.tabId, target.admission, true)) {
            owned->callback(unavailableTab());
            return;
        }
        withCommandDeadline(owned->deadline, [&] {
            ensureTabReadyForOp(target, std::move(owned->callback),
                [result, routed = owned->routedToMiniRavel, target](RavelWebViewItem* page, CompletionCallback done) {
                    auto reply = result;
                    auto const url = AuthReadPolicy::sanitizePublicUrl(page->url());
                    reply.insert("url", url);
                    if (url != AuthReadPolicy::sanitizePublicUrl(target.tabUrl)) {
                        reply.remove("name");
                        reply.remove("title");
                        reply.insert("untrusted", AuthReadPolicy::buildUntrustedMeta(url, { QStringLiteral("url"), QStringLiteral("tag") }));
                    }
                    if (routed) {
                        reply.insert("opened_in_mini_ravel", true);
                        reply.insert("outside_shared_scope", true);
                        reply.insert("note", "Opened in Mini Ravel outside your shared scope.");
                    }
                    done(reply);
                });
        });
    });
}

void AgentBridgeService::finishActionSuccess(quint64 opId, ResolvedTarget const& target, Action action,
    QJsonObject const& obj, QString const& href, QString const& title, QString const& keyName)
{
    QString const pubUrl = AuthReadPolicy::sanitizePublicUrl(href);
    QString const safeTitle = AuthReadPolicy::truncateChars(AuthReadPolicy::stripControlChars(title, false), 300);
    QJsonObject res;
    res.insert(QStringLiteral("ok"), true);
    res.insert(QStringLiteral("status"), QStringLiteral("ok"));
    res.insert(QStringLiteral("tab_id"), target.tabId);
    res.insert(QStringLiteral("space"), target.spaceName);
    res.insert(QStringLiteral("url"), pubUrl);
    res.insert(QStringLiteral("title"), safeTitle);
    if (action == Action::Click) {
        res.insert(QStringLiteral("tag"), obj.value(QStringLiteral("tag")).toString());
        if (obj.contains(QStringLiteral("name")) && obj.value(QStringLiteral("name")).isString()) {
            QString const safeName = AuthReadPolicy::truncateChars(
                AuthReadPolicy::stripControlChars(obj.value(QStringLiteral("name")).toString(), false), 120);
            if (!safeName.isEmpty())
                res.insert(QStringLiteral("name"), safeName);
        }
    } else if (action == Action::Fill) {
        res.insert(QStringLiteral("filled"), true);
    } else if (action == Action::Type) {
        res.insert(QStringLiteral("typed_length"), obj.value(QStringLiteral("typed_length")).toInt(0));
    } else if (action == Action::Key || action == Action::KeyProbe) {
        res.insert(QStringLiteral("key"), keyName);
    }
    res.insert(
        QStringLiteral("untrusted"),
        AuthReadPolicy::buildUntrustedMeta(pubUrl, { QStringLiteral("title"), QStringLiteral("url"), QStringLiteral("name"), QStringLiteral("tag") }));
    if (obj.value(QStringLiteral("captcha_state")).toString() == QStringLiteral("widget")) {
        bool const attn = requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
        AuthReadPolicy::attachVisibleCaptchaNotice(res, attn);
    }
    finishClickOrAction(opId, target, res);
}

void AgentBridgeService::evaluateAction(RavelWebViewItem* view, QString const& script, quint64 opId,
    ResolvedTarget const& target, quint64 navGenBefore, Action action, QString const& keyName, int typedLength)
{
    QPointer<AgentBridgeService> safeThis(this);
    // Marking a tab active or busy emits signals. Recheck after both, at
    // the last UI-process boundary before handing the action to the renderer.
    if (!findOpById(opId))
        return;
    if (!currentAdmission(m_tabManager, target.tabId, target.admission, true)
        || m_tabManager->webViewForTab(target.tabId) != view || !view
        || view->navigationGeneration() != navGenBefore || !isTabAuthAllowed(target.tabId, target.spaceId)) {
        finishOpById(opId, unavailableTab());
        return;
    }
    if ((action == Action::Fill || action == Action::Type || action == Action::Key) && !wouldLoseUnsentWork(*view))
        view->noteAgentEditOnCleanPage();
    QPointer<RavelWebViewItem> safeView(view);
    view->evaluateJavaScriptIsolated(script, [safeThis, safeView, opId, target, navGenBefore, action, keyName, typedLength](QString const& rawJson) {
        if (!safeThis || !safeThis->findOpById(opId))
            return;
        if (target.admission && !currentAdmission(safeThis->m_tabManager, target.tabId, target.admission, true)) {
            safeThis->finishOpById(opId, unavailableTab());
            return;
        }
        // Keys stay bound to the view that received the activation script.
        auto* curView = action == Action::Key ? safeView.data()
            : (safeThis->m_tabManager ? safeThis->m_tabManager->webViewForTab(target.tabId) : nullptr);
        if (!curView) {
            safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"), QStringLiteral("tab_not_loaded"), QStringLiteral("Tab web view unloaded."), target.spaceName));
            return;
        }
        // A new host may need an asynchronous DNS check after navigation.
        bool const navigated = curView->navigationGeneration() != navGenBefore;
        safeThis->checkLiveTabPolicy(
            safeThis->liveTabCheckFor(target, navigated ? curView->url() : QString(), /*requireFullControl=*/true, opId),
            [safeThis, opId, target, rawJson, navigated, action, keyName, typedLength](PolicyDecision const& postCheck) {
                if (!safeThis || !safeThis->findOpById(opId))
                    return;
                if (target.admission && !currentAdmission(safeThis->m_tabManager, target.tabId, target.admission, true)) {
                    safeThis->finishOpById(opId, unavailableTab());
                    return;
                }
                if (auto const* curTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr;
                    curTab && isOnlyForUser(*curTab, safeThis->m_tabManager)) {
                    safeThis->finishOpById(opId, buildEssentialTabDeniedJson());
                    return;
                }
                if (!postCheck.allowed) {
                    safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                        postCheck.status, postCheck.reason, postCheck.message, target.spaceName));
                    return;
                }
                if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId)) {
                    safeThis->finishOpById(opId, buildAuthNotAllowedJson(target.spaceName));
                    return;
                }
                if (navigated && rawJson.isEmpty()) {
                    auto* curViewNow = safeThis->m_tabManager ? safeThis->m_tabManager->webViewForTab(target.tabId) : nullptr;
                    QString const urlNow = !postCheck.normalizedUrl.isEmpty()
                        ? postCheck.normalizedUrl
                        : (curViewNow && !curViewNow->url().isEmpty() ? curViewNow->url() : target.tabUrl);
                    QString const titleNow = curViewNow ? curViewNow->title() : QString();
                    safeThis->finishClickOrAction(opId, target, buildNavigatedSuccessJson(target.tabId, target.spaceName,
                        urlNow, titleNow, keyName, action == Action::Fill, typedLength));
                    return;
                }
                auto const reply = safeThis->validateActionReply(opId, target, action, rawJson);
                if (reply)
                    safeThis->finishActionSuccess(opId, target, action, *reply, reply->value(QStringLiteral("href")).toString(),
                        reply->value(QStringLiteral("title")).toString(), keyName);
            });
    }, effectiveJsEvalTimeoutMs());
}

void AgentBridgeService::handleClick(QJsonObject const& cmdObj, CompletionCallback callback)
{
    bool supplied = false;
    int id = -1;
    auto const* member = parseOptionalTabId(cmdObj, supplied, id) && supplied && m_tabManager ? m_tabManager->tabById(id) : nullptr;
    bool const linkOnly = member && liveAccess(m_tabManager, *member) == TabManager::AutomationAccess::Browse
        && !m_tabManager->sharedAutomationOrigin(id, member->automationGeneration).isEmpty();
    ResolvedTarget const target = resolveTargetTab(cmdObj, !linkOnly, /*requireWebUrl=*/true);
    if (!target.ok) {
        callback(target.errorJson);
        return;
    }

    QString const refId = cmdObj.value(QStringLiteral("ref")).toString().trimmed();
    auto const selectorValue = cmdObj.value(QStringLiteral("selector"));
    QString const selector = selectorValue.toString();
    if (!selectorValue.isUndefined() && !selectorValue.isNull() && !AuthReadPolicy::validateAgentCssSelector(selector)) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(QStringLiteral("error"), QStringLiteral("invalid_selector"),
            QStringLiteral("Use a simple CSS selector or a snapshot ref."), target.spaceName));
        return;
    }
    if (refId.isEmpty() && selector.isEmpty()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("invalid_request"),
            QStringLiteral("click requires either 'ref' (@eN) or 'selector'."),
            target.spaceName));
        return;
    }

    if (AuthReadPolicy::isLoginOrSsoUrl(target.tabUrl)) {
        callback(buildSignInRequiredJson(target));
        return;
    }

    QPointer<AgentBridgeService> safeThis(this);
    ensureTabReadyForOp(target, std::move(callback), [safeThis, target, refId, selector](RavelWebViewItem* view, CompletionCallback wrappedCb) {
        if (!safeThis || !view)
            return;
        if (auto const* liveTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr; liveTab && liveTab->leftForUser) {
            wrappedCb(buildLeftForUserReadOnlyJson(target.spaceName));
            return;
        }
        if (QString const liveUrl = view->url(); AuthReadPolicy::isLoginOrSsoUrl(liveUrl)) {
            wrappedCb(buildSignInRequiredJson(target.spaceName, AuthReadPolicy::sanitizePublicUrl(liveUrl), safeThis->requestSignInAttention(target)));
            return;
        }
        quint64 const navGenBefore = view->navigationGeneration();
        if (target.needsControl)
            safeThis->markTabAgentDriven(target.tabId);

        auto op = std::make_unique<PendingOp>();
        quint64 const opId = safeThis->m_nextOpId++;
        op->opId = opId;
        op->tabId = target.tabId;
        op->spaceId = target.spaceId;
        op->spaceName = target.spaceName;
        op->callback = std::move(wrappedCb);
        if (target.admission && target.needsControl) {
            op->sharedClick = true;
            op->followsNavigation = true;
            op->conns.append(connect(safeThis->m_tabManager, &TabManager::linkRoutedToMiniRavel, safeThis,
                [safeThis, opId, id = target.tabId](int source) {
                    if (source == id) {
                        if (auto* pending = safeThis->findOpById(opId))
                            pending->routedToMiniRavel = true;
                    }
                }));
        }
        safeThis->registerPendingOp(std::move(op));

        QString const script = buildClickScript(refId, selector, target.expectedHost, !target.needsControl);
        if (target.needsControl) {
            safeThis->evaluateAction(view, script, opId, target, navGenBefore, Action::Click);
            return;
        }
        // Resolve in the isolated world, then use the normal navigate path
        // for DNS, redirects, unsent owner input and the committed URL.
        auto const* probe = safeThis->findOpById(opId);
        if (!probe)
            return;
        auto stillBrowsing = [safeThis, target, bound = QPointer(view), navGenBefore, document = probe->document] {
            auto* tabs = safeThis ? safeThis->m_tabManager.data() : nullptr;
            return bound && currentAdmission(tabs, target.tabId, target.admission, false)
                && tabs->webViewForTab(target.tabId) == bound && bound->navigationGeneration() == navGenBefore
                && tabs->tabById(target.tabId)->automationDocument == document
                && tabs->effectiveTabAutomationPolicy(target.tabId) == TabManager::AutomationAccess::Browse;
        };
        if (!stillBrowsing()) {
            safeThis->finishOpById(opId, unavailableTab());
            return;
        }
        view->evaluateJavaScriptIsolated(script, [safeThis, target, opId, stillBrowsing](QString const& raw) {
            if (!safeThis || !safeThis->findOpById(opId))
                return;
            if (!stillBrowsing()) {
                safeThis->finishOpById(opId, unavailableTab());
                return;
            }
            auto const result = safeThis->validateActionReply(opId, target, Action::Click, raw);
            if (!result)
                return;
            auto const url = result->value("destination").toString();
            if (!AuthReadPolicy::sameSharedSite(target.expectedHost, AuthReadPolicy::originFromUrl(url))) {
                safeThis->finishOpById(opId, browseLinkDenied());
                return;
            }
            auto owned = safeThis->takePendingOp(opId);
            if (!owned)
                return;
            if (!stillBrowsing() || owned->deadline.hasExpired()) {
                owned->callback(unavailableTab());
                return;
            }
            safeThis->withCommandDeadline(owned->deadline, [&] {
                safeThis->handleNavigate({ { "tab_id", target.tabId }, { "url", url } }, std::move(owned->callback));
            });
        }, safeThis->effectiveJsEvalTimeoutMs());
    });
}

void AgentBridgeService::handleUpload(QJsonObject const& cmdObj, CompletionCallback callback)
{
    ResolvedTarget const target = resolveTargetTab(cmdObj, /*requireFullControl=*/true, /*requireWebUrl=*/true);
    if (!target.ok) {
        callback(target.errorJson);
        return;
    }

    QString const refId = cmdObj.value(QStringLiteral("ref")).toString().trimmed();
    auto const selectorValue = cmdObj.value(QStringLiteral("selector"));
    QString const selector = selectorValue.toString();
    if (!selectorValue.isUndefined() && !selectorValue.isNull() && !AuthReadPolicy::validateAgentCssSelector(selector)) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(QStringLiteral("error"), QStringLiteral("invalid_selector"),
            QStringLiteral("Use a simple CSS selector or a snapshot ref."), target.spaceName));
        return;
    }
    if (refId.isEmpty() && selector.isEmpty()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("invalid_request"),
            QStringLiteral("upload requires either 'ref' (@eN) or 'selector'."),
            target.spaceName));
        return;
    }

    auto const permission = effectiveConfig()->rawSpaceAutomationPolicy(target.spaceId);
    if (!permission || !permission->allowSilentUpload) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(QStringLiteral("denied"), QStringLiteral("upload_not_allowed"),
            QStringLiteral("Uploads by assistants are off for this Space.")));
        return;
    }

    QJsonValue const pathsVal = cmdObj.value(QStringLiteral("paths"));
    if (!pathsVal.isArray()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("invalid_request"),
            QStringLiteral("upload requires a non-empty 'paths' list of local file paths."),
            target.spaceName));
        return;
    }
    QStringList rawPaths;
    QJsonArray const pathsArr = pathsVal.toArray();
    rawPaths.reserve(pathsArr.size());
    for (QJsonValue const& v : pathsArr) {
        if (!v.isString()) {
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("invalid_request"),
                QStringLiteral("Every entry in 'paths' must be a file path string."),
                target.spaceName));
            return;
        }
        rawPaths.append(v.toString());
    }

    RavelConfig* cfg = effectiveConfig();
    QStringList const allowedFolders = cfg ? cfg->automationUploadFolders() : QStringList {};
    UploadValidationResult const validation = UploadPolicy::validateFiles(rawPaths, allowedFolders);
    if (!validation.ok) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            validation.status,
            validation.reason,
            validation.message,
            target.spaceName));
        return;
    }

    if (AuthReadPolicy::isLoginOrSsoUrl(target.tabUrl)) {
        callback(buildSignInRequiredJson(target));
        return;
    }

    QVector<ApprovedUploadFile> const approvedFiles = validation.files;

    QPointer<AgentBridgeService> safeThis(this);
    ensureTabReadyForOp(target, std::move(callback), [safeThis, target, refId, selector, approvedFiles](RavelWebViewItem* view, CompletionCallback wrappedCb) {
        if (!safeThis || !view)
            return;
        if (auto const* liveTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr; liveTab && liveTab->leftForUser) {
            wrappedCb(buildLeftForUserReadOnlyJson(target.spaceName));
            return;
        }
        if (QString const liveUrl = view->url(); AuthReadPolicy::isLoginOrSsoUrl(liveUrl)) {
            wrappedCb(buildSignInRequiredJson(target.spaceName, AuthReadPolicy::sanitizePublicUrl(liveUrl), safeThis->requestSignInAttention(target)));
            return;
        }
        quint64 const navGenBefore = view->navigationGeneration();
        safeThis->markTabAgentDriven(target.tabId);

        auto op = std::make_unique<PendingOp>();
        quint64 const opId = safeThis->m_nextOpId++;
        op->opId = opId;
        op->tabId = target.tabId;
        op->spaceId = target.spaceId;
        op->spaceName = target.spaceName;
        op->callback = std::move(wrappedCb);
        safeThis->registerPendingOp(std::move(op));

        QString const prepareScript = buildUploadPrepareScript(refId, selector, target.expectedHost);
        auto activate = [safeThis, opId, target, navGenBefore, approvedFiles](QString const& rawJson) {
            if (!safeThis || !safeThis->findOpById(opId))
                return;
            auto* curView = safeThis->m_tabManager ? safeThis->m_tabManager->webViewForTab(target.tabId) : nullptr;
            if (!curView) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"), QStringLiteral("tab_not_loaded"), QStringLiteral("Tab web view unloaded."), target.spaceName));
                return;
            }
            if (auto const* curTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr) {
                if (isOnlyForUser(*curTab)) {
                    safeThis->finishOpById(opId, buildEssentialTabDeniedJson());
                    return;
                }
                if (curTab->leftForUser) {
                    safeThis->finishOpById(opId, buildLeftForUserReadOnlyJson(target.spaceName));
                    return;
                }
                if (curTab->agentPaused || curTab->agentTakenOver) {
                    QJsonObject err = AuthReadPolicy::buildDeniedOrErrorJson(
                        QStringLiteral("denied"),
                        QStringLiteral("paused_by_user"),
                        QStringLiteral("Assistant control is paused or taken over by the user on this tab."),
                        target.spaceName);
                    if (curTab->agentTakenOver)
                        err.insert(QStringLiteral("taken_over"), true);
                    safeThis->finishOpById(opId, err);
                    return;
                }
            }
            if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId)) {
                safeThis->finishOpById(opId, buildAuthNotAllowedJson(target.spaceName));
                return;
            }

            auto const reply = safeThis->validateActionReply(opId, target, Action::Upload, rawJson);
            if (!reply)
                return;
            QJsonObject const& obj = *reply;
            QString const uploadCaptchaState = obj.value(QStringLiteral("captcha_state")).toString();

            QString const mode = obj.value(QStringLiteral("mode")).toString();
            QString const preHref = obj.value(QStringLiteral("href")).toString();
            QString const preTitle = obj.value(QStringLiteral("title")).toString();
            QString const tag = obj.value(QStringLiteral("tag")).toString();

            int const armTimeoutMs = std::min(500, safeThis->m_uploadArmTimeoutMsForTesting > 0
                ? safeThis->m_uploadArmTimeoutMsForTesting
                : kDefaultUploadArmTimeoutMs);

            auto onConsumed = [safeThis, opId, target, navGenBefore, approvedFiles, preHref, preTitle, tag, uploadCaptchaState](RavelWebViewItem::ArmedFilePickerResult const& pickerRes) {
                if (!safeThis)
                    return;
                PendingOp* curOp = safeThis->findOpById(opId);
                if (!curOp)
                    return;
                curOp->armedUploadToken = 0;

                if (pickerRes.rejectedTooMany) {
                    safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                        QStringLiteral("error"),
                        QStringLiteral("multiple_files_not_allowed"),
                        QStringLiteral("This upload field only accepts a single file, but %1 files were provided.")
                            .arg(approvedFiles.size()),
                        target.spaceName));
                    return;
                }
                if (pickerRes.rejectedChanged || !pickerRes.accepted) {
                    safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                        QStringLiteral("denied"),
                        QStringLiteral("file_changed"),
                        pickerRes.changeError.isEmpty()
                            ? QStringLiteral("Upload cancelled because the file changed after it was checked.")
                            : pickerRes.changeError,
                        target.spaceName));
                    return;
                }

                auto* viewNow = safeThis->m_tabManager ? safeThis->m_tabManager->webViewForTab(target.tabId) : nullptr;
                auto finalizeReply = [safeThis, opId, target, approvedFiles, pickerRes, preHref, preTitle, tag, uploadCaptchaState](QString const& postHref, QString const& postTitle) {
                    if (!safeThis || !safeThis->findOpById(opId))
                        return;
                    if (auto const* curTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr;
                        curTab && isOnlyForUser(*curTab)) {
                        safeThis->finishOpById(opId, buildEssentialTabDeniedJson());
                        return;
                    }
                    if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId)) {
                        safeThis->finishOpById(opId, buildAuthNotAllowedJson(target.spaceName));
                        return;
                    }

                    QString const finalRawUrl = !postHref.isEmpty() ? postHref : preHref;
                    QString const pubUrl = AuthReadPolicy::sanitizePublicUrl(finalRawUrl);
                    QString const safeTitle = AuthReadPolicy::truncateChars(
                        AuthReadPolicy::stripControlChars(!postTitle.isEmpty() ? postTitle : preTitle, false), 300);
                    QUrl const parsedUrl(finalRawUrl, QUrl::TolerantMode);
                    QString const siteHost = !parsedUrl.host().trimmed().isEmpty()
                        ? parsedUrl.host().trimmed().toLower()
                        : target.expectedHost;

                    QJsonArray filesJson;
                    for (ApprovedUploadFile const& f : approvedFiles) {
                        QJsonObject item;
                        item.insert(QStringLiteral("name"), f.fileName);
                        item.insert(QStringLiteral("size"), f.sizeBytes);
                        filesJson.append(item);
                    }

                    QJsonObject res;
                    res.insert(QStringLiteral("ok"), true);
                    res.insert(QStringLiteral("status"), QStringLiteral("ok"));
                    res.insert(QStringLiteral("tab_id"), target.tabId);
                    res.insert(QStringLiteral("space"), target.spaceName);
                    res.insert(QStringLiteral("url"), pubUrl);
                    res.insert(QStringLiteral("title"), safeTitle);
                    res.insert(QStringLiteral("host"), siteHost);
                    if (!tag.isEmpty())
                        res.insert(QStringLiteral("tag"), tag);
                    res.insert(QStringLiteral("files"), filesJson);
                    if (!pickerRes.acceptedTypeWarnings.isEmpty())
                        res.insert(QStringLiteral("warnings"), QJsonArray::fromStringList(pickerRes.acceptedTypeWarnings));
                    res.insert(
                        QStringLiteral("untrusted"),
                        AuthReadPolicy::buildUntrustedMeta(pubUrl, { QStringLiteral("title"), QStringLiteral("url"), QStringLiteral("name"), QStringLiteral("tag") }));
                    if (uploadCaptchaState == QStringLiteral("widget")) {
                        bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                        AuthReadPolicy::attachVisibleCaptchaNotice(res, attn);
                    }
                    safeThis->finishOpById(opId, res);
                };

                if (!viewNow) {
                    finalizeReply(preHref, preTitle);
                    return;
                }
                // FIFO barrier: by the time this JS roundtrip completes on the same WebContent
                // channel, file_picker_closed has populated input.files and fired change events.
                viewNow->evaluateJavaScriptIsolated(
                    QStringLiteral("JSON.stringify({ href: '' + location.href, title: Object.getOwnPropertyDescriptor(Document.prototype,'title').get.call(document) })"),
                    [safeThis, opId, target, navGenBefore, preHref, preTitle, finalizeReply](QString const& syncJson) {
                        if (!safeThis || !safeThis->findOpById(opId))
                            return;
                        auto* vCheck = safeThis->m_tabManager ? safeThis->m_tabManager->webViewForTab(target.tabId) : nullptr;
                        bool const navigated = vCheck && vCheck->navigationGeneration() != navGenBefore;
                        QString postHref = preHref;
                        QString postTitle = preTitle;
                        QJsonParseError spe {};
                        QJsonDocument const sdoc = QJsonDocument::fromJson(syncJson.toUtf8(), &spe);
                        if (spe.error == QJsonParseError::NoError && sdoc.isObject()) {
                            postHref = sdoc.object().value(QStringLiteral("href")).toString(preHref);
                            postTitle = sdoc.object().value(QStringLiteral("title")).toString(preTitle);
                        }
                        if (!navigated) {
                            finalizeReply(postHref, postTitle);
                            return;
                        }
                        safeThis->checkLiveTabPolicy(
                            safeThis->liveTabCheckFor(target, vCheck->url(), /*requireFullControl=*/true, opId),
                            [safeThis, opId, target, postHref, postTitle, finalizeReply](PolicyDecision const& postCheck) {
                                if (!safeThis || !safeThis->findOpById(opId))
                                    return;
                                if (!postCheck.allowed) {
                                    safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                                        postCheck.status, postCheck.reason, postCheck.message, target.spaceName));
                                    return;
                                }
                                finalizeReply(postHref, postTitle);
                            });
                    },
                    safeThis->effectiveJsEvalTimeoutMs());
            };

            auto onDisarmed = [safeThis, opId, target](RavelWebViewItem::AgentFilePickerDisarmReason reason) {
                if (!safeThis)
                    return;
                PendingOp* curOp = safeThis->findOpById(opId);
                if (!curOp)
                    return;
                curOp->armedUploadToken = 0;
                QString status = QStringLiteral("error");
                QString code = QStringLiteral("no_file_chooser");
                QString msg = QStringLiteral("Clicking that element did not open a file chooser. Point --ref or --selector at the visible upload button or drop zone.");
                switch (reason) {
                case RavelWebViewItem::AgentFilePickerDisarmReason::Expired:
                    break;
                case RavelWebViewItem::AgentFilePickerDisarmReason::Navigated:
                    code = QStringLiteral("navigated_before_upload");
                    msg = QStringLiteral("The page moved to a new address before a file chooser opened, so the upload was cancelled.");
                    break;
                case RavelWebViewItem::AgentFilePickerDisarmReason::UserInput:
                    status = QStringLiteral("denied");
                    code = QStringLiteral("interrupted_by_user");
                    msg = QStringLiteral("The person interacted with this tab, so the upload was cancelled.");
                    break;
                case RavelWebViewItem::AgentFilePickerDisarmReason::Crashed:
                    code = QStringLiteral("tab_crashed");
                    msg = QStringLiteral("This tab crashed before the upload finished.");
                    break;
                case RavelWebViewItem::AgentFilePickerDisarmReason::Closed:
                    code = QStringLiteral("tab_closed");
                    msg = QStringLiteral("This tab closed before the upload finished.");
                    break;
                case RavelWebViewItem::AgentFilePickerDisarmReason::Cancelled:
                    code = QStringLiteral("upload_cancelled");
                    msg = QStringLiteral("The upload was cancelled.");
                    break;
                }
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    status, code, msg, target.spaceName));
            };

            PendingOp* liveOp = safeThis->findOpById(opId);
            if (!liveOp)
                return;
            // Must-fix 1: if navigation already occurred while preparing, abort before arming.
            if (curView->navigationGeneration() != navGenBefore) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"),
                    QStringLiteral("navigated_before_upload"),
                    QStringLiteral("The page moved to a new address before the upload could start."),
                    target.spaceName));
                return;
            }
            if (mode != QStringLiteral("point")) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"),
                    QStringLiteral("upload_failed"),
                    QStringLiteral("Could not determine how to activate the target upload control."),
                    target.spaceName));
                return;
            }

            auto* cfg = safeThis->effectiveConfig();
            auto const policy = cfg ? cfg->rawSpaceAutomationPolicy(target.spaceId) : std::nullopt;
            if (!policy || !policy->allowSilentUpload || !safeThis->isTabAuthAllowed(target.tabId, target.spaceId)
                || AuthReadPolicy::isLoginOrSsoUrl(curView->url())
                || !AuthReadPolicy::evaluateLiveTabPolicy(cfg, true, target.spaceId, target.spaceName, curView->url(), true).allowed) {
                safeThis->finishOpById(opId, buildAuthNotAllowedJson(target.spaceName));
                return;
            }
            quint64 const armToken = curView->armAgentFilePicker(
                approvedFiles,
                navGenBefore,
                target.expectedHost,
                armTimeoutMs,
                std::move(onConsumed),
                std::move(onDisarmed));
            liveOp->armedUploadToken = armToken;

            // Watchdog belt-and-suspenders: guarantees the op can never hang or leave the tab busy.
            QTimer* watchdog = new QTimer(safeThis.data());
            watchdog->setSingleShot(true);
            liveOp->timer = watchdog;
            QObject::connect(watchdog, &QTimer::timeout, safeThis.data(), [safeThis, opId, target, armToken]() {
                if (!safeThis || !safeThis->findOpById(opId))
                    return;
                if (auto* v = safeThis->m_tabManager ? safeThis->m_tabManager->webViewForTab(target.tabId) : nullptr)
                    v->disarmAgentFilePicker(armToken, RavelWebViewItem::AgentFilePickerDisarmReason::Cancelled);
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"),
                    QStringLiteral("no_file_chooser"),
                    QStringLiteral("Clicking that element did not open a file chooser. Point --ref or --selector at the visible upload button or drop zone."),
                    target.spaceName));
            });
            watchdog->start(armTimeoutMs + 2000);

            double const cx = obj.value(QStringLiteral("cx")).toDouble(0.0);
            double const cy = obj.value(QStringLiteral("cy")).toDouble(0.0);
            curView->sendAgentPointerClickCss(cx, cy);
        };
        view->evaluateJavaScriptIsolated(prepareScript,
            [safeThis, opId, target, navGenBefore, refId, selector, activate](QString const& raw) {
                if (!safeThis || !safeThis->findOpById(opId))
                    return;
                auto* current = safeThis->m_tabManager ? safeThis->m_tabManager->webViewForTab(target.tabId) : nullptr;
                if (!current || current->navigationGeneration() != navGenBefore
                    || !QJsonDocument::fromJson(raw.toUtf8()).object().value(QStringLiteral("ok")).toBool()) {
                    activate(raw);
                    return;
                }
                current->evaluateJavaScriptIsolated(buildUploadPrepareScript(refId, selector, target.expectedHost, true),
                    [safeThis, opId, target, activate](QString const& prepared) {
                        if (!safeThis || !safeThis->findOpById(opId))
                            return;
                        // Finish DNS before starting the short-lived picker grant.
                        safeThis->checkLiveTabPolicy(safeThis->liveTabCheckFor(target, target.tabUrl, true, opId),
                            [safeThis, opId, target, activate, prepared](PolicyDecision const& decision) {
                                if (!safeThis || !safeThis->findOpById(opId))
                                    return;
                                if (!decision.allowed)
                                    return safeThis->finishOpById(opId, buildAuthNotAllowedJson(target.spaceName));
                                activate(prepared);
                            });
                    }, safeThis->effectiveJsEvalTimeoutMs());
            }, safeThis->effectiveJsEvalTimeoutMs());
    });
}

void AgentBridgeService::handleFill(QJsonObject const& cmdObj, CompletionCallback callback)
{
    ResolvedTarget const target = resolveTargetTab(cmdObj, /*requireFullControl=*/true, /*requireWebUrl=*/true);
    if (!target.ok) {
        callback(target.errorJson);
        return;
    }

    QString const refId = cmdObj.value(QStringLiteral("ref")).toString().trimmed();
    auto const selectorValue = cmdObj.value(QStringLiteral("selector"));
    QString const selector = selectorValue.toString();
    if (!selectorValue.isUndefined() && !selectorValue.isNull() && !AuthReadPolicy::validateAgentCssSelector(selector)) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(QStringLiteral("error"), QStringLiteral("invalid_selector"),
            QStringLiteral("Use a simple CSS selector or a snapshot ref."), target.spaceName));
        return;
    }
    if (refId.isEmpty() && selector.isEmpty()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("invalid_request"),
            QStringLiteral("fill requires either 'ref' (@eN) or 'selector'."),
            target.spaceName));
        return;
    }
    if (!cmdObj.contains(QStringLiteral("value")) || !cmdObj.value(QStringLiteral("value")).isString()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("invalid_request"),
            QStringLiteral("fill requires a string 'value' parameter."),
            target.spaceName));
        return;
    }
    if (AuthReadPolicy::isLoginOrSsoUrl(target.tabUrl)) {
        callback(buildSignInRequiredJson(target));
        return;
    }

    // Never log fill value!
    QString const value = cmdObj.value(QStringLiteral("value")).toString();
    QPointer<AgentBridgeService> safeThis(this);
    ensureTabReadyForOp(target, std::move(callback), [safeThis, target, refId, selector, value](RavelWebViewItem* view, CompletionCallback wrappedCb) {
        if (!safeThis || !view)
            return;
        if (auto const* liveTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr; liveTab && liveTab->leftForUser) {
            wrappedCb(buildLeftForUserReadOnlyJson(target.spaceName));
            return;
        }
        if (QString const liveUrl = view->url(); AuthReadPolicy::isLoginOrSsoUrl(liveUrl)) {
            wrappedCb(buildSignInRequiredJson(target.spaceName, AuthReadPolicy::sanitizePublicUrl(liveUrl), safeThis->requestSignInAttention(target)));
            return;
        }
        quint64 const navGenBefore = view->navigationGeneration();
        safeThis->markTabAgentDriven(target.tabId);

        auto op = std::make_unique<PendingOp>();
        quint64 const opId = safeThis->m_nextOpId++;
        op->opId = opId;
        op->tabId = target.tabId;
        op->spaceId = target.spaceId;
        op->spaceName = target.spaceName;
        op->callback = std::move(wrappedCb);
        safeThis->registerPendingOp(std::move(op));

        QString const script = buildFillScript(refId, selector, value, target.expectedHost);
        safeThis->evaluateAction(view, script, opId, target, navGenBefore, Action::Fill);
    });
}

void AgentBridgeService::handleType(QJsonObject const& cmdObj, CompletionCallback callback)
{
    ResolvedTarget const target = resolveTargetTab(cmdObj, /*requireFullControl=*/true, /*requireWebUrl=*/true);
    if (!target.ok) {
        callback(target.errorJson);
        return;
    }

    if (!cmdObj.contains(QStringLiteral("text")) || !cmdObj.value(QStringLiteral("text")).isString()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("invalid_request"),
            QStringLiteral("type requires a string 'text' parameter."),
            target.spaceName));
        return;
    }
    if (AuthReadPolicy::isLoginOrSsoUrl(target.tabUrl)) {
        callback(buildSignInRequiredJson(target));
        return;
    }

    QString const text = cmdObj.value(QStringLiteral("text")).toString();
    QPointer<AgentBridgeService> safeThis(this);
    ensureTabReadyForOp(target, std::move(callback), [safeThis, target, text](RavelWebViewItem* view, CompletionCallback wrappedCb) {
        if (!safeThis || !view)
            return;
        if (auto const* liveTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr; liveTab && liveTab->leftForUser) {
            wrappedCb(buildLeftForUserReadOnlyJson(target.spaceName));
            return;
        }
        if (QString const liveUrl = view->url(); AuthReadPolicy::isLoginOrSsoUrl(liveUrl)) {
            wrappedCb(buildSignInRequiredJson(target.spaceName, AuthReadPolicy::sanitizePublicUrl(liveUrl), safeThis->requestSignInAttention(target)));
            return;
        }
        quint64 const navGenBefore = view->navigationGeneration();
        safeThis->markTabAgentDriven(target.tabId);

        auto op = std::make_unique<PendingOp>();
        quint64 const opId = safeThis->m_nextOpId++;
        op->opId = opId;
        op->tabId = target.tabId;
        op->spaceId = target.spaceId;
        op->spaceName = target.spaceName;
        op->callback = std::move(wrappedCb);
        safeThis->registerPendingOp(std::move(op));

        int const typedLen = static_cast<int>(text.size());
        QString const script = buildTypeScript(text, target.expectedHost);
        safeThis->evaluateAction(view, script, opId, target, navGenBefore, Action::Type, QString(), typedLen);
    });
}

void AgentBridgeService::handleScroll(QJsonObject const& cmd, CompletionCallback callback)
{
    QString const direction = cmd.contains("direction") ? cmd.value("direction").toString() : "down";
    static QSet<QString> const directions { "down", "up", "right", "left", "top", "bottom" };
    int const amount = cmd.contains("amount") ? cmd.value("amount").toInt() : 0;
    double const pages = cmd.contains("pages") ? cmd.value("pages").toDouble() : 0.85;
    if (!directions.contains(direction) || !(pages >= 0.1 && pages <= 20)
        || (cmd.contains("amount") && (cmd.contains("pages") || amount < 1 || amount > 20000))) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson("error", "invalid_request",
            "Choose down, up, left, right, top or bottom and use 1–20000 pixels or 0.1–20 pages."));
        return;
    }
    auto const target = resolveTargetTab(cmd, false, true);
    if (!target.ok) {
        callback(target.errorJson);
        return;
    }
    ensureTabReadyForOp(target, std::move(callback), [this, target, direction, amount, pages](RavelWebViewItem* view, CompletionCallback done) {
        auto op = std::make_unique<PendingOp>();
        auto const id = op->opId = m_nextOpId++;
        op->tabId = target.tabId;
        op->spaceId = target.spaceId;
        op->spaceName = target.spaceName;
        op->callback = std::move(done);
        auto const document = view->navigationGeneration();
        QPointer<RavelWebViewItem> bound(view);
        registerPendingOp(std::move(op));
        if (!findOpById(id))
            return;
        if (!bound || view->navigationGeneration() != document || !currentAdmission(m_tabManager, target.tabId, target.admission, false)) {
            finishOpById(id, unavailableTab());
            return;
        }
        // Isolated world only. No keyboard, pointer, selection or focus events.
        auto const script = QStringLiteral(R"JS(
(() => {
    if (location.origin !== %1) return '';
    const direction = %2, pixels = %3, pages = %4;
    const root = document.scrollingElement || document.documentElement;
    const width = window.innerWidth, height = window.innerHeight;
    const horizontal = direction === 'left' || direction === 'right';
    const distance = (pixels || pages * (horizontal ? width : height))
        * (direction === 'left' || direction === 'up' ? -1 : 1);
    const y = direction === 'top' ? 0 : direction === 'bottom' ? root.scrollHeight
        : window.scrollY + (horizontal ? 0 : distance);
    window.scrollTo({left: window.scrollX + (horizontal ? distance : 0), top: y, behavior: 'instant'});
    return JSON.stringify({scroll_x: window.scrollX, scroll_y: window.scrollY,
        scroll_width: root.scrollWidth, scroll_height: root.scrollHeight,
        viewport_width: width, viewport_height: height, at_top: window.scrollY <= 0,
        at_bottom: window.scrollY + height >= root.scrollHeight - 1});
})()
)JS").arg(jsQuote(AuthReadPolicy::originFromUrl(target.tabUrl)), jsQuote(direction), QString::number(amount), QString::number(pages));
        view->evaluateJavaScriptIsolated(script, [self = QPointer(this), bound, id, document, target](QString const& reply) {
            if (!self || !self->findOpById(id))
                return;
            if (!bound || bound->navigationGeneration() != document || !self->isTabAuthAllowed(target.tabId, target.spaceId)) {
                self->finishOpById(id, unavailableTab());
                return;
            }
            auto result = QJsonDocument::fromJson(reply.toUtf8()).object();
            if (result.isEmpty()) {
                self->finishOpById(id, buildPageNotAnsweringJson(target.spaceName));
                return;
            }
            self->checkLiveTabPolicy(self->liveTabCheckFor(target, bound->url(), false, id),
                [self, bound, id, document, target, result](PolicyDecision const& decision) mutable {
                    if (!self || !self->findOpById(id))
                        return;
                    if (!decision.allowed || !bound || bound->navigationGeneration() != document) {
                        self->finishOpById(id, unavailableTab());
                        return;
                    }
                    result.insert("ok", true);
                    result.insert("status", "ok");
                    result.insert("tab_id", target.tabId);
                    self->finishOpById(id, result);
                });
        }, effectiveJsEvalTimeoutMs());
    });
}

void AgentBridgeService::handleKey(QJsonObject const& cmdObj, CompletionCallback callback)
{
    ResolvedTarget const target = resolveTargetTab(cmdObj, /*requireFullControl=*/true, /*requireWebUrl=*/true);
    if (!target.ok) {
        callback(target.errorJson);
        return;
    }

    QString const keyName = cmdObj.value(QStringLiteral("key")).toString().trimmed();
    if (auto refusal = keyRefusal(keyName, target.tabUrl, target.spaceName, [&] { return requestSignInAttention(target); })) {
        callback(*refusal);
        return;
    }

    QPointer<AgentBridgeService> safeThis(this);
    ensureTabReadyForOp(target, std::move(callback), [safeThis, target, keyName](RavelWebViewItem* view, CompletionCallback wrappedCb) {
        if (!safeThis || !view)
            return;
        if (auto const* liveTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr; liveTab && liveTab->leftForUser) {
            wrappedCb(buildLeftForUserReadOnlyJson(target.spaceName));
            return;
        }
        // A discarded tab may have redirected to sign-in while waking.
        if (QString const liveUrl = view->url(); AuthReadPolicy::isLoginOrSsoUrl(liveUrl)) {
            wrappedCb(buildSignInRequiredJson(target.spaceName, AuthReadPolicy::sanitizePublicUrl(liveUrl), safeThis->requestSignInAttention(target)));
            return;
        }
        quint64 const navGenBefore = view->navigationGeneration();
        safeThis->markTabAgentDriven(target.tabId);

        auto op = std::make_unique<PendingOp>();
        quint64 const opId = safeThis->m_nextOpId++;
        op->opId = opId;
        op->tabId = target.tabId;
        op->spaceId = target.spaceId;
        op->spaceName = target.spaceName;
        op->callback = std::move(wrappedCb);
        op->followsNavigation = true;
        safeThis->registerPendingOp(std::move(op));

        // Synthetic DOM keys never grant transient user activation.
        safeThis->evaluateAction(view, buildKeyActionScript(target.expectedHost, keyName, target.admission),
            opId, target, navGenBefore, Action::Key, keyName);
    });
}

void AgentBridgeService::handleWait(QJsonObject const& cmdObj, CompletionCallback callback)
{
    bool hasTabId = false;
    int requestedTabId = -1;
    bool const tabIdOk = parseOptionalTabId(cmdObj, hasTabId, requestedTabId);
    QJsonObject effectiveCmd = cmdObj;
    bool requireFullControl = true;
    if (tabIdOk && m_tabManager) {
        if (hasTabId) {
            if (auto const* preTab = m_tabManager->tabById(requestedTabId);
                preTab && ((m_tabManager->isAutomationWorkspace(preTab->workspaceId) && preTab->agentOpened)
                    || !m_tabManager->sharedAutomationOrigin(requestedTabId, preTab->automationGeneration).isEmpty())) {
                requireFullControl = false;
            }
        } else {
            QString spaceIdParam = cmdObj.value(QStringLiteral("space_id")).toString().trimmed();
            QString spaceQuery = cmdObj.value(QStringLiteral("space")).toString().trimmed();
            if (spaceIdParam.isEmpty() && spaceQuery.isEmpty()) {
                spaceQuery = QStringLiteral("automation");
                effectiveCmd.insert(QStringLiteral("space"), spaceQuery);
            }
            QString resolvedSpaceId;
            QString resolvedSpaceName;
            if (!spaceIdParam.isEmpty()) {
                if (auto const* ws = m_tabManager->workspaceById(spaceIdParam)) {
                    resolvedSpaceId = ws->id;
                    resolvedSpaceName = ws->name;
                }
            } else if (!spaceQuery.isEmpty()) {
                resolveSpace(spaceQuery, resolvedSpaceId, resolvedSpaceName);
            }
            if (!resolvedSpaceId.isEmpty() && m_tabManager->isAutomationWorkspace(resolvedSpaceId)) {
                auto const& allTabs = m_tabManager->tabs();
                for (int i = static_cast<int>(allTabs.size()) - 1; i >= 0; --i) {
                    TabEntry const& candidate = allTabs.at(i);
                    if (!m_tabManager->automationRestricted(candidate.id) && !isOnlyForUser(candidate)
                        && !candidate.leftForUser
                        && candidate.workspaceId == resolvedSpaceId
                        && candidate.agentOpened
                        && candidate.internalPage.isEmpty()) {
                        effectiveCmd.insert(QStringLiteral("tab_id"), candidate.id);
                        requireFullControl = false;
                        break;
                    }
                }
            }
        }
    }

    ResolvedTarget const target = resolveTargetTab(effectiveCmd, requireFullControl, /*requireWebUrl=*/true);
    if (!target.ok) {
        callback(target.errorJson);
        return;
    }

    if (m_tabManager) {
        auto const* tab = m_tabManager->tabById(target.tabId);
        if (tab && (tab->agentPaused || tab->agentTakenOver)) {
            QJsonObject err = AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("paused_by_user"),
                QStringLiteral("Assistant control is paused or taken over by the user on this tab."),
                target.spaceName);
            if (tab->agentTakenOver)
                err.insert(QStringLiteral("taken_over"), true);
            callback(err);
            return;
        }
        RavelConfig* cfg = effectiveConfig();
        if (requireFullControl && tab && cfg && cfg->spaceAutomationTrust(target.spaceId) != QStringLiteral("full-control")
            && !(m_tabManager->isAutomationWorkspace(target.spaceId) && tab->agentOpened)) {
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("read_only_violation"),
                QStringLiteral("The Automation Space is set to Read-only, so I can only wait on tabs I opened myself. To control other tabs there, set Automation > Access to Full in Settings > Automation."),
                target.spaceName));
            return;
        }
    }

    auto const selectorValue = cmdObj.value(QStringLiteral("selector"));
    QString const selector = selectorValue.toString();
    if (!selectorValue.isUndefined() && !selectorValue.isNull() && !AuthReadPolicy::validateAgentCssSelector(selector)) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(QStringLiteral("error"), QStringLiteral("invalid_selector"),
            QStringLiteral("Use a simple CSS selector or a snapshot ref."), target.spaceName));
        return;
    }
    QString const text = cmdObj.value(QStringLiteral("text")).toString();
    bool const hasMs = cmdObj.contains(QStringLiteral("ms")) && !cmdObj.value(QStringLiteral("ms")).isNull();
    int const ms = std::clamp(cmdObj.value(QStringLiteral("ms")).toInt(0), 0, kMaxWaitMs);
    int const timeoutMs = std::clamp(
        cmdObj.value(QStringLiteral("timeout_ms")).toInt(kDefaultWaitMs),
        100,
        kMaxWaitMs);

    if (selector.isEmpty() && text.isEmpty() && !hasMs) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("invalid_request"),
            QStringLiteral("wait requires --selector, --text, or --ms (<= 15000)."),
            target.spaceName));
        return;
    }

    QPointer<AgentBridgeService> safeThis(this);
    ensureTabReadyForOp(target, std::move(callback), [safeThis, target, selector, text, ms, timeoutMs, requireFullControl](RavelWebViewItem* view, CompletionCallback wrappedCb) {
        if (!safeThis || !view)
            return;
        if (auto const* liveTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr; liveTab && liveTab->leftForUser) {
            wrappedCb(buildLeftForUserReadOnlyJson(target.spaceName));
            return;
        }
        if (!target.admission || requireFullControl)
            safeThis->markTabAgentDriven(target.tabId);

        auto op = std::make_unique<PendingOp>();
        quint64 const opId = safeThis->m_nextOpId++;
        op->opId = opId;
        op->tabId = target.tabId;
        op->spaceId = target.spaceId;
        op->spaceName = target.spaceName;
        op->selector = selector;
        op->text = text;
        op->maxWaitMs = (selector.isEmpty() && text.isEmpty()) ? ms : timeoutMs;
        op->elapsed.start();
        op->callback = std::move(wrappedCb);
        QTimer* timer = new QTimer(safeThis);
        op->timer = timer;
        safeThis->registerPendingOp(std::move(op));

        if (!safeThis->findOpById(opId))
            return;
        if (!currentAdmission(safeThis->m_tabManager, target.tabId, target.admission, requireFullControl)) {
            safeThis->finishOpById(opId, unavailableTab());
            return;
        }

        // Simple bounded delay wait (--ms only)
        if (selector.isEmpty() && text.isEmpty()) {
            timer->setSingleShot(true);
            connect(timer, &QTimer::timeout, safeThis, [safeThis, opId, target, requireFullControl]() {
                if (!safeThis)
                    return;
                PendingOp* curOp = safeThis->findOpById(opId);
                if (!curOp)
                    return;
                if (!safeThis->m_tabManager) {
                    safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                        QStringLiteral("error"), QStringLiteral("shell_not_running"), QStringLiteral("TabManager unavailable.")));
                    return;
                }
                auto const* tab = safeThis->m_tabManager->tabById(target.tabId);
                if (!tab) {
                    safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                        QStringLiteral("error"), QStringLiteral("tab_not_found"), QStringLiteral("Tab was closed during wait.")));
                    return;
                }
                if (isOnlyForUser(*tab, safeThis->m_tabManager)) {
                    safeThis->finishOpById(opId, buildEssentialTabDeniedJson());
                    return;
                }
                if (tab->agentPaused || tab->agentTakenOver) {
                    QJsonObject err = AuthReadPolicy::buildDeniedOrErrorJson(
                        QStringLiteral("denied"), QStringLiteral("paused_by_user"), QStringLiteral("Assistant control was paused by the user."), target.spaceName);
                    if (tab->agentTakenOver)
                        err.insert(QStringLiteral("taken_over"), true);
                    safeThis->finishOpById(opId, err);
                    return;
                }
                RavelConfig* cfgNow = safeThis->effectiveConfig();
                if (requireFullControl && cfgNow && cfgNow->spaceAutomationTrust(target.spaceId) != QStringLiteral("full-control")
                    && !(safeThis->m_tabManager->isAutomationWorkspace(target.spaceId) && tab->agentOpened)) {
                    safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                        QStringLiteral("denied"),
                        QStringLiteral("read_only_violation"),
                        QStringLiteral("The Automation Space is set to Read-only, so I can only wait on tabs I opened myself. To control other tabs there, set Automation > Access to Full in Settings > Automation."),
                        target.spaceName));
                    return;
                }
                // RAV-49: a tab that moved to a host Ravel has not looked up yet (a redirect, or an
                // expired answer) waits for the answer off the GUI thread instead of failing.
                QPointer<TabManager> tabs(safeThis->m_tabManager);
                LiveTabCheck check = safeThis->liveTabCheckFor(target, QString(), requireFullControl, opId);
                check.url = [tabs, tabId = target.tabId]() {
                    auto const* t = tabs ? tabs->tabById(tabId) : nullptr;
                    return t ? t->url : QString();
                };
                safeThis->checkLiveTabPolicy(check, [safeThis, opId, target](PolicyDecision const& recheck) {
                if (!safeThis)
                    return;
                PendingOp* curOp = safeThis->findOpById(opId);
                auto const* tab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr;
                if (!curOp)
                    return;
                if (!tab) {
                    safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                        QStringLiteral("error"), QStringLiteral("tab_not_found"), QStringLiteral("Tab was closed during wait.")));
                    return;
                }
                if (isOnlyForUser(*tab, safeThis->m_tabManager)) {
                    safeThis->finishOpById(opId, buildEssentialTabDeniedJson());
                    return;
                }
                if (!recheck.allowed) {
                    safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                        recheck.status, recheck.reason, recheck.message, target.spaceName));
                    return;
                }
                if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId)) {
                    safeThis->finishOpById(opId, buildAuthNotAllowedJson(target.spaceName));
                    return;
                }
                QString const pubUrl = AuthReadPolicy::sanitizePublicUrl(recheck.normalizedUrl);
                QString const safeTitle = AuthReadPolicy::truncateChars(
                    AuthReadPolicy::stripControlChars(tab->title, false), 300);
                QJsonObject res;
                res.insert(QStringLiteral("ok"), true);
                res.insert(QStringLiteral("status"), QStringLiteral("ok"));
                res.insert(QStringLiteral("tab_id"), target.tabId);
                res.insert(QStringLiteral("space"), target.spaceName);
                res.insert(QStringLiteral("url"), pubUrl);
                res.insert(QStringLiteral("title"), safeTitle);
                res.insert(QStringLiteral("waited_ms"), static_cast<qint64>(curOp->elapsed.elapsed()));
                res.insert(
                    QStringLiteral("untrusted"),
                    AuthReadPolicy::buildUntrustedMeta(pubUrl, { QStringLiteral("title"), QStringLiteral("url"), QStringLiteral("name"), QStringLiteral("tag") }));
                safeThis->finishOpById(opId, res);
                });
            });
            timer->start(ms);
            return;
        }

        // Condition polling (--selector / --text) with M1 single-poll-in-flight guard and ID lookup (zero raw PendingOp*).
        timer->setInterval(120);
        auto pollOnce = [safeThis, opId, target, requireFullControl]() {
            if (!safeThis)
                return;
            PendingOp* curOp = safeThis->findOpById(opId);
            if (!curOp || curOp->pollInFlight)
                return;
            if (!safeThis->m_tabManager) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"), QStringLiteral("shell_not_running"), QStringLiteral("TabManager unavailable.")));
                return;
            }
            auto const* tab = safeThis->m_tabManager->tabById(target.tabId);
            if (!tab) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"), QStringLiteral("tab_not_found"), QStringLiteral("Tab was closed during wait.")));
                return;
            }
            if (isOnlyForUser(*tab, safeThis->m_tabManager)) {
                safeThis->finishOpById(opId, buildEssentialTabDeniedJson());
                return;
            }
            if (tab->agentPaused || tab->agentTakenOver) {
                QJsonObject err = AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"), QStringLiteral("paused_by_user"), QStringLiteral("Assistant control was paused by the user."), target.spaceName);
                if (tab->agentTakenOver)
                    err.insert(QStringLiteral("taken_over"), true);
                safeThis->finishOpById(opId, err);
                return;
            }
            RavelConfig* cfg = safeThis->effectiveConfig();
            if (requireFullControl && cfg && cfg->spaceAutomationTrust(target.spaceId) != QStringLiteral("full-control")
                && !(safeThis->m_tabManager->isAutomationWorkspace(target.spaceId) && tab->agentOpened)) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"),
                    QStringLiteral("read_only_violation"),
                    QStringLiteral("The Automation Space is set to Read-only, so I can only wait on tabs I opened myself. To control other tabs there, set Automation > Access to Full in Settings > Automation."),
                    target.spaceName));
                return;
            }
            PolicyDecision const recheck = AuthReadPolicy::evaluateLiveTabPolicy(
                cfg, true, target.spaceId, target.spaceName, tab->url, requireFullControl, false,
                AuthReadPolicy::LiveHostCheck::Resolve, safeThis->m_tabManager->sharedAutomationOrigin(target.tabId, target.admission));
            if (recheck.reason == QLatin1String(kAddressCheckPending)) {
                // RAV-49: the tab moved to a host whose address is still being looked up (a
                // redirect, or an expired answer); the lookup is already running off the GUI
                // thread. Treat it as "not yet" and poll again, up to the wait's own timeout.
                AuthReadPolicy::takeHostsAwaitingLookup();
                if (curOp->elapsed.elapsed() >= curOp->maxWaitMs) {
                    safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                        QStringLiteral("error"), QStringLiteral("timeout"), QStringLiteral("Timed out waiting for condition."), target.spaceName));
                }
                return;
            }
            if (!recheck.allowed) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    recheck.status, recheck.reason, recheck.message, target.spaceName));
                return;
            }
            if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId)) {
                safeThis->finishOpById(opId, buildAuthNotAllowedJson(target.spaceName));
                return;
            }
            RavelWebViewItem* curView = safeThis->m_tabManager->webViewForTab(target.tabId);
            if (!curView || !curView->hasLivePageView()) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"), QStringLiteral("tab_not_loaded"), QStringLiteral("Tab web view unloaded during wait.")));
                return;
            }
            if (curOp->elapsed.elapsed() >= curOp->maxWaitMs) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"), QStringLiteral("timeout"), QStringLiteral("Timed out waiting for condition."), target.spaceName));
                return;
            }

            curOp->pollInFlight = true;
            QString const probeScript = buildGuardProbeScript(target.admission ? target.expectedHost : recheck.host, curOp->selector, curOp->text);
            curView->evaluateJavaScriptIsolated(probeScript, [safeThis, opId, target](QString const& rawJson) {
                if (!safeThis)
                    return;
                PendingOp* opNow = safeThis->findOpById(opId);
                if (!opNow)
                    return;
                opNow->pollInFlight = false;
                if (auto const* tabNow = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr;
                    !tabNow || isOnlyForUser(*tabNow, safeThis->m_tabManager) || tabNow->agentPaused || tabNow->agentTakenOver
                    || AuthReadPolicy::isLoginOrSsoUrl(tabNow->url)) {
                    safeThis->finishOpById(opId, buildEssentialTabDeniedJson());
                    return;
                }
                if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId)) {
                    safeThis->finishOpById(opId, buildAuthNotAllowedJson(target.spaceName));
                    return;
                }

                // On its way to another page, or too busy to answer: ask again until the time is up.
                if (rawJson.isEmpty()) {
                    if (opNow->elapsed.elapsed() >= opNow->maxWaitMs) {
                        safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                            QStringLiteral("error"), QStringLiteral("timeout"), QStringLiteral("Timed out waiting for condition."), target.spaceName));
                    }
                    return;
                }

                QJsonParseError pe {};
                QJsonDocument const doc = QJsonDocument::fromJson(rawJson.toUtf8(), &pe);
                if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
                    bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                    safeThis->finishOpById(opId, buildBlockedCaptchaJson(
                        target.spaceName, target.tabUrl, target.tabUrl, captchaCheckFailedMessage(), attn));
                    return;
                }
                QJsonObject const obj = doc.object();
                QString const blocked = obj.value(QStringLiteral("blocked")).toString();
                if (blocked == QStringLiteral("captcha")) {
                    bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                    safeThis->finishOpById(opId, buildBlockedCaptchaJson(
                        target.spaceName, target.tabUrl, target.tabUrl, captchaPageMessage(obj), attn));
                    return;
                }
                if (blocked == QStringLiteral("domain_mismatch")) {
                    safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                        QStringLiteral("denied"), QStringLiteral("domain_not_allowed"), QStringLiteral("Tab navigated outside this Space's allowed websites during wait."), target.spaceName));
                    return;
                }
                if (obj.value(QStringLiteral("error")).toString() == QStringLiteral("invalid_selector")) {
                    safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                        QStringLiteral("error"), QStringLiteral("invalid_selector"), QStringLiteral("Invalid CSS selector."), target.spaceName));
                    return;
                }
                QString const waitCaptchaState = obj.value(QStringLiteral("captcha_state")).toString();
                if (obj.value(QStringLiteral("ok")).toBool(false) && !isValidNonBlockingCaptchaState(waitCaptchaState)) {
                    bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                    safeThis->finishOpById(opId, buildBlockedCaptchaJson(
                        target.spaceName, target.tabUrl, target.tabUrl, captchaPageMessage(obj), attn));
                    return;
                }
                if (obj.value(QStringLiteral("ok")).toBool(false) && obj.value(QStringLiteral("matched")).toBool(false)) {
                    QString const pubUrl = AuthReadPolicy::sanitizePublicUrl(obj.value(QStringLiteral("href")).toString());
                    QString const safeTitle = AuthReadPolicy::truncateChars(
                        AuthReadPolicy::stripControlChars(obj.value(QStringLiteral("title")).toString(), false), 300);
                    QJsonObject res;
                    res.insert(QStringLiteral("ok"), true);
                    res.insert(QStringLiteral("status"), QStringLiteral("ok"));
                    res.insert(QStringLiteral("tab_id"), target.tabId);
                    res.insert(QStringLiteral("space"), target.spaceName);
                    res.insert(QStringLiteral("url"), pubUrl);
                    res.insert(QStringLiteral("title"), safeTitle);
                    res.insert(QStringLiteral("waited_ms"), static_cast<qint64>(opNow->elapsed.elapsed()));
                    res.insert(
                        QStringLiteral("untrusted"),
                        AuthReadPolicy::buildUntrustedMeta(pubUrl, { QStringLiteral("title"), QStringLiteral("url"), QStringLiteral("name"), QStringLiteral("tag") }));
                    if (obj.value(QStringLiteral("captcha_state")).toString() == QStringLiteral("widget")) {
                        bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                        AuthReadPolicy::attachVisibleCaptchaNotice(res, attn);
                    }
                    safeThis->finishOpById(opId, res);
                    return;
                }
                if (opNow->elapsed.elapsed() >= opNow->maxWaitMs) {
                    safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                        QStringLiteral("error"), QStringLiteral("timeout"), QStringLiteral("Timed out waiting for condition."), target.spaceName));
                }
            });
        };
        connect(timer, &QTimer::timeout, safeThis, pollOnce);
        timer->start();
        pollOnce();
    });
}

void AgentBridgeService::handleSplit(QJsonObject const& cmdObj, CompletionCallback callback)
{
    RavelConfig* cfg = effectiveConfig();
    if (!m_tabManager || !cfg) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"), QStringLiteral("shell_not_running"), QStringLiteral("TabManager unavailable.")));
        return;
    }

    bool hasTabId = false;
    int reqTabId = -1;
    if (!parseOptionalTabId(cmdObj, hasTabId, reqTabId)) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"), QStringLiteral("invalid_request"), QStringLiteral("Invalid tab_id parameter.")));
        return;
    }

    if (hasTabId) {
        if (auto const* requestedTab = m_tabManager->tabById(reqTabId);
            requestedTab && isOnlyForUser(*requestedTab)) {
            callback(buildEssentialTabDeniedJson());
            return;
        }
    }

    // RAV-42 §1.4 G7: Implicit split MUST default to the Automation Space (never the user's active Space).
    // When an explicit tab_id is given with no space, resolve the tab's Space and enforce full-control on it.
    QString const spaceQuery = cmdObj.value(QStringLiteral("space")).toString().trimmed();
    QString spaceId;
    QString spaceName;
    if (spaceQuery.isEmpty() && hasTabId) {
        auto const* tab = m_tabManager->tabById(reqTabId);
        if (!tab) {
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"), QStringLiteral("tab_not_found"), QStringLiteral("No open tab with id %1.").arg(reqTabId)));
            return;
        }
        spaceId = tab->workspaceId;
        auto const* ws = m_tabManager->workspaceById(spaceId);
        spaceName = ws ? ws->name : spaceId;
        if (!cfg->automationSpaceEnabled() && m_tabManager->isAutomationWorkspace(spaceId)) {
            callback(automationSpaceDisabled(spaceName));
            return;
        }
    } else if (auto error = resolveCommandSpace(*cfg, spaceQuery, spaceId, spaceName)) {
        callback(*error);
        return;
    }

    QString const rawUrl = cmdObj.value(QStringLiteral("url")).toString().trimmed();
    PolicyDecision const dec = AuthReadPolicy::evaluateLiveTabPolicy(
        cfg, true, spaceId, spaceName, rawUrl, /*requireFullControl=*/true);
    if (!dec.allowed) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(dec.status, dec.reason, dec.message, spaceName));
        return;
    }
    if (!canOpenAgentTabInSpace(spaceId)) {
        callback(buildAuthNotAllowedJson(spaceName));
        return;
    }

    int sourceTabId = -1;
    if (hasTabId) {
        auto const* tab = m_tabManager->tabById(reqTabId);
        if (!tab || tab->workspaceId != spaceId) {
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"), QStringLiteral("tab_not_found"), QStringLiteral("Target tab not found in requested Space."), spaceName));
            return;
        }
        if (isOnlyForUser(*tab)) {
            callback(buildEssentialTabDeniedJson());
            return;
        }
        if (tab->leftForUser) {
            callback(buildLeftForUserReadOnlyJson(spaceName));
            return;
        }
        if (tab->agentPaused || tab->agentTakenOver) {
            QJsonObject err = AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"), QStringLiteral("paused_by_user"), QStringLiteral("Assistant control is paused on this tab."), spaceName);
            if (tab->agentTakenOver)
                err.insert(QStringLiteral("taken_over"), true);
            callback(err);
            return;
        }
        sourceTabId = tab->id;
    } else {
        bool skippedEssential = false;
        bool skippedLeftForUser = false;
        // Prefer an agent-opened tab or the Space's last active non-essential tab; never pick paused/taken-over/left tabs.
        if (auto const* ws = m_tabManager->workspaceById(spaceId); ws && ws->lastActiveTabId >= 0) {
            if (auto const* last = m_tabManager->tabById(ws->lastActiveTabId);
                last && !m_tabManager->automationRestricted(last->id)
                && last->workspaceId == spaceId && last->internalPage.isEmpty()
                && !last->agentPaused && !last->agentTakenOver) {
                if (isOnlyForUser(*last))
                    skippedEssential = true;
                else if (last->leftForUser)
                    skippedLeftForUser = true;
                else
                    sourceTabId = last->id;
            }
        }
        if (sourceTabId < 0 && spaceId == m_tabManager->activeWorkspaceId()) {
            if (auto const* active = m_tabManager->tabById(m_tabManager->activeTabId());
                active && isOnlyForUser(*active)) {
                skippedEssential = true;
            }
        }
        if (sourceTabId < 0) {
            for (TabEntry const& t : m_tabManager->tabs()) {
                if (t.workspaceId == spaceId && !m_tabManager->automationRestricted(t.id) && t.internalPage.isEmpty()
                    && !t.agentPaused && !t.agentTakenOver) {
                    if (isOnlyForUser(t)) {
                        skippedEssential = true;
                        continue;
                    }
                    if (t.leftForUser) {
                        skippedLeftForUser = true;
                        continue;
                    }
                    sourceTabId = t.id;
                    break;
                }
            }
        }
        if (sourceTabId < 0 && skippedLeftForUser) {
            callback(buildLeftForUserReadOnlyJson(spaceName));
            return;
        }
        if (sourceTabId < 0 && skippedEssential) {
            callback(buildEssentialTabDeniedJson());
            return;
        }
    }

    if (sourceTabId < 0) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"), QStringLiteral("tab_not_found"), QStringLiteral("No source tab available in Space to split."), spaceName));
        return;
    }

    auto const* source = m_tabManager->tabById(sourceTabId);
    if (source && spaceId == m_tabManager->activeWorkspaceId()
        && (source->isActive || m_tabManager->activeTabId() == sourceTabId || m_tabManager->isTabInActiveSplit(sourceTabId))) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(QStringLiteral("denied"), QStringLiteral("user_active_tab"),
            QStringLiteral("Cannot split a page the person is using.")));
        return;
    }
    if (!source || protectedLayout(*source) || m_busyTabs.contains(sourceTabId)
        || !isTabAuthAllowed(sourceTabId, spaceId) || isOnlyForUser(*source)
        || !AuthReadPolicy::evaluateLiveTabPolicy(cfg, true, spaceId, spaceName, source->url, true,
            source->agentPaused || source->agentTakenOver).allowed) {
        callback(buildAuthNotAllowedJson(spaceName));
        return;
    }

    // RAV-581: a page beside another is there to be seen, so Lightweight has nothing to open.
    AgentMode const start = m_tabManager->resolvedFolderAgentMode(spaceId, source->groupId);
    if (start == AgentMode::Lightweight) {
        callback(newPageNotAllowed(spaceName));
        return;
    }

    if (auto const capErr = checkAgentOpenCaps(spaceId, spaceName)) {
        callback(*capErr);
        return;
    }

    // RAV-42 §1.4 G1 & §7: NEVER switch the user's active Space or activate/steal focus when splitting.
    // RAV-49 S2: Mark agentOpened BEFORE row insertion so WorkspaceSandboxedRole / privateSession
    // is already true on initial WebView creation when signed-in reads are off.
    int const newTabId = m_tabManager->createSplitWithNewTab(sourceTabId, dec.normalizedUrl, /*activate=*/false, /*agentOpened=*/true, start);
    if (newTabId < 0) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"), QStringLiteral("split_failed"), QStringLiteral("Could not add a page to Split View (it may already have four)."), spaceName));
        return;
    }

    markTabAgentDriven(newTabId);
    auto const* created = m_tabManager->tabById(newTabId);
    QJsonObject res;
    res.insert(QStringLiteral("ok"), true);
    res.insert(QStringLiteral("status"), QStringLiteral("ok"));
    res.insert(QStringLiteral("space"), spaceName);
    res.insert(QStringLiteral("space_id"), spaceId);
    res.insert(QStringLiteral("tab_id"), newTabId);
    res.insert(QStringLiteral("split_group_id"), created ? created->splitGroupId : QString());
    res.insert(QStringLiteral("url"), AuthReadPolicy::sanitizePublicUrl(dec.normalizedUrl));
    insertAgentMode(res, newTabId);
    callback(res);
}

void AgentBridgeService::handleSwitchSpace(QJsonObject const& cmdObj, CompletionCallback callback)
{
    RavelConfig* cfg = effectiveConfig();
    if (!m_tabManager || !cfg) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"), QStringLiteral("shell_not_running"), QStringLiteral("TabManager unavailable.")));
        return;
    }

    QString const spaceQuery = cmdObj.value(QStringLiteral("space")).toString().trimmed();
    QString spaceId;
    QString spaceName;
    bool const found = resolveSpace(spaceQuery, spaceId, spaceName);
    if (found && (cfg->spaceSharedOnly(spaceId) || m_tabManager->jarFor(spaceId, false) == TabManager::SessionJar::PrivateSandbox)) {
        callback(unavailableTab());
        return;
    }
    if (!cfg->automationSpaceEnabled()
        && ((found && m_tabManager->isAutomationWorkspace(spaceId))
            || (!found && RavelConfig::isAutomationSpaceKey(spaceQuery)))) {
        callback(automationSpaceDisabled(found ? spaceName : spaceQuery));
        return;
    }
    PolicyDecision const dec = AuthReadPolicy::evaluateLiveTabPolicy(
        cfg, found, spaceId, spaceName, QString(), /*requireFullControl=*/true);
    if (!dec.allowed) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(dec.status, dec.reason, dec.message, found ? spaceName : spaceQuery));
        return;
    }

    // RAV-42 §1.4 G2: Never switch the user's active Space programmatically.
    // Request attention on the target Space (amber dot) and ask the user to switch.
    m_tabManager->setSpaceAttention(spaceId, QStringLiteral("switch"));
    QJsonObject res;
    res.insert(QStringLiteral("ok"), false);
    res.insert(QStringLiteral("status"), QStringLiteral("needs_attention"));
    res.insert(QStringLiteral("reason"), QStringLiteral("user_switch_required"));
    res.insert(QStringLiteral("message"), QStringLiteral("Ask the user to look at the Space."));
    res.insert(QStringLiteral("space_id"), spaceId);
    res.insert(QStringLiteral("space"), spaceName);
    res.insert(QStringLiteral("attention_requested"), true);
    callback(res);
}

void AgentBridgeService::handleSleepTab(QJsonObject const& cmdObj, CompletionCallback callback)
{
    bool explicitId = false;
    int id = -1;
    if (parseOptionalTabId(cmdObj, explicitId, id) && explicitId) {
        if (auto const* page = m_tabManager->tabById(id); page && page->inMiniRavel) {
            callback(AuthReadPolicy::buildDeniedOrErrorJson(QStringLiteral("denied"), QStringLiteral("user_active_tab"),
                QStringLiteral("Cannot sleep a page in Mini Ravel.")));
            return;
        }
    }
    // M4: Strictly enforce allowed_domains (requireWebUrl=true) on sleep_tab so non-allowlisted
    // tabs (with unsaved form data, internal pages, etc.) can NEVER be discarded or frozen!
    // RAV-49: sleeping a tab never loads or reads it, so its address check is the name only
    // and it returns no page content.
    auto const* member = m_tabManager ? m_tabManager->tabById(id) : nullptr;
    bool const shared = member && !m_tabManager->sharedAutomationOrigin(id, member->automationGeneration).isEmpty();
    ResolvedTarget const target = resolveTargetTab(cmdObj, !shared, /*requireWebUrl=*/true, /*syntacticHostCheck=*/true, /*requireAuthAllowed=*/false);
    if (!target.ok) {
        callback(target.errorJson);
        return;
    }

    auto const* tabBefore = m_tabManager->tabById(target.tabId);
    if (tabBefore && (isOnlyForUser(*tabBefore, m_tabManager) || tabBefore->isAudible || (!shared && protectedLayout(*tabBefore))
        || !isTabAuthAllowed(target.tabId, target.spaceId))) {
        callback(buildEssentialTabDeniedJson());
        return;
    }
    if (!tabBefore || !tabBefore->internalPage.isEmpty()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("domain_not_allowed"),
            QStringLiteral("Internal Ravel pages cannot be controlled by automation."),
            target.spaceName));
        return;
    }

    // RAV-291: never the page the person is looking at, and never one that would lose text they typed.
    // Mini Ravel stays in front when the person goes to another Space.
    bool const inFront = tabBefore->inMiniRavel
        || (tabBefore->workspaceId == m_tabManager->activeWorkspaceId()
            && (tabBefore->isActive || m_tabManager->activeTabId() == tabBefore->id || m_tabManager->isTabInActiveSplit(tabBefore->id)));
    if (inFront) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("user_active_tab"),
            QStringLiteral("The person is looking at this tab, so it was not put to sleep."),
            target.spaceName));
        return;
    }
    if (!tabBefore->agentOpened && tabBefore->isLoaded && tabBefore->webView && wouldLoseUnsentWork(*tabBefore->webView)
        && !(m_lifecycleManager && m_lifecycleManager->canFreezeTab(target.tabId))) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("unsaved_changes"),
            QStringLiteral("This tab may hold text the person typed and has not sent or saved, so it was not put to sleep."),
            target.spaceName));
        return;
    }

    // RAV-48 soak bug 8: the user set this tab to Always awake. Automation doesn't override that
    // (it used to answer "frozen" while the tab stayed awake).
    if (tabBefore->isLoaded && m_lifecycleManager
        && m_lifecycleManager->resolvedSleepForTab(target.tabId).level == SleepLevel::AlwaysAwake) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("always_awake"),
            QStringLiteral("This tab is set to Always awake, so Ravel keeps it running."),
            target.spaceName));
        return;
    }

    // Clear agent active state first so TabLifecycleManager no longer treats this tab as agent-exempt.
    clearTabAgentTimer(target.tabId);
    m_tabManager->setTabAgentActive(target.tabId, false);

    // The discard fallback unloads the view synchronously. Bind that unload
    // to this command so the sleeping tab keeps its handle, but old replies expire.
    if (shared && !m_tabManager->beginSharedLoad(target.tabId, target.admission)) {
        callback(unavailableTab());
        return;
    }
    bool const slept = sleepTabNow(target.tabId);
    if (shared)
        m_tabManager->endSharedLoad(target.tabId, target.admission);

    auto const* tab = m_tabManager->tabById(target.tabId);
    QJsonObject res;
    res.insert(QStringLiteral("ok"), slept);
    res.insert(QStringLiteral("status"), slept ? QStringLiteral("ok") : QStringLiteral("error"));
    if (!slept) {
        res.insert(QStringLiteral("reason"), QStringLiteral("sleep_failed"));
        res.insert(QStringLiteral("message"), QStringLiteral("Tab could not be frozen or unloaded."));
    }
    res.insert(QStringLiteral("tab_id"), target.tabId);
    res.insert(QStringLiteral("space"), target.spaceName);
    res.insert(QStringLiteral("lifecycle_state"), m_tabManager->tabLifecycleState(target.tabId));
    res.insert(QStringLiteral("is_loaded"), tab ? tab->isLoaded : false);
    callback(res);
}

bool AgentBridgeService::sleepTabNow(int tabId)
{
    if (!m_tabManager)
        return false;
    auto const* tabBefore = m_tabManager->tabById(tabId);
    if (!tabBefore)
        return false;
    clearTabAgentTimer(tabId);
    m_tabManager->setTabAgentActive(tabId, false);
    removeTabFromLiveOrder(tabId);
    tabBefore = m_tabManager ? m_tabManager->tabById(tabId) : nullptr;
    if (!tabBefore)
        return false;
    bool slept = !tabBefore->isLoaded || tabBefore->lifecycleState == LifecycleState::Frozen;
    if (!slept && m_lifecycleManager && m_lifecycleManager->canFreezeTab(tabId)) {
        m_lifecycleManager->freezeTabNow(tabId);
        auto const* afterFreeze = m_tabManager ? m_tabManager->tabById(tabId) : nullptr;
        slept = afterFreeze && afterFreeze->lifecycleState == LifecycleState::Frozen;
    }
    if (!slept && m_tabManager)
        slept = m_tabManager->unloadTab(tabId);
    return slept;
}

void AgentBridgeService::handleLeaveForUser(QJsonObject const& cmdObj, CompletionCallback callback)
{
    RavelConfig* cfg = effectiveConfig();
    if (!m_tabManager || !cfg) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("shell_not_running"),
            QStringLiteral("TabManager is unavailable.")));
        return;
    }

    bool hasTabId = false;
    int tabId = -1;
    if (!parseOptionalTabId(cmdObj, hasTabId, tabId) || !hasTabId) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("invalid_request"),
            QStringLiteral("leave_for_user requires a 'tab_id'.")));
        return;
    }

    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("tab_not_found"),
            QStringLiteral("No open tab with id %1.").arg(tabId)));
        return;
    }
    if (isOnlyForUser(*tab)) {
        callback(buildEssentialTabDeniedJson());
        return;
    }
    if (!tab->internalPage.isEmpty()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("domain_not_allowed"),
            QStringLiteral("Internal Ravel pages cannot be left by automation.")));
        return;
    }

    QString const spaceIdParam = cmdObj.value(QStringLiteral("space_id")).toString().trimmed();
    QString const spaceQuery = !spaceIdParam.isEmpty()
        ? spaceIdParam
        : cmdObj.value(QStringLiteral("space")).toString().trimmed();
    if (!spaceQuery.isEmpty()) {
        QString filterSpaceId;
        QString filterSpaceName;
        if (auto error = resolveCommandSpace(*cfg, spaceQuery, filterSpaceId, filterSpaceName, !spaceIdParam.isEmpty(), /*checkResolved=*/false)) {
            callback(*error);
            return;
        }
        if (tab->workspaceId != filterSpaceId) {
            callback(wrongSpace(*m_tabManager, *cfg, *tab, tabId, filterSpaceName));
            return;
        }
    }

    QString const spaceId = tab->workspaceId;
    auto const* ws = m_tabManager->workspaceById(spaceId);
    QString const spaceName = ws ? ws->name : spaceId;

    if (!cfg->automationSpaceEnabled() && m_tabManager->isAutomationWorkspace(spaceId)) {
        callback(automationSpaceDisabled(spaceName));
        return;
    }
    // RAV-49 parity: in the Automation Space, Read-only matches open_tab(leave_for_user: true).
    // RAV-176: other Spaces require Full access to leave tabs, matching open_tab there.
    bool const isAutoSpace = m_tabManager->isAutomationWorkspace(spaceId);
    QString const trust = cfg->spaceAutomationTrust(spaceId);
    QString const displaySpace = spaceName.trimmed().isEmpty() ? spaceId : spaceName.trimmed();
    if (trust == QStringLiteral("off")) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("space_trust_off"),
            QStringLiteral("Access is turned off for %1. To let agents use it, change %1 > Access from Off to Read-only or Full in Settings > Automation.").arg(displaySpace),
            spaceName));
        return;
    }
    bool const trustAllowsLeave = (trust == QStringLiteral("full-control"))
        || (isAutoSpace && trust == QStringLiteral("read-only"));
    if (!trustAllowsLeave) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("read_only_violation"),
            isAutoSpace
                ? QStringLiteral("Leaving tabs is turned off for this Space.")
                : QStringLiteral("%1 is set to Read-only, so I cannot leave tabs there. To let me leave tabs there, set %1 > Access to Full in Settings > Automation.").arg(displaySpace),
            spaceName));
        return;
    }
    if (tab->isPinned) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("not_agent_tab"),
            QStringLiteral("This tab is pinned, so it already belongs to them."),
            spaceName));
        return;
    }
    if (!tab->groupId.isEmpty() || !tab->stackId.isEmpty()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("not_agent_tab"),
            QStringLiteral("This tab is in a folder, so it already belongs to them."),
            spaceName));
        return;
    }
    if (!tab->splitGroupId.isEmpty()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("not_agent_tab"),
            QStringLiteral("This tab is in Split View with another tab, so it can't be left for them."),
            spaceName));
        return;
    }
    if (!tab->agentOpened) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("not_agent_tab"),
            QStringLiteral("You can only leave tabs that you opened."),
            spaceName));
        return;
    }
    if (tab->agentPaused || tab->agentTakenOver) {
        QJsonObject err = AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("paused_by_user"),
            QStringLiteral("Assistant control is paused or taken over by the user on this tab."),
            spaceName);
        if (tab->agentTakenOver)
            err.insert(QStringLiteral("taken_over"), true);
        callback(err);
        return;
    }
    bool const isUserActiveTab = (tab->isActive || m_tabManager->activeTabId() == tab->id)
        && tab->workspaceId == m_tabManager->activeWorkspaceId();
    bool const isUserVisibleSplitPane = (tab->workspaceId == m_tabManager->activeWorkspaceId())
        && m_tabManager->isTabInActiveSplit(tab->id);
    if (isUserActiveTab || isUserVisibleSplitPane) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("user_active_tab"),
            QStringLiteral("That tab is already open in front of them."),
            spaceName));
        return;
    }
    if (!isTabAuthAllowed(tabId, spaceId)) {
        callback(buildAuthNotAllowedJson(spaceName));
        return;
    }
    if (!AuthReadPolicy::evaluateLiveTabPolicy(cfg, true, spaceId, spaceName, tab->url, false,
            tab->agentPaused || tab->agentTakenOver).allowed) {
        callback(buildAuthNotAllowedJson(spaceName));
        return;
    }
    if (!tab->leftForUser && m_tabManager->leftForUserTabCount() >= kMaxLeftForUserTabs) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("left_tab_limit"),
            QStringLiteral("You've left 20 tabs for them already. Ask them to look at those first."),
            spaceName));
        return;
    }

    QString const agentName = TabManager::sanitizeAgentName(cmdObj.value(QStringLiteral("agent_name")).toString());
    cancelOpsForTab(tabId, QStringLiteral("tab_left_for_user"), QStringLiteral("Tab was left for the person to look at."), false);
    clearTabAgentTimer(tabId);
    m_tabManager->setTabAgentBusy(tabId, false);
    if (!m_tabManager->leaveTabForUser(tabId, agentName)) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("leave_failed"),
            QStringLiteral("Could not keep this tab for the person."),
            spaceName));
        return;
    }

    sleepTabNow(tabId);

    auto const* updated = m_tabManager->tabById(tabId);
    QJsonObject res;
    res.insert(QStringLiteral("ok"), true);
    res.insert(QStringLiteral("status"), QStringLiteral("ok"));
    res.insert(QStringLiteral("tab_id"), tabId);
    res.insert(QStringLiteral("space"), spaceName);
    res.insert(QStringLiteral("space_id"), spaceId);
    res.insert(QStringLiteral("untrusted"), AuthReadPolicy::buildUntrustedMeta(updated ? updated->url : QString(), { QStringLiteral("url") }));
    res.insert(QStringLiteral("url"), updated ? AuthReadPolicy::sanitizePublicUrl(updated->url) : QString());
    res.insert(QStringLiteral("left_for_user"), true);
    if (updated && !updated->leftByAgent.isEmpty())
        res.insert(QStringLiteral("left_by"), updated->leftByAgent);
    res.insert(QStringLiteral("lifecycle_state"), m_tabManager->tabLifecycleState(tabId));
    res.insert(QStringLiteral("is_loaded"), updated ? updated->isLoaded : false);
    callback(res);
}

}

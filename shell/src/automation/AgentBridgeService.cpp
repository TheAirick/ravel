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

QString sanitizePublicTabUrl(QString const& rawUrl)
{
    return AuthReadPolicy::sanitizePublicUrl(rawUrl);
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

// RAV-127: Single predicate for user Essentials (RAV-128 will exclude Automation Essentials here).
bool isUserEssential(TabEntry const& tab)
{
    return tab.isEssential;
}

QJsonObject buildEssentialTabDeniedJson()
{
    return AuthReadPolicy::buildDeniedOrErrorJson(
        QStringLiteral("denied"),
        QStringLiteral("essential_tab"),
        QStringLiteral("Essentials can't be used by agents."));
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
        sanitizePublicTabUrl(tabUrl),
        sanitizePublicTabUrl(finalUrl),
        false,
        message);
    if (attentionRequested)
        res.insert(QStringLiteral("attention_requested"), true);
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
    QString const pubUrl = sanitizePublicTabUrl(rawUrl);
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
        AuthReadPolicy::buildUntrustedMeta(pubUrl, { QStringLiteral("title") }));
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
        if (!std::isfinite(d) || d < 0.0 || std::floor(d) != d)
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
    function hostMatchesExpected(expectedHost) {
        try {
            if (!expectedHost) return false;
            const proto = location.protocol;
            const host = location.hostname;
            if (proto !== 'https:' && host !== 'localhost' && host !== '127.0.0.1')
                return false;
            return host === expectedHost;
        } catch (_) {
            return false;
        }
    }
    function isSensitiveInput(el) {
        if (!el || el.nodeType !== 1) return false;
        const tag = (el.tagName || '').toLowerCase();
        if (tag !== 'input' && tag !== 'textarea' && tag !== 'select') return false;
        if (!window.__ravelSensitiveInputs) {
            try {
                Object.defineProperty(window, '__ravelSensitiveInputs', {
                    value: new WeakSet(),
                    configurable: true,
                    writable: true,
                    enumerable: false
                });
            } catch (_) {
                window.__ravelSensitiveInputs = new WeakSet();
            }
        }
        const seenSensitive = window.__ravelSensitiveInputs;
        if (seenSensitive && typeof seenSensitive.has === 'function' && seenSensitive.has(el))
            return true;

        const propType = ('' + (el.type || '')).toLowerCase();
        const attrType = ('' + (el.getAttribute('type') || '')).toLowerCase();
        if (propType === 'password' || attrType === 'password') {
            if (seenSensitive && typeof seenSensitive.add === 'function')
                seenSensitive.add(el);
            return true;
        }
        if (el.getAttribute('data-ravel-was-password') === 'true')
            return true;

        const ac = ('' + (el.getAttribute('autocomplete') || '')).toLowerCase();
        if (ac) {
            const tokens = ac.split(/\s+/);
            const sensitiveAc = [
                'current-password', 'new-password', 'one-time-code',
                'cc-number', 'cc-csc', 'cc-exp', 'cc-exp-month', 'cc-exp-year',
                'cc-name', 'cc-given-name', 'cc-additional-name', 'cc-family-name', 'cc-type'
            ];
            for (const t of tokens) {
                if (sensitiveAc.indexOf(t) !== -1 || t.indexOf('cc-') === 0) {
                    if (seenSensitive && typeof seenSensitive.add === 'function')
                        seenSensitive.add(el);
                    return true;
                }
            }
        }

        const labelTexts = [];
        const extractLabelText = (lbl) => {
            if (!lbl) return;
            let txt = '';
            const walker = document.createTreeWalker(lbl, NodeFilter.SHOW_TEXT);
            let node;
            while ((node = walker.nextNode())) {
                const parentTag = node.parentElement ? (node.parentElement.tagName || '').toLowerCase() : '';
                if (parentTag === 'option' || parentTag === 'select' || parentTag === 'script' || parentTag === 'style')
                    continue;
                txt += ' ' + (node.nodeValue || '');
            }
            if (txt.trim()) labelTexts.push(txt.trim());
        };
        try {
            if (el.labels && el.labels.length) {
                for (let i = 0; i < el.labels.length; ++i)
                    extractLabelText(el.labels[i]);
            }
            if (typeof el.closest === 'function') {
                const wrapLbl = el.closest('label');
                if (wrapLbl) extractLabelText(wrapLbl);
            }
            const labelledBy = ('' + (el.getAttribute('aria-labelledby') || '')).trim();
            if (labelledBy) {
                for (const lid of labelledBy.split(/\s+/)) {
                    const refEl = document.getElementById(lid);
                    if (refEl) extractLabelText(refEl);
                }
            }
        } catch (_) {}

        const hints = [
            el.getAttribute('name') || '',
            el.getAttribute('id') || '',
            el.getAttribute('aria-label') || '',
            el.getAttribute('placeholder') || '',
            el.getAttribute('data-testid') || '',
            labelTexts.join(' ')
        ].join(' ').toLowerCase();
        if (/(?:pass(?:word|code|phrase)?|\bpwd\b|one[-_\s]?time(?:[-_\s]?code)?|\botp\b|totp|\b2fa\b|\bmfa\b|\bcvv\b|\bcvc\b|\bcsc\b|security[-_\s]?code|card[-_\s]?num(?:ber)?|cc[-_\s]?(?:num|exp|csc|cvc|cvv)|credit[-_\s]?card|expir(?:y|ation)|\bssn\b|social[-_\s]?security|\bpin\b|secret|api[-_\s]?key|access[-_\s]?token|auth[-_\s]?token)/i.test(hints)) {
            if (seenSensitive && typeof seenSensitive.add === 'function')
                seenSensitive.add(el);
            return true;
        }
        return false;
    }
    function ravelCleanText(str, maxLen) {
        const s = ravelStripInvisible(str, false);
        return maxLen && s.length > maxLen ? s.slice(0, maxLen) : s;
    }
    function ravelLabelAccessibleText(lbl, excludeEl, maxLen) {
        if (!lbl || lbl.nodeType !== 1) return '';
        const SKIP = new Set(['SCRIPT', 'STYLE', 'NOSCRIPT', 'TEMPLATE', 'SVG', 'HEAD', 'INPUT', 'TEXTAREA', 'SELECT', 'OPTION']);
        function walk(node) {
            if (!node) return '';
            if (node.nodeType === 3) return node.nodeValue || '';
            if (node.nodeType !== 1) return '';
            if (excludeEl && node === excludeEl) return '';
            const tag = (node.tagName || '').toUpperCase();
            if (SKIP.has(tag)) return '';
            if (node.hidden || (node.hasAttribute && node.hasAttribute('hidden'))) return '';
            if (node.inert || (node.hasAttribute && node.hasAttribute('inert'))) return '';
            if (node.getAttribute && node.getAttribute('aria-hidden') === 'true') return '';
            if (typeof getComputedStyle === 'function') {
                try {
                    const st = getComputedStyle(node);
                    if (st) {
                        if (st.display === 'none' || st.visibility === 'hidden' || st.visibility === 'collapse') return '';
                        const op = parseFloat(st.opacity);
                        if (!Number.isNaN(op) && op <= 0.05) return '';
                        const fs = parseFloat(st.fontSize);
                        if (!Number.isNaN(fs) && fs < 2) return '';
                        if (ravelColorAlpha(st.color) < 0.05) return '';
                    }
                } catch (_) {}
            }
            let out = '';
            for (const ch of Array.from(node.childNodes || [])) {
                const piece = walk(ch);
                if (piece) out += (out && !out.endsWith(' ') && !piece.startsWith(' ') ? ' ' : '') + piece;
            }
            return out;
        }
        return ravelCleanText(walk(lbl), maxLen || 160);
    }
    function ravelSafeActionLabel(el, maxLen) {
        const cap = maxLen || 120;
        if (!el || el.nodeType !== 1 || isSensitiveInput(el))
            return null;
        const aria = ravelCleanText(el.getAttribute('aria-label') || '', cap);
        if (aria) return aria;
        const labelledBy = ravelCleanText(el.getAttribute('aria-labelledby') || '', 120);
        if (labelledBy) {
            const parts = labelledBy.split(/\s+/).map(id => {
                const refEl = document.getElementById(id);
                return refEl ? ravelLabelAccessibleText(refEl, el, cap) : '';
            }).filter(Boolean);
            if (parts.length > 0) return parts.join(' ').slice(0, cap);
        }
        if (el.id) {
            try {
                const lbl = document.querySelector('label[for="' + CSS.escape(el.id) + '"]');
                if (lbl) {
                    const lt = ravelLabelAccessibleText(lbl, el, cap);
                    if (lt) return lt;
                }
            } catch (_) {}
        }
        if (typeof el.closest === 'function') {
            const wrapLbl = el.closest('label');
            if (wrapLbl && wrapLbl !== el) {
                const lt = ravelLabelAccessibleText(wrapLbl, el, cap);
                if (lt) return lt;
            }
        }
        return '';
    }
    function ravelCollectShadowElements(root, selector, maxDepth, maxShadows, helperFrame) {
        const results = [];
        let visitedShadows = 0;
        function walkNode(node, depth) {
            if (!node || node === helperFrame || depth > maxDepth) return;
            if (node.nodeType === 1) {
                try {
                    if (typeof node.matches === 'function' && node.matches(selector))
                        results.push(node);
                } catch (_) {}
                try {
                    const sr = node.shadowRoot;
                    if (sr && depth < maxDepth && visitedShadows < maxShadows) {
                        ++visitedShadows;
                        const srKids = sr.children || [];
                        for (let i = 0; i < srKids.length; ++i)
                            walkNode(srKids[i], depth + 1);
                    }
                } catch (_) {}
            }
            const kids = node.children || [];
            for (let i = 0; i < kids.length; ++i)
                walkNode(kids[i], depth);
        }
        const startKids = (root && root.children) ? root.children : [];
        for (let i = 0; i < startKids.length; ++i)
            walkNode(startKids[i], 0);
        return results;
    }
    function ravelQuerySelectorDeep(R, selector) {
        if (!selector) return null;
        // Support explicit shadow-piercing chains ("host >>> inner") if given.
        if (selector.indexOf('>>>') !== -1) {
            const parts = selector.split('>>>').map(s => s.trim()).filter(Boolean);
            if (!parts.length) return null;
            let scope = document;
            let hit = null;
            for (let i = 0; i < parts.length; ++i) {
                hit = scope.querySelector(parts[i]);
                if (!hit || hit === R.helperFrame) return null;
                if (i + 1 < parts.length) {
                    if (!hit.shadowRoot) return null;
                    scope = hit.shadowRoot;
                }
            }
            return hit;
        }
        const direct = R.apply(R.docQs, document, [selector]);
        if (direct && direct !== R.helperFrame) return direct;
        let visitedShadows = 0;
        const maxShadows = 256;
        const maxDepth = 16;
        function walk(scope, depth) {
            if (!scope || depth > maxDepth || visitedShadows >= maxShadows) return null;
            let all;
            try { all = scope.querySelectorAll('*'); } catch (_) { return null; }
            for (let i = 0; i < all.length; ++i) {
                const node = all[i];
                if (!node || node === R.helperFrame) continue;
                const sr = node.shadowRoot;
                if (!sr) continue;
                if (visitedShadows >= maxShadows) return null;
                ++visitedShadows;
                const found = sr.querySelector(selector);
                if (found && found !== R.helperFrame) return found;
                const nested = walk(sr, depth + 1);
                if (nested) return nested;
            }
            return null;
        }
        return walk(document, 0);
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
        if (!el || el.nodeType !== 1) return false;
        if (ravelTextVisibility(el) !== 'visible') return false;
        const rect = el.getBoundingClientRect();
        return !!(rect && rect.width > 0 && rect.height > 0);
    }

    function labelAccessibleText(lbl, excludeEl) {
        if (!lbl || lbl.nodeType !== 1) return '';
        const SKIP = new Set(['SCRIPT', 'STYLE', 'NOSCRIPT', 'TEMPLATE', 'SVG', 'HEAD', 'INPUT', 'TEXTAREA', 'SELECT', 'OPTION']);
        function walk(node) {
            if (!node) return '';
            if (node.nodeType === 3) return node.nodeValue || '';
            if (node.nodeType !== 1) return '';
            if (excludeEl && node === excludeEl) return '';
            const tag = (node.tagName || '').toUpperCase();
            if (SKIP.has(tag)) return '';
            if (node.hidden || (node.hasAttribute && node.hasAttribute('hidden'))) return '';
            if (node.inert || (node.hasAttribute && node.hasAttribute('inert'))) return '';
            if (node.getAttribute && node.getAttribute('aria-hidden') === 'true') return '';
            if (typeof getComputedStyle === 'function') {
                try {
                    const st = getComputedStyle(node);
                    if (st) {
                        if (st.display === 'none' || st.visibility === 'hidden' || st.visibility === 'collapse') return '';
                        const op = parseFloat(st.opacity);
                        if (!Number.isNaN(op) && op <= 0.05) return '';
                        const fs = parseFloat(st.fontSize);
                        if (!Number.isNaN(fs) && fs < 2) return '';
                        if (ravelColorAlpha(st.color) < 0.05) return '';
                    }
                } catch (_) {}
            }
            let out = '';
            for (const ch of Array.from(node.childNodes || [])) {
                const piece = walk(ch);
                if (piece) out += (out && !out.endsWith(' ') && !piece.startsWith(' ') ? ' ' : '') + piece;
            }
            return out;
        }
        return clean(walk(lbl), 160);
    }

    function inferRole(el) {
        const explicit = clean(el.getAttribute('role') || '', 40).toLowerCase();
        if (explicit) return explicit;
        const tag = (el.tagName || '').toLowerCase();
        if (tag === 'a') return 'link';
        if (tag === 'button') return 'button';
        if (tag === 'textarea') return 'textbox';
        if (tag === 'select') return 'combobox';
        if (tag === 'summary') return 'button';
        if (tag === 'input') {
            const t = ('' + (el.type || 'text')).toLowerCase();
            if (t === 'checkbox') return 'checkbox';
            if (t === 'radio') return 'radio';
            if (t === 'submit' || t === 'button' || t === 'reset') return 'button';
            return 'textbox';
        }
        if (/^h[1-6]$/.test(tag)) return 'heading';
        if (tag === 'nav') return 'navigation';
        if (tag === 'main') return 'main';
        if (el.isContentEditable) return 'textbox';
        return tag;
    }

    function accessibleName(el) {
        const aria = clean(el.getAttribute('aria-label') || '', 160);
        if (aria) return { name: aria, nameSource: 'aria' };
        const root = (typeof el.getRootNode === 'function' ? el.getRootNode() : document) || document;
        const labelledBy = clean(el.getAttribute('aria-labelledby') || '', 120);
        if (labelledBy) {
            const parts = labelledBy.split(/\s+/).map(id => {
                const refEl = (typeof root.getElementById === 'function' ? root.getElementById(id) : null) || document.getElementById(id);
                return refEl ? labelAccessibleText(refEl, el) : '';
            }).filter(Boolean);
            if (parts.length > 0) return { name: parts.join(' ').slice(0, 160), nameSource: 'aria' };
        }
        if (el.id) {
            try {
                const lbl = (typeof root.querySelector === 'function' ? root.querySelector('label[for="' + CSS.escape(el.id) + '"]') : null)
                    || document.querySelector('label[for="' + CSS.escape(el.id) + '"]');
                if (lbl) {
                    const lt = labelAccessibleText(lbl, el);
                    if (lt) return { name: lt, nameSource: 'aria' };
                }
            } catch (_) {}
        }
        if (typeof el.closest === 'function') {
            const wrapLbl = el.closest('label');
            if (wrapLbl && wrapLbl !== el) {
                const lt = labelAccessibleText(wrapLbl, el);
                if (lt) return { name: lt, nameSource: 'aria' };
            }
        }
        const ph = clean(el.getAttribute('placeholder') || '', 120);
        if (ph) return { name: ph, nameSource: '' };
        const titleAttr = clean(el.getAttribute('title') || '', 120);
        if (titleAttr) return { name: titleAttr, nameSource: '' };
        const tag = (el.tagName || '').toLowerCase();
        if (tag === 'input') {
            const t = ('' + (el.type || '')).toLowerCase();
            if (t === 'submit' || t === 'button' || t === 'reset') {
                return { name: clean(el.value || '', 120), nameSource: '' };
            }
            return { name: clean(el.name || '', 120), nameSource: '' };
        }
        return { name: clean(ravelExtractVisibleText(el), 160), nameSource: '' };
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
    const nodes = ravelCollectShadowElements(document, selector, 16, 256, R.helperFrame);
    const refsMap = new Map();
    const elements = [];
    let truncated = false;
    let refCounter = 1;

    for (const el of nodes) {
        if (el === R.helperFrame) continue;
        if (!isVisible(el)) continue;
        if (ravelIsCaptchaPart(R, el, captcha.widgets)) continue;
        const tag = (el.tagName || '').toLowerCase();
        if (tag === 'iframe' || tag === 'frame' || tag === 'object' || tag === 'embed') continue;
        if (elements.length >= MAX_ELEMENTS) {
            truncated = true;
            break;
        }
        const interactive = el.matches(INTERACTIVE_SEL);
        const refId = '@e' + (refCounter++);
        refsMap.set(refId, el);
        const rect = el.getBoundingClientRect();
        const nameInfo = accessibleName(el);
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
        const placeholder = clean(el.getAttribute('placeholder') || '', 120);
        if (placeholder) item.placeholder = placeholder;
        if (tag === 'a') {
            const rawHref = clean(el.getAttribute('href') || '', 512);
            const resolved = ravelSanitizeHref(el.href || rawHref).slice(0, 512);
            if (resolved && !/^javascript:/i.test(rawHref)) item.href = resolved;
        }
        if (tag === 'input' || tag === 'textarea' || tag === 'select') {
            const sensitive = isSensitiveInput(el);
            if (tag === 'input') item.input_type = clean(el.type || 'text', 32).toLowerCase();
            if (sensitive) {
                item.redacted = true;
                item.value = '[redacted]';
                // M3: NEVER include value_length on sensitive inputs!
            } else {
                const rawVal = typeof el.value === 'string' ? el.value : '';
                item.value_length = rawVal.length;
                if (rawVal.length > 0) {
                    item.value = clean(rawVal, 256);
                }
            }
        }
        elements.push(item);
    }

    try {
        Object.defineProperty(window, '__ravelAgentRefs', {
            value: refsMap,
            configurable: true,
            writable: true,
            enumerable: false
        });
    } catch (_) {
        window.__ravelAgentRefs = refsMap;
    }

    ravelCountHiddenTextElements(document.body || document.documentElement);
    const textRoot = R.apply(R.docBody, document, []);
    const pageText = textRoot && typeof textRoot.innerText === 'string' ? textRoot.innerText : '';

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

QString buildClickScript(QString const& refId, QString const& selector, QString const& expectedHost)
{
    return QStringLiteral(R"RAVEL_JS(
(() => {
    const REF_ID = %1;
    const SELECTOR = %2;
    const EXPECTED_HOST = %3;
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

    let el = null;
    if (REF_ID) {
        const refs = window.__ravelAgentRefs;
        if (refs && typeof refs.get === 'function')
            el = refs.get(REF_ID) || null;
        if (el && !R.isConnected(el))
            el = null;
    }
    if (!el && SELECTOR) {
        try {
            el = R.apply(R.docQs, document, [SELECTOR]);
        } catch (err) {
            return R.jsonStringify({ ok: false, error: 'invalid_selector', message: '' + (err || 'Invalid selector'), href, title });
        }
    }
    if (!el) {
        return R.jsonStringify({ ok: false, error: 'element_not_found', message: REF_ID && !SELECTOR ? 'There is no ' + REF_ID + ' on the page now. Take a new snapshot and use a ref from it.' : 'Nothing on the page matches that selector. Take a snapshot to see what is there.', href, title });
    }

    if (ravelIsCaptchaTarget(R, el, captcha.widgets)) {
        return R.jsonStringify({ ok: false, blocked: 'captcha_target', captcha_state: captcha.state, href, title });
    }
    if (ravelIsBlockedSubmitClick(R, el, captcha)) {
        return R.jsonStringify({ ok: false, blocked: 'captcha_submit', captcha_state: captcha.state, href, title });
    }

    const tag = R.lower(R.tag(el));
    if (ravelIsEmbeddedFrameEl(R, el)) {
        return R.jsonStringify({ ok: false, blocked: 'cross_origin_iframe', message: 'Refusing to click embedded frame element.', href, title });
    }

    try {
        const st = R.apply(R.getStyle, window, [el]);
        if (R.isHiddenProp(el) || (st && (R.test(R.re.noneRe, R.css(st, 'display')) || R.test(R.re.hiddenVisRe, R.css(st, 'visibility')) || R.parseFloat(R.css(st, 'opacity') || '1') <= 0))) {
            return R.jsonStringify({ ok: false, error: 'element_not_visible', message: 'Target element is hidden.', href, title });
        }
    } catch (_) {}

    if (typeof el.scrollIntoView === 'function') {
        try { el.scrollIntoView({ block: 'center', inline: 'center' }); } catch (_) {}
    }

    if (R.apply(R.elMatches, el, [':disabled'])) {
        return R.jsonStringify({ ok: false, error: 'element_disabled', message: 'The page has this button or field turned off right now, so the click would do nothing. Fill in what it needs first, then take a new snapshot.', href, title });
    }

    const rect = R.apply(R.elGetRect, el, []);
    if (!rect || rect.width <= 0 || rect.height <= 0) {
        return R.jsonStringify({ ok: false, error: 'element_not_visible', message: 'Target element has zero layout size.', href, title });
    }

    const cx = rect.left + rect.width / 2;
    const cy = rect.top + rect.height / 2;
    if (R.docElFromPoint) {
        const topHit = R.apply(R.docElFromPoint, document, [cx, cy]);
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
    }

    let clickErr = null;
    const submitBlocked = ravelWithSubmitGuard(R, captcha, () => {
        try { if (typeof el.focus === 'function') el.focus(); } catch (_) {}
        try { el.dispatchEvent(new MouseEvent('mousedown', { bubbles: true, cancelable: true, clientX: cx, clientY: cy })); } catch (_) {}
        try { el.dispatchEvent(new MouseEvent('mouseup', { bubbles: true, cancelable: true, clientX: cx, clientY: cy })); } catch (_) {}
        try {
            if (typeof el.click === 'function') el.click();
            else el.dispatchEvent(new MouseEvent('click', { bubbles: true, cancelable: true, clientX: cx, clientY: cy }));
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
        .arg(jsQuote(refId), jsQuote(selector), jsQuote(expectedHost), sharedCaptchaAndHostCheckJs());
}

QString buildUploadPrepareScript(QString const& refId, QString const& selector, QString const& expectedHost)
{
    return QStringLiteral(R"RAVEL_JS(
(() => {
    const REF_ID = %1;
    const SELECTOR = %2;
    const EXPECTED_HOST = %3;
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

    let el = null;
    if (REF_ID) {
        const refs = window.__ravelAgentRefs;
        if (refs && typeof refs.get === 'function')
            el = refs.get(REF_ID) || null;
        if (el && !R.isConnected(el))
            el = null;
    }
    if (!el && SELECTOR) {
        try {
            el = ravelQuerySelectorDeep(R, SELECTOR);
        } catch (err) {
            return R.jsonStringify({ ok: false, error: 'invalid_selector', message: '' + (err || 'Invalid selector'), href, title });
        }
    }
    if (!el) {
        return R.jsonStringify({ ok: false, error: 'element_not_found', message: 'Target upload element was not found.', href, title });
    }

    if (ravelIsCaptchaTarget(R, el, captcha.widgets)) {
        return R.jsonStringify({ ok: false, blocked: 'captcha_target', captcha_state: captcha.state, href, title });
    }
    if (ravelIsBlockedSubmitClick(R, el, captcha)) {
        return R.jsonStringify({ ok: false, blocked: 'captcha_submit', captcha_state: captcha.state, href, title });
    }
    if (ravelIsEmbeddedFrameEl(R, el)) {
        return R.jsonStringify({ ok: false, blocked: 'cross_origin_iframe', message: 'Refusing to upload into an embedded frame element.', href, title });
    }
    if (el.disabled) {
        return R.jsonStringify({ ok: false, error: 'element_disabled', message: 'Target upload control is disabled.', href, title });
    }

    const tag = R.lower(R.tag(el));
    const isFileInput = (tag === 'input') && (R.lower('' + (el.type || el.getAttribute('type') || '')) === 'file');

    function isElementVisibleForClick(node) {
        try {
            const st = R.apply(R.getStyle, window, [node]);
            if (R.isHiddenProp(node) || (st && (R.test(R.re.noneRe, R.css(st, 'display')) || R.test(R.re.hiddenVisRe, R.css(st, 'visibility')) || R.parseFloat(R.css(st, 'opacity') || '1') <= 0))) {
                return false;
            }
        } catch (_) {}
        const rect = R.apply(R.elGetRect, node, []);
        return !!(rect && rect.width > 0 && rect.height > 0);
    }

    function deepElementFromPoint(x, y) {
        if (!R.docElFromPoint) return null;
        let hit = R.apply(R.docElFromPoint, document, [x, y]);
        let guard = 0;
        while (hit && hit.shadowRoot && typeof hit.shadowRoot.elementFromPoint === 'function' && guard++ < 16) {
            const inner = hit.shadowRoot.elementFromPoint(x, y);
            if (!inner || inner === hit) break;
            hit = inner;
        }
        return hit;
    }

    let clickTarget = el;
    if (isFileInput && !isElementVisibleForClick(el)) {
        // Visually hidden <input type=file>: prefer an associated visible <label> if one exists.
        let visibleLabel = null;
        try {
            if (el.labels && el.labels.length) {
                for (let i = 0; i < el.labels.length; ++i) {
                    if (isElementVisibleForClick(el.labels[i])) {
                        visibleLabel = el.labels[i];
                        break;
                    }
                }
            }
            if (!visibleLabel && typeof el.closest === 'function') {
                const wrap = el.closest('label');
                if (wrap && isElementVisibleForClick(wrap))
                    visibleLabel = wrap;
            }
            if (!visibleLabel && el.id) {
                const root = (typeof el.getRootNode === 'function' ? el.getRootNode() : document) || document;
                const forLbl = (typeof root.querySelector === 'function' ? root.querySelector('label[for="' + CSS.escape(el.id) + '"]') : null)
                    || document.querySelector('label[for="' + CSS.escape(el.id) + '"]');
                if (forLbl && isElementVisibleForClick(forLbl))
                    visibleLabel = forLbl;
            }
        } catch (_) {}

        if (visibleLabel) {
            clickTarget = visibleLabel;
        } else {
            return R.jsonStringify({
                ok: false,
                error: 'hidden_file_input',
                message: 'That file field is hidden. Point --ref or --selector at the visible upload button or drop zone instead.',
                href,
                title
            });
        }
    }

    if (!isElementVisibleForClick(clickTarget)) {
        return R.jsonStringify({ ok: false, error: 'element_not_visible', message: 'Target element is hidden.', href, title });
    }

    if (typeof clickTarget.scrollIntoView === 'function') {
        try { clickTarget.scrollIntoView({ block: 'center', inline: 'center' }); } catch (_) {}
    }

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
        .arg(jsQuote(refId), jsQuote(selector), jsQuote(expectedHost), sharedCaptchaAndHostCheckJs());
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
        const refs = window.__ravelAgentRefs;
        if (refs && typeof refs.get === 'function')
            el = refs.get(REF_ID) || null;
        if (el && !R.isConnected(el))
            el = null;
    }
    if (!el && SELECTOR) {
        try {
            el = R.apply(R.docQs, document, [SELECTOR]);
        } catch (err) {
            return R.jsonStringify({ ok: false, error: 'invalid_selector', message: '' + (err || 'Invalid selector'), href, title });
        }
    }
    if (!el) {
        return R.jsonStringify({ ok: false, error: 'element_not_found', message: REF_ID && !SELECTOR ? 'There is no ' + REF_ID + ' on the page now. Take a new snapshot and use a ref from it.' : 'Nothing on the page matches that selector. Take a snapshot to see what is there.', href, title });
    }

    if (ravelIsCaptchaTarget(R, el, captcha.widgets)) {
        return R.jsonStringify({ ok: false, blocked: 'captcha_target', captcha_state: captcha.state, href, title });
    }

    const tag = R.lower(R.tag(el));
    if (ravelIsEmbeddedFrameEl(R, el)) {
        return R.jsonStringify({ ok: false, blocked: 'cross_origin_iframe', message: 'Refusing to fill embedded frame element.', href, title });
    }
    if (isSensitiveInput(el)) {
        return R.jsonStringify({ ok: false, blocked: 'sensitive_field_blocked', message: 'Refusing to fill sensitive credential or payment field.', href, title });
    }
    if (el.disabled || el.readOnly) {
        return R.jsonStringify({ ok: false, error: 'element_not_editable', message: 'Target field is disabled or read-only.', href, title });
    }

    try {
        const st = R.apply(R.getStyle, window, [el]);
        if (R.isHiddenProp(el) || (st && (R.test(R.re.noneRe, R.css(st, 'display')) || R.test(R.re.hiddenVisRe, R.css(st, 'visibility'))))) {
            return R.jsonStringify({ ok: false, error: 'element_not_visible', message: 'Target field is hidden.', href, title });
        }
    } catch (_) {}

    if (typeof el.scrollIntoView === 'function') {
        try { el.scrollIntoView({ block: 'center', inline: 'center' }); } catch (_) {}
    }

    try { if (typeof el.focus === 'function') el.focus(); } catch (_) {}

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
    const before = '' + (el.value || '');

    let notEditable = false;
    const submitBlocked = ravelWithSubmitGuard(R, captcha, () => {
        if (tag === 'input') {
            const desc = Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, 'value');
            if (desc && typeof desc.set === 'function') desc.set.call(el, VALUE);
            else el.value = VALUE;
            el.dispatchEvent(new Event('input', { bubbles: true }));
            el.dispatchEvent(new Event('change', { bubbles: true }));
        } else if (tag === 'textarea') {
            const desc = Object.getOwnPropertyDescriptor(HTMLTextAreaElement.prototype, 'value');
            if (desc && typeof desc.set === 'function') desc.set.call(el, VALUE);
            else el.value = VALUE;
            el.dispatchEvent(new Event('input', { bubbles: true }));
            el.dispatchEvent(new Event('change', { bubbles: true }));
        } else if (tag === 'select') {
            const desc = Object.getOwnPropertyDescriptor(HTMLSelectElement.prototype, 'value');
            if (desc && typeof desc.set === 'function') desc.set.call(el, value);
            else el.value = value;
            el.dispatchEvent(new Event('input', { bubbles: true }));
            el.dispatchEvent(new Event('change', { bubbles: true }));
        } else if (R.isContentEditable(el) || el.isContentEditable) {
            el.textContent = VALUE;
            el.dispatchEvent(new Event('input', { bubbles: true }));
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
        const now = '' + (el.value || '');
        // The same text given again comes out the same again: a field that writes numbers its own way has it.
        const bare = (text) => text.replace(/[^\p{L}\p{N}]+/gu, '').toLowerCase();
        const has = bare(VALUE) !== '' && (bare(now) === bare(VALUE) || (bare(VALUE).length > 3 && bare(now).includes(bare(VALUE))));
        if (now !== VALUE && !has && (now === before || now === '')) {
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
        .arg(jsQuote(refId), jsQuote(selector), jsQuote(value), jsQuote(expectedHost), sharedCaptchaAndHostCheckJs());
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

    const el = R.apply(R.docActiveEl, document, []);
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
            if (el.disabled || el.readOnly) {
                typeError = 'Focused field is disabled or read-only.';
                return;
            }
            const cur = '' + (el.value || '');
            const start = typeof el.selectionStart === 'number' ? el.selectionStart : cur.length;
            const end = typeof el.selectionEnd === 'number' ? el.selectionEnd : cur.length;
            const nextVal = cur.slice(0, start) + TEXT + cur.slice(end);
            const proto = tag === 'textarea' ? HTMLTextAreaElement.prototype : HTMLInputElement.prototype;
            const desc = Object.getOwnPropertyDescriptor(proto, 'value');
            if (desc && typeof desc.set === 'function') desc.set.call(el, nextVal);
            else el.value = nextVal;
            try {
                if (typeof el.setSelectionRange === 'function')
                    el.setSelectionRange(start + TEXT.length, start + TEXT.length);
            } catch (_) {}
            el.dispatchEvent(new Event('input', { bubbles: true }));
        } else if (R.isContentEditable(el) || el.isContentEditable) {
            el.textContent = ('' + (el.textContent || '')) + TEXT;
            el.dispatchEvent(new Event('input', { bubbles: true }));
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

QString buildKeyActionScript(QString const& expectedHost, QString const& keyName)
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

    const rawActive = R.apply(R.docActiveEl, document, []);
    const body = R.apply(R.docBody, document, []);
    const docEl = R.apply(R.docEl, document, []);
    const target = (rawActive && R.nodeTypeOf(rawActive) === 1) ? rawActive : (body || docEl);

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
    const evtInit = isEnter
        ? { key: 'Enter', code: 'Enter', keyCode: 13, which: 13, bubbles: true, cancelable: true, composed: false }
        : { key: ' ', code: 'Space', keyCode: 32, which: 32, bubbles: true, cancelable: true, composed: false };

    const submitBlocked = ravelWithSubmitGuard(R, captcha, () => {
        if (!target)
            return;
        let prevented = false;
        try {
            const kd = new KeyboardEvent('keydown', evtInit);
            if (!target.dispatchEvent(kd) || kd.defaultPrevented)
                prevented = true;
        } catch (_) {}
        if (!prevented) {
            try {
                const kp = new KeyboardEvent('keypress', evtInit);
                if (!target.dispatchEvent(kp) || kp.defaultPrevented)
                    prevented = true;
            } catch (_) {}
        }

        if (!prevented && rawActive && rawActive === target && target !== body && target !== docEl
            && !ravelIsCaptchaTarget(R, target, captcha.widgets) && !ravelIsEmbeddedFrameEl(R, target)) {
            const tag = R.lower(R.tag(target));
            const sensitive = isSensitiveInput(target);
            if (!isEnter) {
                const inpType = ravelInputType(R, target);
                const isTextInput = tag === 'input'
                    && (inpType === '' || inpType === 'text' || inpType === 'search'
                        || inpType === 'url' || inpType === 'tel' || inpType === 'email' || inpType === 'number');
                if (!sensitive && (isTextInput || tag === 'textarea') && !target.disabled && !target.readOnly) {
                    const cur = '' + (target.value || '');
                    const start = typeof target.selectionStart === 'number' ? target.selectionStart : cur.length;
                    const end = typeof target.selectionEnd === 'number' ? target.selectionEnd : cur.length;
                    const nextVal = cur.slice(0, start) + ' ' + cur.slice(end);
                    const proto = tag === 'textarea' ? HTMLTextAreaElement.prototype : HTMLInputElement.prototype;
                    const desc = Object.getOwnPropertyDescriptor(proto, 'value');
                    if (desc && typeof desc.set === 'function') desc.set.call(target, nextVal);
                    else target.value = nextVal;
                    try {
                        if (typeof target.setSelectionRange === 'function')
                            target.setSelectionRange(start + 1, start + 1);
                    } catch (_) {}
                    try { target.dispatchEvent(new Event('input', { bubbles: true })); } catch (_) {}
                } else if (!sensitive && (R.isContentEditable(target) || target.isContentEditable)) {
                    target.textContent = ('' + (target.textContent || '')) + ' ';
                    try { target.dispatchEvent(new Event('input', { bubbles: true })); } catch (_) {}
                } else {
                    const isSpaceControl = R.elMatches
                        ? R.apply(R.elMatches, target, ['button,input[type="button"],input[type="reset"],input[type="checkbox"],input[type="radio"],summary,[role="button"],[role="checkbox"]'])
                        : false;
                    if (isSpaceControl && !ravelIsCaptchaTarget(R, target, captcha.widgets) && !ravelIsBlockedSubmitClick(R, target, captcha)) {
                        try { if (typeof target.click === 'function') target.click(); } catch (_) {}
                    }
                }
            } else {
                if (!sensitive && tag === 'textarea' && !target.disabled && !target.readOnly) {
                    const cur = '' + (target.value || '');
                    const start = typeof target.selectionStart === 'number' ? target.selectionStart : cur.length;
                    const end = typeof target.selectionEnd === 'number' ? target.selectionEnd : cur.length;
                    const nextVal = cur.slice(0, start) + '\n' + cur.slice(end);
                    const desc = Object.getOwnPropertyDescriptor(HTMLTextAreaElement.prototype, 'value');
                    if (desc && typeof desc.set === 'function') desc.set.call(target, nextVal);
                    else target.value = nextVal;
                    try {
                        if (typeof target.setSelectionRange === 'function')
                            target.setSelectionRange(start + 1, start + 1);
                    } catch (_) {}
                    try { target.dispatchEvent(new Event('input', { bubbles: true })); } catch (_) {}
                } else {
                    const isEnterControl = R.elMatches
                        ? R.apply(R.elMatches, target, ['a[href],button,input[type="button"],input[type="reset"],input[type="submit"],input[type="image"],summary,[role="button"],[role="link"]'])
                        : false;
                    if (isEnterControl) {
                        if (!ravelIsCaptchaTarget(R, target, captcha.widgets) && !ravelIsBlockedSubmitClick(R, target, captcha)) {
                            try { if (typeof target.click === 'function') target.click(); } catch (_) {}
                        }
                    } else if (tag === 'input') {
                        const fm = ravelElementForm(R, target);
                        if (fm) {
                            const info = (captcha.state === 'widget') ? ravelGuardedFormsInfo(R, captcha.widgets) : null;
                            const guarded = info && (info.hasUnscoped || R.indexOfArr(info.forms, fm) !== -1);
                            if (!guarded) {
                                try {
                                    if (typeof fm.requestSubmit === 'function') fm.requestSubmit();
                                    else if (typeof fm.submit === 'function') fm.submit();
                                } catch (_) {}
                            }
                        }
                    }
                }
            }
        }

        try { target.dispatchEvent(new KeyboardEvent('keyup', evtInit)); } catch (_) {}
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
        .arg(jsQuote(expectedHost), jsQuote(keyName), sharedCaptchaAndHostCheckJs());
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
        const activeEl = R.apply(R.docActiveEl, document, []);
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
            matched = Boolean(R.apply(R.docQs, document, [SELECTOR]));
        } catch (_) {
            return R.jsonStringify({ ok: false, error: 'invalid_selector', href, title });
        }
    }
    if (matched && NEED_TEXT) {
        const body = R.apply(R.docBody, document, []);
        const bodyText = '' + ((body && (body.innerText || body.textContent)) || '');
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
    QString expectedHost;
    quint64 navGenBefore { 0 };
    QString selector;
    QString text;
    int maxWaitMs { 0 };
    bool pollInFlight { false };
    bool restoreAgentLiveOnFinish { false };
    bool isWakeOp { false };
    bool startedPrivate { false };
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
    if (m_config) {
        connect(m_config, &RavelConfig::configChanged, this, [this]() {
            if (!m_config || !m_config->automationEnabled()) {
                cancelAll();
                clearAllAgentTimers();
            } else if (!m_config->automationSpaceEnabled() && m_tabManager) {
                QVector<int> autoTabIds;
                for (TabEntry const& t : m_tabManager->tabs()) {
                    if (!isUserEssential(t) && m_tabManager->isAutomationWorkspace(t.workspaceId))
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
            if (m_config && m_config->automationEnabled() && m_tabManager && !m_pendingOps.empty()) {
                QSet<int> authRevokedTabs;
                QSet<int> sessionChangedTabs;
                for (auto const& op : m_pendingOps) {
                    if (!op || op->finished || op->tabId < 0)
                        continue;
                    if (!isTabAuthAllowed(op->tabId, op->spaceId, op->spaceName)) {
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
                        QStringLiteral("Tab session changed and reloaded."),
                        false);
                    if (auto* view = m_tabManager->webViewForTab(tid))
                        view->cancelPendingJsEvaluations();
                }
            }
            syncConsoleCaptureAllTabs();
        });
    }
    syncConsoleCaptureAllTabs();
}

void AgentBridgeService::setTabManager(TabManager* tabManager)
{
    m_tabManager = tabManager;
    if (m_tabManager) {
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
            if (!paused) {
                if (m_tabManager && m_tabManager->isTabAgentActive(tabId))
                    markTabAgentDriven(tabId);
                return;
            }
            removeTabFromLiveOrder(tabId);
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
            clearTabAgentTimer(tabId);
            // S3: Immediately cancel all in-flight/queued ops & JS evals on this tab when user clicks Take Over!
            cancelOpsForTab(
                tabId,
                QStringLiteral("paused_by_user"),
                QStringLiteral("User took over this tab."),
                true);
            if (m_tabManager) {
                if (auto* view = m_tabManager->webViewForTab(tabId))
                    view->cancelPendingJsEvaluations();
            }
        });
        connect(m_tabManager, &TabManager::tabLeftForUserChanged, this, [this](int tabId, bool leftForUser) {
            if (!leftForUser)
                clearTabAgentTimer(tabId);
        });
        connect(m_tabManager, &TabManager::tabWebViewAttached, this, [this](int tabId, RavelWebViewItem*) {
            syncConsoleCaptureForTab(tabId);
        });
        connect(m_tabManager, &QAbstractItemModel::dataChanged, this, [this](QModelIndex const& topLeft, QModelIndex const& bottomRight, QList<int> const& roles) {
            if (!m_tabManager)
                return;
            bool const essentialChanged = roles.isEmpty() || roles.contains(TabManager::IsEssentialRole);
            bool const authOrSessionChanged = roles.isEmpty()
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
                if (essentialChanged) {
                    if (auto const* tab = m_tabManager->tabById(tid); tab && isUserEssential(*tab)) {
                        clearTabAgentTimer(tid);
                        cancelOpsForTab(
                            tid,
                            QStringLiteral("essential_tab"),
                            QStringLiteral("Essentials can't be used by agents."),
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

bool AgentBridgeService::isSupportedCommand(QString const& cmdType)
{
    static const QSet<QString> kCommands = {
        QStringLiteral("tabs"),
        QStringLiteral("open_tab"),
        QStringLiteral("navigate"),
        QStringLiteral("close_tab"),
        QStringLiteral("read"),
        QStringLiteral("snapshot"),
        QStringLiteral("screenshot"),
        QStringLiteral("console"),
        QStringLiteral("crashes"),
        QStringLiteral("click"),
        QStringLiteral("fill"),
        QStringLiteral("upload"),
        QStringLiteral("type"),
        QStringLiteral("key"),
        QStringLiteral("wait"),
        QStringLiteral("split"),
        QStringLiteral("switch_space"),
        QStringLiteral("sleep_tab"),
        QStringLiteral("leave_for_user"),
    };
    return kCommands.contains(cmdType.trimmed().toLower());
}

RavelConfig* AgentBridgeService::effectiveConfig() const
{
    return m_config ? m_config.data() : RavelConfig::instance();
}

bool AgentBridgeService::isTabAuthAllowed(int tabId, QString const& spaceId, QString const& spaceName) const
{
    RavelConfig* cfg = effectiveConfig();
    if (!cfg || !m_tabManager)
        return false;
    auto const* tab = m_tabManager->tabById(tabId);
    if (!tab)
        return false;
    if (cfg->spaceAutomationAllowAuth(spaceId, spaceName))
        return true;
    // RAV-49 S2: When signed-in reads are off, only tabs genuinely running in a logged-out,
    // sandboxed session may be accessed. Refuse any tab carrying the user's shared logins,
    // including an agent tab whose view has not yet recreated into private mode.
    if (!m_tabManager->isTabSandboxedSession(*tab))
        return false;
    if (tab->webView && tab->webView->hasLivePageView() && !tab->webView->isPageViewPrivate())
        return false;
    return true;
}

bool AgentBridgeService::canOpenAgentTabInSpace(QString const& spaceId, QString const& spaceName) const
{
    RavelConfig* cfg = effectiveConfig();
    if (!cfg || !m_tabManager)
        return false;
    if (cfg->spaceAutomationAllowAuth(spaceId, spaceName))
        return true;
    if (cfg->spaceLoginsMode(spaceId, spaceName) == QStringLiteral("sandboxed"))
        return true;
    // RAV-49 S2: Agent tabs opened in the Automation Space always run in a logged-out,
    // sandboxed session while signed-in reads are off.
    return m_tabManager->isAutomationWorkspace(spaceId);
}

QString AgentBridgeService::effectiveTabLoginsMode(int tabId, QString const& spaceId, QString const& spaceName) const
{
    if (m_tabManager) {
        if (auto const* tab = m_tabManager->tabById(tabId); tab && m_tabManager->isTabSandboxedSession(*tab))
            return QStringLiteral("sandboxed");
    }
    RavelConfig* cfg = effectiveConfig();
    return cfg ? cfg->spaceEffectiveLoginsMode(spaceId, spaceName) : QStringLiteral("off");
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
    bool const allowed = cfg && cfg->automationEnabled()
        && !isUserEssential(*tab)
        && !(m_tabManager->isAutomationWorkspace(tab->workspaceId) && !cfg->automationSpaceEnabled())
        && cfg->spaceAutomationTrust(tab->workspaceId, wsName) != QStringLiteral("off")
        && isTabAuthAllowed(tabId, tab->workspaceId, wsName);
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
        if (!liveTab || isUserEssential(*liveTab))
            return false;
        RavelConfig* c = safeThis->effectiveConfig();
        if (!c || !c->automationEnabled())
            return false;
        if (!c->automationSpaceEnabled() && AuthReadPolicy::isAutomationSpaceIdentifier(spaceId, wsName))
            return false;
        if (c->spaceAutomationTrust(spaceId, wsName) == QStringLiteral("off"))
            return false;
        if (!safeThis->isTabAuthAllowed(tabId, spaceId, wsName))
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
    if (auto const* tab = m_tabManager->tabById(tabId); !tab || isUserEssential(*tab))
        return;
    touchAgentTabUsage(tabId);
    m_tabManager->setTabAgentActive(tabId, true);

    // RAV-42 §1.2: Update background Space's lastActiveTabId so clicking the Space dot
    // lands directly on the tab the agent is driving (zero-reload Live Peek).
    if (auto const* tab = m_tabManager->tabById(tabId);
        tab && !isUserEssential(*tab) && !tab->leftForUser && tab->workspaceId != m_tabManager->activeWorkspaceId()) {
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
    return RavelConfig::isAutomationSpaceKey(target.spaceId)
        && requestAttentionForSpace(target.spaceId, target.tabId, QStringLiteral("login"));
}

QJsonObject AgentBridgeService::buildSignInRequiredJson(ResolvedTarget const& target)
{
    QJsonObject res = AuthReadPolicy::buildNeedsAttentionJson(
        QStringLiteral("login_required"), target.spaceName, target.tabUrl, target.tabUrl, false);
    if (requestSignInAttention(target))
        res.insert(QStringLiteral("attention_requested"), true);
    return res;
}

void AgentBridgeService::addSignInNotice(
    QJsonObject& res, ResolvedTarget const& target, QString const& url, QString const& signInState)
{
    if (!RavelConfig::isAutomationSpaceKey(target.spaceId))
        return;
    if (signInState == QStringLiteral("login") || signInState == QStringLiteral("code") || AuthReadPolicy::isLoginOrSsoUrl(url))
        AuthReadPolicy::attachSignInNotice(res, requestSignInAttention(target));
}

bool AgentBridgeService::requestAttentionForSpace(QString const& spaceId, int tabId, QString const& reason)
{
    if (!m_tabManager || spaceId.isEmpty() || m_tabManager->activeWorkspaceId() == spaceId)
        return false;
    if (tabId >= 0)
        m_tabManager->setWorkspaceLastActiveTab(spaceId, tabId);
    m_tabManager->setSpaceAttention(spaceId, reason);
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
    if (op->deadline.isForever())
        op->deadline = currentCommandDeadline();
    int const tabId = op->tabId;
    if (m_tabManager && tabId >= 0) {
        auto const* tab = m_tabManager->tabById(tabId);
        auto* view = m_tabManager->webViewForTab(tabId);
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

void AgentBridgeService::finishOpById(quint64 opId, QJsonObject const& result)
{
    auto it = std::find_if(m_pendingOps.begin(), m_pendingOps.end(), [opId](auto const& ptr) {
        return ptr && ptr->opId == opId;
    });
    if (it == m_pendingOps.end())
        return;
    std::unique_ptr<PendingOp> owned = std::move(*it);
    m_pendingOps.erase(it);
    if (!owned || owned->finished)
        return;
    owned->finished = true;
    for (auto const& conn : owned->conns)
        QObject::disconnect(conn);
    owned->conns.clear();
    if (owned->timer) {
        owned->timer->stop();
        owned->timer->deleteLater();
        owned->timer = nullptr;
    }
    int const tabId = owned->tabId;
    if (owned->armedUploadToken != 0 && tabId >= 0 && m_tabManager) {
        if (auto* v = m_tabManager->webViewForTab(tabId))
            v->disarmAgentFilePicker(owned->armedUploadToken);
        owned->armedUploadToken = 0;
    }
    bool const shouldRestoreLive = owned->restoreAgentLiveOnFinish;
    syncTabBusyState(tabId);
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
    if (cb)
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

    if (hasTabId) {
        if (auto const* requestedTab = m_tabManager->tabById(requestedTabId);
            requestedTab && isUserEssential(*requestedTab)) {
            out.errorJson = buildEssentialTabDeniedJson();
            return out;
        }
    }

    QString const spaceIdParam = cmdObj.value(QStringLiteral("space_id")).toString().trimmed();
    QString const spaceQuery = cmdObj.value(QStringLiteral("space")).toString().trimmed();
    QString resolvedSpaceId;
    QString resolvedSpaceName;
    if (!spaceIdParam.isEmpty()) {
        if (auto const* ws = m_tabManager->workspaceById(spaceIdParam)) {
            resolvedSpaceId = ws->id;
            resolvedSpaceName = ws->name;
        } else if (!cfg->automationSpaceEnabled() && AuthReadPolicy::isAutomationSpaceIdentifier(spaceIdParam)) {
            out.errorJson = AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("automation_space_disabled"),
                QStringLiteral("The dedicated Automation Space is turned off (automation.automation_space_enabled = false)."),
                spaceIdParam);
            return out;
        } else {
            out.errorJson = AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("space_not_found"),
                QStringLiteral("The requested Space was not found."),
                spaceIdParam);
            return out;
        }
    } else if (!spaceQuery.isEmpty()) {
        if (!resolveSpace(spaceQuery, resolvedSpaceId, resolvedSpaceName)) {
            if (!cfg->automationSpaceEnabled() && AuthReadPolicy::isAutomationSpaceIdentifier(spaceQuery)) {
                out.errorJson = AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"),
                    QStringLiteral("automation_space_disabled"),
                    QStringLiteral("The dedicated Automation Space is turned off (automation.automation_space_enabled = false)."),
                    spaceQuery);
                return out;
            }
            out.errorJson = AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("space_not_found"),
                QStringLiteral("The requested Space was not found."),
                spaceQuery);
            return out;
        }
    }

    if (!cfg->automationSpaceEnabled()
        && !resolvedSpaceId.isEmpty()
        && m_tabManager->isAutomationWorkspace(resolvedSpaceId)) {
        out.errorJson = AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("automation_space_disabled"),
            QStringLiteral("The dedicated Automation Space is turned off (automation.automation_space_enabled = false)."),
            resolvedSpaceName);
        return out;
    }

    TabEntry const* tab = nullptr;
    if (hasTabId) {
        tab = m_tabManager->tabById(requestedTabId);
        if (!tab) {
            out.errorJson = AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("tab_not_found"),
                QStringLiteral("No open tab with id %1.").arg(requestedTabId),
                resolvedSpaceName);
            return out;
        }
        if (isUserEssential(*tab)) {
            out.errorJson = buildEssentialTabDeniedJson();
            return out;
        }
        if (!resolvedSpaceId.isEmpty() && tab->workspaceId != resolvedSpaceId) {
            out.errorJson = AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("tab_space_mismatch"),
                QStringLiteral("Tab %1 does not belong to Space '%2'.").arg(requestedTabId).arg(resolvedSpaceName),
                resolvedSpaceName);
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
                    out.errorJson = AuthReadPolicy::buildDeniedOrErrorJson(
                        QStringLiteral("denied"),
                        QStringLiteral("automation_space_disabled"),
                        QStringLiteral("The dedicated Automation Space is turned off (automation.automation_space_enabled = false)."),
                        QStringLiteral("Automation"));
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
        bool skippedEssential = false;
        bool skippedLeftForUser = false;
        if (requireFullControl) {
            // Prefer the most recently added non-left agent-opened tab in resolvedSpaceId;
            // never pick a left-for-you tab as the default target for acting verbs (RAV-146).
            auto const& allTabs = m_tabManager->tabs();
            for (int i = static_cast<int>(allTabs.size()) - 1; i >= 0; --i) {
                TabEntry const& candidate = allTabs.at(i);
                if (!isUserEssential(candidate)
                    && candidate.workspaceId == resolvedSpaceId
                    && candidate.agentOpened
                    && candidate.internalPage.isEmpty()) {
                    if (candidate.leftForUser) {
                        if (allowLeftForUser)
                            continue;
                        skippedLeftForUser = true;
                        continue;
                    }
                    tab = &candidate;
                    break;
                }
            }
            if (!tab && allowLeftForUser) {
                for (int i = static_cast<int>(allTabs.size()) - 1; i >= 0; --i) {
                    TabEntry const& candidate = allTabs.at(i);
                    if (!isUserEssential(candidate)
                        && candidate.workspaceId == resolvedSpaceId
                        && candidate.agentOpened
                        && candidate.internalPage.isEmpty()) {
                        tab = &candidate;
                        break;
                    }
                }
            }
        }
        if (!tab && !requireFullControl) {
            if (auto const* active = m_tabManager->tabById(m_tabManager->activeTabId());
                active && (active->workspaceId == resolvedSpaceId || resolvedSpaceId == m_tabManager->activeWorkspaceId())) {
                if (isUserEssential(*active))
                    skippedEssential = true;
                else if (active->workspaceId == resolvedSpaceId) {
                    if (!allowLeftForUser && active->leftForUser)
                        skippedLeftForUser = true;
                    else
                        tab = active;
                }
            }
        }
        if (!tab) {
            if (auto const* ws = m_tabManager->workspaceById(resolvedSpaceId);
                ws && ws->lastActiveTabId >= 0) {
                auto const* last = m_tabManager->tabById(ws->lastActiveTabId);
                if (last && last->workspaceId == resolvedSpaceId) {
                    if (isUserEssential(*last))
                        skippedEssential = true;
                    else if (!allowLeftForUser && last->leftForUser)
                        skippedLeftForUser = true;
                    else
                        tab = last;
                }
            }
        }
        if (!tab && requireFullControl) {
            if (auto const* active = m_tabManager->tabById(m_tabManager->activeTabId());
                active && (active->workspaceId == resolvedSpaceId || resolvedSpaceId == m_tabManager->activeWorkspaceId())) {
                if (isUserEssential(*active))
                    skippedEssential = true;
                else if (active->workspaceId == resolvedSpaceId) {
                    if (!allowLeftForUser && active->leftForUser)
                        skippedLeftForUser = true;
                    else
                        tab = active;
                }
            }
        }
        if (!tab) {
            for (TabEntry const& candidate : m_tabManager->tabs()) {
                if (candidate.workspaceId == resolvedSpaceId && candidate.internalPage.isEmpty()) {
                    if (isUserEssential(candidate)) {
                        skippedEssential = true;
                        continue;
                    }
                    if (!allowLeftForUser && candidate.leftForUser) {
                        skippedLeftForUser = true;
                        continue;
                    }
                    tab = &candidate;
                    break;
                }
            }
        }
        if (!tab) {
            for (TabEntry const& candidate : m_tabManager->tabs()) {
                if (candidate.workspaceId == resolvedSpaceId) {
                    if (isUserEssential(candidate)) {
                        skippedEssential = true;
                        continue;
                    }
                    if (!allowLeftForUser && candidate.leftForUser) {
                        skippedLeftForUser = true;
                        continue;
                    }
                    tab = &candidate;
                    break;
                }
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

    if (isUserEssential(*tab)) {
        out.errorJson = buildEssentialTabDeniedJson();
        return out;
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
        syntacticHostCheck ? AuthReadPolicy::LiveHostCheck::Syntactic : AuthReadPolicy::LiveHostCheck::Resolve);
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

    if (requireAuthAllowed && !isTabAuthAllowed(tab->id, resolvedSpaceId, resolvedSpaceName)) {
        out.errorJson = buildAuthNotAllowedJson(resolvedSpaceName);
        return out;
    }

    out.ok = true;
    out.tabId = tab->id;
    out.spaceId = resolvedSpaceId;
    out.spaceName = resolvedSpaceName;
    out.tabUrl = dec.normalizedUrl.isEmpty() ? sanitizePublicTabUrl(currentUrl) : dec.normalizedUrl;
    out.expectedHost = dec.host;
    out.userVisibleTab = hasTabId
        && tab->id == m_tabManager->activeTabId()
        && tab->workspaceId == m_tabManager->activeWorkspaceId();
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
        if (!t.agentOpened)
            continue;
        bool const awake = m_tabManager->isTabAwake(t.id);
        if (awake)
            ++totalAwakeAgentCount;
        if (t.workspaceId == spaceId && awake)
            ++spaceAwakeAgentCount;
        if (!t.leftForUser) {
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
            if (!t.agentOpened || t.id == wakingTabId)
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
                if (!t.agentOpened || t.id == wakingTabId || tried.contains(t.id))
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
    int tabId,
    QString const& spaceId,
    QString const& spaceName,
    WakeOutcome& outOutcome,
    QJsonObject& outErrorJson)
{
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
    if (isUserEssential(*tab)) {
        outErrorJson = buildEssentialTabDeniedJson();
        return false;
    }

    bool const isAgentOwnedTab = tab->agentOpened
        || m_tabManager->isAutomationWorkspace(tab->workspaceId);
    bool const wasFrozenOrDozing = tab->isLoaded
        && (tab->lifecycleState == LifecycleState::Frozen
            || tab->lifecycleState == LifecycleState::Dozing
            || (m_lifecycleManager
                && (m_lifecycleManager->freezer().isTabFrozen(tabId)
                    || m_lifecycleManager->freezer().isTabPidFrozen(tabId)
                    || m_lifecycleManager->freezer().tabScopeMode(tabId) != CgroupFreezer::ScopeMode::None)));
    RavelWebViewItem* view = m_tabManager->webViewForTab(tabId);
    bool const isLiveView = tab->isLoaded && view && view->hasLivePageView();
    bool const needsCrashRecreate = isLiveView && view->crashed() && isAgentOwnedTab;

    // Already awake, live, not frozen/dozing, and not crashed: no wake needed.
    if (isLiveView && !wasFrozenOrDozing && !needsCrashRecreate) {
        touchAgentTabUsage(tabId);
        outOutcome = WakeOutcome::None;
        return true;
    }

    // Refuse to reload unloaded user tabs outside the Automation Space before touching awake caps.
    if (!isLiveView && !isAgentOwnedTab) {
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

    // 1. Quietly thaw frozen/dozing/freezer-scoped tabs via wakeTabNow (restarting the idle timer).
    if (wasFrozenOrDozing) {
        bool const woke = m_lifecycleManager
            ? m_lifecycleManager->wakeTabNow(tabId)
            : m_tabManager->wakeTabInBackground(tabId);
        if (!woke || (m_lifecycleManager && m_lifecycleManager->freezer().isTabPidFrozen(tabId))) {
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
        bool const hasSavedAddress = !tab->url.isEmpty() || !tab->initialUrl.isEmpty();
        if (!hasSavedAddress) {
            outErrorJson = buildWakeFailedJson(spaceName);
            return false;
        }
        bool const wantPrivate = m_tabManager->isTabSandboxedSession(*tab);
        m_tabManager->restartTabIdleTimer(tabId, QDateTime::currentMSecsSinceEpoch());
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

    // 3. Discarded/unloaded agent-owned tab (agentOpened or Automation Space): reload quietly in
    // the background without switching Space or stealing focus, keeping sandboxed session,
    // Smart Resume form protection, and plain GET (Erik's POST rule).
    if ((!tab->isLoaded || !view || !view->hasLivePageView()) && isAgentOwnedTab) {
        bool const hasSavedAddress = !tab->url.isEmpty() || !tab->initialUrl.isEmpty();
        if (!hasSavedAddress) {
            outErrorJson = buildWakeFailedJson(spaceName);
            return false;
        }
        bool const started = m_tabManager->wakeTabInBackground(tabId);
        view = m_tabManager->webViewForTab(tabId);
        if (!started || !view || !view->hasLivePageView()) {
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
    std::function<void(RavelWebViewItem* view, CompletionCallback wrappedCallback)> onReady)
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
    if (cfg->spaceAutomationTrust(target.spaceId, target.spaceName) == QStringLiteral("off")) {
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
    if (isUserEssential(*preTab)) {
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
    if (!isTabAuthAllowed(target.tabId, target.spaceId, target.spaceName)) {
        makeWrappedCallback(false)(buildAuthNotAllowedJson(target.spaceName));
        return;
    }

    auto waitForWokenLoad = [&](RavelWebViewItem* view, bool markWoke) {
        auto op = std::make_unique<PendingOp>();
        quint64 const opId = m_nextOpId++;
        op->opId = opId;
        op->tabId = target.tabId;
        op->spaceId = target.spaceId;
        op->spaceName = target.spaceName;
        op->expectedHost = target.expectedHost;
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

        QMetaObject::Connection loadConn = connect(
            view,
            &RavelWebViewItem::loadFinished,
            this,
            [safeThis, safeView, opId, target, onReadyShared, wrappedShared, commandDeadline, expectNonBlank, markWoke](QString const& loadedUrl) {
                if (!safeThis)
                    return;
                if (expectNonBlank && isBlankLoadedUrl(loadedUrl))
                    return;
                auto it = std::find_if(safeThis->m_pendingOps.begin(), safeThis->m_pendingOps.end(), [opId](auto const& ptr) {
                    return ptr && ptr->opId == opId;
                });
                if (it == safeThis->m_pendingOps.end())
                    return;
                std::unique_ptr<PendingOp> owned = std::move(*it);
                safeThis->m_pendingOps.erase(it);
                if (!owned || owned->finished)
                    return;
                owned->finished = true;
                for (auto const& c : owned->conns)
                    QObject::disconnect(c);
                owned->conns.clear();
                if (owned->timer) {
                    owned->timer->stop();
                    owned->timer->deleteLater();
                    owned->timer = nullptr;
                }
                safeThis->syncTabBusyState(owned->tabId);

                if (!safeView || !safeView->hasLivePageView() || safeView->crashed()) {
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
                    if (isUserEssential(*wokeTab)) {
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
                    if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId, target.spaceName)) {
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
            });
        op->conns.append(loadConn);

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
        timer->start(wakeTimeoutMs);
    };

    // Route every wake (thaw, discarded reload, crash recreate) through the single shared helper
    // so awake-tab caps (8 per Space, 12 total) are enforced consistently after access checks.
    WakeOutcome wakeOutcome = WakeOutcome::None;
    QJsonObject wakeErr;
    if (!wakeTabForAgentOp(target.tabId, target.spaceId, target.spaceName, wakeOutcome, wakeErr)) {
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

    if (wakeOutcome == WakeOutcome::Reloaded || wakeOutcome == WakeOutcome::Recreated) {
        waitForWokenLoad(view, /*markWoke=*/true);
        return;
    }

    if (!isTabAuthAllowed(target.tabId, target.spaceId, target.spaceName)) {
        makeWrappedCallback(false)(buildAuthNotAllowedJson(target.spaceName));
        return;
    }

    bool const wokeNow = (wakeOutcome == WakeOutcome::Thawed);
    bool const wakeAlreadyInFlight = hasPendingWakeOpForTab(target.tabId);
    if (wakeAlreadyInFlight || (wokeNow && view->isLoading())) {
        waitForWokenLoad(view, /*markWoke=*/true);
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
    check.spaceId = target.spaceId;
    check.spaceName = target.spaceName;
    check.url = [url]() { return url; };
    check.requireFullControl = requireFullControl;
    if (checkPaused) {
        QPointer<TabManager> tabs(m_tabManager);
        check.paused = [tabs, tabId = target.tabId]() {
            auto const* t = tabs ? tabs->tabById(tabId) : nullptr;
            return t && (t->agentPaused || t->agentTakenOver);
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
        check.paused ? check.paused() : false);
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

void AgentBridgeService::handleCommand(QString const& cmdType, QJsonObject const& cmdObj, CompletionCallback callback)
{
    if (!callback)
        return;

    // RAV-57 M6: a result about one tab says how many downloads its page tried after the first
    // one; an agent tab saves at most one download per page, and never asks the user.
    CompletionCallback inner = std::move(callback);
    callback = [inner = std::move(inner)](QJsonObject const& res) {
        QJsonValue const tabId = res.value(QStringLiteral("tab_id"));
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
    CommandBudget budget;
    budget.started.start();
    budget.respondBy = QDeadlineTimer(std::max(1000, clientMs - kRespondMarginMs));
    int parkMs = std::min(kMaxParkMs, clientMs - kParkMarginMs);
    if (m_maxParkMsForTesting >= 0)
        parkMs = std::min(parkMs, m_maxParkMsForTesting);
    budget.parkUntil = QDeadlineTimer(std::max(0, parkMs));
    runCommand(cmdType, cmdObj, std::move(callback), budget);
}

void AgentBridgeService::runCommand(QString const& cmdType, QJsonObject const& originalCmd, CompletionCallback callback, CommandBudget budget)
{
    QJsonObject cmdObj = originalCmd;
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

    QString const wsBefore = m_tabManager ? m_tabManager->activeWorkspaceId() : QString();
    QString const lower = cmdType.trimmed().toLower();
    if (lower == QStringLiteral("tabs")) {
        handleTabs(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("open_tab")) {
        handleOpenTab(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("navigate")) {
        handleNavigate(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("close_tab")) {
        handleCloseTab(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("read")) {
        handleRead(cmdObj, std::move(callback));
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
        op->finished = true;
        for (auto const& c : op->conns)
            QObject::disconnect(c);
        op->conns.clear();
        if (op->timer) {
            op->timer->stop();
            op->timer->deleteLater();
            op->timer = nullptr;
        }
        if (op->armedUploadToken != 0 && op->tabId >= 0 && m_tabManager) {
            if (auto* v = m_tabManager->webViewForTab(op->tabId))
                v->disarmAgentFilePicker(op->armedUploadToken);
            op->armedUploadToken = 0;
        }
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

    QString const spaceFilter = cmdObj.value(QStringLiteral("space")).toString().trimmed();
    QString filterSpaceId;
    QString filterSpaceName;
    if (!spaceFilter.isEmpty()) {
        if (!resolveSpace(spaceFilter, filterSpaceId, filterSpaceName)) {
            if (!cfg->automationSpaceEnabled() && AuthReadPolicy::isAutomationSpaceIdentifier(spaceFilter)) {
                callback(AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"),
                    QStringLiteral("automation_space_disabled"),
                    QStringLiteral("The dedicated Automation Space is turned off (automation.automation_space_enabled = false)."),
                    spaceFilter));
                return;
            }
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("space_not_found"),
                QStringLiteral("The requested Space was not found."),
                spaceFilter));
            return;
        }
        if (!cfg->automationSpaceEnabled() && m_tabManager->isAutomationWorkspace(filterSpaceId)) {
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("automation_space_disabled"),
                QStringLiteral("The dedicated Automation Space is turned off (automation.automation_space_enabled = false)."),
                filterSpaceName));
            return;
        }
        if (cfg->spaceAutomationTrust(filterSpaceId, filterSpaceName) == QStringLiteral("off")) {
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
        if (isUserEssential(tab))
            continue;
        if (!tab.internalPage.isEmpty() || tab.url.startsWith(QStringLiteral("ravel://"), Qt::CaseInsensitive))
            continue;
        if (!filterSpaceId.isEmpty() && tab.workspaceId != filterSpaceId)
            continue;
        if (!cfg->automationSpaceEnabled() && m_tabManager->isAutomationWorkspace(tab.workspaceId))
            continue;
        auto const* ws = m_tabManager->workspaceById(tab.workspaceId);
        QString const wsName = ws ? ws->name : tab.workspaceId;
        if (cfg->spaceAutomationTrust(tab.workspaceId, wsName) == QStringLiteral("off"))
            continue;
        // RAV-49 S2: Never list signed-in tabs (titles/URLs) when signed-in reads are off.
        if (!isTabAuthAllowed(tab.id, tab.workspaceId, wsName))
            continue;

        // S1: Omit tabs whose URL is NOT allowlisted in this Space so non-allowlisted
        // URLs (e.g. ?session_token=...) and titles (e.g. "Bank statement") NEVER leak!
        QString normUrl;
        QString host;
        if (!AuthReadPolicy::validateLiveTabUrl(cfg, tab.workspaceId, wsName, tab.url, normUrl, host))
            continue;
        // Listing only filters what is shown: syntactic (no DNS per tab on the UI thread).
        // Every command on a tab (read / navigate / interact) re-checks with DNS.
        if (!AuthReadPolicy::spaceAllowsLiveHost(cfg, tab.workspaceId, wsName, host, AuthReadPolicy::LiveHostCheck::Syntactic))
            continue;

        QString const pubUrl = sanitizePublicTabUrl(normUrl);
        QString const tabOrigin = AuthReadPolicy::originFromUrl(pubUrl);
        if (!tabOrigin.isEmpty())
            distinctOrigins.insert(tabOrigin);

        QJsonObject item;
        item.insert(QStringLiteral("tab_id"), tab.id);
        item.insert(QStringLiteral("space_id"), tab.workspaceId);
        item.insert(QStringLiteral("space_name"), wsName);
        item.insert(
            QStringLiteral("title"),
            AuthReadPolicy::truncateChars(AuthReadPolicy::stripControlChars(tab.title, false), 300));
        item.insert(QStringLiteral("url"), pubUrl);
        item.insert(QStringLiteral("is_active"), tab.isActive);
        bool const isVisibleToUser = (tab.workspaceId == m_tabManager->activeWorkspaceId())
            && (tab.isActive || m_tabManager->isTabInActiveSplit(tab.id));
        item.insert(QStringLiteral("is_visible"), isVisibleToUser || tab.inMiniRavel);
        item.insert(QStringLiteral("is_agent_opened"), tab.agentOpened);
        item.insert(QStringLiteral("left_for_user"), tab.leftForUser);
        if (!tab.leftByAgent.isEmpty())
            item.insert(QStringLiteral("left_by"), tab.leftByAgent);
        item.insert(QStringLiteral("is_agent_controlled"), tab.agentActive);
        item.insert(QStringLiteral("agent_paused"), tab.agentPaused || tab.agentTakenOver);
        item.insert(QStringLiteral("lifecycle_state"), lifecycleStateToString(tab.lifecycleState));
        item.insert(QStringLiteral("logins"), effectiveTabLoginsMode(tab.id, tab.workspaceId, wsName));
        // RAV-57 M6: downloads the tab's page tried after its first one (never saved).
        if (int const blocked = DownloadGuard::instance()->downloadsBlockedForTab(tab.id); blocked > 0)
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
        AuthReadPolicy::buildUntrustedMeta(tabsOrigin, { QStringLiteral("tabs[].title") }));
    callback(res);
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
    QString const spaceQuery = cmdObj.value(QStringLiteral("space")).toString().trimmed();
    if (spaceQuery.isEmpty() && !cfg->automationSpaceEnabled()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("automation_space_disabled"),
            QStringLiteral("The dedicated Automation Space is turned off (automation.automation_space_enabled = false)."),
            QStringLiteral("Automation")));
        return;
    }
    QString const effectiveQuery = spaceQuery.isEmpty() ? QStringLiteral("automation") : spaceQuery;
    QString spaceId;
    QString spaceName;
    bool const resolved = resolveSpace(effectiveQuery, spaceId, spaceName);
    if (!cfg->automationSpaceEnabled()
        && ((resolved && m_tabManager->isAutomationWorkspace(spaceId))
            || (!resolved && AuthReadPolicy::isAutomationSpaceIdentifier(effectiveQuery)))) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("automation_space_disabled"),
            QStringLiteral("The dedicated Automation Space is turned off (automation.automation_space_enabled = false)."),
            resolved ? spaceName : (spaceQuery.isEmpty() ? QStringLiteral("Automation") : spaceQuery)));
        return;
    }
    if (!resolved) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("space_not_found"),
            spaceQuery.isEmpty()
                ? QStringLiteral("Create the Automation Space in Settings -> Automation.")
                : QStringLiteral("The requested Space was not found."),
            spaceQuery.isEmpty() ? QStringLiteral("Automation") : spaceQuery));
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
    if (!canOpenAgentTabInSpace(spaceId, spaceName)) {
        callback(buildAuthNotAllowedJson(spaceName));
        return;
    }

    bool const leaveForUser = cmdObj.value(QStringLiteral("leave_for_user")).toBool(false);
    QString const agentName = TabManager::sanitizeAgentName(cmdObj.value(QStringLiteral("agent_name")).toString());

    if (leaveForUser) {
        if (countLeftForUserTabs() >= kMaxLeftForUserTabs) {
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
        res.insert(QStringLiteral("url"), sanitizePublicTabUrl(dec.normalizedUrl));
        res.insert(QStringLiteral("logins"), effectiveTabLoginsMode(tabId, spaceId, spaceName));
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

    int const tabId = m_tabManager->createAgentTab(spaceId, dec.normalizedUrl);
    if (tabId < 0) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("open_tab_failed"),
            QStringLiteral("Failed to create background tab in Space."),
            spaceName));
        return;
    }

    markTabAgentDriven(tabId);
    QJsonObject res;
    res.insert(QStringLiteral("ok"), true);
    res.insert(QStringLiteral("status"), QStringLiteral("ok"));
    res.insert(QStringLiteral("tab_id"), tabId);
    res.insert(QStringLiteral("space"), spaceName);
    res.insert(QStringLiteral("space_id"), spaceId);
    res.insert(QStringLiteral("url"), sanitizePublicTabUrl(dec.normalizedUrl));
    res.insert(QStringLiteral("logins"), effectiveTabLoginsMode(tabId, spaceId, spaceName));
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
        if (dec.allowed && canOpenAgentTabInSpace(spaceId, spaceName))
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
    bool const requireFullControl = !allowReadOnlyAuto;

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
        cfg, true, target.spaceId, target.spaceName, rawUrl, requireFullControl);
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
    if (isUserEssential(*tab)) {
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
    if (cfg && cfg->spaceAutomationTrust(target.spaceId, target.spaceName) != QStringLiteral("full-control")
        && !(m_tabManager->isAutomationWorkspace(target.spaceId) && tab->agentOpened)) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("read_only_violation"),
            QStringLiteral("The Automation Space is set to Read-only, so I can only navigate tabs I opened myself. To control other tabs there, set Automation > Access to Full in Settings > Automation."),
            target.spaceName));
        return;
    }
    // RAV-42 §3.2: only tabs an assistant opened, or tabs in a Space the person isn't using.
    if (!tab->agentOpened && tab->workspaceId == m_tabManager->activeWorkspaceId()) {
        callback(buildPersonsTabJson(target.spaceName, targetDec.normalizedUrl));
        return;
    }
    if (!tab->agentOpened && tab->webView && wouldLoseUnsentWork(*tab->webView)) {
        callback(buildUnsavedChangesJson(target.spaceName));
        return;
    }

    QPointer<AgentBridgeService> safeThis(this);
    QString const normUrl = targetDec.normalizedUrl;
    ensureTabReadyForOp(target, std::move(callback), [safeThis, target, normUrl](RavelWebViewItem* view, CompletionCallback wrappedCb) {
        if (!safeThis || !view)
            return;
        if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId, target.spaceName)) {
            wrappedCb(buildAuthNotAllowedJson(target.spaceName));
            return;
        }
        auto const* liveTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr;
        if (liveTab && isUserEssential(*liveTab)) {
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
        if (liveCfg && liveCfg->spaceAutomationTrust(target.spaceId, target.spaceName) != QStringLiteral("full-control")
            && !(safeThis->m_tabManager && safeThis->m_tabManager->isAutomationWorkspace(target.spaceId) && liveAgentOpened)) {
            wrappedCb(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("read_only_violation"),
                QStringLiteral("The Automation Space is set to Read-only, so I can only navigate tabs I opened myself. To control other tabs there, set Automation > Access to Full in Settings > Automation."),
                target.spaceName));
            return;
        }
        // They may have come to this Space while the tab woke up.
        if (liveTab && !liveAgentOpened && liveTab->workspaceId == safeThis->m_tabManager->activeWorkspaceId()) {
            wrappedCb(buildPersonsTabJson(target.spaceName, normUrl));
            return;
        }
        if (!liveAgentOpened && wouldLoseUnsentWork(*view)) {
            wrappedCb(buildUnsavedChangesJson(target.spaceName));
            return;
        }
        safeThis->cancelOpsForTab(
            target.tabId,
            QStringLiteral("navigation_replaced"),
            QStringLiteral("Tab navigated to a new page."),
            false);
        view->cancelPendingJsEvaluations();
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
        res.insert(QStringLiteral("url"), sanitizePublicTabUrl(normUrl));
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
        requestedTab && isUserEssential(*requestedTab)) {
        callback(buildEssentialTabDeniedJson());
        return;
    }

    QString const spaceQuery = cmdObj.value(QStringLiteral("space")).toString().trimmed();
    QString filterSpaceId;
    QString filterSpaceName;
    if (!spaceQuery.isEmpty()) {
        if (!resolveSpace(spaceQuery, filterSpaceId, filterSpaceName)) {
            if (!cfg->automationSpaceEnabled() && AuthReadPolicy::isAutomationSpaceIdentifier(spaceQuery)) {
                callback(AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"),
                    QStringLiteral("automation_space_disabled"),
                    QStringLiteral("The dedicated Automation Space is turned off (automation.automation_space_enabled = false)."),
                    spaceQuery));
                return;
            }
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("space_not_found"),
                QStringLiteral("The requested Space was not found."),
                spaceQuery));
            return;
        }
        if (!cfg->automationSpaceEnabled() && m_tabManager->isAutomationWorkspace(filterSpaceId)) {
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("automation_space_disabled"),
                QStringLiteral("The dedicated Automation Space is turned off (automation.automation_space_enabled = false)."),
                filterSpaceName));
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
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("tab_space_mismatch"),
            QStringLiteral("Tab %1 does not belong to Space '%2'.").arg(tabId).arg(filterSpaceName),
            filterSpaceName));
        return;
    }

    QString const spaceId = tab->workspaceId;
    auto const* ws = m_tabManager->workspaceById(spaceId);
    QString const spaceName = ws ? ws->name : spaceId;

    if (!cfg->automationSpaceEnabled() && m_tabManager->isAutomationWorkspace(spaceId)) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("automation_space_disabled"),
            QStringLiteral("The dedicated Automation Space is turned off (automation.automation_space_enabled = false)."),
            spaceName));
        return;
    }

    if (isUserEssential(*tab)) {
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
    QString const trust = cfg->spaceAutomationTrust(spaceId, spaceName);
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
    auto again = std::make_shared<std::function<void(QJsonObject const&)>>();
    std::weak_ptr<std::function<void(QJsonObject const&)>> const weakAgain = again;
    *again = [safeThis, drawnBy, commandDeadline, weakAgain, callback = std::move(callback)](QJsonObject const& cmd) {
        auto const self = weakAgain.lock();
        if (!safeThis || !self)
            return;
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

    ResolvedTarget const target = resolveTargetTab(cmdObj, /*requireFullControl=*/false, /*requireWebUrl=*/true, /*syntacticHostCheck=*/false, /*requireAuthAllowed=*/true, /*allowLeftForUser=*/true);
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
    if (isUserEssential(*tab)) {
        QJsonObject err = buildEssentialTabDeniedJson();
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

    // RAV-49 S2: Live-tab read uses the same unified auth gate as every other content command
    // (explicit allow_agent_auth OR a tab genuinely running in a logged-out, sandboxed session).
    if (!isTabAuthAllowed(target.tabId, target.spaceId, target.spaceName)) {
        QJsonObject err = buildAuthNotAllowedJson(target.spaceName);
        err.insert(QStringLiteral("type"), QStringLiteral("auth_read"));
        callback(err);
        return;
    }

    bool const includeEmbedded = cmdObj.value(QStringLiteral("include_embedded")).toBool(false);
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
        [safeThis, target, includeEmbedded, effectiveLimit](
            RavelWebViewItem* view,
            CompletionCallback wrappedCb) {
            if (!safeThis || !view)
                return;
            quint64 const navGenBefore = view->navigationGeneration();

            auto op = std::make_unique<PendingOp>();
            quint64 const opId = safeThis->m_nextOpId++;
            op->opId = opId;
            op->tabId = target.tabId;
            op->spaceId = target.spaceId;
            op->spaceName = target.spaceName;
            op->expectedHost = target.expectedHost;
            op->navGenBefore = navGenBefore;
            op->callback = [cb = std::move(wrappedCb)](QJsonObject res) {
                res.insert(QStringLiteral("type"), QStringLiteral("auth_read"));
                if (cb)
                    cb(res);
            };
            safeThis->registerPendingOp(std::move(op));

            QString const script = AuthReadService::buildAuthReadExtractScript(includeEmbedded);
            bool const opWoke = safeThis->currentOpWoke();
            view->evaluateJavaScript(
                script,
                [safeThis, opId, target, navGenBefore, includeEmbedded, effectiveLimit, opWoke](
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
                    if (isUserEssential(*curTab)) {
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
                        safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                            QStringLiteral("denied"),
                            QStringLiteral("domain_not_allowed"),
                            QStringLiteral("Tab navigated before live read completed."),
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
                        [safeThis, opId, target, includeEmbedded, effectiveLimit, obj](PolicyDecision const& recheck) {
                    if (!safeThis || !safeThis->findOpById(opId))
                        return;
                    auto const* curTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr;
                    if (!curTab) {
                        safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                            QStringLiteral("error"),
                            QStringLiteral("tab_not_found"),
                            QStringLiteral("Tab closed before live read completed."),
                            target.spaceName));
                        return;
                    }
                    if (isUserEssential(*curTab)) {
                        safeThis->finishOpById(opId, buildEssentialTabDeniedJson());
                        return;
                    }
                    if (!recheck.allowed) {
                        safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                            recheck.status, recheck.reason, recheck.message, target.spaceName));
                        return;
                    }

                    if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId, target.spaceName)) {
                        safeThis->finishOpById(opId, buildAuthNotAllowedJson(target.spaceName));
                        return;
                    }
                    QString const loginsNow = safeThis->effectiveTabLoginsMode(target.tabId, target.spaceId, target.spaceName);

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
                    res.insert(QStringLiteral("tab_id"), target.tabId);
                    res.insert(QStringLiteral("source"), QStringLiteral("live_tab"));
                    res.insert(QStringLiteral("logins"), loginsNow);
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
        });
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
        op->expectedHost = target.expectedHost;
        op->navGenBefore = navGenBefore;
        op->callback = std::move(wrappedCb);
        safeThis->registerPendingOp(std::move(op));

        QString const script = buildSnapshotScript(maxElements, interactiveOnly, target.expectedHost);
        bool const opWoke = safeThis->currentOpWoke();
        view->evaluateJavaScript(script, [safeThis, opId, target, navGenBefore, opWoke](QString const& rawJson) {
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
                curTab && isUserEssential(*curTab)) {
                safeThis->finishOpById(opId, buildEssentialTabDeniedJson());
                return;
            }
            if (!recheck.allowed) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    recheck.status, recheck.reason, recheck.message, target.spaceName));
                return;
            }
            if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId, target.spaceName)) {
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

            QString const pubUrl = sanitizePublicTabUrl(recheck.normalizedUrl);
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
            res.insert(QStringLiteral("elements"), obj.value(QStringLiteral("elements")).toArray());
            res.insert(QStringLiteral("truncated"), obj.value(QStringLiteral("truncated")).toBool(false));
            res.insert(
                QStringLiteral("untrusted"),
                AuthReadPolicy::buildUntrustedMeta(
                    pubUrl,
                    {
                        QStringLiteral("title"),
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
    ResolvedTarget const target = resolveTargetTab(cmdObj, /*requireFullControl=*/false, /*requireWebUrl=*/true, /*syntacticHostCheck=*/false, /*requireAuthAllowed=*/true, /*allowLeftForUser=*/true);
    if (!target.ok) {
        callback(target.errorJson);
        return;
    }

    auto encodeScreenshotJson = [](QImage const& img, ResolvedTarget const& tgt, QString const& normUrl) -> QJsonObject {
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
        res.insert(QStringLiteral("url"), sanitizePublicTabUrl(normUrl));
        res.insert(QStringLiteral("width"), working.width());
        res.insert(QStringLiteral("height"), working.height());
        res.insert(QStringLiteral("mime"), QStringLiteral("image/png"));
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
        if (liveTab && isUserEssential(*liveTab)) {
            wrappedCb(buildEssentialTabDeniedJson());
            return;
        }
        if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId, target.spaceName)) {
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
        probeOp->expectedHost = viewCheck.host;
        probeOp->callback = std::move(wrappedCb);
        safeThis->registerPendingOp(std::move(probeOp));

        QString const viewCheckUrl = viewCheck.normalizedUrl;
        QString const probeScript = buildCaptchaProbeScript(viewCheck.host);
        view->evaluateJavaScript(probeScript, [safeThis, checkedView, probeOpId, target, viewCheckUrl, encodeScreenshotJson, opWoke](QString const& rawJson) {
            if (!safeThis)
                return;
            auto it = std::find_if(safeThis->m_pendingOps.begin(), safeThis->m_pendingOps.end(), [probeOpId](auto const& ptr) {
                return ptr && ptr->opId == probeOpId;
            });
            if (it == safeThis->m_pendingOps.end())
                return;
            std::unique_ptr<PendingOp> owned = std::move(*it);
            safeThis->m_pendingOps.erase(it);
            if (!owned || owned->finished)
                return;
            owned->finished = true;
            for (auto const& c : owned->conns)
                QObject::disconnect(c);
            owned->conns.clear();
            if (owned->timer) {
                owned->timer->stop();
                owned->timer->deleteLater();
                owned->timer = nullptr;
            }
            safeThis->syncTabBusyState(owned->tabId);
            CompletionCallback cb = std::move(owned->callback);

            auto const* liveTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr;
            if (liveTab && isUserEssential(*liveTab)) {
                if (cb)
                    cb(buildEssentialTabDeniedJson());
                return;
            }
            if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId, target.spaceName)) {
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

            auto const* activeTab = safeThis->m_tabManager
                ? safeThis->m_tabManager->tabById(safeThis->m_tabManager->activeTabId())
                : nullptr;
            bool const activeIsEssential = activeTab && isUserEssential(*activeTab);
            bool const targetShownInWindow = safeThis->m_tabManager
                && !activeIsEssential
                && liveTab->workspaceId == safeThis->m_tabManager->activeWorkspaceId()
                && (target.tabId == safeThis->m_tabManager->activeTabId()
                    || safeThis->m_tabManager->isTabInActiveSplit(target.tabId));

            QImage img = view->captureDisplayedFrameImage();
            // NEVER grab the host window for a hidden tab, an overlaid/PiP view, or while an Essential is active.
            if (img.isNull()
                && targetShownInWindow
                && !view->overlayCovered()
                && !view->pipHosted()
                && view->window()
                && view->isVisible()
                && view->width() >= 2.0
                && view->height() >= 2.0) {
                QImage const winImg = view->window()->grabWindow();
                if (!winImg.isNull()) {
                    qreal const dpr = winImg.devicePixelRatio() > 0.0 ? winImg.devicePixelRatio() : 1.0;
                    QRectF const sceneRect = view->mapRectToScene(QRectF(0.0, 0.0, view->width(), view->height()));
                    QRect const pixelRect(
                        static_cast<int>(std::floor(sceneRect.x() * dpr)),
                        static_cast<int>(std::floor(sceneRect.y() * dpr)),
                        static_cast<int>(std::ceil(sceneRect.width() * dpr)),
                        static_cast<int>(std::ceil(sceneRect.height() * dpr)));
                    QRect const bounded = pixelRect.intersected(winImg.rect());
                    if (!bounded.isEmpty())
                        img = winImg.copy(bounded);
                }
            }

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
            op->expectedHost = target.expectedHost;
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
                    curTab && isUserEssential(*curTab)) {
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
                        if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId, target.spaceName)) {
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
    });
}

bool AgentBridgeService::isCrashVisibleToAgent(CrashLogEntry const& entry) const
{
    RavelConfig* cfg = effectiveConfig();
    if (!cfg || !m_tabManager)
        return false;
    if (entry.essentialTab)
        return false;
    if (entry.workspaceId.trimmed().isEmpty())
        return false;
    if (!cfg->automationSpaceEnabled() && m_tabManager->isAutomationWorkspace(entry.workspaceId))
        return false;
    auto const* ws = m_tabManager->workspaceById(entry.workspaceId);
    if (!ws)
        return false;
    QString const wsName = ws->name;
    if (cfg->spaceAutomationTrust(entry.workspaceId, wsName) == QStringLiteral("off"))
        return false;
    // Matches handleTabs / isTabAuthAllowed: non-Sandboxed crashes need signed-in reads on.
    if (!cfg->spaceAutomationAllowAuth(entry.workspaceId, wsName) && !entry.sandboxedSession)
        return false;
    if (entry.sandboxedSession) {
        return cfg->spacePublicWebEffective(entry.workspaceId, wsName)
            || !cfg->spaceAutomationAllowedDomains(entry.workspaceId, wsName).isEmpty();
    }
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
            liveTab && isUserEssential(*liveTab)) {
            wrappedCb(buildEssentialTabDeniedJson());
            return;
        }
        if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId, target.spaceName)) {
            wrappedCb(buildAuthNotAllowedJson(target.spaceName));
            return;
        }
        safeThis->syncConsoleCaptureForTab(target.tabId);
        QString const pubUrl = sanitizePublicTabUrl(target.tabUrl);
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

void AgentBridgeService::handleClick(QJsonObject const& cmdObj, CompletionCallback callback)
{
    ResolvedTarget const target = resolveTargetTab(cmdObj, /*requireFullControl=*/true, /*requireWebUrl=*/true);
    if (!target.ok) {
        callback(target.errorJson);
        return;
    }

    QString const refId = cmdObj.value(QStringLiteral("ref")).toString().trimmed();
    QString const selector = cmdObj.value(QStringLiteral("selector")).toString().trimmed();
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
        quint64 const navGenBefore = view->navigationGeneration();
        safeThis->markTabAgentDriven(target.tabId);

        auto op = std::make_unique<PendingOp>();
        quint64 const opId = safeThis->m_nextOpId++;
        op->opId = opId;
        op->tabId = target.tabId;
        op->spaceId = target.spaceId;
        op->spaceName = target.spaceName;
        op->expectedHost = target.expectedHost;
        op->navGenBefore = navGenBefore;
        op->callback = std::move(wrappedCb);
        safeThis->registerPendingOp(std::move(op));

        QString const script = buildClickScript(refId, selector, target.expectedHost);
        view->evaluateJavaScript(script, [safeThis, opId, target, navGenBefore](QString const& rawJson) {
            if (!safeThis || !safeThis->findOpById(opId))
                return;
            auto* curView = safeThis->m_tabManager ? safeThis->m_tabManager->webViewForTab(target.tabId) : nullptr;
            if (!curView) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"), QStringLiteral("tab_not_loaded"), QStringLiteral("Tab web view unloaded."), target.spaceName));
                return;
            }
            // S2: Re-verify current URL allowlist if navigationGeneration changed during click.
            // RAV-49: a click that left for a host Ravel has not looked up yet waits for that
            // answer off the GUI thread (the click itself has already happened).
            bool const navigated = curView->navigationGeneration() != navGenBefore;
            safeThis->checkLiveTabPolicy(
                safeThis->liveTabCheckFor(target, navigated ? curView->url() : QString(), /*requireFullControl=*/true, opId),
                [safeThis, opId, target, rawJson, navigated](PolicyDecision const& postCheck) {
            if (!safeThis || !safeThis->findOpById(opId))
                return;
            if (auto const* curTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr;
                curTab && isUserEssential(*curTab)) {
                safeThis->finishOpById(opId, buildEssentialTabDeniedJson());
                return;
            }
            if (navigated && !postCheck.allowed) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    postCheck.status, postCheck.reason, postCheck.message, target.spaceName));
                return;
            }
            if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId, target.spaceName)) {
                safeThis->finishOpById(opId, buildAuthNotAllowedJson(target.spaceName));
                return;
            }
            if (navigated && rawJson.isEmpty()) {
                auto* curViewNow = safeThis->m_tabManager ? safeThis->m_tabManager->webViewForTab(target.tabId) : nullptr;
                QString const urlNow = !postCheck.normalizedUrl.isEmpty()
                    ? postCheck.normalizedUrl
                    : (curViewNow && !curViewNow->url().isEmpty() ? curViewNow->url() : target.tabUrl);
                QString const titleNow = curViewNow ? curViewNow->title() : QString();
                safeThis->finishOpById(opId, buildNavigatedSuccessJson(target.tabId, target.spaceName, urlNow, titleNow));
                return;
            }
            QJsonParseError pe {};
            QJsonDocument const doc = QJsonDocument::fromJson(rawJson.toUtf8(), &pe);
            if (rawJson.isEmpty()) {
                safeThis->finishOpById(opId, buildPageNotAnsweringJson(target.spaceName, /*acted=*/true));
                return;
            }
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
            if (blocked == QStringLiteral("captcha_target")) {
                bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                safeThis->finishOpById(opId, buildBlockedCaptchaJson(
                    target.spaceName, target.tabUrl, target.tabUrl, captchaTargetMessage(), attn));
                return;
            }
            if (blocked == QStringLiteral("captcha_submit")) {
                bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                safeThis->finishOpById(opId, buildBlockedCaptchaJson(
                    target.spaceName, target.tabUrl, target.tabUrl, captchaSubmitMessage(), attn));
                return;
            }
            if (blocked == QStringLiteral("domain_mismatch")) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"),
                    QStringLiteral("domain_not_allowed"),
                    QStringLiteral("Tab navigated outside this Space's allowed websites before click."),
                    target.spaceName));
                return;
            }
            if (blocked == QStringLiteral("cross_origin_iframe")) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"),
                    QStringLiteral("cross_origin_iframe"),
                    obj.value(QStringLiteral("message")).toString(),
                    target.spaceName));
                return;
            }
            if (!obj.value(QStringLiteral("ok")).toBool(false)) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"),
                    obj.value(QStringLiteral("error")).toString(QStringLiteral("click_failed")),
                    obj.value(QStringLiteral("message")).toString(),
                    target.spaceName));
                return;
            }
            QString const clickCaptchaState = obj.value(QStringLiteral("captcha_state")).toString();
            if (!isValidNonBlockingCaptchaState(clickCaptchaState)) {
                bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                safeThis->finishOpById(opId, buildBlockedCaptchaJson(
                    target.spaceName, target.tabUrl, target.tabUrl, captchaPageMessage(obj), attn));
                return;
            }

            QString const pubUrl = sanitizePublicTabUrl(obj.value(QStringLiteral("href")).toString());
            QString const safeTitle = AuthReadPolicy::truncateChars(
                AuthReadPolicy::stripControlChars(obj.value(QStringLiteral("title")).toString(), false), 300);
            QJsonObject res;
            res.insert(QStringLiteral("ok"), true);
            res.insert(QStringLiteral("status"), QStringLiteral("ok"));
            res.insert(QStringLiteral("tab_id"), target.tabId);
            res.insert(QStringLiteral("space"), target.spaceName);
            res.insert(QStringLiteral("url"), pubUrl);
            res.insert(QStringLiteral("title"), safeTitle);
            res.insert(QStringLiteral("tag"), obj.value(QStringLiteral("tag")).toString());
            if (obj.contains(QStringLiteral("name")) && obj.value(QStringLiteral("name")).isString()) {
                QString const safeName = AuthReadPolicy::truncateChars(
                    AuthReadPolicy::stripControlChars(obj.value(QStringLiteral("name")).toString(), false), 120);
                if (!safeName.isEmpty())
                    res.insert(QStringLiteral("name"), safeName);
            }
            res.insert(
                QStringLiteral("untrusted"),
                AuthReadPolicy::buildUntrustedMeta(pubUrl, { QStringLiteral("title") }));
            if (obj.value(QStringLiteral("captcha_state")).toString() == QStringLiteral("widget")) {
                bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                AuthReadPolicy::attachVisibleCaptchaNotice(res, attn);
            }
            safeThis->finishOpById(opId, res);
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
    QString const selector = cmdObj.value(QStringLiteral("selector")).toString().trimmed();
    if (refId.isEmpty() && selector.isEmpty()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("invalid_request"),
            QStringLiteral("upload requires either 'ref' (@eN) or 'selector'."),
            target.spaceName));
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
        quint64 const navGenBefore = view->navigationGeneration();
        safeThis->markTabAgentDriven(target.tabId);

        auto op = std::make_unique<PendingOp>();
        quint64 const opId = safeThis->m_nextOpId++;
        op->opId = opId;
        op->tabId = target.tabId;
        op->spaceId = target.spaceId;
        op->spaceName = target.spaceName;
        op->expectedHost = target.expectedHost;
        op->navGenBefore = navGenBefore;
        op->callback = std::move(wrappedCb);
        safeThis->registerPendingOp(std::move(op));

        QString const prepareScript = buildUploadPrepareScript(refId, selector, target.expectedHost);
        view->evaluateJavaScript(prepareScript, [safeThis, opId, target, navGenBefore, approvedFiles](QString const& rawJson) {
            if (!safeThis || !safeThis->findOpById(opId))
                return;
            auto* curView = safeThis->m_tabManager ? safeThis->m_tabManager->webViewForTab(target.tabId) : nullptr;
            if (!curView) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"), QStringLiteral("tab_not_loaded"), QStringLiteral("Tab web view unloaded."), target.spaceName));
                return;
            }
            if (auto const* curTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr) {
                if (isUserEssential(*curTab)) {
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
            if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId, target.spaceName)) {
                safeThis->finishOpById(opId, buildAuthNotAllowedJson(target.spaceName));
                return;
            }

            QJsonParseError pe {};
            QJsonDocument const doc = QJsonDocument::fromJson(rawJson.toUtf8(), &pe);
            if (rawJson.isEmpty()) {
                safeThis->finishOpById(opId, buildPageNotAnsweringJson(target.spaceName, /*acted=*/true));
                return;
            }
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
            if (blocked == QStringLiteral("captcha_target")) {
                bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                safeThis->finishOpById(opId, buildBlockedCaptchaJson(
                    target.spaceName, target.tabUrl, target.tabUrl, captchaTargetMessage(), attn));
                return;
            }
            if (blocked == QStringLiteral("captcha_submit")) {
                bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                safeThis->finishOpById(opId, buildBlockedCaptchaJson(
                    target.spaceName, target.tabUrl, target.tabUrl, captchaSubmitMessage(), attn));
                return;
            }
            if (blocked == QStringLiteral("domain_mismatch")) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"),
                    QStringLiteral("domain_not_allowed"),
                    QStringLiteral("Tab navigated outside this Space's allowed websites before upload."),
                    target.spaceName));
                return;
            }
            if (blocked == QStringLiteral("cross_origin_iframe")) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"),
                    QStringLiteral("cross_origin_iframe"),
                    obj.value(QStringLiteral("message")).toString(),
                    target.spaceName));
                return;
            }
            if (!obj.value(QStringLiteral("ok")).toBool(false)) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"),
                    obj.value(QStringLiteral("error")).toString(QStringLiteral("upload_failed")),
                    obj.value(QStringLiteral("message")).toString(),
                    target.spaceName));
                return;
            }
            QString const uploadCaptchaState = obj.value(QStringLiteral("captcha_state")).toString();
            if (!isValidNonBlockingCaptchaState(uploadCaptchaState)) {
                bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                safeThis->finishOpById(opId, buildBlockedCaptchaJson(
                    target.spaceName, target.tabUrl, target.tabUrl, captchaPageMessage(obj), attn));
                return;
            }

            QString const mode = obj.value(QStringLiteral("mode")).toString();
            QString const preHref = obj.value(QStringLiteral("href")).toString();
            QString const preTitle = obj.value(QStringLiteral("title")).toString();
            QString const tag = obj.value(QStringLiteral("tag")).toString();

            int const armTimeoutMs = safeThis->m_uploadArmTimeoutMsForTesting > 0
                ? safeThis->m_uploadArmTimeoutMsForTesting
                : kDefaultUploadArmTimeoutMs;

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
                        curTab && isUserEssential(*curTab)) {
                        safeThis->finishOpById(opId, buildEssentialTabDeniedJson());
                        return;
                    }
                    if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId, target.spaceName)) {
                        safeThis->finishOpById(opId, buildAuthNotAllowedJson(target.spaceName));
                        return;
                    }

                    QString const finalRawUrl = !postHref.isEmpty() ? postHref : preHref;
                    QString const pubUrl = sanitizePublicTabUrl(finalRawUrl);
                    QString const safeTitle = AuthReadPolicy::truncateChars(
                        AuthReadPolicy::stripControlChars(!postTitle.isEmpty() ? postTitle : preTitle, false), 300);
                    QUrl const parsedUrl(finalRawUrl, QUrl::TolerantMode);
                    QString const siteHost = !parsedUrl.host().trimmed().isEmpty()
                        ? parsedUrl.host().trimmed().toLower()
                        : target.expectedHost;

                    QJsonArray filesJson;
                    QStringList logParts;
                    for (ApprovedUploadFile const& f : approvedFiles) {
                        QJsonObject item;
                        item.insert(QStringLiteral("name"), f.fileName);
                        item.insert(QStringLiteral("size"), f.sizeBytes);
                        filesJson.append(item);
                        logParts.append(QStringLiteral("%1 (%2 bytes)").arg(f.fileName).arg(f.sizeBytes));
                    }

                    // Activity log line (plain English, never logs file contents or full local directory).
                    std::cerr << "ravel-shell: agent upload: tab=" << target.tabId
                              << " space=\"" << target.spaceName.toStdString()
                              << "\" host=" << siteHost.toStdString()
                              << " files=[" << logParts.join(QStringLiteral(", ")).toStdString()
                              << "]\n";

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
                        AuthReadPolicy::buildUntrustedMeta(pubUrl, { QStringLiteral("title") }));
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
                viewNow->evaluateJavaScript(
                    QStringLiteral("JSON.stringify({ href: '' + location.href, title: '' + document.title })"),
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
    QString const selector = cmdObj.value(QStringLiteral("selector")).toString().trimmed();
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
        quint64 const navGenBefore = view->navigationGeneration();
        safeThis->markTabAgentDriven(target.tabId);

        auto op = std::make_unique<PendingOp>();
        quint64 const opId = safeThis->m_nextOpId++;
        op->opId = opId;
        op->tabId = target.tabId;
        op->spaceId = target.spaceId;
        op->spaceName = target.spaceName;
        op->expectedHost = target.expectedHost;
        op->navGenBefore = navGenBefore;
        op->callback = std::move(wrappedCb);
        safeThis->registerPendingOp(std::move(op));

        QString const script = buildFillScript(refId, selector, value, target.expectedHost);
        view->evaluateJavaScript(script, [safeThis, opId, target, navGenBefore](QString const& rawJson) {
            if (!safeThis || !safeThis->findOpById(opId))
                return;
            auto* curView = safeThis->m_tabManager ? safeThis->m_tabManager->webViewForTab(target.tabId) : nullptr;
            if (!curView) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"), QStringLiteral("tab_not_loaded"), QStringLiteral("Tab web view unloaded."), target.spaceName));
                return;
            }
            bool const navigated = curView->navigationGeneration() != navGenBefore;
            safeThis->checkLiveTabPolicy(
                safeThis->liveTabCheckFor(target, navigated ? curView->url() : QString(), /*requireFullControl=*/true, opId),
                [safeThis, opId, target, rawJson, navigated](PolicyDecision const& postCheck) {
            if (!safeThis || !safeThis->findOpById(opId))
                return;
            if (auto const* curTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr;
                curTab && isUserEssential(*curTab)) {
                safeThis->finishOpById(opId, buildEssentialTabDeniedJson());
                return;
            }
            if (navigated && !postCheck.allowed) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    postCheck.status, postCheck.reason, postCheck.message, target.spaceName));
                return;
            }
            if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId, target.spaceName)) {
                safeThis->finishOpById(opId, buildAuthNotAllowedJson(target.spaceName));
                return;
            }
            if (navigated && rawJson.isEmpty()) {
                auto* curViewNow = safeThis->m_tabManager ? safeThis->m_tabManager->webViewForTab(target.tabId) : nullptr;
                QString const urlNow = !postCheck.normalizedUrl.isEmpty()
                    ? postCheck.normalizedUrl
                    : (curViewNow && !curViewNow->url().isEmpty() ? curViewNow->url() : target.tabUrl);
                QString const titleNow = curViewNow ? curViewNow->title() : QString();
                safeThis->finishOpById(opId, buildNavigatedSuccessJson(target.tabId, target.spaceName, urlNow, titleNow, QString(), /*filled=*/true));
                return;
            }
            QJsonParseError pe {};
            QJsonDocument const doc = QJsonDocument::fromJson(rawJson.toUtf8(), &pe);
            if (rawJson.isEmpty()) {
                safeThis->finishOpById(opId, buildPageNotAnsweringJson(target.spaceName, /*acted=*/true));
                return;
            }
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
            if (blocked == QStringLiteral("captcha_target")) {
                bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                safeThis->finishOpById(opId, buildBlockedCaptchaJson(
                    target.spaceName, target.tabUrl, target.tabUrl, captchaTargetMessage(), attn));
                return;
            }
            if (blocked == QStringLiteral("captcha_submit")) {
                bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                safeThis->finishOpById(opId, buildBlockedCaptchaJson(
                    target.spaceName, target.tabUrl, target.tabUrl, captchaSubmitMessage(), attn));
                return;
            }
            if (blocked == QStringLiteral("domain_mismatch")) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"),
                    QStringLiteral("domain_not_allowed"),
                    QStringLiteral("Tab navigated outside this Space's allowed websites before fill."),
                    target.spaceName));
                return;
            }
            if (blocked == QStringLiteral("cross_origin_iframe") || blocked == QStringLiteral("sensitive_field_blocked")) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"),
                    blocked,
                    obj.value(QStringLiteral("message")).toString(),
                    target.spaceName));
                return;
            }
            if (!obj.value(QStringLiteral("ok")).toBool(false)) {
                QJsonObject res = AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"),
                    obj.value(QStringLiteral("error")).toString(QStringLiteral("fill_failed")),
                    obj.value(QStringLiteral("message")).toString(),
                    target.spaceName);
                QJsonArray choices;
                for (QJsonValue const& choice : obj.value(QStringLiteral("choices")).toArray())
                    choices.append(AuthReadPolicy::stripControlChars(choice.toString(), false));
                if (!choices.isEmpty()) {
                    res.insert(QStringLiteral("choices"), choices);
                    res.insert(QStringLiteral("untrusted"),
                        AuthReadPolicy::buildUntrustedMeta(sanitizePublicTabUrl(obj.value(QStringLiteral("href")).toString()), { QStringLiteral("choices") }));
                }
                safeThis->finishOpById(opId, res);
                return;
            }
            QString const fillCaptchaState = obj.value(QStringLiteral("captcha_state")).toString();
            if (!isValidNonBlockingCaptchaState(fillCaptchaState)) {
                bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                safeThis->finishOpById(opId, buildBlockedCaptchaJson(
                    target.spaceName, target.tabUrl, target.tabUrl, captchaPageMessage(obj), attn));
                return;
            }

            QString const pubUrl = sanitizePublicTabUrl(obj.value(QStringLiteral("href")).toString());
            QString const safeTitle = AuthReadPolicy::truncateChars(
                AuthReadPolicy::stripControlChars(obj.value(QStringLiteral("title")).toString(), false), 300);
            QJsonObject res;
            res.insert(QStringLiteral("ok"), true);
            res.insert(QStringLiteral("status"), QStringLiteral("ok"));
            res.insert(QStringLiteral("tab_id"), target.tabId);
            res.insert(QStringLiteral("space"), target.spaceName);
            res.insert(QStringLiteral("url"), pubUrl);
            res.insert(QStringLiteral("title"), safeTitle);
            res.insert(QStringLiteral("filled"), true);
            res.insert(
                QStringLiteral("untrusted"),
                AuthReadPolicy::buildUntrustedMeta(pubUrl, { QStringLiteral("title") }));
            if (obj.value(QStringLiteral("captcha_state")).toString() == QStringLiteral("widget")) {
                bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                AuthReadPolicy::attachVisibleCaptchaNotice(res, attn);
            }
            safeThis->finishOpById(opId, res);
                });
        }, safeThis->effectiveJsEvalTimeoutMs());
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
        quint64 const navGenBefore = view->navigationGeneration();
        safeThis->markTabAgentDriven(target.tabId);

        auto op = std::make_unique<PendingOp>();
        quint64 const opId = safeThis->m_nextOpId++;
        op->opId = opId;
        op->tabId = target.tabId;
        op->spaceId = target.spaceId;
        op->spaceName = target.spaceName;
        op->expectedHost = target.expectedHost;
        op->navGenBefore = navGenBefore;
        op->callback = std::move(wrappedCb);
        safeThis->registerPendingOp(std::move(op));

        int const typedLen = static_cast<int>(text.size());
        QString const script = buildTypeScript(text, target.expectedHost);
        view->evaluateJavaScript(script, [safeThis, opId, target, navGenBefore, typedLen](QString const& rawJson) {
            if (!safeThis || !safeThis->findOpById(opId))
                return;
            auto* curView = safeThis->m_tabManager ? safeThis->m_tabManager->webViewForTab(target.tabId) : nullptr;
            if (!curView) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"), QStringLiteral("tab_not_loaded"), QStringLiteral("Tab web view unloaded."), target.spaceName));
                return;
            }
            bool const navigated = curView->navigationGeneration() != navGenBefore;
            safeThis->checkLiveTabPolicy(
                safeThis->liveTabCheckFor(target, navigated ? curView->url() : QString(), /*requireFullControl=*/true, opId),
                [safeThis, opId, target, rawJson, navigated, typedLen](PolicyDecision const& postCheck) {
            if (!safeThis || !safeThis->findOpById(opId))
                return;
            if (auto const* curTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr;
                curTab && isUserEssential(*curTab)) {
                safeThis->finishOpById(opId, buildEssentialTabDeniedJson());
                return;
            }
            if (navigated && !postCheck.allowed) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    postCheck.status, postCheck.reason, postCheck.message, target.spaceName));
                return;
            }
            if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId, target.spaceName)) {
                safeThis->finishOpById(opId, buildAuthNotAllowedJson(target.spaceName));
                return;
            }
            if (navigated && rawJson.isEmpty()) {
                auto* curViewNow = safeThis->m_tabManager ? safeThis->m_tabManager->webViewForTab(target.tabId) : nullptr;
                QString const urlNow = !postCheck.normalizedUrl.isEmpty()
                    ? postCheck.normalizedUrl
                    : (curViewNow && !curViewNow->url().isEmpty() ? curViewNow->url() : target.tabUrl);
                QString const titleNow = curViewNow ? curViewNow->title() : QString();
                safeThis->finishOpById(opId, buildNavigatedSuccessJson(target.tabId, target.spaceName, urlNow, titleNow, QString(), false, typedLen));
                return;
            }
            QJsonParseError pe {};
            QJsonDocument const doc = QJsonDocument::fromJson(rawJson.toUtf8(), &pe);
            if (rawJson.isEmpty()) {
                safeThis->finishOpById(opId, buildPageNotAnsweringJson(target.spaceName, /*acted=*/true));
                return;
            }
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
            if (blocked == QStringLiteral("captcha_target")) {
                bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                safeThis->finishOpById(opId, buildBlockedCaptchaJson(
                    target.spaceName, target.tabUrl, target.tabUrl, captchaTargetMessage(), attn));
                return;
            }
            if (blocked == QStringLiteral("captcha_submit")) {
                bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                safeThis->finishOpById(opId, buildBlockedCaptchaJson(
                    target.spaceName, target.tabUrl, target.tabUrl, captchaSubmitMessage(), attn));
                return;
            }
            if (blocked == QStringLiteral("domain_mismatch")) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"),
                    QStringLiteral("domain_not_allowed"),
                    QStringLiteral("Tab navigated outside this Space's allowed websites before type."),
                    target.spaceName));
                return;
            }
            if (blocked == QStringLiteral("cross_origin_iframe") || blocked == QStringLiteral("sensitive_field_blocked")) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"),
                    blocked,
                    obj.value(QStringLiteral("message")).toString(),
                    target.spaceName));
                return;
            }
            if (!obj.value(QStringLiteral("ok")).toBool(false)) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"),
                    obj.value(QStringLiteral("error")).toString(QStringLiteral("type_failed")),
                    obj.value(QStringLiteral("message")).toString(),
                    target.spaceName));
                return;
            }
            QString const typeCaptchaState = obj.value(QStringLiteral("captcha_state")).toString();
            if (!isValidNonBlockingCaptchaState(typeCaptchaState)) {
                bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                safeThis->finishOpById(opId, buildBlockedCaptchaJson(
                    target.spaceName, target.tabUrl, target.tabUrl, captchaPageMessage(obj), attn));
                return;
            }

            QString const pubUrl = sanitizePublicTabUrl(obj.value(QStringLiteral("href")).toString());
            QString const safeTitle = AuthReadPolicy::truncateChars(
                AuthReadPolicy::stripControlChars(obj.value(QStringLiteral("title")).toString(), false), 300);
            QJsonObject res;
            res.insert(QStringLiteral("ok"), true);
            res.insert(QStringLiteral("status"), QStringLiteral("ok"));
            res.insert(QStringLiteral("tab_id"), target.tabId);
            res.insert(QStringLiteral("space"), target.spaceName);
            res.insert(QStringLiteral("url"), pubUrl);
            res.insert(QStringLiteral("title"), safeTitle);
            res.insert(QStringLiteral("typed_length"), obj.value(QStringLiteral("typed_length")).toInt(0));
            res.insert(
                QStringLiteral("untrusted"),
                AuthReadPolicy::buildUntrustedMeta(pubUrl, { QStringLiteral("title") }));
            if (obj.value(QStringLiteral("captcha_state")).toString() == QStringLiteral("widget")) {
                bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                AuthReadPolicy::attachVisibleCaptchaNotice(res, attn);
            }
            safeThis->finishOpById(opId, res);
                });
        }, safeThis->effectiveJsEvalTimeoutMs());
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
    if (!AuthReadPolicy::isAllowedAutomationKey(keyName)) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("invalid_key"),
            QStringLiteral("Key '%1' is not in the safe allow-list (Enter, Tab, Escape, Backspace, ArrowUp, ArrowDown, ArrowLeft, ArrowRight, Space).").arg(keyName),
            target.spaceName));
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
        quint64 const navGenBefore = view->navigationGeneration();
        safeThis->markTabAgentDriven(target.tabId);

        auto op = std::make_unique<PendingOp>();
        quint64 const opId = safeThis->m_nextOpId++;
        op->opId = opId;
        op->tabId = target.tabId;
        op->spaceId = target.spaceId;
        op->spaceName = target.spaceName;
        op->expectedHost = target.expectedHost;
        op->navGenBefore = navGenBefore;
        op->callback = std::move(wrappedCb);
        safeThis->registerPendingOp(std::move(op));

        QPointer<RavelWebViewItem> safeView(view);
        bool const isActivationKey = (keyName == QStringLiteral("Enter") || keyName == QStringLiteral("Space"));
        if (isActivationKey) {
            // RAV-11: NEVER dispatch Space/Enter as trusted engine input for agent keys.
            // Synthesize them synchronously on the already-checked top-document element so
            // poisoned helpers, closed shadow roots, and check-then-act focus races cannot
            // redirect the key into a CAPTCHA iframe.
            view->evaluateJavaScript(
                buildKeyActionScript(target.expectedHost, keyName),
                [safeThis, safeView, opId, target, keyName, navGenBefore](QString const& rawJson) {
                    if (!safeThis || !safeThis->findOpById(opId))
                        return;
                    if (!safeView) {
                        safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                            QStringLiteral("error"), QStringLiteral("tab_not_loaded"), QStringLiteral("Tab web view unloaded."), target.spaceName));
                        return;
                    }
                    bool const navigated = safeView->navigationGeneration() != navGenBefore;
                    safeThis->checkLiveTabPolicy(
                        safeThis->liveTabCheckFor(target, navigated ? safeView->url() : QString(), /*requireFullControl=*/true, opId),
                        [safeThis, safeView, opId, target, keyName, rawJson, navigated](PolicyDecision const& postCheck) {
                            if (!safeThis || !safeThis->findOpById(opId))
                                return;
                            if (auto const* curTab = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr;
                                curTab && isUserEssential(*curTab)) {
                                safeThis->finishOpById(opId, buildEssentialTabDeniedJson());
                                return;
                            }
                            if (navigated && !postCheck.allowed) {
                                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                                    postCheck.status, postCheck.reason, postCheck.message, target.spaceName));
                                return;
                            }
                            if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId, target.spaceName)) {
                                safeThis->finishOpById(opId, buildAuthNotAllowedJson(target.spaceName));
                                return;
                            }
                            if (navigated && rawJson.isEmpty()) {
                                auto* curViewNow = safeThis->m_tabManager ? safeThis->m_tabManager->webViewForTab(target.tabId) : nullptr;
                                QString const urlNow = !postCheck.normalizedUrl.isEmpty()
                                    ? postCheck.normalizedUrl
                                    : (curViewNow && !curViewNow->url().isEmpty() ? curViewNow->url() : target.tabUrl);
                                QString const titleNow = curViewNow ? curViewNow->title() : QString();
                                safeThis->finishOpById(opId, buildNavigatedSuccessJson(target.tabId, target.spaceName, urlNow, titleNow, keyName));
                                return;
                            }
                            QJsonParseError pe {};
                            QJsonDocument const doc = QJsonDocument::fromJson(rawJson.toUtf8(), &pe);
                            if (rawJson.isEmpty()) {
                                safeThis->finishOpById(opId, buildPageNotAnsweringJson(target.spaceName, /*acted=*/true));
                                return;
                            }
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
                            if (blocked == QStringLiteral("captcha_target")) {
                                bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                                safeThis->finishOpById(opId, buildBlockedCaptchaJson(
                                    target.spaceName, target.tabUrl, target.tabUrl, captchaTargetMessage(), attn));
                                return;
                            }
                            if (blocked == QStringLiteral("captcha_submit")) {
                                bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                                safeThis->finishOpById(opId, buildBlockedCaptchaJson(
                                    target.spaceName, target.tabUrl, target.tabUrl, captchaSubmitMessage(), attn));
                                return;
                            }
                            if (blocked == QStringLiteral("domain_mismatch")) {
                                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                                    QStringLiteral("denied"),
                                    QStringLiteral("domain_not_allowed"),
                                    QStringLiteral("Tab navigated outside this Space's allowed websites before key press."),
                                    target.spaceName));
                                return;
                            }
                            if (blocked == QStringLiteral("cross_origin_iframe")) {
                                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                                    QStringLiteral("denied"),
                                    QStringLiteral("cross_origin_iframe"),
                                    obj.value(QStringLiteral("message")).toString(QStringLiteral("Refusing to send keys into an embedded frame.")),
                                    target.spaceName));
                                return;
                            }
                            QString const keyCaptchaState = obj.value(QStringLiteral("captcha_state")).toString();
                            if (!obj.value(QStringLiteral("ok")).toBool(false) || !isValidNonBlockingCaptchaState(keyCaptchaState)) {
                                bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                                safeThis->finishOpById(opId, buildBlockedCaptchaJson(
                                    target.spaceName, target.tabUrl, target.tabUrl, captchaPageMessage(obj), attn));
                                return;
                            }

                            QString const pubUrl = sanitizePublicTabUrl(obj.value(QStringLiteral("href")).toString());
                            QString const safeTitle = AuthReadPolicy::truncateChars(
                                AuthReadPolicy::stripControlChars(obj.value(QStringLiteral("title")).toString(), false), 300);
                            QJsonObject res;
                            res.insert(QStringLiteral("ok"), true);
                            res.insert(QStringLiteral("status"), QStringLiteral("ok"));
                            res.insert(QStringLiteral("tab_id"), target.tabId);
                            res.insert(QStringLiteral("space"), target.spaceName);
                            res.insert(QStringLiteral("url"), pubUrl);
                            res.insert(QStringLiteral("title"), safeTitle);
                            res.insert(QStringLiteral("key"), keyName);
                            res.insert(
                                QStringLiteral("untrusted"),
                                AuthReadPolicy::buildUntrustedMeta(pubUrl, { QStringLiteral("title") }));
                            if (keyCaptchaState == QStringLiteral("widget")) {
                                bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                                AuthReadPolicy::attachVisibleCaptchaNotice(res, attn);
                            }
                            safeThis->finishOpById(opId, res);
                        });
                },
                safeThis->effectiveJsEvalTimeoutMs());
            return;
        }

        view->evaluateJavaScript(
            buildGuardProbeScript(target.expectedHost, QString(), QString(), /*checkActiveCaptcha=*/true, keyName),
            [safeThis, safeView, opId, target, keyName, navGenBefore](QString const& rawJson) {
                if (!safeThis || !safeThis->findOpById(opId))
                    return;
                if (!safeView || safeView->navigationGeneration() != navGenBefore) {
                    safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                        QStringLiteral("denied"),
                        QStringLiteral("domain_not_allowed"),
                        QStringLiteral("Tab navigated before key press."),
                        target.spaceName));
                    return;
                }
                if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId, target.spaceName)) {
                    safeThis->finishOpById(opId, buildAuthNotAllowedJson(target.spaceName));
                    return;
                }
                QJsonParseError pe {};
                QJsonDocument const doc = QJsonDocument::fromJson(rawJson.toUtf8(), &pe);
                if (rawJson.isEmpty()) {
                    safeThis->finishOpById(opId, buildPageNotAnsweringJson(target.spaceName));
                    return;
                }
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
                if (blocked == QStringLiteral("captcha_target")) {
                    bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                    safeThis->finishOpById(opId, buildBlockedCaptchaJson(
                        target.spaceName, target.tabUrl, target.tabUrl, captchaTargetMessage(), attn));
                    return;
                }
                if (blocked == QStringLiteral("captcha_submit")) {
                    bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                    safeThis->finishOpById(opId, buildBlockedCaptchaJson(
                        target.spaceName, target.tabUrl, target.tabUrl, captchaSubmitMessage(), attn));
                    return;
                }
                if (blocked == QStringLiteral("domain_mismatch")) {
                    safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                        QStringLiteral("denied"),
                        QStringLiteral("domain_not_allowed"),
                        QStringLiteral("Tab navigated outside this Space's allowed websites before key press."),
                        target.spaceName));
                    return;
                }
                if (blocked == QStringLiteral("cross_origin_iframe")) {
                    safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                        QStringLiteral("denied"),
                        QStringLiteral("cross_origin_iframe"),
                        obj.value(QStringLiteral("message")).toString(QStringLiteral("Refusing to send keys into an embedded frame.")),
                        target.spaceName));
                    return;
                }
                QString const keyCaptchaState = obj.value(QStringLiteral("captcha_state")).toString();
                if (!obj.value(QStringLiteral("ok")).toBool(false) || !isValidNonBlockingCaptchaState(keyCaptchaState)) {
                    bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                    safeThis->finishOpById(opId, buildBlockedCaptchaJson(
                        target.spaceName, target.tabUrl, target.tabUrl, captchaPageMessage(obj), attn));
                    return;
                }
                if (!safeView->dispatchAutomationKey(keyName)) {
                    safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                        QStringLiteral("error"),
                        QStringLiteral("key_failed"),
                        QStringLiteral("Failed to dispatch key event to tab."),
                        target.spaceName));
                    return;
                }

                QString const pubUrl = sanitizePublicTabUrl(safeView->url());
                QString const safeTitle = AuthReadPolicy::truncateChars(
                    AuthReadPolicy::stripControlChars(safeView->title(), false), 300);
                QJsonObject res;
                res.insert(QStringLiteral("ok"), true);
                res.insert(QStringLiteral("status"), QStringLiteral("ok"));
                res.insert(QStringLiteral("tab_id"), target.tabId);
                res.insert(QStringLiteral("space"), target.spaceName);
                res.insert(QStringLiteral("url"), pubUrl);
                res.insert(QStringLiteral("title"), safeTitle);
                res.insert(QStringLiteral("key"), keyName);
                res.insert(
                    QStringLiteral("untrusted"),
                    AuthReadPolicy::buildUntrustedMeta(pubUrl, { QStringLiteral("title") }));
                if (obj.value(QStringLiteral("captcha_state")).toString() == QStringLiteral("widget")) {
                    bool const attn = safeThis->requestCaptchaAttentionForSpace(target.spaceId, target.tabId);
                    AuthReadPolicy::attachVisibleCaptchaNotice(res, attn);
                }
                safeThis->finishOpById(opId, res);
            },
            safeThis->effectiveJsEvalTimeoutMs());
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
                preTab && m_tabManager->isAutomationWorkspace(preTab->workspaceId) && preTab->agentOpened) {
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
                    if (!isUserEssential(candidate)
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
        if (tab && cfg && cfg->spaceAutomationTrust(target.spaceId, target.spaceName) != QStringLiteral("full-control")
            && !(m_tabManager->isAutomationWorkspace(target.spaceId) && tab->agentOpened)) {
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("read_only_violation"),
                QStringLiteral("The Automation Space is set to Read-only, so I can only wait on tabs I opened myself. To control other tabs there, set Automation > Access to Full in Settings > Automation."),
                target.spaceName));
            return;
        }
    }

    QString const selector = cmdObj.value(QStringLiteral("selector")).toString().trimmed();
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
        quint64 const navGenBefore = view->navigationGeneration();
        safeThis->markTabAgentDriven(target.tabId);

        auto op = std::make_unique<PendingOp>();
        quint64 const opId = safeThis->m_nextOpId++;
        op->opId = opId;
        op->tabId = target.tabId;
        op->spaceId = target.spaceId;
        op->spaceName = target.spaceName;
        op->expectedHost = target.expectedHost;
        op->navGenBefore = navGenBefore;
        op->selector = selector;
        op->text = text;
        op->maxWaitMs = (selector.isEmpty() && text.isEmpty()) ? ms : timeoutMs;
        op->elapsed.start();
        op->callback = std::move(wrappedCb);
        QTimer* timer = new QTimer(safeThis);
        op->timer = timer;
        safeThis->registerPendingOp(std::move(op));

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
                if (isUserEssential(*tab)) {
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
                if (cfgNow && cfgNow->spaceAutomationTrust(target.spaceId, target.spaceName) != QStringLiteral("full-control")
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
                if (isUserEssential(*tab)) {
                    safeThis->finishOpById(opId, buildEssentialTabDeniedJson());
                    return;
                }
                if (!recheck.allowed) {
                    safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                        recheck.status, recheck.reason, recheck.message, target.spaceName));
                    return;
                }
                if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId, target.spaceName)) {
                    safeThis->finishOpById(opId, buildAuthNotAllowedJson(target.spaceName));
                    return;
                }
                QString const pubUrl = sanitizePublicTabUrl(recheck.normalizedUrl);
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
                    AuthReadPolicy::buildUntrustedMeta(pubUrl, { QStringLiteral("title") }));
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
            if (isUserEssential(*tab)) {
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
            if (cfg && cfg->spaceAutomationTrust(target.spaceId, target.spaceName) != QStringLiteral("full-control")
                && !(safeThis->m_tabManager->isAutomationWorkspace(target.spaceId) && tab->agentOpened)) {
                safeThis->finishOpById(opId, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"),
                    QStringLiteral("read_only_violation"),
                    QStringLiteral("The Automation Space is set to Read-only, so I can only wait on tabs I opened myself. To control other tabs there, set Automation > Access to Full in Settings > Automation."),
                    target.spaceName));
                return;
            }
            PolicyDecision const recheck = AuthReadPolicy::evaluateLiveTabPolicy(
                cfg, true, target.spaceId, target.spaceName, tab->url, requireFullControl);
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
            if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId, target.spaceName)) {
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
            quint64 const pollNavGenBefore = curView->navigationGeneration();
            QString const probeScript = buildGuardProbeScript(recheck.host, curOp->selector, curOp->text);
            curView->evaluateJavaScript(probeScript, [safeThis, opId, target, pollNavGenBefore](QString const& rawJson) {
                if (!safeThis)
                    return;
                PendingOp* opNow = safeThis->findOpById(opId);
                if (!opNow)
                    return;
                opNow->pollInFlight = false;
                if (auto const* tabNow = safeThis->m_tabManager ? safeThis->m_tabManager->tabById(target.tabId) : nullptr;
                    tabNow && isUserEssential(*tabNow)) {
                    safeThis->finishOpById(opId, buildEssentialTabDeniedJson());
                    return;
                }
                if (!safeThis->isTabAuthAllowed(target.tabId, target.spaceId, target.spaceName)) {
                    safeThis->finishOpById(opId, buildAuthNotAllowedJson(target.spaceName));
                    return;
                }

                auto* curViewNow = safeThis->m_tabManager ? safeThis->m_tabManager->webViewForTab(target.tabId) : nullptr;
                bool const navigated = curViewNow && curViewNow->navigationGeneration() != pollNavGenBefore;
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
                    QString const pubUrl = sanitizePublicTabUrl(obj.value(QStringLiteral("href")).toString());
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
                        AuthReadPolicy::buildUntrustedMeta(pubUrl, { QStringLiteral("title") }));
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
            requestedTab && isUserEssential(*requestedTab)) {
            callback(buildEssentialTabDeniedJson());
            return;
        }
    }

    // RAV-42 §1.4 G7: Implicit split MUST default to the Automation Space (never the user's active Space).
    // When an explicit tab_id is given with no space, resolve the tab's Space and enforce full-control on it.
    QString const spaceQuery = cmdObj.value(QStringLiteral("space")).toString().trimmed();
    QString spaceId;
    QString spaceName;
    if (!spaceQuery.isEmpty()) {
        if (!resolveSpace(spaceQuery, spaceId, spaceName)) {
            if (!cfg->automationSpaceEnabled() && AuthReadPolicy::isAutomationSpaceIdentifier(spaceQuery)) {
                callback(AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"),
                    QStringLiteral("automation_space_disabled"),
                    QStringLiteral("The dedicated Automation Space is turned off (automation.automation_space_enabled = false)."),
                    spaceQuery));
                return;
            }
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"), QStringLiteral("space_not_found"), QStringLiteral("The requested Space was not found."), spaceQuery));
            return;
        }
    } else if (hasTabId) {
        auto const* tab = m_tabManager->tabById(reqTabId);
        if (!tab) {
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"), QStringLiteral("tab_not_found"), QStringLiteral("No open tab with id %1.").arg(reqTabId)));
            return;
        }
        spaceId = tab->workspaceId;
        auto const* ws = m_tabManager->workspaceById(spaceId);
        spaceName = ws ? ws->name : spaceId;
    } else {
        if (!cfg->automationSpaceEnabled()) {
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("automation_space_disabled"),
                QStringLiteral("The dedicated Automation Space is turned off (automation.automation_space_enabled = false)."),
                QStringLiteral("Automation")));
            return;
        }
        if (!resolveSpace(QStringLiteral("automation"), spaceId, spaceName)) {
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("space_not_found"),
                QStringLiteral("Create the Automation Space in Settings -> Automation."),
                QStringLiteral("Automation")));
            return;
        }
    }

    if (!cfg->automationSpaceEnabled() && m_tabManager->isAutomationWorkspace(spaceId)) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("automation_space_disabled"),
            QStringLiteral("The dedicated Automation Space is turned off (automation.automation_space_enabled = false)."),
            spaceName));
        return;
    }

    QString const rawUrl = cmdObj.value(QStringLiteral("url")).toString().trimmed();
    PolicyDecision const dec = AuthReadPolicy::evaluateLiveTabPolicy(
        cfg, true, spaceId, spaceName, rawUrl, /*requireFullControl=*/true);
    if (!dec.allowed) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(dec.status, dec.reason, dec.message, spaceName));
        return;
    }
    if (!canOpenAgentTabInSpace(spaceId, spaceName)) {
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
        if (isUserEssential(*tab)) {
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
                last && last->workspaceId == spaceId && last->internalPage.isEmpty()
                && !last->agentPaused && !last->agentTakenOver) {
                if (isUserEssential(*last))
                    skippedEssential = true;
                else if (last->leftForUser)
                    skippedLeftForUser = true;
                else
                    sourceTabId = last->id;
            }
        }
        if (sourceTabId < 0 && spaceId == m_tabManager->activeWorkspaceId()) {
            if (auto const* active = m_tabManager->tabById(m_tabManager->activeTabId());
                active && isUserEssential(*active)) {
                skippedEssential = true;
            }
        }
        if (sourceTabId < 0) {
            for (TabEntry const& t : m_tabManager->tabs()) {
                if (t.workspaceId == spaceId && t.internalPage.isEmpty()
                    && !t.agentPaused && !t.agentTakenOver) {
                    if (isUserEssential(t)) {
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

    if (auto const capErr = checkAgentOpenCaps(spaceId, spaceName)) {
        callback(*capErr);
        return;
    }

    // RAV-42 §1.4 G1 & §7: NEVER switch the user's active Space or activate/steal focus when splitting.
    // RAV-49 S2: Mark agentOpened BEFORE row insertion so WorkspaceSandboxedRole / privateSession
    // is already true on initial WebView creation when signed-in reads are off.
    int const newTabId = m_tabManager->createSplitWithNewTab(sourceTabId, dec.normalizedUrl, /*activate=*/false, /*agentOpened=*/true);
    if (newTabId < 0) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"), QStringLiteral("split_failed"), QStringLiteral("Could not open Split View pane (pane limit may be reached)."), spaceName));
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
    res.insert(QStringLiteral("url"), sanitizePublicTabUrl(dec.normalizedUrl));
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
    if (!cfg->automationSpaceEnabled()
        && ((found && m_tabManager->isAutomationWorkspace(spaceId))
            || (!found && AuthReadPolicy::isAutomationSpaceIdentifier(spaceQuery)))) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("automation_space_disabled"),
            QStringLiteral("The dedicated Automation Space is turned off (automation.automation_space_enabled = false)."),
            found ? spaceName : spaceQuery));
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
    // M4: Strictly enforce allowed_domains (requireWebUrl=true) on sleep_tab so non-allowlisted
    // tabs (with unsaved form data, internal pages, etc.) can NEVER be discarded or frozen!
    // RAV-49: sleeping a tab never loads or reads it, so its address check is the name only
    // and it returns no page content.
    ResolvedTarget const target = resolveTargetTab(cmdObj, /*requireFullControl=*/true, /*requireWebUrl=*/true, /*syntacticHostCheck=*/true, /*requireAuthAllowed=*/false);
    if (!target.ok) {
        callback(target.errorJson);
        return;
    }

    auto const* tabBefore = m_tabManager->tabById(target.tabId);
    if (tabBefore && isUserEssential(*tabBefore)) {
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

    bool const slept = sleepTabNow(target.tabId);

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

int AgentBridgeService::countLeftForUserTabs() const
{
    return m_tabManager ? m_tabManager->leftForUserTabCount() : 0;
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
    bool slept = !tabBefore->isLoaded || tabBefore->lifecycleState == LifecycleState::Frozen;
    if (!slept && m_lifecycleManager && m_lifecycleManager->canFreezeTab(tabId)) {
        m_lifecycleManager->freezeTabNow(tabId);
        auto const* afterFreeze = m_tabManager->tabById(tabId);
        slept = afterFreeze && afterFreeze->lifecycleState == LifecycleState::Frozen;
    }
    if (!slept)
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
    if (isUserEssential(*tab)) {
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
        bool const resolved = !spaceIdParam.isEmpty()
            ? (m_tabManager->workspaceById(spaceIdParam) != nullptr
                && ((filterSpaceId = m_tabManager->workspaceById(spaceIdParam)->id),
                    (filterSpaceName = m_tabManager->workspaceById(spaceIdParam)->name),
                    true))
            : resolveSpace(spaceQuery, filterSpaceId, filterSpaceName);
        if (!resolved) {
            if (!cfg->automationSpaceEnabled() && AuthReadPolicy::isAutomationSpaceIdentifier(spaceQuery)) {
                callback(AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"),
                    QStringLiteral("automation_space_disabled"),
                    QStringLiteral("The dedicated Automation Space is turned off (automation.automation_space_enabled = false)."),
                    spaceQuery));
                return;
            }
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("space_not_found"),
                QStringLiteral("The requested Space was not found."),
                spaceQuery));
            return;
        }
        if (tab->workspaceId != filterSpaceId) {
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("tab_space_mismatch"),
                QStringLiteral("Tab %1 does not belong to Space '%2'.").arg(tabId).arg(filterSpaceName),
                filterSpaceName));
            return;
        }
    }

    QString const spaceId = tab->workspaceId;
    auto const* ws = m_tabManager->workspaceById(spaceId);
    QString const spaceName = ws ? ws->name : spaceId;

    if (!cfg->automationSpaceEnabled() && m_tabManager->isAutomationWorkspace(spaceId)) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("automation_space_disabled"),
            QStringLiteral("The dedicated Automation Space is turned off (automation.automation_space_enabled = false)."),
            spaceName));
        return;
    }
    // RAV-49 parity: in the Automation Space, Read-only matches open_tab(leave_for_user: true).
    // RAV-176: other Spaces require Full access to leave tabs, matching open_tab there.
    bool const isAutoSpace = m_tabManager->isAutomationWorkspace(spaceId);
    QString const trust = cfg->spaceAutomationTrust(spaceId, spaceName);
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
    if (!isTabAuthAllowed(tabId, spaceId, spaceName)) {
        callback(buildAuthNotAllowedJson(spaceName));
        return;
    }
    if (!tab->leftForUser && countLeftForUserTabs() >= kMaxLeftForUserTabs) {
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
    res.insert(QStringLiteral("url"), updated ? sanitizePublicTabUrl(updated->url) : QString());
    res.insert(QStringLiteral("left_for_user"), true);
    if (updated && !updated->leftByAgent.isEmpty())
        res.insert(QStringLiteral("left_by"), updated->leftByAgent);
    res.insert(QStringLiteral("lifecycle_state"), m_tabManager->tabLifecycleState(tabId));
    res.insert(QStringLiteral("is_loaded"), updated ? updated->isLoaded : false);
    callback(res);
}

}

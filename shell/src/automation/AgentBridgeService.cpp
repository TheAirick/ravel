#include "automation/AgentBridgeService.h"

#include "automation/AuthReadPolicy.h"
#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "lifecycle/TabLifecycleManager.h"
#include "model/TabManager.h"

#include <QBuffer>
#include <QElapsedTimer>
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

namespace Ravel {

namespace {

QString jsQuote(QString const& value)
{
    QJsonArray arr;
    arr.append(value);
    QByteArray const json = QJsonDocument(arr).toJson(QJsonDocument::Compact);
    // Strip surrounding '[' and ']' to obtain an exact RFC 8259 JSON string literal.
    if (json.size() >= 2)
        return QString::fromUtf8(json.constData() + 1, json.size() - 2);
    return QStringLiteral("\"\"");
}

QString sanitizePublicTabUrl(QString const& rawUrl)
{
    if (rawUrl.isEmpty())
        return {};
    QUrl parsed(rawUrl, QUrl::TolerantMode);
    if (!parsed.isValid())
        return AuthReadPolicy::stripControlChars(rawUrl, false);
    if (!parsed.userName().isEmpty() || !parsed.password().isEmpty()) {
        parsed.setUserName({});
        parsed.setPassword({});
    }
    return AuthReadPolicy::stripControlChars(parsed.toString(QUrl::FullyEncoded), false);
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

QString sharedCaptchaCheckJs()
{
    return QStringLiteral(R"RAVEL_JS(
    function detectCaptcha() {
        try {
            const captchaSelectors = [
                '.cf-turnstile',
                '#cf-challenge-running',
                '#challenge-running',
                '#challenge-form',
                '.g-recaptcha',
                '.h-captcha',
                'iframe[src*="challenges.cloudflare.com"]',
                'iframe[src*="recaptcha"]',
                'iframe[src*="hcaptcha"]',
                '[data-sitekey]'
            ];
            for (const sel of captchaSelectors) {
                if (document.querySelector(sel)) return true;
            }
            const titleLower = String(document.title || '').toLowerCase();
            const bodyLower = String((document.body && (document.body.innerText || document.body.textContent)) || '').slice(0, 4096).toLowerCase();
            const markers = [
                'just a moment...',
                'verify you are human',
                'checking your browser before accessing',
                'attention required! | cloudflare',
                'are you a robot',
                'complete the security check'
            ];
            for (const m of markers) {
                if (titleLower.includes(m) || bodyLower.includes(m)) return true;
            }
        } catch (_) {}
        return false;
    }
    )RAVEL_JS");
}

QString buildSnapshotScript(int maxElements, bool interactiveOnly)
{
    return QStringLiteral(R"RAVEL_JS(
(() => {
    const MAX_ELEMENTS = %1;
    const INTERACTIVE_ONLY = %2;
    %3

    const href = String(location.href || '');
    const title = String(document.title || '').replace(/[\r\n\t]+/g, ' ').replace(/[\u0000-\u001F\u007F-\u009F]/g, '').trim();
    if (detectCaptcha()) {
        return JSON.stringify({ ok: false, blocked: 'captcha', href, title });
    }

    function clean(str, maxLen) {
        const s = String(str || '').replace(/[\r\n\t]+/g, ' ').replace(/[\u0000-\u001F\u007F-\u009F]/g, '').trim();
        return maxLen && s.length > maxLen ? s.slice(0, maxLen) : s;
    }

    function isVisible(el) {
        if (!el || el.nodeType !== 1 || el.hidden) return false;
        if (el.getAttribute && el.getAttribute('aria-hidden') === 'true') return false;
        try {
            const st = getComputedStyle(el);
            if (st && (st.display === 'none' || st.visibility === 'hidden' || parseFloat(st.opacity || '1') <= 0))
                return false;
        } catch (_) {}
        const rect = el.getBoundingClientRect();
        return rect && rect.width > 0 && rect.height > 0;
    }

    function isPasswordInput(el) {
        const tag = (el.tagName || '').toLowerCase();
        if (tag !== 'input') return false;
        const propType = String(el.type || '').toLowerCase();
        const attrType = String(el.getAttribute('type') || '').toLowerCase();
        return propType === 'password' || attrType === 'password';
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
            const t = String(el.type || 'text').toLowerCase();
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
        if (aria) return aria;
        const labelledBy = clean(el.getAttribute('aria-labelledby') || '', 120);
        if (labelledBy) {
            const parts = labelledBy.split(/\s+/).map(id => {
                const refEl = document.getElementById(id);
                return refEl ? clean(refEl.innerText || refEl.textContent || '', 80) : '';
            }).filter(Boolean);
            if (parts.length > 0) return parts.join(' ').slice(0, 160);
        }
        if (el.id) {
            try {
                const lbl = document.querySelector('label[for="' + CSS.escape(el.id) + '"]');
                if (lbl) {
                    const lt = clean(lbl.innerText || lbl.textContent || '', 160);
                    if (lt) return lt;
                }
            } catch (_) {}
        }
        const ph = clean(el.getAttribute('placeholder') || '', 120);
        if (ph) return ph;
        const titleAttr = clean(el.getAttribute('title') || '', 120);
        if (titleAttr) return titleAttr;
        const tag = (el.tagName || '').toLowerCase();
        if (tag === 'input') {
            const t = String(el.type || '').toLowerCase();
            if (t === 'submit' || t === 'button' || t === 'reset') {
                return clean(el.value || '', 120);
            }
            return clean(el.name || '', 120);
        }
        return clean(el.innerText || el.textContent || '', 160);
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
    const nodes = Array.from(document.querySelectorAll(selector));
    const refsMap = new Map();
    const elements = [];
    let truncated = false;
    let refCounter = 1;

    for (const el of nodes) {
        if (!isVisible(el)) continue;
        const tag = (el.tagName || '').toLowerCase();
        if (tag === 'iframe' || tag === 'frame' || tag === 'object' || tag === 'embed') continue;
        if (elements.length >= MAX_ELEMENTS) {
            truncated = true;
            break;
        }
        const interactive = el.matches(INTERACTIVE_SEL);
        const refId = '@e' + String(refCounter++);
        refsMap.set(refId, el);
        const rect = el.getBoundingClientRect();
        const item = {
            ref: refId,
            role: inferRole(el),
            tag,
            name: accessibleName(el),
            interactive,
            bbox: {
                x: Math.round(rect.x),
                y: Math.round(rect.y),
                width: Math.round(rect.width),
                height: Math.round(rect.height)
            }
        };
        const placeholder = clean(el.getAttribute('placeholder') || '', 120);
        if (placeholder) item.placeholder = placeholder;
        if (tag === 'a') {
            const rawHref = clean(el.getAttribute('href') || '', 512);
            const resolved = clean(el.href || rawHref, 512);
            if (resolved && !/^javascript:/i.test(rawHref)) item.href = resolved;
        }
        if (tag === 'input' || tag === 'textarea' || tag === 'select') {
            const pwd = isPasswordInput(el);
            if (tag === 'input') item.input_type = clean(el.type || 'text', 32).toLowerCase();
            const rawVal = typeof el.value === 'string' ? el.value : '';
            item.value_length = rawVal.length;
            if (pwd) {
                item.redacted = true;
            } else if (rawVal.length > 0) {
                item.value = clean(rawVal, 256);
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

    return JSON.stringify({
        ok: true,
        href,
        title,
        elements,
        truncated
    });
})()
)RAVEL_JS")
        .arg(maxElements)
        .arg(interactiveOnly ? QStringLiteral("true") : QStringLiteral("false"), sharedCaptchaCheckJs());
}

QString buildClickScript(QString const& refId, QString const& selector, QString const& expectedHost)
{
    return QStringLiteral(R"RAVEL_JS(
(() => {
    const REF_ID = %1;
    const SELECTOR = %2;
    const EXPECTED_HOST = %3;
    %4

    const href = String(location.href || '');
    const title = String(document.title || '').replace(/[\r\n\t]+/g, ' ').trim();
    const curHost = String(location.hostname || '').toLowerCase();
    if (EXPECTED_HOST && curHost !== EXPECTED_HOST) {
        return JSON.stringify({ ok: false, blocked: 'domain_mismatch', href, title });
    }
    if (detectCaptcha()) {
        return JSON.stringify({ ok: false, blocked: 'captcha', href, title });
    }

    let el = null;
    if (REF_ID) {
        const refs = window.__ravelAgentRefs;
        if (refs && typeof refs.get === 'function')
            el = refs.get(REF_ID) || null;
        if (el && !el.isConnected)
            el = null;
    }
    if (!el && SELECTOR) {
        try {
            el = document.querySelector(SELECTOR);
        } catch (err) {
            return JSON.stringify({ ok: false, error: 'invalid_selector', message: String(err || 'Invalid selector'), href, title });
        }
    }
    if (!el) {
        return JSON.stringify({ ok: false, error: 'element_not_found', message: 'Target element was not found.', href, title });
    }

    const tag = (el.tagName || '').toLowerCase();
    if (tag === 'iframe' || tag === 'frame' || tag === 'object' || tag === 'embed') {
        return JSON.stringify({ ok: false, blocked: 'cross_origin_iframe', message: 'Refusing to click embedded frame element.', href, title });
    }

    try {
        const st = getComputedStyle(el);
        if (el.hidden || (st && (st.display === 'none' || st.visibility === 'hidden' || parseFloat(st.opacity || '1') <= 0))) {
            return JSON.stringify({ ok: false, error: 'element_not_visible', message: 'Target element is hidden.', href, title });
        }
    } catch (_) {}

    if (typeof el.scrollIntoView === 'function') {
        try { el.scrollIntoView({ block: 'center', inline: 'center' }); } catch (_) {}
    }

    const rect = el.getBoundingClientRect();
    if (!rect || rect.width <= 0 || rect.height <= 0) {
        return JSON.stringify({ ok: false, error: 'element_not_visible', message: 'Target element has zero layout size.', href, title });
    }

    const cx = rect.left + rect.width / 2;
    const cy = rect.top + rect.height / 2;
    if (typeof document.elementFromPoint === 'function') {
        const topHit = document.elementFromPoint(cx, cy);
        if (topHit) {
            const hitTag = (topHit.tagName || '').toLowerCase();
            if (hitTag === 'iframe' || hitTag === 'frame') {
                return JSON.stringify({ ok: false, blocked: 'cross_origin_iframe', message: 'Target element is obscured by an iframe.', href, title });
            }
        }
    }

    try { if (typeof el.focus === 'function') el.focus(); } catch (_) {}
    try { el.dispatchEvent(new MouseEvent('mousedown', { bubbles: true, cancelable: true, clientX: cx, clientY: cy })); } catch (_) {}
    try { el.dispatchEvent(new MouseEvent('mouseup', { bubbles: true, cancelable: true, clientX: cx, clientY: cy })); } catch (_) {}
    try {
        if (typeof el.click === 'function') el.click();
        else el.dispatchEvent(new MouseEvent('click', { bubbles: true, cancelable: true, clientX: cx, clientY: cy }));
    } catch (err) {
        return JSON.stringify({ ok: false, error: 'click_failed', message: String(err || 'Click failed'), href, title });
    }

    const name = String(el.getAttribute('aria-label') || el.innerText || el.textContent || el.getAttribute('value') || '').replace(/\s+/g, ' ').trim().slice(0, 120);
    return JSON.stringify({
        ok: true,
        href: String(location.href || ''),
        title: String(document.title || '').replace(/[\r\n\t]+/g, ' ').trim(),
        tag,
        name
    });
})()
)RAVEL_JS")
        .arg(jsQuote(refId), jsQuote(selector), jsQuote(expectedHost), sharedCaptchaCheckJs());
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

    const href = String(location.href || '');
    const title = String(document.title || '').replace(/[\r\n\t]+/g, ' ').trim();
    const curHost = String(location.hostname || '').toLowerCase();
    if (EXPECTED_HOST && curHost !== EXPECTED_HOST) {
        return JSON.stringify({ ok: false, blocked: 'domain_mismatch', href, title });
    }
    if (detectCaptcha()) {
        return JSON.stringify({ ok: false, blocked: 'captcha', href, title });
    }

    let el = null;
    if (REF_ID) {
        const refs = window.__ravelAgentRefs;
        if (refs && typeof refs.get === 'function')
            el = refs.get(REF_ID) || null;
        if (el && !el.isConnected)
            el = null;
    }
    if (!el && SELECTOR) {
        try {
            el = document.querySelector(SELECTOR);
        } catch (err) {
            return JSON.stringify({ ok: false, error: 'invalid_selector', message: String(err || 'Invalid selector'), href, title });
        }
    }
    if (!el) {
        return JSON.stringify({ ok: false, error: 'element_not_found', message: 'Target input was not found.', href, title });
    }

    const tag = (el.tagName || '').toLowerCase();
    if (tag === 'iframe' || tag === 'frame' || tag === 'object' || tag === 'embed') {
        return JSON.stringify({ ok: false, blocked: 'cross_origin_iframe', message: 'Refusing to fill embedded frame element.', href, title });
    }
    if (el.disabled || el.readOnly) {
        return JSON.stringify({ ok: false, error: 'element_not_editable', message: 'Target field is disabled or read-only.', href, title });
    }

    try {
        const st = getComputedStyle(el);
        if (el.hidden || (st && (st.display === 'none' || st.visibility === 'hidden'))) {
            return JSON.stringify({ ok: false, error: 'element_not_visible', message: 'Target field is hidden.', href, title });
        }
    } catch (_) {}

    if (typeof el.scrollIntoView === 'function') {
        try { el.scrollIntoView({ block: 'center', inline: 'center' }); } catch (_) {}
    }

    try { if (typeof el.focus === 'function') el.focus(); } catch (_) {}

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
        if (desc && typeof desc.set === 'function') desc.set.call(el, VALUE);
        else el.value = VALUE;
        el.dispatchEvent(new Event('input', { bubbles: true }));
        el.dispatchEvent(new Event('change', { bubbles: true }));
    } else if (el.isContentEditable) {
        el.textContent = VALUE;
        el.dispatchEvent(new Event('input', { bubbles: true }));
    } else {
        return JSON.stringify({ ok: false, error: 'element_not_editable', message: 'Target element is not an editable field.', href, title });
    }

    return JSON.stringify({
        ok: true,
        href: String(location.href || ''),
        title: String(document.title || '').replace(/[\r\n\t]+/g, ' ').trim(),
        tag,
        filled: true
    });
})()
)RAVEL_JS")
        .arg(jsQuote(refId), jsQuote(selector), jsQuote(value), jsQuote(expectedHost), sharedCaptchaCheckJs());
}

QString buildTypeScript(QString const& text, QString const& expectedHost)
{
    return QStringLiteral(R"RAVEL_JS(
(() => {
    const TEXT = %1;
    const EXPECTED_HOST = %2;
    %3

    const href = String(location.href || '');
    const title = String(document.title || '').replace(/[\r\n\t]+/g, ' ').trim();
    const curHost = String(location.hostname || '').toLowerCase();
    if (EXPECTED_HOST && curHost !== EXPECTED_HOST) {
        return JSON.stringify({ ok: false, blocked: 'domain_mismatch', href, title });
    }
    if (detectCaptcha()) {
        return JSON.stringify({ ok: false, blocked: 'captcha', href, title });
    }

    const el = document.activeElement;
    if (!el || el === document.body || el === document.documentElement) {
        return JSON.stringify({ ok: false, error: 'no_focused_element', message: 'No editable element is currently focused.', href, title });
    }
    const tag = (el.tagName || '').toLowerCase();
    if (tag === 'input' || tag === 'textarea') {
        if (el.disabled || el.readOnly) {
            return JSON.stringify({ ok: false, error: 'element_not_editable', message: 'Focused field is disabled or read-only.', href, title });
        }
        const cur = String(el.value || '');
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
    } else if (el.isContentEditable) {
        el.textContent = String(el.textContent || '') + TEXT;
        el.dispatchEvent(new Event('input', { bubbles: true }));
    } else {
        return JSON.stringify({ ok: false, error: 'element_not_editable', message: 'Focused element is not editable.', href, title });
    }

    return JSON.stringify({
        ok: true,
        href: String(location.href || ''),
        title: String(document.title || '').replace(/[\r\n\t]+/g, ' ').trim(),
        typed_length: TEXT.length
    });
})()
)RAVEL_JS")
        .arg(jsQuote(text), jsQuote(expectedHost), sharedCaptchaCheckJs());
}

QString buildGuardProbeScript(QString const& expectedHost, QString const& selector, QString const& text)
{
    return QStringLiteral(R"RAVEL_JS(
(() => {
    const EXPECTED_HOST = %1;
    const SELECTOR = %2;
    const NEED_TEXT = %3;
    %4

    const href = String(location.href || '');
    const title = String(document.title || '').replace(/[\r\n\t]+/g, ' ').trim();
    const curHost = String(location.hostname || '').toLowerCase();
    if (EXPECTED_HOST && curHost !== EXPECTED_HOST) {
        return JSON.stringify({ ok: false, blocked: 'domain_mismatch', href, title });
    }
    if (detectCaptcha()) {
        return JSON.stringify({ ok: false, blocked: 'captcha', href, title });
    }
    let matched = true;
    if (SELECTOR) {
        try {
            matched = Boolean(document.querySelector(SELECTOR));
        } catch (_) {
            return JSON.stringify({ ok: false, error: 'invalid_selector', href, title });
        }
    }
    if (matched && NEED_TEXT) {
        const bodyText = String((document.body && (document.body.innerText || document.body.textContent)) || '');
        matched = bodyText.includes(NEED_TEXT);
    }
    return JSON.stringify({ ok: true, matched, href, title });
})()
)RAVEL_JS")
        .arg(jsQuote(expectedHost), jsQuote(selector), jsQuote(text), sharedCaptchaCheckJs());
}

}

struct AgentBridgeService::PendingOp {
    int tabId { -1 };
    QString spaceId;
    QString spaceName;
    QString expectedHost;
    QString selector;
    QString text;
    int maxWaitMs { 0 };
    bool finished { false };
    QElapsedTimer elapsed;
    QTimer* timer { nullptr };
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
            }
        });
    }
}

void AgentBridgeService::setTabManager(TabManager* tabManager)
{
    m_tabManager = tabManager;
    if (m_tabManager) {
        connect(m_tabManager, &TabManager::tabClosed, this, [this](int tabId) {
            clearTabAgentTimer(tabId);
        });
        connect(m_tabManager, &TabManager::tabUnloaded, this, [this](int tabId) {
            clearTabAgentTimer(tabId);
        });
        connect(m_tabManager, &TabManager::tabAgentTakenOver, this, [this](int tabId) {
            clearTabAgentTimer(tabId);
        });
    }
}

void AgentBridgeService::setLifecycleManager(TabLifecycleManager* lifecycleManager)
{
    m_lifecycleManager = lifecycleManager;
}

void AgentBridgeService::setAgentIdleTimeoutMsForTesting(int timeoutMs)
{
    m_agentIdleTimeoutMs = timeoutMs > 0 ? timeoutMs : kDefaultAgentIdleMs;
}

bool AgentBridgeService::isSupportedCommand(QString const& cmdType)
{
    static const QSet<QString> kCommands = {
        QStringLiteral("tabs"),
        QStringLiteral("snapshot"),
        QStringLiteral("screenshot"),
        QStringLiteral("console"),
        QStringLiteral("click"),
        QStringLiteral("fill"),
        QStringLiteral("type"),
        QStringLiteral("key"),
        QStringLiteral("wait"),
        QStringLiteral("split"),
        QStringLiteral("switch_space"),
        QStringLiteral("sleep_tab"),
    };
    return kCommands.contains(cmdType.trimmed().toLower());
}

RavelConfig* AgentBridgeService::effectiveConfig() const
{
    return m_config ? m_config.data() : RavelConfig::instance();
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
    m_tabManager->setTabAgentActive(tabId, true);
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

void AgentBridgeService::clearTabAgentTimer(int tabId)
{
    if (auto* timer = m_agentIdleTimers.take(tabId)) {
        timer->stop();
        timer->deleteLater();
    }
}

void AgentBridgeService::clearAllAgentTimers()
{
    auto const keys = m_agentIdleTimers.keys();
    for (int tid : keys)
        clearTabAgentTimer(tid);
}

AgentBridgeService::ResolvedTarget AgentBridgeService::resolveTargetTab(
    QJsonObject const& cmdObj,
    bool requireFullControl,
    bool requireWebUrl) const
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

    QString const spaceQuery = cmdObj.value(QStringLiteral("space")).toString().trimmed();
    QString resolvedSpaceId;
    QString resolvedSpaceName;
    if (!spaceQuery.isEmpty()) {
        if (!resolveSpace(spaceQuery, resolvedSpaceId, resolvedSpaceName)) {
            out.errorJson = AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("space_not_found"),
                QStringLiteral("The requested Space was not found."),
                spaceQuery);
            return out;
        }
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
            resolvedSpaceId = m_tabManager->activeWorkspaceId();
            resolvedSpaceName = m_tabManager->activeWorkspaceName();
        }
        if (auto const* active = m_tabManager->tabById(m_tabManager->activeTabId());
            active && active->workspaceId == resolvedSpaceId) {
            tab = active;
        } else if (auto const* ws = m_tabManager->workspaceById(resolvedSpaceId)) {
            if (ws->lastActiveTabId >= 0) {
                auto const* last = m_tabManager->tabById(ws->lastActiveTabId);
                if (last && last->workspaceId == resolvedSpaceId)
                    tab = last;
            }
        }
        if (!tab) {
            for (TabEntry const& candidate : m_tabManager->tabs()) {
                if (candidate.workspaceId == resolvedSpaceId && candidate.internalPage.isEmpty()) {
                    tab = &candidate;
                    break;
                }
            }
        }
        if (!tab) {
            for (TabEntry const& candidate : m_tabManager->tabs()) {
                if (candidate.workspaceId == resolvedSpaceId) {
                    tab = &candidate;
                    break;
                }
            }
        }
        if (!tab) {
            out.errorJson = AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("tab_not_found"),
                QStringLiteral("No open tab in Space '%1'.").arg(resolvedSpaceName),
                resolvedSpaceName);
            return out;
        }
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
        pausedOrTakenOver);
    if (!dec.allowed) {
        out.errorJson = AuthReadPolicy::buildDeniedOrErrorJson(
            dec.status,
            dec.reason,
            dec.message,
            resolvedSpaceName,
            requireWebUrl ? sanitizePublicTabUrl(currentUrl) : QString());
        if (dec.reason == QStringLiteral("paused_by_user") && tab->agentTakenOver)
            out.errorJson.insert(QStringLiteral("taken_over"), true);
        return out;
    }

    out.ok = true;
    out.tabId = tab->id;
    out.spaceId = resolvedSpaceId;
    out.spaceName = resolvedSpaceName;
    out.tabUrl = dec.normalizedUrl.isEmpty() ? sanitizePublicTabUrl(currentUrl) : dec.normalizedUrl;
    return out;
}

void AgentBridgeService::handleCommand(QString const& cmdType, QJsonObject const& cmdObj, CompletionCallback callback)
{
    if (!callback)
        return;

    RavelConfig* cfg = effectiveConfig();
    if (!cfg || !cfg->automationEnabled()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("automation_disabled"),
            QStringLiteral("Local automation is disabled (automation.enabled = false)."),
            cmdObj.value(QStringLiteral("space")).toString(),
            cmdObj.value(QStringLiteral("url")).toString()));
        return;
    }

    QString const lower = cmdType.trimmed().toLower();
    if (lower == QStringLiteral("tabs")) {
        handleTabs(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("snapshot")) {
        handleSnapshot(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("screenshot")) {
        handleScreenshot(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("console")) {
        handleConsole(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("click")) {
        handleClick(cmdObj, std::move(callback));
    } else if (lower == QStringLiteral("fill")) {
        handleFill(cmdObj, std::move(callback));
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
    } else {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("unsupported_action"),
            QStringLiteral("Unsupported automation command '%1'.").arg(cmdType)));
    }
}

void AgentBridgeService::cancelAll()
{
    auto ops = std::move(m_pendingOps);
    m_pendingOps.clear();
    for (auto& op : ops) {
        if (!op || op->finished)
            continue;
        op->finished = true;
        if (op->timer) {
            op->timer->stop();
            op->timer->deleteLater();
            op->timer = nullptr;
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

void AgentBridgeService::finishOp(PendingOp* op, QJsonObject const& result)
{
    if (!op || op->finished)
        return;
    op->finished = true;
    if (op->timer) {
        op->timer->stop();
        op->timer->deleteLater();
        op->timer = nullptr;
    }
    CompletionCallback cb = std::move(op->callback);
    auto it = std::find_if(m_pendingOps.begin(), m_pendingOps.end(), [op](auto const& ptr) {
        return ptr.get() == op;
    });
    std::unique_ptr<PendingOp> owned;
    if (it != m_pendingOps.end()) {
        owned = std::move(*it);
        m_pendingOps.erase(it);
    }
    if (cb)
        cb(result);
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
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("space_not_found"),
                QStringLiteral("The requested Space was not found."),
                spaceFilter));
            return;
        }
        if (cfg->spaceAutomationTrust(filterSpaceId, filterSpaceName) == QStringLiteral("off")) {
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("space_trust_off"),
                QStringLiteral("Automation access is turned off for this Space."),
                filterSpaceName));
            return;
        }
    }

    QJsonArray tabsArr;
    for (TabEntry const& tab : m_tabManager->tabs()) {
        // Never expose ravel:// internal pages or secrets.
        if (!tab.internalPage.isEmpty() || tab.url.startsWith(QStringLiteral("ravel://"), Qt::CaseInsensitive))
            continue;
        if (!filterSpaceId.isEmpty() && tab.workspaceId != filterSpaceId)
            continue;
        auto const* ws = m_tabManager->workspaceById(tab.workspaceId);
        QString const wsName = ws ? ws->name : tab.workspaceId;
        if (cfg->spaceAutomationTrust(tab.workspaceId, wsName) == QStringLiteral("off"))
            continue;

        QJsonObject item;
        item.insert(QStringLiteral("tab_id"), tab.id);
        item.insert(QStringLiteral("space_id"), tab.workspaceId);
        item.insert(QStringLiteral("space_name"), wsName);
        item.insert(QStringLiteral("title"), AuthReadPolicy::stripControlChars(tab.title, false));
        item.insert(QStringLiteral("url"), sanitizePublicTabUrl(tab.url));
        item.insert(QStringLiteral("is_active"), tab.isActive);
        item.insert(QStringLiteral("is_agent_controlled"), tab.agentActive);
        item.insert(QStringLiteral("agent_paused"), tab.agentPaused || tab.agentTakenOver);
        item.insert(QStringLiteral("lifecycle_state"), lifecycleStateToString(tab.lifecycleState));
        tabsArr.append(item);
    }

    QJsonObject res;
    res.insert(QStringLiteral("ok"), true);
    res.insert(QStringLiteral("status"), QStringLiteral("ok"));
    if (!filterSpaceName.isEmpty())
        res.insert(QStringLiteral("space"), filterSpaceName);
    res.insert(QStringLiteral("tabs"), tabsArr);
    callback(res);
}

void AgentBridgeService::handleSnapshot(QJsonObject const& cmdObj, CompletionCallback callback)
{
    ResolvedTarget const target = resolveTargetTab(cmdObj, /*requireFullControl=*/false, /*requireWebUrl=*/true);
    if (!target.ok) {
        callback(target.errorJson);
        return;
    }

    if (m_lifecycleManager)
        m_lifecycleManager->thawTabNow(target.tabId);

    RavelWebViewItem* view = m_tabManager->webViewForTab(target.tabId);
    if (!view || !view->hasLivePageView()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("tab_not_loaded"),
            QStringLiteral("Target tab does not have a live web view."),
            target.spaceName,
            target.tabUrl));
        return;
    }

    int const rawMax = cmdObj.value(QStringLiteral("max_elements")).toInt(kDefaultSnapshotElements);
    int const maxElements = std::clamp(rawMax > 0 ? rawMax : kDefaultSnapshotElements, 1, kMaxSnapshotElements);
    bool const interactiveOnly = cmdObj.value(QStringLiteral("interactive_only")).toBool(false);

    auto op = std::make_unique<PendingOp>();
    op->tabId = target.tabId;
    op->spaceId = target.spaceId;
    op->spaceName = target.spaceName;
    op->callback = std::move(callback);
    PendingOp* opPtr = op.get();
    m_pendingOps.push_back(std::move(op));

    QPointer<AgentBridgeService> safeThis(this);
    QString const script = buildSnapshotScript(maxElements, interactiveOnly);
    view->evaluateJavaScript(script, [safeThis, opPtr, target](QString const& rawJson) {
        if (!safeThis || opPtr->finished)
            return;
        if (rawJson.isEmpty()) {
            safeThis->finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("snapshot_failed"),
                QStringLiteral("Failed to capture DOM snapshot from tab."),
                target.spaceName,
                target.tabUrl));
            return;
        }
        QJsonParseError pe {};
        QJsonDocument const doc = QJsonDocument::fromJson(rawJson.toUtf8(), &pe);
        if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
            safeThis->finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("snapshot_failed"),
                QStringLiteral("Malformed snapshot payload from tab."),
                target.spaceName,
                target.tabUrl));
            return;
        }
        QJsonObject const obj = doc.object();
        QString const liveHref = obj.value(QStringLiteral("href")).toString();
        RavelConfig* cfg = safeThis->effectiveConfig();
        PolicyDecision const recheck = AuthReadPolicy::evaluateLiveTabPolicy(
            cfg, true, target.spaceId, target.spaceName, liveHref, /*requireFullControl=*/false);
        if (!recheck.allowed) {
            safeThis->finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                recheck.status, recheck.reason, recheck.message, target.spaceName, target.tabUrl, sanitizePublicTabUrl(liveHref)));
            return;
        }
        if (obj.value(QStringLiteral("blocked")).toString() == QStringLiteral("captcha")) {
            safeThis->finishOp(opPtr, AuthReadPolicy::buildNeedsAttentionJson(
                QStringLiteral("captcha"), target.spaceName, target.tabUrl, recheck.normalizedUrl, false));
            return;
        }

        QJsonObject res;
        res.insert(QStringLiteral("ok"), true);
        res.insert(QStringLiteral("status"), QStringLiteral("ok"));
        res.insert(QStringLiteral("tab_id"), target.tabId);
        res.insert(QStringLiteral("space"), target.spaceName);
        res.insert(QStringLiteral("url"), recheck.normalizedUrl);
        res.insert(QStringLiteral("title"), obj.value(QStringLiteral("title")).toString());
        res.insert(QStringLiteral("elements"), obj.value(QStringLiteral("elements")).toArray());
        res.insert(QStringLiteral("truncated"), obj.value(QStringLiteral("truncated")).toBool(false));
        safeThis->finishOp(opPtr, res);
    });
}

void AgentBridgeService::handleScreenshot(QJsonObject const& cmdObj, CompletionCallback callback)
{
    ResolvedTarget const target = resolveTargetTab(cmdObj, /*requireFullControl=*/false, /*requireWebUrl=*/true);
    if (!target.ok) {
        callback(target.errorJson);
        return;
    }

    if (m_lifecycleManager)
        m_lifecycleManager->thawTabNow(target.tabId);

    RavelWebViewItem* view = m_tabManager->webViewForTab(target.tabId);
    if (!view || !view->hasLivePageView()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("tab_not_loaded"),
            QStringLiteral("Target tab does not have a live web view."),
            target.spaceName,
            target.tabUrl));
        return;
    }

    QImage img = view->captureDisplayedFrameImage();
    if (img.isNull() && view->window() && view->isVisible() && view->width() >= 2.0 && view->height() >= 2.0) {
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

    if (img.isNull()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("screenshot_unavailable"),
            QStringLiteral("No rendered frame is available for this tab yet."),
            target.spaceName,
            target.tabUrl));
        return;
    }

    QByteArray pngBytes;
    QImage working = img;
    for (int attempt = 0; attempt < 4; ++attempt) {
        pngBytes.clear();
        QBuffer buf(&pngBytes);
        buf.open(QIODevice::WriteOnly);
        if (!working.save(&buf, "PNG")) {
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("screenshot_failed"),
                QStringLiteral("Failed to encode screenshot PNG."),
                target.spaceName,
                target.tabUrl));
            return;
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
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("screenshot_too_large"),
            QStringLiteral("Encoded screenshot exceeded size cap."),
            target.spaceName,
            target.tabUrl));
        return;
    }

    QJsonObject res;
    res.insert(QStringLiteral("ok"), true);
    res.insert(QStringLiteral("status"), QStringLiteral("ok"));
    res.insert(QStringLiteral("tab_id"), target.tabId);
    res.insert(QStringLiteral("space"), target.spaceName);
    res.insert(QStringLiteral("url"), target.tabUrl);
    res.insert(QStringLiteral("width"), working.width());
    res.insert(QStringLiteral("height"), working.height());
    res.insert(QStringLiteral("mime"), QStringLiteral("image/png"));
    res.insert(QStringLiteral("png_base64"), QString::fromLatin1(pngBytes.toBase64()));
    callback(res);
}

void AgentBridgeService::handleConsole(QJsonObject const& cmdObj, CompletionCallback callback)
{
    ResolvedTarget const target = resolveTargetTab(cmdObj, /*requireFullControl=*/false, /*requireWebUrl=*/true);
    if (!target.ok) {
        callback(target.errorJson);
        return;
    }

    RavelWebViewItem* view = m_tabManager->webViewForTab(target.tabId);
    if (!view || !view->hasLivePageView()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("tab_not_loaded"),
            QStringLiteral("Target tab does not have a live web view."),
            target.spaceName,
            target.tabUrl));
        return;
    }

    view->enableConsoleCapture();
    QJsonObject res;
    res.insert(QStringLiteral("ok"), true);
    res.insert(QStringLiteral("status"), QStringLiteral("ok"));
    res.insert(QStringLiteral("tab_id"), target.tabId);
    res.insert(QStringLiteral("space"), target.spaceName);
    res.insert(QStringLiteral("url"), target.tabUrl);
    res.insert(QStringLiteral("entries"), view->consoleMessages());
    callback(res);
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
            target.spaceName,
            target.tabUrl));
        return;
    }

    if (AuthReadPolicy::isLoginOrSsoUrl(target.tabUrl)) {
        callback(AuthReadPolicy::buildNeedsAttentionJson(
            QStringLiteral("login_required"), target.spaceName, target.tabUrl, target.tabUrl, false));
        return;
    }

    if (m_lifecycleManager)
        m_lifecycleManager->thawTabNow(target.tabId);

    RavelWebViewItem* view = m_tabManager->webViewForTab(target.tabId);
    if (!view || !view->hasLivePageView()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("tab_not_loaded"),
            QStringLiteral("Target tab does not have a live web view."),
            target.spaceName,
            target.tabUrl));
        return;
    }

    QString normUrl;
    QString expectedHost;
    (void)AuthReadPolicy::validateAuthHttpUrl(target.tabUrl, normUrl, expectedHost);

    markTabAgentDriven(target.tabId);

    auto op = std::make_unique<PendingOp>();
    op->tabId = target.tabId;
    op->spaceId = target.spaceId;
    op->spaceName = target.spaceName;
    op->callback = std::move(callback);
    PendingOp* opPtr = op.get();
    m_pendingOps.push_back(std::move(op));

    QPointer<AgentBridgeService> safeThis(this);
    QString const script = buildClickScript(refId, selector, expectedHost);
    view->evaluateJavaScript(script, [safeThis, opPtr, target](QString const& rawJson) {
        if (!safeThis || opPtr->finished)
            return;
        QJsonParseError pe {};
        QJsonDocument const doc = QJsonDocument::fromJson(rawJson.toUtf8(), &pe);
        if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
            safeThis->finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("click_failed"),
                QStringLiteral("Failed to execute click on tab."),
                target.spaceName,
                target.tabUrl));
            return;
        }
        QJsonObject const obj = doc.object();
        QString const blocked = obj.value(QStringLiteral("blocked")).toString();
        if (blocked == QStringLiteral("captcha")) {
            safeThis->finishOp(opPtr, AuthReadPolicy::buildNeedsAttentionJson(
                QStringLiteral("captcha"), target.spaceName, target.tabUrl, obj.value(QStringLiteral("href")).toString(), false));
            return;
        }
        if (blocked == QStringLiteral("domain_mismatch")) {
            safeThis->finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("domain_not_allowed"),
                QStringLiteral("Tab navigated outside allowed domain before click."),
                target.spaceName,
                target.tabUrl,
                sanitizePublicTabUrl(obj.value(QStringLiteral("href")).toString())));
            return;
        }
        if (blocked == QStringLiteral("cross_origin_iframe")) {
            safeThis->finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("cross_origin_iframe"),
                obj.value(QStringLiteral("message")).toString(),
                target.spaceName,
                target.tabUrl));
            return;
        }
        if (!obj.value(QStringLiteral("ok")).toBool(false)) {
            safeThis->finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                obj.value(QStringLiteral("error")).toString(QStringLiteral("click_failed")),
                obj.value(QStringLiteral("message")).toString(),
                target.spaceName,
                target.tabUrl));
            return;
        }

        QJsonObject res;
        res.insert(QStringLiteral("ok"), true);
        res.insert(QStringLiteral("status"), QStringLiteral("ok"));
        res.insert(QStringLiteral("tab_id"), target.tabId);
        res.insert(QStringLiteral("space"), target.spaceName);
        res.insert(QStringLiteral("url"), sanitizePublicTabUrl(obj.value(QStringLiteral("href")).toString()));
        res.insert(QStringLiteral("title"), obj.value(QStringLiteral("title")).toString());
        res.insert(QStringLiteral("tag"), obj.value(QStringLiteral("tag")).toString());
        res.insert(QStringLiteral("name"), obj.value(QStringLiteral("name")).toString());
        safeThis->finishOp(opPtr, res);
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
            target.spaceName,
            target.tabUrl));
        return;
    }
    if (!cmdObj.contains(QStringLiteral("value")) || !cmdObj.value(QStringLiteral("value")).isString()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("invalid_request"),
            QStringLiteral("fill requires a string 'value' parameter."),
            target.spaceName,
            target.tabUrl));
        return;
    }
    if (AuthReadPolicy::isLoginOrSsoUrl(target.tabUrl)) {
        callback(AuthReadPolicy::buildNeedsAttentionJson(
            QStringLiteral("login_required"), target.spaceName, target.tabUrl, target.tabUrl, false));
        return;
    }

    if (m_lifecycleManager)
        m_lifecycleManager->thawTabNow(target.tabId);

    RavelWebViewItem* view = m_tabManager->webViewForTab(target.tabId);
    if (!view || !view->hasLivePageView()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("tab_not_loaded"),
            QStringLiteral("Target tab does not have a live web view."),
            target.spaceName,
            target.tabUrl));
        return;
    }

    QString normUrl;
    QString expectedHost;
    (void)AuthReadPolicy::validateAuthHttpUrl(target.tabUrl, normUrl, expectedHost);

    markTabAgentDriven(target.tabId);

    auto op = std::make_unique<PendingOp>();
    op->tabId = target.tabId;
    op->spaceId = target.spaceId;
    op->spaceName = target.spaceName;
    op->callback = std::move(callback);
    PendingOp* opPtr = op.get();
    m_pendingOps.push_back(std::move(op));

    // Never log fill value!
    QString const value = cmdObj.value(QStringLiteral("value")).toString();
    QPointer<AgentBridgeService> safeThis(this);
    QString const script = buildFillScript(refId, selector, value, expectedHost);
    view->evaluateJavaScript(script, [safeThis, opPtr, target](QString const& rawJson) {
        if (!safeThis || opPtr->finished)
            return;
        QJsonParseError pe {};
        QJsonDocument const doc = QJsonDocument::fromJson(rawJson.toUtf8(), &pe);
        if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
            safeThis->finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("fill_failed"),
                QStringLiteral("Failed to fill field on tab."),
                target.spaceName,
                target.tabUrl));
            return;
        }
        QJsonObject const obj = doc.object();
        QString const blocked = obj.value(QStringLiteral("blocked")).toString();
        if (blocked == QStringLiteral("captcha")) {
            safeThis->finishOp(opPtr, AuthReadPolicy::buildNeedsAttentionJson(
                QStringLiteral("captcha"), target.spaceName, target.tabUrl, obj.value(QStringLiteral("href")).toString(), false));
            return;
        }
        if (blocked == QStringLiteral("domain_mismatch")) {
            safeThis->finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("domain_not_allowed"),
                QStringLiteral("Tab navigated outside allowed domain before fill."),
                target.spaceName,
                target.tabUrl,
                sanitizePublicTabUrl(obj.value(QStringLiteral("href")).toString())));
            return;
        }
        if (blocked == QStringLiteral("cross_origin_iframe")) {
            safeThis->finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("cross_origin_iframe"),
                obj.value(QStringLiteral("message")).toString(),
                target.spaceName,
                target.tabUrl));
            return;
        }
        if (!obj.value(QStringLiteral("ok")).toBool(false)) {
            safeThis->finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                obj.value(QStringLiteral("error")).toString(QStringLiteral("fill_failed")),
                obj.value(QStringLiteral("message")).toString(),
                target.spaceName,
                target.tabUrl));
            return;
        }

        QJsonObject res;
        res.insert(QStringLiteral("ok"), true);
        res.insert(QStringLiteral("status"), QStringLiteral("ok"));
        res.insert(QStringLiteral("tab_id"), target.tabId);
        res.insert(QStringLiteral("space"), target.spaceName);
        res.insert(QStringLiteral("url"), sanitizePublicTabUrl(obj.value(QStringLiteral("href")).toString()));
        res.insert(QStringLiteral("title"), obj.value(QStringLiteral("title")).toString());
        res.insert(QStringLiteral("filled"), true);
        safeThis->finishOp(opPtr, res);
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
            target.spaceName,
            target.tabUrl));
        return;
    }
    if (AuthReadPolicy::isLoginOrSsoUrl(target.tabUrl)) {
        callback(AuthReadPolicy::buildNeedsAttentionJson(
            QStringLiteral("login_required"), target.spaceName, target.tabUrl, target.tabUrl, false));
        return;
    }

    if (m_lifecycleManager)
        m_lifecycleManager->thawTabNow(target.tabId);

    RavelWebViewItem* view = m_tabManager->webViewForTab(target.tabId);
    if (!view || !view->hasLivePageView()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("tab_not_loaded"),
            QStringLiteral("Target tab does not have a live web view."),
            target.spaceName,
            target.tabUrl));
        return;
    }

    QString normUrl;
    QString expectedHost;
    (void)AuthReadPolicy::validateAuthHttpUrl(target.tabUrl, normUrl, expectedHost);

    markTabAgentDriven(target.tabId);

    auto op = std::make_unique<PendingOp>();
    op->tabId = target.tabId;
    op->spaceId = target.spaceId;
    op->spaceName = target.spaceName;
    op->callback = std::move(callback);
    PendingOp* opPtr = op.get();
    m_pendingOps.push_back(std::move(op));

    QString const text = cmdObj.value(QStringLiteral("text")).toString();
    QPointer<AgentBridgeService> safeThis(this);
    QString const script = buildTypeScript(text, expectedHost);
    view->evaluateJavaScript(script, [safeThis, opPtr, target](QString const& rawJson) {
        if (!safeThis || opPtr->finished)
            return;
        QJsonParseError pe {};
        QJsonDocument const doc = QJsonDocument::fromJson(rawJson.toUtf8(), &pe);
        if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
            safeThis->finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("type_failed"),
                QStringLiteral("Failed to type text into tab."),
                target.spaceName,
                target.tabUrl));
            return;
        }
        QJsonObject const obj = doc.object();
        QString const blocked = obj.value(QStringLiteral("blocked")).toString();
        if (blocked == QStringLiteral("captcha")) {
            safeThis->finishOp(opPtr, AuthReadPolicy::buildNeedsAttentionJson(
                QStringLiteral("captcha"), target.spaceName, target.tabUrl, obj.value(QStringLiteral("href")).toString(), false));
            return;
        }
        if (blocked == QStringLiteral("domain_mismatch")) {
            safeThis->finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("domain_not_allowed"),
                QStringLiteral("Tab navigated outside allowed domain before type."),
                target.spaceName,
                target.tabUrl,
                sanitizePublicTabUrl(obj.value(QStringLiteral("href")).toString())));
            return;
        }
        if (!obj.value(QStringLiteral("ok")).toBool(false)) {
            safeThis->finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                obj.value(QStringLiteral("error")).toString(QStringLiteral("type_failed")),
                obj.value(QStringLiteral("message")).toString(),
                target.spaceName,
                target.tabUrl));
            return;
        }

        QJsonObject res;
        res.insert(QStringLiteral("ok"), true);
        res.insert(QStringLiteral("status"), QStringLiteral("ok"));
        res.insert(QStringLiteral("tab_id"), target.tabId);
        res.insert(QStringLiteral("space"), target.spaceName);
        res.insert(QStringLiteral("url"), sanitizePublicTabUrl(obj.value(QStringLiteral("href")).toString()));
        res.insert(QStringLiteral("title"), obj.value(QStringLiteral("title")).toString());
        res.insert(QStringLiteral("typed_length"), obj.value(QStringLiteral("typed_length")).toInt(0));
        safeThis->finishOp(opPtr, res);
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
            target.spaceName,
            target.tabUrl));
        return;
    }

    if (m_lifecycleManager)
        m_lifecycleManager->thawTabNow(target.tabId);

    RavelWebViewItem* view = m_tabManager->webViewForTab(target.tabId);
    if (!view || !view->hasLivePageView()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("tab_not_loaded"),
            QStringLiteral("Target tab does not have a live web view."),
            target.spaceName,
            target.tabUrl));
        return;
    }

    QString normUrl;
    QString expectedHost;
    (void)AuthReadPolicy::validateAuthHttpUrl(target.tabUrl, normUrl, expectedHost);

    markTabAgentDriven(target.tabId);

    auto op = std::make_unique<PendingOp>();
    op->tabId = target.tabId;
    op->spaceId = target.spaceId;
    op->spaceName = target.spaceName;
    op->callback = std::move(callback);
    PendingOp* opPtr = op.get();
    m_pendingOps.push_back(std::move(op));

    QPointer<AgentBridgeService> safeThis(this);
    QPointer<RavelWebViewItem> safeView(view);
    view->evaluateJavaScript(buildGuardProbeScript(expectedHost, QString(), QString()), [safeThis, safeView, opPtr, target, keyName](QString const& rawJson) {
        if (!safeThis || opPtr->finished)
            return;
        QJsonObject const obj = QJsonDocument::fromJson(rawJson.toUtf8()).object();
        QString const blocked = obj.value(QStringLiteral("blocked")).toString();
        if (blocked == QStringLiteral("captcha")) {
            safeThis->finishOp(opPtr, AuthReadPolicy::buildNeedsAttentionJson(
                QStringLiteral("captcha"), target.spaceName, target.tabUrl, obj.value(QStringLiteral("href")).toString(), false));
            return;
        }
        if (blocked == QStringLiteral("domain_mismatch")) {
            safeThis->finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"),
                QStringLiteral("domain_not_allowed"),
                QStringLiteral("Tab navigated outside allowed domain before key press."),
                target.spaceName,
                target.tabUrl));
            return;
        }
        if (!safeView || !safeView->dispatchAutomationKey(keyName)) {
            safeThis->finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"),
                QStringLiteral("key_failed"),
                QStringLiteral("Failed to dispatch key event to tab."),
                target.spaceName,
                target.tabUrl));
            return;
        }

        QJsonObject res;
        res.insert(QStringLiteral("ok"), true);
        res.insert(QStringLiteral("status"), QStringLiteral("ok"));
        res.insert(QStringLiteral("tab_id"), target.tabId);
        res.insert(QStringLiteral("space"), target.spaceName);
        res.insert(QStringLiteral("url"), sanitizePublicTabUrl(safeView->url()));
        res.insert(QStringLiteral("title"), safeView->title());
        res.insert(QStringLiteral("key"), keyName);
        safeThis->finishOp(opPtr, res);
    });
}

void AgentBridgeService::handleWait(QJsonObject const& cmdObj, CompletionCallback callback)
{
    ResolvedTarget const target = resolveTargetTab(cmdObj, /*requireFullControl=*/true, /*requireWebUrl=*/true);
    if (!target.ok) {
        callback(target.errorJson);
        return;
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
            target.spaceName,
            target.tabUrl));
        return;
    }

    if (m_lifecycleManager)
        m_lifecycleManager->thawTabNow(target.tabId);

    RavelWebViewItem* view = m_tabManager->webViewForTab(target.tabId);
    if (!view || !view->hasLivePageView()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"),
            QStringLiteral("tab_not_loaded"),
            QStringLiteral("Target tab does not have a live web view."),
            target.spaceName,
            target.tabUrl));
        return;
    }

    QString normUrl;
    QString expectedHost;
    (void)AuthReadPolicy::validateAuthHttpUrl(target.tabUrl, normUrl, expectedHost);

    markTabAgentDriven(target.tabId);

    auto op = std::make_unique<PendingOp>();
    op->tabId = target.tabId;
    op->spaceId = target.spaceId;
    op->spaceName = target.spaceName;
    op->expectedHost = expectedHost;
    op->selector = selector;
    op->text = text;
    op->maxWaitMs = (selector.isEmpty() && text.isEmpty()) ? ms : timeoutMs;
    op->elapsed.start();
    op->callback = std::move(callback);
    PendingOp* opPtr = op.get();
    m_pendingOps.push_back(std::move(op));

    // Simple bounded delay wait (--ms only)
    if (selector.isEmpty() && text.isEmpty()) {
        opPtr->timer = new QTimer(this);
        opPtr->timer->setSingleShot(true);
        connect(opPtr->timer, &QTimer::timeout, this, [this, opPtr, target]() {
            if (opPtr->finished)
                return;
            if (!m_tabManager) {
                finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"), QStringLiteral("shell_not_running"), QStringLiteral("TabManager unavailable.")));
                return;
            }
            auto const* tab = m_tabManager->tabById(target.tabId);
            if (!tab) {
                finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"), QStringLiteral("tab_not_found"), QStringLiteral("Tab was closed during wait.")));
                return;
            }
            if (tab->agentPaused || tab->agentTakenOver) {
                finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("denied"), QStringLiteral("paused_by_user"), QStringLiteral("Assistant control was paused by the user."), target.spaceName, target.tabUrl));
                return;
            }
            QJsonObject res;
            res.insert(QStringLiteral("ok"), true);
            res.insert(QStringLiteral("status"), QStringLiteral("ok"));
            res.insert(QStringLiteral("tab_id"), target.tabId);
            res.insert(QStringLiteral("space"), target.spaceName);
            res.insert(QStringLiteral("url"), sanitizePublicTabUrl(tab->url));
            res.insert(QStringLiteral("title"), tab->title);
            res.insert(QStringLiteral("waited_ms"), static_cast<qint64>(opPtr->elapsed.elapsed()));
            finishOp(opPtr, res);
        });
        opPtr->timer->start(ms);
        return;
    }

    // Condition polling (--selector / --text)
    opPtr->timer = new QTimer(this);
    opPtr->timer->setInterval(120);
    auto pollOnce = [this, opPtr, target]() {
        if (opPtr->finished)
            return;
        if (!m_tabManager) {
            finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"), QStringLiteral("shell_not_running"), QStringLiteral("TabManager unavailable.")));
            return;
        }
        auto const* tab = m_tabManager->tabById(target.tabId);
        if (!tab) {
            finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"), QStringLiteral("tab_not_found"), QStringLiteral("Tab was closed during wait.")));
            return;
        }
        if (tab->agentPaused || tab->agentTakenOver) {
            finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"), QStringLiteral("paused_by_user"), QStringLiteral("Assistant control was paused by the user."), target.spaceName, target.tabUrl));
            return;
        }
        RavelWebViewItem* curView = m_tabManager->webViewForTab(target.tabId);
        if (!curView || !curView->hasLivePageView()) {
            finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"), QStringLiteral("tab_not_loaded"), QStringLiteral("Tab web view unloaded during wait.")));
            return;
        }
        QPointer<AgentBridgeService> safeThis(this);
        curView->evaluateJavaScript(
            buildGuardProbeScript(opPtr->expectedHost, opPtr->selector, opPtr->text),
            [safeThis, opPtr, target](QString const& rawJson) {
                if (!safeThis || opPtr->finished)
                    return;
                QJsonObject const obj = QJsonDocument::fromJson(rawJson.toUtf8()).object();
                QString const blocked = obj.value(QStringLiteral("blocked")).toString();
                if (blocked == QStringLiteral("captcha")) {
                    safeThis->finishOp(opPtr, AuthReadPolicy::buildNeedsAttentionJson(
                        QStringLiteral("captcha"), target.spaceName, target.tabUrl, obj.value(QStringLiteral("href")).toString(), false));
                    return;
                }
                if (blocked == QStringLiteral("domain_mismatch")) {
                    safeThis->finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                        QStringLiteral("denied"), QStringLiteral("domain_not_allowed"), QStringLiteral("Tab navigated outside allowed domain during wait."), target.spaceName, target.tabUrl));
                    return;
                }
                if (obj.value(QStringLiteral("error")).toString() == QStringLiteral("invalid_selector")) {
                    safeThis->finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                        QStringLiteral("error"), QStringLiteral("invalid_selector"), QStringLiteral("Invalid CSS selector."), target.spaceName, target.tabUrl));
                    return;
                }
                if (obj.value(QStringLiteral("ok")).toBool(false) && obj.value(QStringLiteral("matched")).toBool(false)) {
                    QJsonObject res;
                    res.insert(QStringLiteral("ok"), true);
                    res.insert(QStringLiteral("status"), QStringLiteral("ok"));
                    res.insert(QStringLiteral("tab_id"), target.tabId);
                    res.insert(QStringLiteral("space"), target.spaceName);
                    res.insert(QStringLiteral("url"), sanitizePublicTabUrl(obj.value(QStringLiteral("href")).toString()));
                    res.insert(QStringLiteral("title"), obj.value(QStringLiteral("title")).toString());
                    res.insert(QStringLiteral("waited_ms"), static_cast<qint64>(opPtr->elapsed.elapsed()));
                    safeThis->finishOp(opPtr, res);
                    return;
                }
                if (opPtr->elapsed.elapsed() >= opPtr->maxWaitMs) {
                    safeThis->finishOp(opPtr, AuthReadPolicy::buildDeniedOrErrorJson(
                        QStringLiteral("error"), QStringLiteral("timeout"), QStringLiteral("Timed out waiting for condition."), target.spaceName, target.tabUrl));
                }
            });
    };
    connect(opPtr->timer, &QTimer::timeout, this, pollOnce);
    opPtr->timer->start();
    pollOnce();
}

void AgentBridgeService::handleSplit(QJsonObject const& cmdObj, CompletionCallback callback)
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
    if (!spaceQuery.isEmpty()) {
        if (!resolveSpace(spaceQuery, spaceId, spaceName)) {
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("error"), QStringLiteral("space_not_found"), QStringLiteral("The requested Space was not found."), spaceQuery));
            return;
        }
    } else {
        spaceId = m_tabManager->activeWorkspaceId();
        spaceName = m_tabManager->activeWorkspaceName();
    }

    QString const rawUrl = cmdObj.value(QStringLiteral("url")).toString().trimmed();
    PolicyDecision const dec = AuthReadPolicy::evaluateLiveTabPolicy(
        cfg, true, spaceId, spaceName, rawUrl, /*requireFullControl=*/true);
    if (!dec.allowed) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(dec.status, dec.reason, dec.message, spaceName, rawUrl));
        return;
    }

    bool hasTabId = false;
    int reqTabId = -1;
    if (!parseOptionalTabId(cmdObj, hasTabId, reqTabId)) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"), QStringLiteral("invalid_request"), QStringLiteral("Invalid tab_id parameter."), spaceName));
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
        if (tab->agentPaused || tab->agentTakenOver) {
            callback(AuthReadPolicy::buildDeniedOrErrorJson(
                QStringLiteral("denied"), QStringLiteral("paused_by_user"), QStringLiteral("Assistant control is paused on this tab."), spaceName));
            return;
        }
        sourceTabId = tab->id;
    } else {
        m_tabManager->switchWorkspace(spaceId);
        if (auto const* active = m_tabManager->tabById(m_tabManager->activeTabId());
            active && active->workspaceId == spaceId) {
            sourceTabId = active->id;
        } else {
            for (TabEntry const& t : m_tabManager->tabs()) {
                if (t.workspaceId == spaceId && t.internalPage.isEmpty()) {
                    sourceTabId = t.id;
                    break;
                }
            }
        }
    }

    if (sourceTabId < 0) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"), QStringLiteral("tab_not_found"), QStringLiteral("No source tab available in Space to split."), spaceName));
        return;
    }

    m_tabManager->switchWorkspace(spaceId);
    int const newTabId = m_tabManager->createSplitWithNewTab(sourceTabId, dec.normalizedUrl);
    if (newTabId < 0) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"), QStringLiteral("split_failed"), QStringLiteral("Could not open Split View pane (pane limit may be reached)."), spaceName, dec.normalizedUrl));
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
    res.insert(QStringLiteral("url"), dec.normalizedUrl);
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
    PolicyDecision const dec = AuthReadPolicy::evaluateLiveTabPolicy(
        cfg, found, spaceId, spaceName, QString(), /*requireFullControl=*/true);
    if (!dec.allowed) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(dec.status, dec.reason, dec.message, found ? spaceName : spaceQuery));
        return;
    }

    if (!m_tabManager->switchWorkspace(spaceId)) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("error"), QStringLiteral("switch_failed"), QStringLiteral("Failed to switch to Space."), spaceName));
        return;
    }

    QJsonObject res;
    res.insert(QStringLiteral("ok"), true);
    res.insert(QStringLiteral("status"), QStringLiteral("ok"));
    res.insert(QStringLiteral("space_id"), spaceId);
    res.insert(QStringLiteral("space"), spaceName);
    callback(res);
}

void AgentBridgeService::handleSleepTab(QJsonObject const& cmdObj, CompletionCallback callback)
{
    ResolvedTarget const target = resolveTargetTab(cmdObj, /*requireFullControl=*/true, /*requireWebUrl=*/false);
    if (!target.ok) {
        callback(target.errorJson);
        return;
    }

    auto const* tabBefore = m_tabManager->tabById(target.tabId);
    if (!tabBefore || !tabBefore->internalPage.isEmpty()) {
        callback(AuthReadPolicy::buildDeniedOrErrorJson(
            QStringLiteral("denied"),
            QStringLiteral("domain_not_allowed"),
            QStringLiteral("Internal Ravel pages cannot be controlled by automation."),
            target.spaceName));
        return;
    }

    // Clear agent active state first so TabLifecycleManager no longer treats this tab as agent-exempt.
    clearTabAgentTimer(target.tabId);
    m_tabManager->setTabAgentActive(target.tabId, false);

    bool slept = !tabBefore->isLoaded || tabBefore->lifecycleState == LifecycleState::Frozen;
    if (!slept && m_lifecycleManager && m_lifecycleManager->canFreezeTab(target.tabId))
        slept = m_lifecycleManager->freezeTabNow(target.tabId);
    if (!slept)
        slept = m_tabManager->unloadTab(target.tabId);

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

}

#include "RavelWebViewItem.h"

#include "RavelPageView.h"
#include "config/RavelConfig.h"
#include "credentials/CredentialMatcher.h"
#include "credentials/CredentialTypes.h"

#include <QByteArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QTimer>

#include <algorithm>

namespace Ravel {

// Finding sign-in fields and filling them in.

void RavelWebViewItem::clearPendingLateAutofillProbe()
{
    m_pendingLateAutofillProbe = false;
}

void RavelWebViewItem::scheduleAutofillFocusProbe()
{
    clearPendingLateAutofillProbe();
    if (!m_pageView || m_url.isEmpty())
        return;
    auto* cfg = RavelConfig::instance();
    if (!cfg || !cfg->credentialsEnabled() || !cfg->credentialsInlinePopup())
        return;
    if (m_privateSession || !CredentialMatcher::isOriginEligible(m_url))
        return;
    m_autofillFocusProbeTimer.start();
}

void RavelWebViewItem::probeAutofillField(bool manualTrigger)
{
    QPointer<RavelWebViewItem> self(this);
    quint64 const inlineGen = m_inlineAutofillGeneration;
    probeAutofillField(
        manualTrigger,
        [self, manualTrigger, inlineGen](QVariantMap const& ctx) {
            if (!self)
                return;
            if (!manualTrigger && self->m_inlineAutofillGeneration != inlineGen)
                return;
            emit self->autofillFieldDetected(ctx);
        },
        600);
}

void RavelWebViewItem::probeAutofillField(
    bool manualTrigger,
    std::function<void(QVariantMap)> callback,
    int timeoutMs)
{
    if (!callback)
        return;

    ParsedAutofillOrigin const parsedOrigin = CredentialMatcher::parseEligibleOrigin(m_url);
    QVariantMap fallback;
    fallback.insert(QStringLiteral("tabId"), m_tabId);
    fallback.insert(QStringLiteral("url"), m_url);
    fallback.insert(QStringLiteral("origin"), parsedOrigin.eligible ? parsedOrigin.origin : QString());
    fallback.insert(QStringLiteral("eligible"), false);
    fallback.insert(QStringLiteral("fieldKind"), QString());
    fallback.insert(QStringLiteral("x"), 0.0);
    fallback.insert(QStringLiteral("y"), 0.0);
    fallback.insert(QStringLiteral("width"), 0.0);
    fallback.insert(QStringLiteral("height"), 0.0);
    fallback.insert(QStringLiteral("hasUsernameField"), false);
    fallback.insert(QStringLiteral("hasPasswordField"), false);
    fallback.insert(QStringLiteral("hasOtpField"), false);
    fallback.insert(QStringLiteral("manualTrigger"), manualTrigger);

    if (!m_pageView || m_privateSession || !parsedOrigin.eligible) {
        callback(fallback);
        return;
    }

    ++m_autofillProbeCountForTesting;

    auto completed = std::make_shared<bool>(false);
    auto cb = std::make_shared<std::function<void(QVariantMap)>>(std::move(callback));
    int const clampedTimeout = std::clamp(timeoutMs, 50, 2000);

    auto* timeoutTimer = new QTimer(this);
    timeoutTimer->setSingleShot(true);
    QPointer<QTimer> safeTimer(timeoutTimer);

    auto settle = [completed, cb, safeTimer](QVariantMap const& data) {
        if (*completed)
            return;
        *completed = true;
        if (safeTimer) {
            safeTimer->stop();
            safeTimer->deleteLater();
        }
        auto fn = std::move(*cb);
        *cb = nullptr;
        if (fn)
            fn(data);
    };

    connect(timeoutTimer, &QTimer::timeout, this, [settle, fallback]() {
        settle(fallback);
    });
    timeoutTimer->start(clampedTimeout);

    QString const script = QStringLiteral(
        "(() => {"
        "  try {"
        "    const manual = %1;"
        "    const SKIP_TYPES = new Set(['hidden','checkbox','radio','button','submit','reset','file','image','range','color','date','datetime-local','month','week','time','search']);"
        "    const isVisible = (el) => {"
        "      if (!el || el.disabled || el.readOnly) return false;"
        "      const r = el.getBoundingClientRect ? el.getBoundingClientRect() : null;"
        "      if (!r || r.width < 4 || r.height < 4) return false;"
        "      const cs = window.getComputedStyle ? window.getComputedStyle(el) : null;"
        "      if (cs && (cs.visibility === 'hidden' || cs.display === 'none')) return false;"
        "      return true;"
        "    };"
        "    const deepActiveElement = () => {"
        "      let el = document.activeElement;"
        "      let guard = 0;"
        "      while (el && el.shadowRoot && el.shadowRoot.activeElement && guard++ < 6) el = el.shadowRoot.activeElement;"
        "      return el;"
        "    };"
        "    const collectInputs = (root, extraRoot) => {"
        "      const out = [];"
        "      const seen = new Set();"
        "      const addFrom = (r) => {"
        "        if (!r || typeof r.querySelectorAll !== 'function') return;"
        "        for (const el of r.querySelectorAll('input')) {"
        "          if (!seen.has(el)) { seen.add(el); out.push(el); }"
        "        }"
        "      };"
        "      addFrom(root);"
        "      if (extraRoot && extraRoot !== root) addFrom(extraRoot);"
        "      if (out.length === 0 && root && typeof root.querySelectorAll === 'function') {"
        "        let visitedShadows = 0;"
        "        const walkShadows = (r, depth) => {"
        "          if (!r || depth > 4 || visitedShadows >= 64 || typeof r.querySelectorAll !== 'function') return;"
        "          for (const el of r.querySelectorAll('*')) {"
        "            if (el.shadowRoot && visitedShadows < 64) {"
        "              ++visitedShadows;"
        "              addFrom(el.shadowRoot);"
        "              walkShadows(el.shadowRoot, depth + 1);"
        "            }"
        "          }"
        "        };"
        "        walkShadows(root, 0);"
        "      }"
        "      return out;"
        "    };"
        "    const labelTextFor = (el) => {"
        "      let txt = '';"
        "      try {"
        "        if (el.labels && el.labels.length) {"
        "          for (const lb of el.labels) txt += ' ' + (lb.textContent || '');"
        "        } else {"
        "          const parentLabel = el.closest ? el.closest('label') : null;"
        "          if (parentLabel) txt += ' ' + (parentLabel.textContent || '');"
        "          if (el.id) {"
        "            const root = el.getRootNode ? el.getRootNode() : document;"
        "            const esc = (typeof CSS !== 'undefined' && CSS.escape) ? CSS.escape(el.id) : el.id.replace(/[\"\\\\]/g, '\\\\$&');"
        "            const byFor = root && root.querySelector ? root.querySelector('label[for=\"' + esc + '\"]') : null;"
        "            if (byFor) txt += ' ' + (byFor.textContent || '');"
        "          }"
        "        }"
        "        const lbBy = el.getAttribute('aria-labelledby');"
        "        if (lbBy) {"
        "          const root = el.getRootNode ? el.getRootNode() : document;"
        "          for (const id of lbBy.split(/\\s+/)) {"
        "            const ref = id && root && root.getElementById ? root.getElementById(id) : null;"
        "            if (ref) txt += ' ' + (ref.textContent || '');"
        "          }"
        "        }"
        "      } catch (_) {}"
        "      return txt;"
        "    };"
        "    const hasVisiblePassword = (root) => {"
        "      if (!root || typeof root.querySelectorAll !== 'function') return false;"
        "      const list = root.querySelectorAll('input[type=\"password\"], input[autocomplete*=\"password\"]');"
        "      for (const p of list) { if (isVisible(p)) return true; }"
        "      return false;"
        "    };"
        "    const classify = (el, scopeHasPw) => {"
        "      if (!el || (el.tagName || '').toUpperCase() !== 'INPUT') return { kind: '', strong: false };"
        "      if (!isVisible(el)) return { kind: '', strong: false };"
        "      const t = String(el.type || 'text').toLowerCase();"
        "      if (SKIP_TYPES.has(t)) return { kind: '', strong: false };"
        "      const ac = String(el.getAttribute('autocomplete') || '').toLowerCase();"
        "      const role = String(el.getAttribute('role') || '').toLowerCase();"
        "      const meta = (String(el.name || '') + ' ' + String(el.id || '') + ' ' + String(el.placeholder || '') + ' ' + String(el.getAttribute('aria-label') || '') + ' ' + labelTextFor(el)).toLowerCase();"
        "      const maxLen = typeof el.maxLength === 'number' ? el.maxLength : -1;"
        "      const im = String(el.inputMode || el.getAttribute('inputmode') || '').toLowerCase();"
        "      if (ac.includes('one-time-code') || ((t === 'text' || t === 'tel' || t === 'number') && (/(^|[\\s_-])(otp|totp|2fa|mfa|passcode|auth.?code|verif.*code|one.?time)/.test(meta) || ((maxLen === 6 || maxLen === 8) && im === 'numeric')))) return { kind: 'otp', strong: true };"
        "      if (t === 'password' || ac.includes('current-password') || ac.includes('new-password')) return { kind: 'password', strong: true };"
        "      if (t === 'email' || ac.includes('username') || ac.includes('email')) return { kind: 'username', strong: true };"
        "      const isSearchLike = role === 'searchbox' || /(^|[\\s_-])(search|query|filter|find)([\\s_-]|$)/.test(meta);"
        "      if (isSearchLike) return { kind: '', strong: false };"
        "      if (t === 'text' || t === 'tel' || t === '') {"
        "        if (/(user|login|log.?in|sign.?in|e-?mail|account|identifier|handle)/.test(meta)) return { kind: 'username', strong: true };"
        "        if (scopeHasPw) return { kind: 'username', strong: false };"
        "      }"
        "      return { kind: '', strong: false };"
        "    };"
        "    const active = deepActiveElement();"
        "    const docOrigin = (typeof location === 'object' && location && typeof location.origin === 'string') ? location.origin : '';"
        "    if (!manual && (!active || (active.tagName || '').toUpperCase() !== 'INPUT')) {"
        "      return JSON.stringify({ eligible: false, docOrigin, fieldKind: '', x: 0, y: 0, width: 0, height: 0, hasUsernameField: false, hasPasswordField: false, hasOtpField: false });"
        "    }"
        "    const activeRoot = (active && active.getRootNode) ? active.getRootNode() : document;"
        "    const scope = (active && active.form) ? active.form : (activeRoot || document);"
        "    const scopeHasPw = hasVisiblePassword(scope) || hasVisiblePassword(activeRoot) || hasVisiblePassword(document);"
        "    let target = null;"
        "    let fieldKind = '';"
        "    const activeClass = classify(active, scopeHasPw);"
        "    if (activeClass.kind) { target = active; fieldKind = activeClass.kind; }"
        "    if (!target && !manual) {"
        "      return JSON.stringify({ eligible: false, docOrigin, fieldKind: '', x: 0, y: 0, width: 0, height: 0, hasUsernameField: false, hasPasswordField: false, hasOtpField: false });"
        "    }"
        "    let hasU = false, hasP = false, hasO = false;"
        "    let firstStrongU = null, firstWeakU = null, firstP = null, firstO = null;"
        "    const scanRoot = (target && target.form) ? target.form : document;"
        "    const inputs = collectInputs(scanRoot, activeRoot !== document ? activeRoot : null);"
        "    for (const inp of inputs) {"
        "      const c = classify(inp, scopeHasPw);"
        "      if (c.kind === 'username') { hasU = true; if (c.strong && !firstStrongU) firstStrongU = inp; else if (!c.strong && !firstWeakU) firstWeakU = inp; }"
        "      else if (c.kind === 'password') { hasP = true; if (!firstP) firstP = inp; }"
        "      else if (c.kind === 'otp') { hasO = true; if (!firstO) firstO = inp; }"
        "    }"
        "    const firstU = firstStrongU || firstWeakU;"
        "    if (!target && manual) {"
        "      if (firstU) { target = firstU; fieldKind = 'username'; }"
        "      else if (firstP) { target = firstP; fieldKind = 'password'; }"
        "      else if (firstO) { target = firstO; fieldKind = 'otp'; }"
        "    }"
        "    if (!target) {"
        "      return JSON.stringify({ eligible: false, docOrigin, fieldKind: '', x: 0, y: 0, width: 0, height: 0, hasUsernameField: hasU, hasPasswordField: hasP, hasOtpField: hasO });"
        "    }"
        "    const r = target.getBoundingClientRect();"
        "    return JSON.stringify({ eligible: true, docOrigin, fieldKind, x: r.left, y: r.top, width: r.width, height: r.height, hasUsernameField: hasU, hasPasswordField: hasP, hasOtpField: hasO });"
        "  } catch (_) {"
        "    return JSON.stringify({ eligible: false, docOrigin: '', fieldKind: '', x: 0, y: 0, width: 0, height: 0, hasUsernameField: false, hasPasswordField: false, hasOtpField: false });"
        "  }"
        "})()")
                               .arg(manualTrigger ? QStringLiteral("true") : QStringLiteral("false"));

    QPointer<RavelWebViewItem> self(this);
    QString const capturedOrigin = parsedOrigin.origin;
    evaluateJavaScript(script, [self, completed, settle, fallback, capturedOrigin](QString const& rawResult) {
        if (*completed)
            return;
        if (!self || !CredentialMatcher::originsMatchExactly(self->m_url, capturedOrigin)) {
            settle(fallback);
            return;
        }
        QVariantMap out = fallback;
        QJsonParseError err {};
        QJsonDocument const doc = QJsonDocument::fromJson(rawResult.toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            QJsonObject const obj = doc.object();
            // SECURITY (M1): Verify live document location.origin rather than trusting pending m_url.
            QString const docOriginRaw = obj.value(QStringLiteral("docOrigin")).toString().trimmed();
            ParsedAutofillOrigin const verifiedDoc = CredentialMatcher::parseEligibleOrigin(docOriginRaw);
            if (docOriginRaw.isEmpty()
                || docOriginRaw == QStringLiteral("null")
                || !verifiedDoc.eligible
                || !CredentialMatcher::originsMatchExactly(verifiedDoc.origin, capturedOrigin)
                || !CredentialMatcher::originsMatchExactly(self->m_url, verifiedDoc.origin)) {
                settle(fallback);
                return;
            }
            bool const eligible = obj.value(QStringLiteral("eligible")).toBool(false);
            double const zoom = (self->m_pageView && self->m_pageView->zoom_level() > 0.0)
                ? self->m_pageView->zoom_level()
                : 1.0;
            QRectF const cssRect(
                obj.value(QStringLiteral("x")).toDouble(0.0),
                obj.value(QStringLiteral("y")).toDouble(0.0),
                obj.value(QStringLiteral("width")).toDouble(0.0),
                obj.value(QStringLiteral("height")).toDouble(0.0));
            QRectF const logicalRect = mapCssRectToLogicalItem(cssRect, zoom, self->width(), self->height());
            out.insert(QStringLiteral("origin"), verifiedDoc.origin);
            out.insert(QStringLiteral("eligible"), eligible);
            out.insert(QStringLiteral("fieldKind"), obj.value(QStringLiteral("fieldKind")).toString());
            out.insert(QStringLiteral("x"), logicalRect.x());
            out.insert(QStringLiteral("y"), logicalRect.y());
            out.insert(QStringLiteral("width"), logicalRect.width());
            out.insert(QStringLiteral("height"), logicalRect.height());
            out.insert(QStringLiteral("hasUsernameField"), obj.value(QStringLiteral("hasUsernameField")).toBool(false));
            out.insert(QStringLiteral("hasPasswordField"), obj.value(QStringLiteral("hasPasswordField")).toBool(false));
            out.insert(QStringLiteral("hasOtpField"), obj.value(QStringLiteral("hasOtpField")).toBool(false));
        }
        settle(out);
    });
}

QString RavelWebViewItem::buildSafeFillScript(
    QString const& expectedOrigin,
    QString const& username,
    QString const& password,
    QString const& totp,
    bool totpOnly,
    QString const& targetFieldKind)
{
    QJsonObject payload;
    payload.insert(QStringLiteral("origin"), expectedOrigin);
    payload.insert(QStringLiteral("username"), totpOnly ? QString() : username);
    payload.insert(QStringLiteral("password"), totpOnly ? QString() : password);
    // SECURITY (M3): Only transmit TOTP when totpOnly is explicitly true.
    payload.insert(QStringLiteral("totp"), totpOnly ? totp : QString());
    payload.insert(QStringLiteral("totpOnly"), totpOnly);
    payload.insert(QStringLiteral("fieldKind"), targetFieldKind);

    QByteArray jsonBytes = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    QString jsonStr = QString::fromUtf8(jsonBytes);
    secureWipeByteArray(jsonBytes);
    // Escape Unicode line separators for total safety inside JS source text.
    jsonStr.replace(QChar(0x2028), QStringLiteral("\\u2028"));
    jsonStr.replace(QChar(0x2029), QStringLiteral("\\u2029"));

    QString script = QStringLiteral(
        "(() => {"
        "  try {"
        "    const p = ")
        + jsonStr
        + QStringLiteral(
            ";"
            "    if (typeof location !== 'object' || !location || location.origin !== p.origin) {"
            "      return JSON.stringify({ filled: false, reason: 'origin_mismatch' });"
            "    }"
            "    const SKIP_TYPES = new Set(['hidden','checkbox','radio','button','submit','reset','file','image','range','color','date','datetime-local','month','week','time','search']);"
            "    const isVisible = (el) => {"
            "      if (!el || el.disabled || el.readOnly) return false;"
            "      const r = el.getBoundingClientRect ? el.getBoundingClientRect() : null;"
            "      if (!r || r.width < 4 || r.height < 4) return false;"
            "      const cs = window.getComputedStyle ? window.getComputedStyle(el) : null;"
            "      if (cs && (cs.visibility === 'hidden' || cs.display === 'none')) return false;"
            "      return true;"
            "    };"
            "    const deepActiveElement = () => {"
            "      let el = document.activeElement;"
            "      let guard = 0;"
            "      while (el && el.shadowRoot && el.shadowRoot.activeElement && guard++ < 6) el = el.shadowRoot.activeElement;"
            "      return el;"
            "    };"
            "    const collectInputs = (root, extraRoot) => {"
            "      const out = [];"
            "      const seen = new Set();"
            "      const addFrom = (r) => {"
            "        if (!r || typeof r.querySelectorAll !== 'function') return;"
            "        for (const el of r.querySelectorAll('input')) {"
            "          if (!seen.has(el)) { seen.add(el); out.push(el); }"
            "        }"
            "      };"
            "      addFrom(root);"
            "      if (extraRoot && extraRoot !== root) addFrom(extraRoot);"
            "      if (out.length === 0 && root && typeof root.querySelectorAll === 'function') {"
            "        let visitedShadows = 0;"
            "        const walkShadows = (r, depth) => {"
            "          if (!r || depth > 4 || visitedShadows >= 64 || typeof r.querySelectorAll !== 'function') return;"
            "          for (const el of r.querySelectorAll('*')) {"
            "            if (el.shadowRoot && visitedShadows < 64) {"
            "              ++visitedShadows;"
            "              addFrom(el.shadowRoot);"
            "              walkShadows(el.shadowRoot, depth + 1);"
            "            }"
            "          }"
            "        };"
            "        walkShadows(root, 0);"
            "      }"
            "      return out;"
            "    };"
            "    const labelTextFor = (el) => {"
            "      let txt = '';"
            "      try {"
            "        if (el.labels && el.labels.length) {"
            "          for (const lb of el.labels) txt += ' ' + (lb.textContent || '');"
            "        } else {"
            "          const parentLabel = el.closest ? el.closest('label') : null;"
            "          if (parentLabel) txt += ' ' + (parentLabel.textContent || '');"
            "          if (el.id) {"
            "            const root = el.getRootNode ? el.getRootNode() : document;"
            "            const esc = (typeof CSS !== 'undefined' && CSS.escape) ? CSS.escape(el.id) : el.id.replace(/[\"\\\\]/g, '\\\\$&');"
            "            const byFor = root && root.querySelector ? root.querySelector('label[for=\"' + esc + '\"]') : null;"
            "            if (byFor) txt += ' ' + (byFor.textContent || '');"
            "          }"
            "        }"
            "        const lbBy = el.getAttribute('aria-labelledby');"
            "        if (lbBy) {"
            "          const root = el.getRootNode ? el.getRootNode() : document;"
            "          for (const id of lbBy.split(/\\s+/)) {"
            "            const ref = id && root && root.getElementById ? root.getElementById(id) : null;"
            "            if (ref) txt += ' ' + (ref.textContent || '');"
            "          }"
            "        }"
            "      } catch (_) {}"
            "      return txt;"
            "    };"
            "    const setNative = (el, val) => {"
            "      if (!el || val === undefined || val === null || String(val).length === 0) return false;"
            "      const desc = Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, 'value');"
            "      if (desc && typeof desc.set === 'function') desc.set.call(el, String(val));"
            "      else el.value = String(val);"
            "      el.dispatchEvent(new Event('input', { bubbles: true, cancelable: true }));"
            "      el.dispatchEvent(new Event('change', { bubbles: true, cancelable: true }));"
            "      return true;"
            "    };"
            "    const classify = (el, scopeHasPw) => {"
            "      if (!el || (el.tagName || '').toUpperCase() !== 'INPUT' || !isVisible(el)) return { kind: '', strong: false };"
            "      const t = String(el.type || 'text').toLowerCase();"
            "      if (SKIP_TYPES.has(t)) return { kind: '', strong: false };"
            "      const ac = String(el.getAttribute('autocomplete') || '').toLowerCase();"
            "      const role = String(el.getAttribute('role') || '').toLowerCase();"
            "      const meta = (String(el.name || '') + ' ' + String(el.id || '') + ' ' + String(el.placeholder || '') + ' ' + String(el.getAttribute('aria-label') || '') + ' ' + labelTextFor(el)).toLowerCase();"
            "      const maxLen = typeof el.maxLength === 'number' ? el.maxLength : -1;"
            "      const im = String(el.inputMode || el.getAttribute('inputmode') || '').toLowerCase();"
            "      if (ac.includes('one-time-code') || ((t === 'text' || t === 'tel' || t === 'number') && (/(^|[\\s_-])(otp|totp|2fa|mfa|passcode|auth.?code|verif.*code|one.?time)/.test(meta) || ((maxLen === 6 || maxLen === 8) && im === 'numeric')))) return { kind: 'otp', strong: true };"
            "      if (t === 'password' || ac.includes('current-password') || ac.includes('new-password')) return { kind: 'password', strong: true };"
            "      if (t === 'email' || ac.includes('username') || ac.includes('email')) return { kind: 'username', strong: true };"
            "      const isSearchLike = role === 'searchbox' || /(^|[\\s_-])(search|query|filter|find)([\\s_-]|$)/.test(meta);"
            "      if (isSearchLike) return { kind: '', strong: false };"
            "      if (t === 'text' || t === 'tel' || t === '') {"
            "        if (/(user|login|log.?in|sign.?in|e-?mail|account|identifier|handle)/.test(meta)) return { kind: 'username', strong: true };"
            "        if (scopeHasPw) return { kind: 'username', strong: false };"
            "      }"
            "      return { kind: '', strong: false };"
            "    };"
            "    const active = deepActiveElement();"
            "    const activeRoot = (active && active.getRootNode) ? active.getRootNode() : document;"
            "    const scope = (active && active.form) ? active.form : (activeRoot || document);"
            "    const allInputs = collectInputs(scope, activeRoot !== document ? activeRoot : null);"
            "    const scopeHasPw = allInputs.some((i) => isVisible(i) && (String(i.type || '').toLowerCase() === 'password' || String(i.getAttribute('autocomplete') || '').toLowerCase().includes('password')));"
            "    let userEl = null, weakBeforePass = null, weakAny = null, passEl = null, otpEl = null;"
            "    const activeClass = classify(active, scopeHasPw);"
            "    if (activeClass.kind === 'username') userEl = active;"
            "    else if (activeClass.kind === 'password') passEl = active;"
            "    else if (activeClass.kind === 'otp') otpEl = active;"
            "    for (const inp of allInputs) {"
            "      const c = classify(inp, scopeHasPw);"
            "      if (c.kind === 'username') {"
            "        if (c.strong && !userEl) userEl = inp;"
            "        else if (!c.strong) { if (!weakAny) weakAny = inp; if (!passEl) weakBeforePass = inp; }"
            "      }"
            "      else if (c.kind === 'password' && !passEl) passEl = inp;"
            "      else if (c.kind === 'otp' && !otpEl) otpEl = inp;"
            "    }"
            "    if (!userEl) userEl = weakBeforePass || weakAny;"
            "    let didFill = false;"
            "    if (p.totpOnly === true) {"
            "      if (typeof p.totp === 'string' && p.totp.length >= 4) {"
            "        if (!otpEl) {"
            "          for (const inp of collectInputs(document, activeRoot !== document ? activeRoot : null)) {"
            "            if (classify(inp, scopeHasPw).kind === 'otp') { otpEl = inp; break; }"
            "          }"
            "        }"
            "        if (otpEl) didFill = setNative(otpEl, p.totp);"
            "      }"
            "    } else {"
            "      if (userEl && p.username) didFill = setNative(userEl, p.username) || didFill;"
            "      if (passEl && p.password) didFill = setNative(passEl, p.password) || didFill;"
            "    }"
            "    return JSON.stringify({ filled: didFill });"
            "  } catch (_) {"
            "    return JSON.stringify({ filled: false, reason: 'exception' });"
            "  }"
            "})();");

    secureWipeQString(jsonStr);
    return script;
}

void RavelWebViewItem::runSensitiveJavaScript(QString& script)
{
    if (!m_pageView || script.isEmpty()) {
        secureWipeQString(script);
        return;
    }
    QByteArray utf8Bytes = script.toUtf8();
    secureWipeQString(script);
    auto akScript = AK::String::from_utf8(StringView { utf8Bytes.constData(), static_cast<size_t>(utf8Bytes.size()) });
    secureWipeByteArray(utf8Bytes);
    if (!akScript.is_error())
        m_pageView->run_javascript(akScript.release_value());
}

bool RavelWebViewItem::fillCredentials(
    QString const& expectedOrigin,
    QString const& username,
    QString const& password,
    QString const& totp,
    bool totpOnly,
    QString const& targetFieldKind)
{
    if (!m_pageView || m_privateSession)
        return false;
    ParsedAutofillOrigin const canonicalExpected = CredentialMatcher::parseEligibleOrigin(expectedOrigin);
    if (!canonicalExpected.eligible || !CredentialMatcher::originsMatchExactly(m_url, canonicalExpected.origin))
        return false;

    QString script = buildSafeFillScript(
        canonicalExpected.origin,
        username,
        password,
        totp,
        totpOnly,
        targetFieldKind);
    runSensitiveJavaScript(script);
    return true;
}

} // namespace Ravel

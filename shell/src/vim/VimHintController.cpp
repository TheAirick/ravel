#include "vim/VimHintController.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "engine/PageExtractScripts.h"
#include "model/TabManager.h"

#include <QJSEngine>
#include <QJsonObject>
#include <QRectF>

#include <algorithm>

namespace Ravel {

VimHintController::VimHintController(QObject* parent)
    : QObject(parent)
{
    connectConfigSignals();
}

VimHintController* VimHintController::instance()
{
    static VimHintController* s_instance = new VimHintController(nullptr);
    return s_instance;
}

VimHintController* VimHintController::create(QQmlEngine*, QJSEngine*)
{
    auto* inst = instance();
    QJSEngine::setObjectOwnership(inst, QJSEngine::CppOwnership);
    return inst;
}

QStringList VimHintController::generateHintLabels(int count, QString const& hintChars)
{
    if (count <= 0)
        return {};

    QString const alphabet = RavelConfig::normalizeVimHintChars(hintChars);
    int const base = static_cast<int>(alphabet.size());
    if (base < 4)
        return {};

    // Minimum fixed length L such that base^L >= count.
    // Fixed-length codes over a unique alphabet are strictly prefix-free, unique, and deterministic.
    int labelLen = 1;
    qint64 capacity = base;
    while (capacity < count && labelLen < 6) {
        capacity *= base;
        ++labelLen;
    }

    int const cappedCount = static_cast<int>(std::min<qint64>(count, capacity));
    QStringList labels;
    labels.reserve(cappedCount);

    for (int i = 0; i < cappedCount; ++i) {
        QString label(labelLen, QLatin1Char('a'));
        int n = i;
        for (int pos = labelLen - 1; pos >= 0; --pos) {
            label[pos] = alphabet.at(n % base);
            n /= base;
        }
        labels.append(label);
    }
    return labels;
}

QString VimHintController::buildCollectHintsScript(quint64 generation, bool backgroundMode)
{
    QString const genStr = QString::number(generation);
    QString const bgFlag = backgroundMode ? QStringLiteral("true") : QStringLiteral("false");
    QString const maxTargetsStr = QString::number(kMaxHintTargets);
    return QStringLiteral(
               "(() => {"
               RAVEL_SAFE_DOM_JS
               "  try {"
               "    if (String(__S.get(document,'designMode') || '').toLowerCase() === 'on') {"
               "      return JSON.stringify({ editable: true, targets: [] });"
               "    }"
               "    let active = __S.get(document,'activeElement');"
               "    while (active && __S.get(active,'shadowRoot') && __S.get(__S.get(active,'shadowRoot'),'activeElement')) {"
               "      active = __S.get(__S.get(active,'shadowRoot'),'activeElement');"
               "    }"
               "    const isEditable = (el) => {"
               "      if (!el || el === __S.get(document,'body') || el === __S.get(document,'documentElement')) return false;"
               "      if (__S.get(el,'isContentEditable')) return true;"
               "      const tag = (__S.get(el,'tagName') || '').toUpperCase();"
               "      if (tag === 'INPUT' || tag === 'TEXTAREA' || tag === 'SELECT' || tag === 'IFRAME' || tag === 'FRAME' || tag === 'OBJECT' || tag === 'EMBED') return true;"
               "      if (__S.has(el,'getAttribute')) {"
               "        const ce = __S.call(el,'getAttribute','contenteditable');"
               "        if (ce !== null && String(ce).toLowerCase() !== 'false') return true;"
               "        const role = String(__S.call(el,'getAttribute','role') || '').toLowerCase();"
               "        if (role === 'textbox' || role === 'searchbox' || role === 'combobox') return true;"
               "      }"
               "      return false;"
               "    };"
               "    if (isEditable(active)) {"
               "      return JSON.stringify({ editable: true, targets: [] });"
               "    }"
               "    const bgOnly = ")
        + bgFlag
        + QStringLiteral(
            ";"
            "    const sel = bgOnly ? 'a[href]' : 'a[href], button, [role=\"button\"], [role=\"link\"], input:not([type=\"hidden\"]), select, textarea, summary, [tabindex]:not([tabindex=\"-1\"])';"
            "    const nodes = __S.call(document,'querySelectorAll',sel);"
            "    const vw = window.innerWidth || __S.get(__S.get(document,'documentElement'),'clientWidth') || 0;"
            "    const vh = window.innerHeight || __S.get(__S.get(document,'documentElement'),'clientHeight') || 0;"
            "    const elements = [];"
            "    const targets = [];"
            "    const seen = new Set();"
            "    for (let i = 0; i < nodes.length && targets.length < ")
        + maxTargetsStr
        + QStringLiteral(
            "; ++i) {"
            "      const el = nodes[i];"
            "      if (!el || seen.has(el)) continue;"
            "      seen.add(el);"
            "      if (__S.get(el,'disabled') || (__S.has(el,'getAttribute') && __S.call(el,'getAttribute','aria-disabled') === 'true')) continue;"
            "      const st = window.getComputedStyle ? window.getComputedStyle(el) : null;"
            "      if (st && (st.display === 'none' || st.visibility === 'hidden' || parseFloat(st.opacity) === 0)) continue;"
            "      const r = __S.has(el,'getBoundingClientRect') ? __S.call(el,'getBoundingClientRect') : null;"
            "      if (!r || r.width < 2 || r.height < 2) continue;"
            "      if (r.bottom <= 0 || r.right <= 0 || r.top >= vh || r.left >= vw) continue;"
            "      const tag = (__S.get(el,'tagName') || '').toUpperCase();"
            "      let href = '';"
            "      if (tag === 'A' && __S.call(el,'hasAttribute','href')) {"
            "        const rawHref = String(__S.call(el,'getAttribute','href') || '').trim();"
            "        href = rawHref.toLowerCase().startsWith('javascript:') ? rawHref : String(__S.get(el,'href') || rawHref);"
            "      }"
            "      if (bgOnly) {"
            "        const lowHref = href.toLowerCase();"
            "        if (!lowHref.startsWith('http://') && !lowHref.startsWith('https://')) continue;"
            "      }"
            "      const idx = elements.length;"
            "      elements.push(el);"
            "      targets.push({"
            "        idx: idx,"
            "        x: Math.max(0, Math.round(r.left * 10) / 10),"
            "        y: Math.max(0, Math.round(r.top * 10) / 10),"
            "        w: Math.round(r.width * 10) / 10,"
            "        h: Math.round(r.height * 10) / 10,"
            "        href: href,"
            "        isEditable: isEditable(el)"
            "      });"
            "    }"
            "    __S.state.hints = { gen: ")
        + genStr
        + QStringLiteral(
            ", elements: elements };"
            "    return JSON.stringify({ editable: false, gen: ")
        + genStr
        + QStringLiteral(
            ", targets: targets });"
            "  } catch (_) {"
            "    return JSON.stringify({ editable: false, targets: [] });"
            "  }"
            "})()");
}

QVector<VimHintController::HintTarget> VimHintController::parseAndCapTargets(
    QJsonArray const& rawTargets,
    bool backgroundMode,
    QString const& alphabet,
    double zoomLevel,
    qreal itemWidth,
    qreal itemHeight)
{
    QVector<HintTarget> parsed;
    if (rawTargets.isEmpty())
        return parsed;

    int const scanLimit = std::min(static_cast<int>(rawTargets.size()), kMaxRawTargetScan);
    parsed.reserve(std::min(scanLimit, kMaxHintTargets));

    for (int i = 0; i < scanLimit && parsed.size() < kMaxHintTargets; ++i) {
        QJsonObject const obj = rawTargets.at(i).toObject();
        int const domIdx = obj.value(QStringLiteral("idx")).toInt(-1);
        if (domIdx < 0)
            continue;

        QString const href = obj.value(QStringLiteral("href")).toString().trimmed();
        if (backgroundMode && (href.isEmpty() || !TabManager::isWebNavigableUrl(href)))
            continue;

        QRectF const cssRect(
            obj.value(QStringLiteral("x")).toDouble(0.0),
            obj.value(QStringLiteral("y")).toDouble(0.0),
            obj.value(QStringLiteral("w")).toDouble(0.0),
            obj.value(QStringLiteral("h")).toDouble(0.0));
        QRectF const logicalRect = (itemWidth > 1.0 && itemHeight > 1.0)
            ? RavelWebViewItem::mapCssRectToLogicalItem(cssRect, zoomLevel, itemWidth, itemHeight)
            : cssRect;

        HintTarget t;
        t.domIndex = domIdx;
        t.x = logicalRect.x();
        t.y = logicalRect.y();
        t.width = logicalRect.width();
        t.height = logicalRect.height();
        t.href = href;
        t.isEditable = obj.value(QStringLiteral("isEditable")).toBool(false);
        parsed.append(std::move(t));
    }

    if (parsed.isEmpty())
        return parsed;

    QStringList const labels = generateHintLabels(static_cast<int>(parsed.size()), alphabet);
    int const assignedCount = std::min(static_cast<int>(parsed.size()), static_cast<int>(labels.size()));
    parsed.resize(assignedCount);
    for (int i = 0; i < assignedCount; ++i)
        parsed[i].label = labels.at(i);

    return parsed;
}

QString VimHintController::buildActivateHintScript(quint64 generation, int index)
{
    QString const genStr = QString::number(generation);
    QString const idxStr = QString::number(index);
    return QStringLiteral(
               "(() => {"
               RAVEL_SAFE_DOM_JS
               "  try {"
               "    const state = __S.state.hints;"
               "    delete __S.state.hints;"
               "    if (!state || state.gen !== ")
        + genStr
        + QStringLiteral(" || !Array.isArray(state.elements)) return;"
                         "    const el = state.elements[")
        + idxStr
        + QStringLiteral(
            "];"
            "    if (!el) return;"
            "    const tag = (__S.get(el,'tagName') || '').toUpperCase();"
            "    const inputType = tag === 'INPUT' ? String(__S.get(el,'type') || 'text').toLowerCase() : '';"
            "    const focusOnlyInput = tag === 'INPUT' && !['button','submit','reset','checkbox','radio','file','image'].includes(inputType);"
            "    const focusOnly = focusOnlyInput || tag === 'TEXTAREA' || tag === 'SELECT' || Boolean(__S.get(el,'isContentEditable'));"
            "    if (focusOnly) {"
            "      if (__S.has(el,'focus')) __S.call(el,'focus');"
            "    } else {"
            "      if (__S.has(el,'focus')) { try { __S.call(el,'focus',{ preventScroll: true }); } catch (_) { __S.call(el,'focus'); } }"
            "      if (__S.has(el,'click')) __S.call(el,'click');"
            "    }"
            "  } catch (_) {}"
            "})()");
}

QString VimHintController::buildClearHintsScript()
{
    return QStringLiteral("(() => {" RAVEL_SAFE_DOM_JS " try { delete __S.state.hints; } catch (_) {} })()");
}

RavelConfig* VimHintController::effectiveConfig() const
{
    return m_configOverride ? m_configOverride.data() : RavelConfig::instance();
}

void VimHintController::connectConfigSignals()
{
    if (m_configConn)
        disconnect(m_configConn);
    auto* cfg = effectiveConfig();
    if (!cfg)
        return;
    m_configConn = connect(cfg, &RavelConfig::configChanged, this, [this]() {
        auto* c = effectiveConfig();
        if (m_active && c && !c->vimEnabled())
            dismiss();
    });
}

void VimHintController::bindTabManager(TabManager* tabManager)
{
    if (m_tabManager == tabManager)
        return;
    if (m_tabManager)
        disconnect(m_tabManager, nullptr, this, nullptr);
    m_tabManager = tabManager;
    if (!m_tabManager)
        return;
    connect(m_tabManager, &TabManager::activeTabChanged, this, &VimHintController::dismiss);
    connect(m_tabManager, &TabManager::activeWorkspaceChanged, this, &VimHintController::dismiss);
}

bool VimHintController::isActiveForView(RavelWebViewItem const* view) const
{
    return m_active && view != nullptr && m_targetView.data() == view;
}

QVariantList VimHintController::visibleHints() const
{
    QVariantList out;
    if (!m_active)
        return out;

    out.reserve(m_targets.size());
    for (HintTarget const& t : m_targets) {
        if (!m_typedPrefix.isEmpty() && !t.label.startsWith(m_typedPrefix))
            continue;
        QVariantMap item;
        item.insert(QStringLiteral("label"), t.label);
        item.insert(QStringLiteral("matchedLen"), static_cast<int>(m_typedPrefix.size()));
        item.insert(QStringLiteral("x"), t.x);
        item.insert(QStringLiteral("y"), t.y);
        item.insert(QStringLiteral("width"), t.width);
        item.insert(QStringLiteral("height"), t.height);
        item.insert(QStringLiteral("href"), t.href);
        item.insert(QStringLiteral("isEditable"), t.isEditable);
        out.append(item);
    }
    return out;
}

void VimHintController::startHintsForView(
    RavelWebViewItem* view,
    bool backgroundMode,
    QJsonArray const& rawTargets,
    quint64 probeGeneration)
{
    dismiss();
    if (!view || rawTargets.isEmpty())
        return;

    auto* cfg = effectiveConfig();
    if (!cfg || !cfg->vimEnabled())
        return;

    QString const alphabet = RavelConfig::normalizeVimHintChars(cfg->vimHintChars());
    QVector<HintTarget> parsed = parseAndCapTargets(
        rawTargets,
        backgroundMode,
        alphabet,
        view->zoomLevel(),
        view->width(),
        view->height());
    if (parsed.isEmpty())
        return;

    m_active = true;
    m_backgroundMode = backgroundMode;
    m_targetTabId = view->tabId();
    m_probeGeneration = probeGeneration;
    m_activeAlphabet = alphabet;
    m_typedPrefix.clear();
    m_targets = std::move(parsed);
    m_targetView = view;

    m_viewNavConn = connect(view, &RavelWebViewItem::navigationStarted, this, &VimHintController::dismiss);
    m_viewDestroyConn = connect(view, &QObject::destroyed, this, &VimHintController::dismiss);

    emit hintsChanged();
}

void VimHintController::dismiss()
{
    resetState(/*clearPageHints=*/true);
}

void VimHintController::resetState(bool clearPageHints)
{
    if (m_viewNavConn) {
        disconnect(m_viewNavConn);
        m_viewNavConn = {};
    }
    if (m_viewDestroyConn) {
        disconnect(m_viewDestroyConn);
        m_viewDestroyConn = {};
    }

    if (clearPageHints && m_targetView && m_targetView->hasLivePageView())
        m_targetView->evaluateJavaScriptIsolated(buildClearHintsScript());

    bool const wasActive = m_active;
    m_active = false;
    m_backgroundMode = false;
    m_targetTabId = -1;
    m_probeGeneration = 0;
    m_activeAlphabet.clear();
    m_typedPrefix.clear();
    m_targets.clear();
    m_targetView.clear();

    if (wasActive)
        emit hintsChanged();
}

bool VimHintController::handleKeyWhileActive(int qtKey, Qt::KeyboardModifiers modifiers, QString const& text)
{
    if (!m_active)
        return false;

    if (qtKey == Qt::Key_Escape) {
        dismiss();
        return true;
    }

    // Let Ctrl/Alt/Meta browser shortcuts pass through while dismissing hints.
    if (modifiers & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) {
        dismiss();
        return false;
    }

    if (qtKey == Qt::Key_Backspace) {
        if (m_typedPrefix.isEmpty()) {
            dismiss();
        } else {
            m_typedPrefix.chop(1);
            emit hintsChanged();
        }
        return true;
    }

    // Ignore bare modifier presses (Shift, CapsLock, etc.).
    if (qtKey == Qt::Key_Shift || qtKey == Qt::Key_Control || qtKey == Qt::Key_Alt
        || qtKey == Qt::Key_Meta || qtKey == Qt::Key_CapsLock) {
        return true;
    }

    QString const lowered = text.toLower();
    if (lowered.size() == 1 && m_activeAlphabet.contains(lowered.at(0))) {
        QString const nextPrefix = m_typedPrefix + lowered;
        int matchCount = 0;
        HintTarget exactTarget;
        bool hasExact = false;

        for (HintTarget const& t : m_targets) {
            if (t.label == nextPrefix) {
                exactTarget = t;
                hasExact = true;
                ++matchCount;
            } else if (t.label.startsWith(nextPrefix)) {
                ++matchCount;
            }
        }

        if (hasExact) {
            activateTarget(exactTarget);
            return true;
        }
        if (matchCount > 0) {
            m_typedPrefix = nextPrefix;
            emit hintsChanged();
            return true;
        }

        // Typed letter matched no remaining hint: cleanly cancel hint mode.
        dismiss();
        return true;
    }

    // Any other key cancels hint mode without leaking junk text into the page.
    dismiss();
    return true;
}

void VimHintController::activateTarget(HintTarget const& target)
{
    QPointer<RavelWebViewItem> view = m_targetView;
    bool const bgMode = m_backgroundMode;
    int const sourceTabId = m_targetTabId;
    quint64 const gen = m_probeGeneration;

    // Clear state before invoking navigation/click to avoid re-entrant stale hints.
    resetState(/*clearPageHints=*/false);

    if (bgMode) {
        if (view && view->hasLivePageView())
            view->evaluateJavaScriptIsolated(buildClearHintsScript());

        // parseAndCapTargets admits only navigable web links in background mode.
        if (m_tabManager)
            m_tabManager->openUrlFromSource(target.href, /*activate=*/false, sourceTabId, /*skipStartPage=*/false);
        return;
    }

    if (view && view->hasLivePageView())
        view->evaluateJavaScriptIsolated(buildActivateHintScript(gen, target.domIndex));
}

void VimHintController::setConfigForTesting(RavelConfig* config)
{
    m_configOverride = config;
    connectConfigSignals();
}

void VimHintController::clearTestingOverrides()
{
    m_configOverride.clear();
    connectConfigSignals();
    dismiss();
}

}

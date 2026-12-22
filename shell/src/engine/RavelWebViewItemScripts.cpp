#include "RavelWebViewItem.h"

#include "EmbeddedMetadata.h"
#include "RavelPageView.h"
#include "StringUtils.h"
#include "reader/ReaderExtractor.h"

#include <QJSEngine>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QTimer>

#include <algorithm>

namespace Ravel {

// Running scripts in the page, its console messages, and reading its article or text.

void RavelWebViewItem::extractReadabilityPayload(
    QJSValue callback,
    qreal contextX,
    qreal contextY,
    bool includeEmbedded)
{
    if (!callback.isCallable())
        return;
    auto jsCb = std::make_shared<QJSValue>(std::move(callback));
    QPointer<RavelWebViewItem> self(this);
    extractReadabilityPayload(
        [self, jsCb](QVariantMap const& data) {
            QJSValue fn = std::move(*jsCb);
            *jsCb = QJSValue();
            if (!self || !fn.isCallable())
                return;
            if (auto* engine = qjsEngine(self)) {
                QJSValue arg = engine->toScriptValue(data);
                fn.call(QJSValueList { arg });
            }
        },
        contextX,
        contextY,
        250,
        includeEmbedded);
}

void RavelWebViewItem::extractReadabilityPayload(
    std::function<void(QVariantMap)> callback,
    qreal contextX,
    qreal contextY,
    int timeoutMs,
    bool includeEmbedded)
{
    if (!callback)
        return;

    QVariantMap fallback;
    fallback.insert(QStringLiteral("selection_text"), m_lastContextSelectedText);
    fallback.insert(QStringLiteral("selection_markdown"), m_lastContextSelectedText);
    fallback.insert(QStringLiteral("page_markdown"), QString());
    fallback.insert(QStringLiteral("link_text"), QString());

    if (!m_pageView || m_url.isEmpty()) {
        callback(fallback);
        return;
    }

    auto completed = std::make_shared<bool>(false);
    auto cb = std::make_shared<std::function<void(QVariantMap)>>(std::move(callback));
    int const clampedTimeout = std::clamp(timeoutMs, 50, 1000);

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

    double const zoom = (m_pageView && m_pageView->zoom_level() > 0.0) ? m_pageView->zoom_level() : 1.0;
    QPoint const cssPt = mapLogicalItemPointToCss(contextX, contextY, zoom);
    int const cssX = cssPt.x();
    int const cssY = cssPt.y();

    auto computeWebOrigin = [](QString const& rawUrl) -> QString {
        QUrl const u(rawUrl.trimmed(), QUrl::TolerantMode);
        if (!u.isValid() || u.isRelative())
            return {};
        QString const scheme = u.scheme().toLower();
        if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
            return {};
        QString host = u.host(QUrl::FullyEncoded).trimmed().toLower();
        if (host.isEmpty())
            return {};
        if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('[')))
            host = QLatin1Char('[') + host + QLatin1Char(']');
        int const port = u.port(-1);
        bool const isDefaultPort = (port == -1)
            || (scheme == QStringLiteral("http") && port == 80)
            || (scheme == QStringLiteral("https") && port == 443);
        if (isDefaultPort)
            return scheme + QStringLiteral("://") + host;
        return scheme + QStringLiteral("://") + host + QLatin1Char(':') + QString::number(port);
    };

    QString const pageUrlSnapshot = m_url;
    quint64 const navGenSnapshot = m_navigationGeneration;
    QString const expectedOrigin = computeWebOrigin(pageUrlSnapshot);
    bool const shouldExtractEmbedded = includeEmbedded
        && EmbeddedMetadata::isHttpPageUrl(pageUrlSnapshot)
        && !expectedOrigin.isEmpty();
    QString const embeddedExpr = shouldExtractEmbedded
        ? EmbeddedMetadata::buildExtractExpression(/*includeCaptionTracks=*/false)
        : QStringLiteral("null");
    QString const expectedOriginJson = QString::fromUtf8(
        QJsonDocument(QJsonArray { expectedOrigin }).toJson(QJsonDocument::Compact));

    QString const script = QStringLiteral(
        "(() => {"
        "  try {"
        "    const SKIP = new Set(['SCRIPT','STYLE','NOSCRIPT','SVG','TEMPLATE','IFRAME','OBJECT','EMBED','NAV','FOOTER','ASIDE']);"
        "    const MAX = 65536;"
        "    const toMd = (node, budget) => {"
        "      if (!node || budget.len >= MAX) return '';"
        "      if (node.nodeType === 3) {"
        "        const t = String(node.nodeValue || '').replace(/\\s+/g, ' ');"
        "        budget.len += t.length;"
        "        return t;"
        "      }"
        "      if (node.nodeType !== 1) return '';"
        "      const tag = (node.tagName || '').toUpperCase();"
        "      if (SKIP.has(tag)) return '';"
        "      if (tag === 'BR') return '\\n';"
        "      if (tag === 'HR') return '\\n---\\n';"
        "      let inner = '';"
        "      for (let c = node.firstChild; c && budget.len < MAX; c = c.nextSibling) {"
        "        inner += toMd(c, budget);"
        "      }"
        "      const trimmed = inner.trim();"
        "      if (!trimmed) return '';"
        "      if (tag === 'H1') return '\\n# ' + trimmed + '\\n\\n';"
        "      if (tag === 'H2') return '\\n## ' + trimmed + '\\n\\n';"
        "      if (tag === 'H3') return '\\n### ' + trimmed + '\\n\\n';"
        "      if (tag === 'H4') return '\\n#### ' + trimmed + '\\n\\n';"
        "      if (tag === 'H5') return '\\n##### ' + trimmed + '\\n\\n';"
        "      if (tag === 'H6') return '\\n###### ' + trimmed + '\\n\\n';"
        "      if (tag === 'P' || tag === 'DIV' || tag === 'SECTION' || tag === 'ARTICLE') return trimmed + '\\n\\n';"
        "      if (tag === 'LI') return '- ' + trimmed + '\\n';"
        "      if (tag === 'UL' || tag === 'OL') return '\\n' + inner.trim() + '\\n\\n';"
        "      if (tag === 'BLOCKQUOTE') return '\\n> ' + trimmed.replace(/\\n/g, '\\n> ') + '\\n\\n';"
        "      if (tag === 'PRE') return '\\n```\\n' + String(node.textContent || '').trim() + '\\n```\\n\\n';"
        "      if (tag === 'CODE') return '`' + trimmed + '`';"
        "      if (tag === 'STRONG' || tag === 'B') return '**' + trimmed + '**';"
        "      if (tag === 'EM' || tag === 'I') return '*' + trimmed + '*';"
        "      if (tag === 'A') {"
        "        const href = String(node.href || '');"
        "        if (href.startsWith('http://') || href.startsWith('https://')) return '[' + trimmed + '](' + href + ')';"
        "        return trimmed;"
        "      }"
        "      return inner;"
        "    };"
        "    const normMd = (s) => String(s || '').replace(/\\n{3,}/g, '\\n\\n').trim().slice(0, MAX);"
        "    let selText = '';"
        "    let selMd = '';"
        "    const sel = window.getSelection ? window.getSelection() : null;"
        "    if (sel && sel.rangeCount > 0) {"
        "      selText = String(sel.toString() || '').trim();"
        "      if (selText.length > 0) {"
        "        const box = document.createElement('div');"
        "        box.appendChild(sel.getRangeAt(0).cloneContents());"
        "        selMd = normMd(toMd(box, { len: 0 })) || selText;"
        "      }"
        "    }"
        "    const root = document.querySelector('article') || document.querySelector('main') || document.body;"
        "    const pageMd = root ? normMd(toMd(root, { len: 0 })) : '';"
        "    let linkText = '';"
        "    const cx = %1, cy = %2;"
        "    if (cx >= 0 && cy >= 0 && document.elementFromPoint) {"
        "      const hit = document.elementFromPoint(cx, cy);"
        "      const anchor = hit && hit.closest ? hit.closest('a[href]') : null;"
        "      if (anchor) linkText = String(anchor.textContent || '').replace(/\\s+/g, ' ').trim().slice(0, 240);"
        "    }"
        "    const EXPECTED_ORIGIN = (%4)[0];"
        "    let embedded = null;"
        "    try {"
        "      if (typeof location === 'object' && location && location.origin === EXPECTED_ORIGIN) {"
        "        embedded = %3;"
        "      }"
        "    } catch (_) { embedded = null; }"
        "    return JSON.stringify({ selection_text: selText, selection_markdown: selMd, page_markdown: pageMd, link_text: linkText, embedded });"
        "  } catch (_) {"
        "    return JSON.stringify({ selection_text: '', selection_markdown: '', page_markdown: '', link_text: '', embedded: null });"
        "  }"
        "})()")
                               .arg(QString::number(cssX), QString::number(cssY), embeddedExpr, expectedOriginJson);

    QPointer<RavelWebViewItem> safeSelf(this);
    evaluateJavaScript(script, [safeSelf, completed, settle, fallback, shouldExtractEmbedded, pageUrlSnapshot, navGenSnapshot, expectedOrigin, computeWebOrigin](QString const& rawResult) {
        if (*completed)
            return;

        QVariantMap out = fallback;
        QJsonParseError err {};
        QJsonDocument const doc = QJsonDocument::fromJson(rawResult.toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            QJsonObject const obj = doc.object();
            QString const selText = obj.value(QStringLiteral("selection_text")).toString();
            QString const selMd = obj.value(QStringLiteral("selection_markdown")).toString();
            QString const pageMd = obj.value(QStringLiteral("page_markdown")).toString();
            QString const linkText = obj.value(QStringLiteral("link_text")).toString();
            if (!selText.isEmpty())
                out.insert(QStringLiteral("selection_text"), selText);
            if (!selMd.isEmpty())
                out.insert(QStringLiteral("selection_markdown"), selMd);
            else if (!selText.isEmpty())
                out.insert(QStringLiteral("selection_markdown"), selText);
            out.insert(QStringLiteral("page_markdown"), pageMd);
            if (!linkText.isEmpty())
                out.insert(QStringLiteral("link_text"), linkText);
            if (shouldExtractEmbedded
                && safeSelf
                && safeSelf->m_navigationGeneration == navGenSnapshot
                && computeWebOrigin(safeSelf->m_url) == expectedOrigin
                && obj.value(QStringLiteral("embedded")).isObject()) {
                QJsonObject const cleanEmbedded = EmbeddedMetadata::sanitize(
                    obj.value(QStringLiteral("embedded")).toObject(),
                    pageUrlSnapshot,
                    EmbeddedMetadata::kMaxEmbeddedBytes,
                    /*allowCaptionTracks=*/false);
                if (!cleanEmbedded.isEmpty())
                    out.insert(QStringLiteral("embedded"), cleanEmbedded.toVariantMap());
            }
        }
        settle(out);
    });
}

void RavelWebViewItem::extractReaderArticle(
    std::function<void(QString rawJson, quint64 navGen, QString url)> callback)
{
    if (!callback)
        return;

    QString const pageUrlSnapshot = m_url;
    quint64 const navGenSnapshot = m_navigationGeneration;
    if (!m_pageView || !ReaderExtractor::isEligibleUrl(pageUrlSnapshot)) {
        callback(QString(), navGenSnapshot, pageUrlSnapshot);
        return;
    }

    auto computeWebOrigin = [](QString const& rawUrl) -> QString {
        QUrl const u(rawUrl.trimmed(), QUrl::TolerantMode);
        if (!u.isValid() || u.isRelative())
            return {};
        QString const scheme = u.scheme().toLower();
        if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
            return {};
        QString host = u.host(QUrl::FullyEncoded).trimmed().toLower();
        if (host.isEmpty())
            return {};
        if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('[')))
            host = QLatin1Char('[') + host + QLatin1Char(']');
        int const port = u.port(-1);
        bool const isDefaultPort = (port == -1)
            || (scheme == QStringLiteral("http") && port == 80)
            || (scheme == QStringLiteral("https") && port == 443);
        if (isDefaultPort)
            return scheme + QStringLiteral("://") + host;
        return scheme + QStringLiteral("://") + host + QLatin1Char(':') + QString::number(port);
    };

    QString const expectedOrigin = computeWebOrigin(pageUrlSnapshot);
    if (expectedOrigin.isEmpty()) {
        callback(QString(), navGenSnapshot, pageUrlSnapshot);
        return;
    }

    QString const script = ReaderExtractor::buildExtractScript(expectedOrigin);
    evaluateJavaScript(script, [callback = std::move(callback), navGenSnapshot, pageUrlSnapshot](QString const& raw) {
        callback(raw, navGenSnapshot, pageUrlSnapshot);
    });
}

void RavelWebViewItem::runJavaScript(QString const& script)
{
    if (!m_pageView || script.isEmpty())
        return;
    auto const utf8 = ak_byte_string_from_qstring(script);
    auto akScript = AK::String::from_utf8(utf8.view());
    if (akScript.is_error())
        return;
    m_pageView->run_javascript(akScript.release_value());
}

void RavelWebViewItem::evaluateJavaScript(
    QString const& script,
    std::function<void(QString const&)> callback,
    int timeoutMs)
{
    if (!m_pageView || script.isEmpty()) {
        if (callback)
            callback(QString());
        return;
    }
    if (m_jsEvalQueue.size() >= 8) {
        if (callback)
            callback(QString());
        return;
    }
    m_jsEvalQueue.push_back(PendingJsEvaluation {
        .generation = m_jsEvalGeneration,
        .timeoutMs = std::clamp(timeoutMs, 200, 30000),
        .script = script,
        .callback = std::move(callback),
    });
    if (!m_jsEvalInFlight)
        dispatchNextJsEvaluation();
}

void RavelWebViewItem::dispatchNextJsEvaluation()
{
    if (m_jsEvalInFlight || m_jsEvalQueue.empty())
        return;
    if (!m_pageView) {
        cancelPendingJsEvaluations();
        return;
    }
    auto& next = m_jsEvalQueue.front();
    quint64 const reqId = m_nextJsEvalId++;
    next.requestId = reqId;
    QString trimmed = next.script.trimmed();
    while (trimmed.endsWith(QLatin1Char(';')))
        trimmed.chop(1);
    QString const reqIdStr = QString::number(reqId);
    QString const wrapped = QStringLiteral("(() => { try { const __rv = (")
        + trimmed
        + QStringLiteral("); return \"\\u001eRAVEL_EVAL:")
        + reqIdStr
        + QStringLiteral(":\" + (typeof __rv === \"string\" ? __rv : \"\"); } catch (_) { return \"\\u001eRAVEL_EVAL:")
        + reqIdStr
        + QStringLiteral(":\"; } })()");
    auto const utf8 = ak_byte_string_from_qstring(wrapped);
    auto akScript = AK::String::from_utf8(utf8.view());
    if (akScript.is_error()) {
        auto bad = std::move(m_jsEvalQueue.front());
        m_jsEvalQueue.pop_front();
        if (bad.callback)
            bad.callback(QString());
        dispatchNextJsEvaluation();
        return;
    }
    m_jsEvalInFlight = true;
    m_jsEvalInFlightId = reqId;
    m_jsEvalTimeoutTimer.start(std::clamp(next.timeoutMs, 200, 30000));
    m_pageView->js_console_input(akScript.release_value());
}

void RavelWebViewItem::cancelPendingJsEvaluations()
{
    ++m_jsEvalGeneration;
    m_jsEvalTimeoutTimer.stop();
    m_jsEvalInFlight = false;
    m_jsEvalInFlightId = 0;
    auto cancelled = std::move(m_jsEvalQueue);
    m_jsEvalQueue.clear();
    for (auto& pending : cancelled) {
        if (pending.callback)
            pending.callback(QString());
    }
}

QString RavelWebViewItem::normalizedOriginKey(QString const& rawUrl)
{
    QUrl const u(rawUrl.trimmed(), QUrl::StrictMode);
    if (!u.isValid() || u.scheme().isEmpty() || u.host().isEmpty())
        return {};
    QString const scheme = u.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return {};
    int const port = u.port(scheme == QStringLiteral("https") ? 443 : 80);
    return QStringLiteral("%1://%2:%3").arg(scheme, u.host().toLower()).arg(port);
}

void RavelWebViewItem::enableConsoleCapture()
{
    m_consoleCaptureAllowed = true;
    if (!m_pageView || m_consoleCaptureActive)
        return;
    m_pageView->start_sending_console_output(true, true);
    m_consoleCaptureActive = true;
}

void RavelWebViewItem::setConsoleCaptureAllowed(bool allowed)
{
    m_consoleCaptureAllowed = allowed;
    if (!allowed) {
        m_consoleEntries.clear();
        m_lastConsoleOrigin.clear();
        if (m_pageView && m_consoleCaptureActive) {
            m_pageView->start_sending_console_output(false, false);
            m_consoleCaptureActive = false;
        }
    } else if (m_pageView && !m_consoleCaptureActive) {
        m_pageView->start_sending_console_output(true, true);
        m_consoleCaptureActive = true;
    }
}

void RavelWebViewItem::setConsoleOriginValidator(std::function<bool(QString const& url)> validator)
{
    m_consoleOriginValidator = std::move(validator);
}

QJsonArray RavelWebViewItem::consoleMessages() const
{
    QJsonArray out;
    if (!m_consoleCaptureAllowed || m_url.isEmpty())
        return out;
    QString const curOrigin = normalizedOriginKey(m_url);
    if (curOrigin.isEmpty())
        return out;
    for (auto const& e : m_consoleEntries) {
        if (e.origin != curOrigin)
            continue;
        QJsonObject obj;
        obj.insert(QStringLiteral("level"), e.level);
        // RAV-42 §4.2: Strip control, zero-width, bidi, and Unicode tag characters; cap at 500 chars.
        QString cleanText;
        cleanText.reserve(std::min<qsizetype>(e.text.size(), 500));
        qsizetype const n = e.text.size();
        for (qsizetype i = 0; i < n && cleanText.size() < 500; ++i) {
            QChar const ch = e.text.at(i);
            ushort const u = ch.unicode();
            if (u == '\n' || u == '\r' || u == '\t') {
                cleanText.append(QLatin1Char(' '));
                continue;
            }
            if (u <= 0x1F || (u >= 0x7F && u <= 0x9F)
                || (u >= 0x200B && u <= 0x200F)
                || (u >= 0x202A && u <= 0x202E)
                || (u >= 0x2060 && u <= 0x2064)
                || (u >= 0x2066 && u <= 0x2069)
                || u == 0xFEFF) {
                continue;
            }
            if (u == 0xDB40 && i + 1 < n) {
                ushort const low = e.text.at(i + 1).unicode();
                if (low >= 0xDC00 && low <= 0xDC7F) {
                    ++i;
                    continue;
                }
            }
            cleanText.append(ch);
        }
        obj.insert(QStringLiteral("text"), cleanText.trimmed());
        obj.insert(QStringLiteral("timestamp_ms"), e.timestampMs);
        out.append(obj);
    }
    return out;
}

void RavelWebViewItem::clearConsoleMessages()
{
    m_consoleEntries.clear();
}

} // namespace Ravel

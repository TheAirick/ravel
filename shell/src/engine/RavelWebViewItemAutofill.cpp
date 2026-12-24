#include "RavelWebViewItem.h"

#include "RavelPageView.h"
#include "config/RavelConfig.h"
#include "credentials/CredentialMatcher.h"
#include "credentials/CredentialTypes.h"

#include <LibWebCommon/WebExtensions/ContentScripts.h>

#include <QByteArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QTimer>

#include <algorithm>
#include <optional>
#include <vector>

namespace Ravel {

// Finding sign-in fields and filling them in.
//
// RAV-316: a login box is often in a frame, on another host of the same site (a bank's home page shows the box of its
// sign-in page). The engine keeps the tree of a page's frames, with the origin of each document, in this process. So
// each frame is judged here, by its own origin and never by what a page says, and a script runs in exactly the one
// document that was judged. The engine does that for extensions; Ravel uses the same call, in a world of its own that
// neither the page nor an extension can see into.

namespace {

using FrameTrust = CredentialMatcher::FrameTrust;

// How many frames one search asks. A page can make any number of them.
constexpr size_t kMaxFramesAsked = 32;
constexpr int kInlineSearchMs = 600;
constexpr int kManualSearchMs = 1500;
constexpr int kFillAnswerMs = 4000;

// What both scripts share. A box may be built from web components, each field in a shadow root of its own, so the
// fields that belong together are found by form, and without one by how close they are.
QString const& findFieldsJs()
{
    static QString const js = QStringLiteral(R"JS(
    const SKIP_TYPES = new Set(['hidden','checkbox','radio','button','submit','reset','file','image','range','color','date','datetime-local','month','week','time','search']);
    const isShown = (el) => {
      const r = el.getBoundingClientRect();
      if (r.width < 4 || r.height < 4) return false;
      const cs = window.getComputedStyle(el);
      return !cs || (cs.visibility !== 'hidden' && cs.display !== 'none');
    };
    const isUsable = (el) => !el.disabled && !el.readOnly && isShown(el);
    const deepActiveElement = () => {
      let el = document.activeElement;
      let guard = 0;
      while (el && el.shadowRoot && el.shadowRoot.activeElement && guard++ < 16) el = el.shadowRoot.activeElement;
      return el;
    };
    const isInput = (el) => !!el && el.localName === 'input';
    const collectInputs = (intoShadows) => {
      const found = new Set();
      if (intoShadows) {
        let left = 30000;
        const walk = (root, depth) => {
          for (const el of root.querySelectorAll('*')) {
            if (left-- <= 0) return;
            if (isInput(el)) found.add(el);
            else if (el.shadowRoot && depth < 16) walk(el.shadowRoot, depth + 1);
          }
        };
        walk(document, 0);
      }
      for (const el of document.querySelectorAll('input')) found.add(el);
      return Array.from(found);
    };
    const parentOf = (n) => n.parentNode || n.host || null;
    const formOf = (el) => {
      if (el.form) return el.form;
      for (let n = parentOf(el); n; n = parentOf(n)) { if (n.localName === 'form') return n; }
      return null;
    };
    const labelTextFor = (el) => {
      let txt = '';
      try {
        const root = el.getRootNode();
        if (el.labels && el.labels.length) {
          for (const lb of el.labels) txt += ' ' + (lb.textContent || '');
        } else {
          const parentLabel = el.closest('label');
          if (parentLabel) txt += ' ' + (parentLabel.textContent || '');
          if (el.id) {
            const byFor = root.querySelector('label[for="' + CSS.escape(el.id) + '"]');
            if (byFor) txt += ' ' + (byFor.textContent || '');
          }
        }
        for (const id of (el.getAttribute('aria-labelledby') || '').split(/\s+/)) {
          const ref = id ? root.getElementById(id) : null;
          if (ref) txt += ' ' + (ref.textContent || '');
        }
      } catch (_) {}
      return txt;
    };
    const wordsOf = (el) => (String(el.name || '') + ' ' + String(el.id || '') + ' ' + String(el.placeholder || '') + ' ' + String(el.getAttribute('aria-label') || '') + ' ' + labelTextFor(el)).toLowerCase();
    const autocompleteOf = (el) => String(el.getAttribute('autocomplete') || '').toLowerCase();
    const isPassword = (el) => String(el.type || '').toLowerCase() === 'password' || autocompleteOf(el).includes('password');
    // What a field is for: username, password, otp or nothing. A nameless text field ("weak") counts as the username
    // only where there is a password field too.
    const NOTHING = { kind: '', strong: false };
    const classify = (el, hasPassword) => {
      if (!isInput(el)) return NOTHING;
      const t = String(el.type || 'text').toLowerCase();
      if (SKIP_TYPES.has(t)) return NOTHING;
      const ac = autocompleteOf(el);
      const role = String(el.getAttribute('role') || '').toLowerCase();
      const meta = wordsOf(el);
      const maxLen = typeof el.maxLength === 'number' ? el.maxLength : -1;
      const im = String(el.inputMode || el.getAttribute('inputmode') || '').toLowerCase();
      if (ac.includes('one-time-code') || ((t === 'text' || t === 'tel' || t === 'number') && (/(^|[\s_-])(otp|totp|2fa|mfa|passcode|auth.?code|verif.*code|one.?time)/.test(meta) || ((maxLen === 6 || maxLen === 8) && im === 'numeric')))) return { kind: 'otp', strong: true };
      if (t === 'password' || ac.includes('current-password') || ac.includes('new-password')) return { kind: 'password', strong: true };
      if (t === 'email' || ac.includes('username') || ac.includes('email')) return { kind: 'username', strong: true };
      if (role === 'searchbox' || /(^|[\s_-])(search|query|filter|find)([\s_-]|$)/.test(meta)) return NOTHING;
      if (t === 'text' || t === 'tel' || t === '') {
        if (/(user|login|log.?in|sign.?in|e-?mail|account|identifier|handle)/.test(meta)) return { kind: 'username', strong: true };
        if (hasPassword) return { kind: 'username', strong: false };
      }
      return NOTHING;
    };
    // The usable fields that belong to the same login box as `anchor`: the first of each kind in its form, or
    // without a form the closest ones that are in no form either.
    const boxOf = (anchor, all) => {
      const form = formOf(anchor);
      const members = all.filter((el) => el === anchor || formOf(el) === form);
      const hasPassword = members.some(isPassword);
      const chain = [];
      if (!form) { for (let n = anchor; n; n = parentOf(n)) chain.push(n); }
      const distance = (el) => {
        for (let n = el; n && !form; n = parentOf(n)) { const i = chain.indexOf(n); if (i >= 0) return i; }
        return 0;
      };
      const box = { username: null, password: null, otp: null };
      const best = {};
      let weakBefore = null, weakAny = null;
      for (const el of members) {
        const c = classify(el, hasPassword);
        if (!c.kind) continue;
        if (c.kind === 'username' && !c.strong) {
          if (!weakAny) weakAny = el;
          if (!box.password) weakBefore = el;
          continue;
        }
        const d = distance(el);
        if (!box[c.kind] || d < best[c.kind]) { box[c.kind] = el; best[c.kind] = d; }
      }
      const own = classify(anchor, hasPassword).kind;
      if (own) box[own] = anchor;
      if (!box.username) box.username = weakBefore || weakAny;
      return box;
    };
    // The login box of a document when nothing in it has the focus: one with a password first, so that a newsletter's
    // email field is not taken for it.
    const firstBox = (all) => {
      const password = all.find((el) => classify(el, true).kind === 'password');
      if (password) return boxOf(password, all);
      const username = all.find((el) => classify(el, false).kind === 'username');
      if (username) return boxOf(username, all);
      const otp = all.find((el) => classify(el, false).kind === 'otp');
      return otp ? boxOf(otp, all) : null;
    };
    const kindIn = (box, el) => ['username', 'password', 'otp'].find((k) => box[k] === el) || '';
)JS");
    return js;
}

// Finds the login box of one document, and remembers which field it was for the fill script. `mode` is "focused"
// (only the field that has the focus), "any", or "look" (is there a login box at all: nothing else is told).
QString searchScript(QString const& mode)
{
    return QStringLiteral("(() => { try { const mode = '") + mode + QStringLiteral("';") + findFieldsJs()
        + QStringLiteral(R"JS(
    const origins = { location: String(location.origin), own: String(self.origin) };
    const active = deepActiveElement();
    if (mode === 'focused' && !isInput(active)) return { found: false, origins };
    const inShadow = !!active && active.getRootNode() !== document;
    const inputs = collectInputs(mode !== 'focused' || inShadow);
    const all = inputs.filter(isUsable);
    if (mode === 'look') {
      const box = firstBox(all);
      const named = (el) => autocompleteOf(el).includes('username') || /(user.?name|user.?id|log.?in|sign.?in)/.test(wordsOf(el));
      return { login: !!box && (!!box.password || (!!box.username && named(box.username))) };
    }
    let target = null, kind = '', box = null;
    if (isInput(active) && isUsable(active)) {
      kind = classify(active, all.some(isPassword)).kind;
      if (kind) { target = active; box = boxOf(active, all); box[kind] = active; }
    }
    if (!target && mode === 'any') {
      box = firstBox(all);
      if (box) { target = box.username || box.password || box.otp; kind = kindIn(box, target); }
    }
    if (!target) {
      const readOnly = inputs.some((el) => el.readOnly && !el.disabled && classify(el, false).strong && isShown(el));
      return { found: false, readOnly, origins };
    }
    globalThis.ravelLoginField = new WeakRef(target);
    const r = target.getBoundingClientRect();
    return { found: true, origins, kind, focused: target === active, x: r.left, y: r.top, width: r.width, height: r.height,
             username: !!box.username, password: !!box.password, otp: !!box.otp };
  } catch (_) { return { failed: true }; }
})())JS");
}

// One frame of the page, as this process knows it.
struct LoginFrame {
    Web::HTML::CrossProcessId navigable;
    Web::HTML::CrossProcessId document;
    FrameTrust trust { FrameTrust::Unverifiable };
    QString origin;      // of the frame's own document, if it is allowed
    QString blockedHost; // of the frame that is not, if it has one
    bool isPage { false };
};

QString toQString(AK::String const& text)
{
    auto const view = text.bytes_as_string_view();
    return QString::fromUtf8(view.characters_without_null_termination(), static_cast<qsizetype>(view.length()));
}

// A frame may be filled only if it and every frame around it, up to the page, belong to the page's site.
LoginFrame judge(WebView::CanonicalNavigable const& navigable, QString const& pageOrigin)
{
    auto const& document = navigable.active_document();
    LoginFrame frame;
    frame.navigable = navigable.id();
    frame.document = document.id();
    frame.isPage = !navigable.parent();
    frame.trust = FrameTrust::Allowed;
    for (auto const* at = &navigable; at; at = at->parent()) {
        auto const& around = at->active_document();
        QString const origin = around.origin().is_opaque() ? QStringLiteral("null") : toQString(around.origin().serialize());
        FrameTrust trust = around.is_the_browsers_own()
            ? FrameTrust::Unverifiable
            : CredentialMatcher::judgeFrame(pageOrigin, toQString(around.creation_url().serialize()), origin);
        // The page itself is what the address says, or a navigation is under way.
        if (trust == FrameTrust::Allowed && !at->parent() && !CredentialMatcher::originsMatchExactly(origin, pageOrigin))
            trust = FrameTrust::Unverifiable;
        if (trust != FrameTrust::Allowed) {
            frame.trust = trust;
            frame.blockedHost = CredentialMatcher::normalizeHost(origin);
        }
        if (at == &navigable)
            frame.origin = CredentialMatcher::parseEligibleOrigin(origin).origin;
    }
    if (frame.trust != FrameTrust::Allowed)
        frame.origin.clear();
    return frame;
}

std::optional<LoginFrame> frameAgain(RavelPageView& view, LoginFrame const& before, QString const& pageOrigin)
{
    if (!view.has_traversable())
        return {};
    auto const navigable = view.traversable().find(before.navigable);
    if (!navigable.has_value() || navigable->active_document().id() != before.document)
        return {};
    return judge(*navigable, pageOrigin);
}

QString tokenOf(LoginFrame const& frame)
{
    return QStringLiteral("%1:%2:%3:%4")
        .arg(frame.navigable.namespace_id)
        .arg(frame.navigable.local_id)
        .arg(frame.document.namespace_id)
        .arg(frame.document.local_id);
}

std::optional<LoginFrame> frameOfToken(QString const& token)
{
    QStringList const parts = token.split(QLatin1Char(':'));
    if (parts.size() != 4)
        return {};
    u64 numbers[4] {};
    for (int i = 0; i < 4; ++i) {
        bool ok = false;
        numbers[i] = parts[i].toULongLong(&ok);
        if (!ok)
            return {};
    }
    LoginFrame frame;
    frame.navigable = { numbers[0], numbers[1] };
    frame.document = { numbers[2], numbers[3] };
    return frame;
}

// Where the frame's viewport starts, in this item's coordinates.
QPointF offsetOf(RavelPageView& view, LoginFrame const& frame)
{
    auto const navigable = view.traversable().find(frame.navigable);
    if (!navigable.has_value())
        return {};
    // The engine gives the place of the process's part of the page; a frame in the same process adds its own.
    auto offset = view.traversable().local_root_offset(*navigable);
    if (navigable->parent() && !navigable->has_remote_host() && navigable->viewport_rect().has_value())
        offset.translate_by(navigable->viewport_rect()->location());
    double const dpr = view.device_pixel_ratio() > 0.0 ? view.device_pixel_ratio() : 1.0;
    return QPointF(offset.x().value() / dpr, offset.y().value() / dpr);
}

struct FrameAnswer {
    bool answered { false }; // false: the document went away, or its process did
    QJsonObject value;
};

// Runs `script` in the frame's document, and in no other: if the frame shows another one by then, nothing runs.
// `script` is wiped.
void runInFrame(RavelPageView& view, LoginFrame const& frame, QString& script, std::function<void(FrameAnswer)> done)
{
    QByteArray utf8 = script.toUtf8();
    secureWipeQString(script);
    auto source = AK::String::from_utf8(StringView { utf8.constData(), static_cast<size_t>(utf8.size()) });
    secureWipeByteArray(utf8);

    auto const navigable = view.traversable().find(frame.navigable);
    auto const page = navigable.has_value() ? view.traversable().page_hosting(*navigable) : nullptr;
    if (source.is_error() || !page || !page->is_open()) {
        done({});
        return;
    }
    using namespace Web::WebExtensions;
    ContentInjection injection {
        .kind = ContentInjectionKind::Script,
        .extension_uuid = "ravel-autofill"_string,
        // Extensions count from 1.
        .extension_load_serial = 0,
        .api_bootstrap_json = "{}"_string,
        .files = {},
        .run_at = ContentInjectionTime::DocumentStart,
    };
    // A user script's world has nothing of an extension's in it.
    injection.files.append({ .url = "ravel-autofill:/"_string, .source = source.release_value(), .world = ContentScriptWorld::UserScript });
    page->async_inject_extension_content(frame.navigable, frame.document, injection, [done = std::move(done)](IPC::ReplyOr<Messages::WebContentServer::InjectExtensionContentResponse> response) {
        FrameAnswer answer;
        if (!response.is_error() && response.value().outcome() == ContentInjectionOutcome::Done) {
            if (auto result = response.value().take_result(); result.has_value()) {
                answer.answered = true;
                answer.value = QJsonDocument::fromJson(toQString(*result).toUtf8()).object();
            }
        }
        done(answer);
    });
}

QString reasonFor(FrameTrust trust)
{
    switch (trust) {
    case FrameTrust::OtherSite:
        return QStringLiteral("otherSite");
    case FrameTrust::NotSecure:
        return QStringLiteral("notSecure");
    case FrameTrust::Unverifiable:
        return QStringLiteral("unverifiable");
    case FrameTrust::Allowed:
        break;
    }
    return QStringLiteral("none");
}

// One look for a login box: first in the frames that may be filled, then, asked for by hand and in vain, whether
// one of the others has a login box, to say why it stays empty.
struct LoginSearch {
    QVariantMap answer; // what goes back if nothing is found
    QString pageOrigin;
    bool manual { false };
    std::function<void(QVariantMap)> callback;
    QPointer<QTimer> timer;

    std::vector<LoginFrame> blocked;
    int waiting { 0 };
    bool lookingAtBlocked { false };
    bool sawReadOnly { false };
    bool someWentAway { false };
    std::optional<LoginFrame> bestFrame;
    QJsonObject best;
    int bestRank { 0 };
    size_t bestIndex { 0 };

    void settle(QVariantMap const& result)
    {
        if (!callback)
            return;
        if (timer) {
            timer->stop();
            timer->deleteLater();
        }
        auto const tell = std::move(callback);
        callback = nullptr;
        tell(result);
    }

    void giveUp(QString const& reason, QString const& blockedHost = {})
    {
        QVariantMap result = answer;
        result.insert(QStringLiteral("reason"), reason);
        result.insert(QStringLiteral("blockedHost"), blockedHost);
        settle(result);
    }
};

} // namespace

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
        manualTrigger ? kManualSearchMs : kInlineSearchMs);
}

void RavelWebViewItem::probeAutofillField(
    bool manualTrigger,
    std::function<void(QVariantMap)> callback,
    int timeoutMs)
{
    if (!callback)
        return;

    ParsedAutofillOrigin const parsedOrigin = CredentialMatcher::parseEligibleOrigin(m_url);
    auto search = std::make_shared<LoginSearch>();
    search->pageOrigin = parsedOrigin.origin;
    search->manual = manualTrigger;
    search->callback = std::move(callback);
    search->answer = {
        { QStringLiteral("tabId"), m_tabId },
        { QStringLiteral("url"), m_url },
        { QStringLiteral("origin"), parsedOrigin.eligible ? parsedOrigin.origin : QString() },
        { QStringLiteral("eligible"), false },
        { QStringLiteral("fieldKind"), QString() },
        { QStringLiteral("fieldToken"), QString() },
        { QStringLiteral("reason"), QStringLiteral("none") },
        { QStringLiteral("blockedHost"), QString() },
        { QStringLiteral("x"), 0.0 },
        { QStringLiteral("y"), 0.0 },
        { QStringLiteral("width"), 0.0 },
        { QStringLiteral("height"), 0.0 },
        { QStringLiteral("hasUsernameField"), false },
        { QStringLiteral("hasPasswordField"), false },
        { QStringLiteral("hasOtpField"), false },
        { QStringLiteral("manualTrigger"), manualTrigger },
    };

    if (!m_pageView || m_privateSession || !parsedOrigin.eligible) {
        search->giveUp(QStringLiteral("none"));
        return;
    }
    if (!m_pageView->has_traversable()) {
        search->giveUp(QStringLiteral("busy"));
        return;
    }

    ++m_autofillProbeCountForTesting;

    auto& traversable = m_pageView->traversable();
    LoginFrame const page = judge(traversable, parsedOrigin.origin);
    if (page.trust != FrameTrust::Allowed) {
        // SECURITY (M1): m_url may already name a page that isn't there yet.
        bool const underWay = isLoading()
            || !CredentialMatcher::originsMatchExactly(toQString(traversable.active_document().creation_url().serialize()), m_url);
        search->giveUp(traversable.active_document().is_the_browsers_own() ? QStringLiteral("none")
                : underWay                                                 ? QStringLiteral("loading")
                                                                           : reasonFor(page.trust),
            page.blockedHost);
        return;
    }

    std::vector<LoginFrame> toAsk;
    auto const focused = traversable.focused_navigable_id();
    if (manualTrigger) {
        traversable.for_each_in_inclusive_subtree([&](WebView::CanonicalNavigable const& navigable) {
            // A frame that isn't shown has no login box to fill.
            if (navigable.parent()) {
                auto const& rect = navigable.viewport_rect();
                if (!rect.has_value() || rect->width().value() < 4 || rect->height().value() < 4)
                    return IterationDecision::Continue;
            }
            LoginFrame const frame = judge(navigable, parsedOrigin.origin);
            auto& list = frame.trust == FrameTrust::Allowed ? toAsk : search->blocked;
            if (list.size() < kMaxFramesAsked)
                list.push_back(frame);
            return IterationDecision::Continue;
        });
    } else {
        auto const navigable = focused.has_value() ? traversable.find(*focused) : OptionalNone {};
        LoginFrame const frame = navigable.has_value() ? judge(*navigable, parsedOrigin.origin) : page;
        if (frame.trust != FrameTrust::Allowed) {
            search->giveUp(reasonFor(frame.trust), frame.blockedHost);
            return;
        }
        toAsk.push_back(frame);
    }

    QPointer<RavelWebViewItem> self(this);

    // The frame may have gone elsewhere since it was asked, and the page too.
    auto tellBest = [self, search]() -> bool {
        if (!search->bestFrame)
            return false;
        if (!self || !self->m_pageView || !CredentialMatcher::originsMatchExactly(self->m_url, search->pageOrigin)) {
            search->giveUp(QStringLiteral("loading"));
            return true;
        }
        auto& view = *self->m_pageView;
        auto const frame = frameAgain(view, *search->bestFrame, search->pageOrigin);
        if (!frame || frame->trust != FrameTrust::Allowed) {
            search->giveUp(QStringLiteral("loading"));
            return true;
        }
        QJsonObject const& box = search->best;
        double const zoom = view.zoom_level() > 0.0 ? view.zoom_level() : 1.0;
        QPointF const offset = offsetOf(view, *frame);
        QRectF const rect = mapCssRectToLogicalItem(
            QRectF(
                box.value(QStringLiteral("x")).toDouble() + offset.x() / zoom,
                box.value(QStringLiteral("y")).toDouble() + offset.y() / zoom,
                box.value(QStringLiteral("width")).toDouble(),
                box.value(QStringLiteral("height")).toDouble()),
            zoom, self->width(), self->height());
        QVariantMap out = search->answer;
        out.insert(QStringLiteral("eligible"), true);
        out.insert(QStringLiteral("reason"), QString());
        out.insert(QStringLiteral("origin"), frame->origin);
        out.insert(QStringLiteral("fieldToken"), tokenOf(*frame));
        out.insert(QStringLiteral("fieldKind"), box.value(QStringLiteral("kind")).toString());
        out.insert(QStringLiteral("x"), rect.x());
        out.insert(QStringLiteral("y"), rect.y());
        out.insert(QStringLiteral("width"), rect.width());
        out.insert(QStringLiteral("height"), rect.height());
        out.insert(QStringLiteral("hasUsernameField"), box.value(QStringLiteral("username")).toBool());
        out.insert(QStringLiteral("hasPasswordField"), box.value(QStringLiteral("password")).toBool());
        out.insert(QStringLiteral("hasOtpField"), box.value(QStringLiteral("otp")).toBool());
        search->settle(out);
        return true;
    };

    auto nothingFound = [self, search]() {
        bool const underWay = search->someWentAway || (self && self->isLoading());
        search->giveUp(search->sawReadOnly ? QStringLiteral("readOnly")
                : underWay                 ? QStringLiteral("loading")
                                           : QStringLiteral("none"));
    };

    auto lookAtBlocked = [self, search, nothingFound]() {
        search->lookingAtBlocked = true;
        if (!search->manual || search->blocked.empty() || !self || !self->m_pageView || !self->m_pageView->has_traversable()) {
            nothingFound();
            return;
        }
        search->waiting = static_cast<int>(search->blocked.size());
        for (LoginFrame const& frame : search->blocked) {
            QString script = searchScript(QStringLiteral("look"));
            runInFrame(*self->m_pageView, frame, script, [search, frame, nothingFound](FrameAnswer const& answer) {
                --search->waiting;
                if (answer.value.value(QStringLiteral("login")).toBool())
                    search->giveUp(reasonFor(frame.trust), frame.blockedHost);
                else if (search->waiting == 0)
                    nothingFound();
            });
        }
    };

    auto* timer = new QTimer(this);
    timer->setSingleShot(true);
    search->timer = timer;
    connect(timer, &QTimer::timeout, this, [search, tellBest, nothingFound]() {
        if (tellBest())
            return;
        if (search->lookingAtBlocked)
            nothingFound();
        else
            search->giveUp(QStringLiteral("busy"));
    });
    timer->start(std::clamp(timeoutMs, 50, 2000));

    search->waiting = static_cast<int>(toAsk.size());
    for (size_t index = 0; index < toAsk.size(); ++index) {
        LoginFrame const frame = toAsk[index];
        bool const hasFocus = focused.has_value() ? *focused == frame.navigable : frame.isPage;
        QString script = searchScript(manualTrigger ? QStringLiteral("any") : QStringLiteral("focused"));
        runInFrame(*m_pageView, frame, script, [search, frame, index, hasFocus, tellBest, lookAtBlocked](FrameAnswer const& answer) {
            --search->waiting;
            QJsonObject const& box = answer.value;
            if (!answer.answered)
                search->someWentAway = true;
            if (box.value(QStringLiteral("readOnly")).toBool())
                search->sawReadOnly = true;
            QJsonObject const origins = box.value(QStringLiteral("origins")).toObject();
            if (box.value(QStringLiteral("found")).toBool()
                && origins.value(QStringLiteral("location")).toString() == origins.value(QStringLiteral("own")).toString()
                && CredentialMatcher::originsMatchExactly(origins.value(QStringLiteral("location")).toString(), frame.origin)) {
                // The field the person is in, then a box with a password, then the first one of the page.
                int const rank = (hasFocus && box.value(QStringLiteral("focused")).toBool()) ? 3
                    : box.value(QStringLiteral("password")).toBool()                          ? 2
                                                                                               : 1;
                if (rank > search->bestRank || (rank == search->bestRank && index < search->bestIndex)) {
                    search->bestRank = rank;
                    search->bestIndex = index;
                    search->best = box;
                    search->bestFrame = frame;
                }
            }
            if (search->callback && search->waiting == 0 && !tellBest())
                lookAtBlocked();
        });
    }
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

    QString script = QStringLiteral("(() => { try { const p = ") + jsonStr + QStringLiteral(R"JS(;
    if (typeof location !== 'object' || !location || location.origin !== p.origin || self.origin !== p.origin)
      return { filled: false, reason: 'origin' };
)JS") + findFieldsJs()
        + QStringLiteral(R"JS(
    const setNative = (el, val) => {
      if (!el || typeof val !== 'string' || val.length === 0) return false;
      Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, 'value').set.call(el, val);
      el.dispatchEvent(new Event('input', { bubbles: true, cancelable: true }));
      el.dispatchEvent(new Event('change', { bubbles: true, cancelable: true }));
      return true;
    };
    const all = collectInputs(true).filter(isUsable);
    // The field the search found, or if the page has drawn its box anew since, the one that has the focus.
    const remembered = globalThis.ravelLoginField ? globalThis.ravelLoginField.deref() : null;
    globalThis.ravelLoginField = undefined;
    const anchor = [remembered, deepActiveElement()].find((el) => all.includes(el) && classify(el, all.some(isPassword)).kind);
    const box = (anchor ? boxOf(anchor, all) : firstBox(all)) || {};
    let filled = false;
    if (p.totpOnly === true) {
      const otp = box.otp || all.find((el) => classify(el, false).kind === 'otp');
      filled = p.totp.length >= 4 && setNative(otp, p.totp);
    } else {
      filled = setNative(box.username, p.username);
      filled = setNative(box.password, p.password) || filled;
    }
    return { filled, reason: filled ? '' : 'noField' };
  } catch (_) { return { filled: false, reason: 'exception' }; }
})();)JS");

    secureWipeQString(jsonStr);
    return script;
}

void RavelWebViewItem::fillCredentials(
    QString const& expectedOrigin,
    CredentialSecret const& secret,
    bool totpOnly,
    QString const& targetFieldKind,
    QString const& fieldToken,
    CredentialFillDone done)
{
    using Outcome = CredentialFillOutcome;
    if (!m_pageView || m_privateSession || !m_pageView->has_traversable()) {
        done(Outcome::Failed, QStringLiteral("Page is not ready for autofill."));
        return;
    }
    QString const changed = QStringLiteral("The page changed before the login was filled in, so nothing was filled.");

    // SECURITY: the frame is judged again now, with every frame around it. It must be the very document the login box
    // was found in, on the origin the login was picked for; the script goes to that document only, and checks its
    // origin once more before it writes anything.
    ParsedAutofillOrigin const page = CredentialMatcher::parseEligibleOrigin(m_url);
    std::optional<LoginFrame> frame;
    if (page.eligible) {
        if (fieldToken.isEmpty())
            frame = judge(m_pageView->traversable(), page.origin);
        else if (auto const named = frameOfToken(fieldToken))
            frame = frameAgain(*m_pageView, *named, page.origin);
    }
    if (!frame || frame->trust != FrameTrust::Allowed || !CredentialMatcher::originsMatchExactly(frame->origin, expectedOrigin)) {
        done(Outcome::AbortedOriginMismatch, changed);
        return;
    }

    auto tell = std::make_shared<CredentialFillDone>(std::move(done));
    auto* timer = new QTimer(this);
    timer->setSingleShot(true);
    QPointer<QTimer> safeTimer(timer);
    auto settle = [tell, safeTimer](Outcome outcome, QString const& detail) {
        if (!*tell)
            return;
        if (safeTimer)
            safeTimer->deleteLater();
        auto const fn = std::move(*tell);
        *tell = nullptr;
        fn(outcome, detail);
    };
    connect(timer, &QTimer::timeout, this, [settle]() {
        settle(Outcome::Failed, QStringLiteral("The page isn't answering. Look at the login box before you try again."));
    });
    timer->start(kFillAnswerMs);

    QString script = buildSafeFillScript(frame->origin, secret.username, secret.password, secret.totp, totpOnly, targetFieldKind);
    runInFrame(*m_pageView, *frame, script, [settle, changed](FrameAnswer const& answer) {
        if (answer.value.value(QStringLiteral("filled")).toBool())
            settle(Outcome::Succeeded, {});
        else if (!answer.answered || answer.value.value(QStringLiteral("reason")).toString() == QStringLiteral("origin"))
            settle(Outcome::AbortedOriginMismatch, changed);
        else
            settle(Outcome::Failed, QStringLiteral("The login box is no longer on this page, so nothing was filled."));
    });
}

} // namespace Ravel

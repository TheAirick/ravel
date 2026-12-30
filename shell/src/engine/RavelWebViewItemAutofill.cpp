#include "engine/PageExtractScripts.h"
#include "RavelWebViewItem.h"

#include "RavelPageView.h"
#include "StringUtils.h"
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
//
// The person has to see the box. A frame doesn't know whether the page around it shows it, so before a login is
// listed for a box in a frame, and again before one is written there, every document around it is asked.

namespace {

using FrameTrust = CredentialMatcher::FrameTrust;

// How many frames one search asks. A page can make any number of them.
constexpr size_t kMaxFramesAsked = 32;
constexpr int kInlineSearchMs = 600;
constexpr int kManualSearchMs = 1500;
constexpr int kSightCheckMs = 500;
constexpr int kFillAnswerMs = 4000;

// What both scripts share. A box may be built from web components, each field in a shadow root of its own, so the
// fields that belong together are found by form, and without one by how close they are.
QString const& findFieldsJs()
{
    static QString const js = QStringLiteral(RAVEL_SAFE_DOM_JS R"JS(
    __S.state.observe(document);
    const SKIP_TYPES = new Set(['hidden','checkbox','radio','button','submit','reset','file','image','range','color','date','datetime-local','month','week','time','search']);
    const isShown = (el) => {
      const r = __S.call(el,'getBoundingClientRect');
      if (r.width < 4 || r.height < 4) return false;
      const cs = window.getComputedStyle(el);
      return !cs || (cs.visibility !== 'hidden' && cs.display !== 'none');
    };
    const isUsable = (el) => !__S.get(el,'disabled') && !__S.get(el,'readOnly') && isShown(el);
    const deepActiveElement = () => {
      let el = __S.get(document,'activeElement');
      let guard = 0;
      while (el && __S.get(el,'shadowRoot') && __S.get(__S.get(el,'shadowRoot'),'activeElement') && guard++ < 16) el = __S.get(__S.get(el,'shadowRoot'),'activeElement');
      return el;
    };
    const isInput = (el) => !!el && __S.get(el,'localName') === 'input';
    const collect = (tags, intoShadows) => {
      const found = new Set();
      if (intoShadows) {
        let left = 30000;
        const walk = (root, depth) => {
          for (const el of __S.call(root,'querySelectorAll','*')) {
            if (left-- <= 0) return;
            if (tags.includes(__S.get(el,'localName'))) found.add(el);
            else if (__S.get(el,'shadowRoot') && depth < 16) walk(__S.get(el,'shadowRoot'), depth + 1);
          }
        };
        walk(document, 0);
      }
      for (const el of __S.call(document,'querySelectorAll',tags.join(','))) found.add(el);
      return Array.from(found);
    };
    const collectInputs = (intoShadows) => collect(['input'], intoShadows);
    const parentOf = n => __S.get(n,'parentNode') || (__S.get(n,'nodeType') === 11 && __S.get(n,'host')) || null;
    const formOf = el => {
      const form = __S.get(el,'form');
      if (form) return form;
      const visited = new Set();
      for (let n = parentOf(el); n; n = parentOf(n)) {
        if (visited.has(n) || visited.size >= 256) throw Error();
        visited.add(n);
        if (__S.get(n,'localName') === 'form') return n;
      }
      return null;
    };
    const safeAction = el => {
      const form = formOf(el);
      if (!form) return true;
      const same = url => {
        const dest = new URL(url || location.href, __S.get(document,'baseURI'));
        return dest.origin === location.origin && dest.protocol === location.protocol;
      };
      if (!same(__S.get(form,'action') || __S.call(form,'getAttribute','action'))) return false;
      for (const button of __S.call(__S.call(form,'getRootNode'),'querySelectorAll','button[formaction],input[formaction]')) {
        if (__S.get(button,'form') === form && !same(__S.get(button,'formAction') || __S.call(button,'getAttribute','formaction'))) return false;
      }
      return true;
    };
    const labelTextFor = (el) => {
      let txt = '';
      try {
        const root = __S.call(el,'getRootNode');
        if (__S.get(el,'labels') && __S.get(el,'labels').length) {
          for (const lb of __S.get(el,'labels')) txt += ' ' + (__S.get(lb,'textContent') || '');
        } else {
          const parentLabel = __S.call(el,'closest','label');
          if (parentLabel) txt += ' ' + (__S.get(parentLabel,'textContent') || '');
          if (__S.get(el,'id')) {
            const byFor = __S.call(root,'querySelector','label[for="' + CSS.escape(__S.get(el,'id')) + '"]');
            if (byFor) txt += ' ' + (__S.get(byFor,'textContent') || '');
          }
        }
        for (const id of (__S.call(el,'getAttribute','aria-labelledby') || '').split(/\s+/)) {
          const ref = id ? __S.byId(root,id) : null;
          if (ref) txt += ' ' + (__S.get(ref,'textContent') || '');
        }
      } catch (_) {}
      return txt;
    };
    const wordsOf = (el) => (String(__S.get(el,'name') || '') + ' ' + String(__S.get(el,'id') || '') + ' ' + String(__S.get(el,'placeholder') || '') + ' ' + String(__S.call(el,'getAttribute','aria-label') || '') + ' ' + labelTextFor(el)).toLowerCase();
    const autocompleteOf = (el) => String(__S.call(el,'getAttribute','autocomplete') || '').toLowerCase();
    const isPassword = (el) => String(__S.get(el,'type') || '').toLowerCase() === 'password' || autocompleteOf(el).includes('password');
    // What a field is for: username, password, otp or nothing. A nameless text field ("weak") counts as the username
    // only where there is a password field too.
    const NOTHING = { kind: '', strong: false };
    const classify = (el, hasPassword) => {
      if (!isInput(el)) return NOTHING;
      const t = String(__S.get(el,'type') || 'text').toLowerCase();
      if (SKIP_TYPES.has(t)) return NOTHING;
      const ac = autocompleteOf(el);
      const role = String(__S.call(el,'getAttribute','role') || '').toLowerCase();
      const meta = wordsOf(el);
      const maxLen = typeof __S.get(el,'maxLength') === 'number' ? __S.get(el,'maxLength') : -1;
      const im = String(__S.get(el,'inputMode') || __S.call(el,'getAttribute','inputmode') || '').toLowerCase();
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
    // Whether a person sees it where it is now: not see-through, and not hidden, covered, cut off or scrolled away.
    const chainOf = (el) => {
      const chain = [];
      const visited = new Set();
      for (let n = el; n; n = __S.get(n,'assignedSlot') || parentOf(n)) {
        if (visited.has(n) || visited.size >= 256) throw Error();
        visited.add(n);
        chain.push(n);
      }
      return chain;
    };
    const isSeeThrough = (el) => {
      let left = 1;
      for (const n of chainOf(el)) {
        if (__S.get(n,'nodeType') !== 1) continue;
        const cs = window.getComputedStyle(n);
        if (cs.visibility !== 'visible' || cs.display === 'none' || (cs.clipPath && cs.clipPath !== 'none')) return true;
        left *= parseFloat(cs.opacity);
      }
      return !(left >= 0.9);
    };
    const elementAt = (x, y) => {
      let at = __S.call(document,'elementFromPoint',x,y);
      for (let guard = 0; at && __S.get(at,'shadowRoot') && guard < 16; ++guard) {
        const inner = __S.call(__S.get(at,'shadowRoot'),'elementFromPoint',x,y);
        if (!inner || inner === at) break;
        at = inner;
      }
      return at;
    };
    const isOnTop = (r, isIt) => {
      const w = Math.min(innerWidth, r.left + r.width) - Math.max(0, r.left);
      const h = Math.min(innerHeight, r.top + r.height) - Math.max(0, r.top);
      if (w <= 0 || h <= 0 || w*h < 0.8*r.width*r.height) return false;
      return [[.5,.5],[.15,.2],[.85,.2],[.15,.8],[.85,.8]].every(([x,y]) => {
        const at = elementAt(r.left + r.width*x, r.top + r.height*y);
        return !!at && isIt(at);
      });
    };
    const isSeen = el => !isSeeThrough(el) && isOnTop(__S.call(el,'getBoundingClientRect'), at =>
      at === el || (__S.get(at,'localName') === 'label' && __S.get(at,'control') === el));
    // Surely part of a login box, where an email field alone may be a newsletter's.
    const isClear = (el) => {
      const kind = classify(el, false).kind;
      if (kind !== 'username') return kind !== '';
      const form = formOf(el);
      const about = form ? ['id', 'name', 'action'].map((name) => __S.call(form,'getAttribute',name) || '').join(' ') : '';
      return autocompleteOf(el).includes('username') || /(user.?name|user.?id|log.?in|sign.?in)/.test(wordsOf(el) + ' ' + about.toLowerCase());
    };
    // The usable fields that belong to the same login box as `anchor`: the first of each kind in its form, or
    // without a form the closest ones that are in no form either.
    const boxOf = (anchor, all) => {
      const form = formOf(anchor);
      const members = all.filter((el) => el === anchor || formOf(el) === form);
      const hasPassword = members.some(isPassword);
      const chain = !form ? chainOf(anchor) : [];
      const distance = (el) => {
        if (!form) {
          for (const n of chainOf(el)) { const i = chain.indexOf(n); if (i >= 0) return i; }
        }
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
    // The login box of a document when nothing in it has the focus: one the person sees first, then one with a
    // password, so that a newsletter's email field is not taken for it.
    const firstBox = (all) => {
      const clear = all.filter(isClear);
      for (const some of [clear.filter(isSeen), clear, all]) {
        for (const kind of ['password', 'username', 'otp']) {
          const el = some.find((one) => classify(one, false).kind === kind);
          if (el) return boxOf(el, all);
        }
      }
      return null;
    };
    const targetOf = (box) => box ? box.username || box.password || box.otp : null;
    // The field the search found, or if the page has drawn its box anew since, the one that has the focus.
    const fieldNow = (all) => {
      const remembered = globalThis.ravelLoginField ? globalThis.ravelLoginField.deref() : null;
      return [remembered, deepActiveElement()].find((el) => all.includes(el) && classify(el, all.some(isPassword)).kind) || null;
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
    const active = deepActiveElement();
    if (mode === 'focused' && !isInput(active)) return { found: false };
    const inShadow = !!active && __S.call(active,'getRootNode') !== document;
    const inputs = collectInputs(mode !== 'focused' || inShadow);
    const all = inputs.filter(isUsable);
    if (mode === 'look') {
      const box = firstBox(all);
      return { login: !!box && (!!box.password || (!!box.username && isClear(box.username))) };
    }
    let target = null, kind = '', box = null;
    if (isInput(active) && isUsable(active)) {
      kind = classify(active, all.some(isPassword)).kind;
      if (kind) { target = active; box = boxOf(active, all); box[kind] = active; }
    }
    if (!target && mode === 'any') {
      box = firstBox(all);
      if (box) { target = targetOf(box); kind = kindIn(box, target); }
    }
    if (!target) {
      const readOnly = inputs.some((el) => __S.get(el,'readOnly') && !__S.get(el,'disabled') && classify(el, false).strong && isShown(el));
      return { found: false, readOnly };
    }
    globalThis.ravelLoginField = new WeakRef(target);
    const r = __S.call(target,'getBoundingClientRect');
    return { found: true, kind, focused: target === active, seen: isSeen(target), clear: !!box.password || isClear(target), x: r.left, y: r.top, width: r.width, height: r.height,
             username: !!box.username, password: !!box.password, otp: !!box.otp };
  } catch (_) { return { failed: true }; }
})())JS");
}

// Where the field is that the fill script would start from, and whether it is seen in its own document.
QString fieldPlaceScript()
{
    return QStringLiteral("(() => { try {") + findFieldsJs() + QStringLiteral(R"JS(
    const all = collectInputs(true).filter(isUsable);
    const target = fieldNow(all) || targetOf(firstBox(all));
    if (!target) return { found: false };
    const r = __S.call(target,'getBoundingClientRect');
    return { found: true, seen: isSeen(target), x: r.left, y: r.top, width: r.width, height: r.height };
  } catch (_) { return { failed: true }; }
})())JS");
}

// Runs in the document around a frame: does it show the frame, at the place of the field? `asked` has the frame's
// place (`frame`: left, top, width, height), whether it has the focus, whether another frame of this document was
// last seen at the same place, and the field's place in the frame (`field`). The engine names frames to this
// process, not to scripts, so the frame is told by its place; if that isn't certain, it doesn't count as seen.
QString frameSightScript(QJsonObject const& asked)
{
    return QStringLiteral("(() => { try { const p = ") + QString::fromUtf8(QJsonDocument(asked).toJson(QJsonDocument::Compact))
        + QStringLiteral(";") + findFieldsJs() + QStringLiteral(R"JS(
    const tags = ['iframe', 'frame', 'object', 'embed'];
    const px = (length) => parseFloat(length) || 0;
    // The frame's viewport: its content box. Its size is told as it is before any transform, its corner after.
    const placeOf = (el) => {
      const r = __S.call(el,'getBoundingClientRect');
      const cs = window.getComputedStyle(el);
      const sx = __S.get(el,'offsetWidth') ? r.width / __S.get(el,'offsetWidth') : 1;
      const sy = __S.get(el,'offsetHeight') ? r.height / __S.get(el,'offsetHeight') : 1;
      return { sx, sy, left: r.left + sx * (__S.get(el,'clientLeft') + px(cs.paddingLeft)), top: r.top + sy * (__S.get(el,'clientTop') + px(cs.paddingTop)),
               width: __S.get(el,'clientWidth') - px(cs.paddingLeft) - px(cs.paddingRight), height: __S.get(el,'clientHeight') - px(cs.paddingTop) - px(cs.paddingBottom) };
    };
    const isThere = (el) => {
      const at = placeOf(el);
      return ['left', 'top', 'width', 'height'].every((side) => Math.abs(at[side] - p.frame[side]) <= 1.5);
    };
    const there = collect(tags, true).filter(isThere);
    const active = deepActiveElement();
    const el = p.focused && there.includes(active) ? active : (there.length === 1 && !p.twin ? there[0] : null);
    if (!el || isSeeThrough(el)) return { seen: false };
    const at = placeOf(el);
    const r = { left: at.left + at.sx * p.field.x, top: at.top + at.sy * p.field.y, width: at.sx * p.field.width, height: at.sy * p.field.height };
    return { seen: isOnTop(r, (hit) => hit === el), x: r.left, y: r.top, width: r.width, height: r.height };
  } catch (_) { return { failed: true }; }
})())JS");
}

// One frame of the page, as this process knows it.
struct LoginFrame {
    Web::HTML::CrossProcessId navigable;
    Web::HTML::CrossProcessId document;
    FrameTrust trust { FrameTrust::Unverifiable };
    QString origin;      // of the frame's own document, if a login can have it
    QString blockedHost; // of the frame that is not, if it has one
    bool isPage { false };
};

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
        QString const origin = around.origin().is_opaque() ? QStringLiteral("null") : qstring_from_ak_string(around.origin().serialize());
        FrameTrust trust = around.is_the_browsers_own()
            ? FrameTrust::Unverifiable
            : CredentialMatcher::judgeFrame(pageOrigin, qstring_from_ak_string(around.creation_url().serialize()), origin);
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

// The engine's device pixels, in CSS pixels.
double devicePixelsPerCssPixel(RavelPageView& view)
{
    double const dpr = view.device_pixel_ratio() > 0.0 ? view.device_pixel_ratio() : 1.0;
    return dpr * (view.zoom_level() > 0.0 ? view.zoom_level() : 1.0);
}

struct FrameAnswer {
    bool answered { false }; // false: the document went away, or its process did
    QJsonObject value;
};

// Runs `script` in the frame's document, and in no other: if the frame shows another one by then, nothing runs.
// `script` is wiped.
void runInFrame(RavelPageView& view, LoginFrame const& frame, QString& script, std::function<void(FrameAnswer)> done, bool boost = false)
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
        .extension_uuid = boost ? "ravel-boost"_string : "ravel-autofill"_string,
        // Extensions count from 1.
        .extension_load_serial = 0,
        .api_bootstrap_json = "{}"_string,
        .files = {},
        .run_at = ContentInjectionTime::DocumentStart,
    };
    // A user script's world has nothing of an extension's in it.
    injection.files.append({ .url = boost ? "ravel-boost:/"_string : "ravel-autofill:/"_string, .source = source.release_value(), .world = ContentScriptWorld::UserScript });
    page->async_inject_extension_content(frame.navigable, frame.document, injection, [done = std::move(done)](IPC::ReplyOr<Messages::WebContentServer::InjectExtensionContentResponse> response) {
        FrameAnswer answer;
        if (!response.is_error() && response.value().outcome() == ContentInjectionOutcome::Done) {
            if (auto result = response.value().take_result(); result.has_value()) {
                answer.answered = true;
                answer.value = QJsonDocument::fromJson(qstring_from_ak_string(*result).toUtf8()).object();
            }
        }
        done(answer);
    });
}

QRectF rectIn(QJsonObject const& answer)
{
    return { answer.value(QStringLiteral("x")).toDouble(), answer.value(QStringLiteral("y")).toDouble(),
        answer.value(QStringLiteral("width")).toDouble(), answer.value(QStringLiteral("height")).toDouble() };
}

using ViewNow = std::function<RavelPageView*()>; // nullptr once the page's view is gone

// Whether the person can see `field`, a place in the viewport of the frame `child`: every document around it is
// asked in turn. If one of them went away meanwhile, it can't.
void askWhetherInSight(ViewNow const& viewNow, Web::HTML::CrossProcessId child, QRectF const& field, std::function<void(bool)> done)
{
    auto* view = viewNow();
    auto const navigable = view ? view->traversable().find(child) : OptionalNone {};
    if (!navigable.has_value()) {
        done(false);
        return;
    }
    auto const* parent = navigable->parent();
    if (!parent) {
        done(true);
        return;
    }
    auto const& rect = navigable->viewport_rect();
    if (!rect.has_value()) {
        // It was never laid out.
        done(false);
        return;
    }
    // Both places count from the same corner, unless the frame around this one has a process of its own.
    auto corner = rect->location();
    if (parent->parent() && !parent->has_remote_host()) {
        if (!parent->viewport_rect().has_value()) {
            done(false);
            return;
        }
        corner.translate_by(-parent->viewport_rect()->x(), -parent->viewport_rect()->y());
    }
    bool focused = false;
    if (auto const id = view->traversable().focused_navigable_id(); id.has_value()) {
        auto const holder = view->traversable().find(*id);
        for (auto const* at = holder.has_value() ? &*holder : nullptr; at && !focused; at = at->parent())
            focused = at == &*navigable;
    }
    bool twin = false;
    for (auto const& sibling : parent->children())
        twin = twin || (sibling.ptr() != &*navigable && sibling->viewport_rect().has_value() && *sibling->viewport_rect() == *rect);

    double const scale = devicePixelsPerCssPixel(*view);
    QJsonObject const asked {
        { QStringLiteral("frame"), QJsonObject {
                                       { QStringLiteral("left"), corner.x().value() / scale },
                                       { QStringLiteral("top"), corner.y().value() / scale },
                                       { QStringLiteral("width"), rect->width().value() / scale },
                                       { QStringLiteral("height"), rect->height().value() / scale },
                                   } },
        { QStringLiteral("focused"), focused },
        { QStringLiteral("twin"), twin },
        { QStringLiteral("field"), QJsonObject {
                                       { QStringLiteral("x"), field.x() },
                                       { QStringLiteral("y"), field.y() },
                                       { QStringLiteral("width"), field.width() },
                                       { QStringLiteral("height"), field.height() },
                                   } },
    };
    LoginFrame around;
    around.navigable = parent->id();
    around.document = parent->active_document().id();
    QString script = frameSightScript(asked);
    runInFrame(*view, around, script, [viewNow, around, done = std::move(done)](FrameAnswer const& answer) mutable {
        if (answer.value.value(QStringLiteral("seen")).toBool())
            askWhetherInSight(viewNow, around.navigable, rectIn(answer.value), std::move(done));
        else
            done(false);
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

// A login box that was found. The one with the highest rank wins, then the first one.
struct FoundBox {
    LoginFrame frame;
    QJsonObject box;
    int rank { 0 };
    size_t index { 0 };
};

// One look for a login box: first in the frames that may be filled, then, asked for by hand and in vain, whether
// one of the others has a login box, to say why it stays empty.
struct LoginSearch {
    enum class Stage {
        Asking,
        Choosing,
        LookingAtBlocked,
    };

    QVariantMap answer; // what goes back if nothing is found
    bool manual { false };
    std::function<void(QVariantMap)> callback;
    QPointer<QTimer> timer;

    Stage stage { Stage::Asking };
    std::vector<LoginFrame> blocked;
    std::vector<FoundBox> found;
    int waiting { 0 };
    bool sawReadOnly { false };
    bool sawHidden { false };
    bool tooMany { false };
    bool someWentAway { false };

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
    // Include the initial focus debounce in the gesture window.
    m_pendingLateAutofillProbeTimer.start();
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

    if (!m_pageView || hasCertificateWarning() || m_privateSession || !parsedOrigin.eligible) {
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
            || !CredentialMatcher::originsMatchExactly(qstring_from_ak_string(traversable.active_document().creation_url().serialize()), m_url);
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
            // Saves asking the many frames that sites use without showing them. What counts is askWhetherInSight().
            if (navigable.parent()) {
                auto const& rect = navigable.viewport_rect();
                if (!rect.has_value() || rect->width().value() < 4 || rect->height().value() < 4)
                    return IterationDecision::Continue;
            }
            LoginFrame const frame = judge(navigable, parsedOrigin.origin);
            auto& list = frame.trust == FrameTrust::Allowed ? toAsk : search->blocked;
            if (list.size() < kMaxFramesAsked)
                list.push_back(frame);
            else if (frame.trust == FrameTrust::Allowed) {
                search->tooMany = true;
                if (focused.has_value() && *focused == frame.navigable)
                    list.back() = frame;
            }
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

    ViewNow const viewNow = [self]() -> RavelPageView* {
        return self && self->m_pageView && self->m_pageView->has_traversable() ? self->m_pageView.ptr() : nullptr;
    };

    auto tell = [self, search, viewNow](FoundBox const& found) {
        auto* view = viewNow();
        // The frame may have gone elsewhere since it was asked, and the page too.
        std::optional<LoginFrame> frame;
        if (view)
            frame = frameAgain(*view, found.frame, CredentialMatcher::parseEligibleOrigin(self->m_url).origin);
        if (!frame || frame->trust != FrameTrust::Allowed) {
            search->giveUp(QStringLiteral("loading"));
            return;
        }
        QJsonObject const& box = found.box;
        double const zoom = view->zoom_level() > 0.0 ? view->zoom_level() : 1.0;
        QRectF const rect = mapCssRectToLogicalItem(rectIn(box).translated(offsetOf(*view, *frame) / zoom), zoom, self->width(), self->height());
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
    };

    auto nothingFound = [self, search]() {
        bool const underWay = search->someWentAway || (self && self->isLoading());
        search->giveUp(search->sawHidden ? QStringLiteral("hidden")
                : search->sawReadOnly    ? QStringLiteral("readOnly")
                : underWay               ? QStringLiteral("loading")
                : search->tooMany        ? QStringLiteral("tooMany")
                                         : QStringLiteral("none"));
    };

    auto lookAtBlocked = [viewNow, search, nothingFound]() {
        search->stage = LoginSearch::Stage::LookingAtBlocked;
        auto* view = viewNow();
        if (!search->manual || search->blocked.empty() || !view) {
            nothingFound();
            return;
        }
        search->waiting = static_cast<int>(search->blocked.size());
        for (LoginFrame const& frame : search->blocked) {
            QString script = searchScript(QStringLiteral("look"));
            runInFrame(*view, frame, script, [search, frame, nothingFound](FrameAnswer const& answer) {
                --search->waiting;
                if (answer.value.value(QStringLiteral("login")).toBool())
                    search->giveUp(reasonFor(frame.trust), frame.blockedHost);
                else if (search->waiting == 0)
                    nothingFound();
            });
        }
    };

    // The best box that the person can see. The page's own boxes need no document around them asked.
    auto choose = std::make_shared<std::function<void()>>();
    std::weak_ptr<std::function<void()>> const chooseNext = choose;
    *choose = [viewNow, search, tell, lookAtBlocked, chooseNext]() {
        if (!search->callback)
            return;
        search->stage = LoginSearch::Stage::Choosing;
        auto const best = std::min_element(search->found.begin(), search->found.end(), [](FoundBox const& a, FoundBox const& b) {
            return a.rank != b.rank ? a.rank > b.rank : a.index < b.index;
        });
        if (best == search->found.end()) {
            lookAtBlocked();
            return;
        }
        FoundBox const found = *best;
        search->found.erase(best);
        askWhetherInSight(viewNow, found.frame.navigable, rectIn(found.box), [search, found, tell, again = chooseNext.lock()](bool inSight) {
            if (!search->callback)
                return;
            if (inSight) {
                tell(found);
                return;
            }
            search->sawHidden = search->sawHidden || found.box.value(QStringLiteral("clear")).toBool();
            (*again)();
        });
    };

    auto* timer = new QTimer(this);
    timer->setSingleShot(true);
    search->timer = timer;
    connect(timer, &QTimer::timeout, this, [search, nothingFound, choose]() {
        if (search->stage == LoginSearch::Stage::LookingAtBlocked) {
            nothingFound();
        } else if (search->stage == LoginSearch::Stage::Asking && !search->found.empty()) {
            // One frame that doesn't answer doesn't hold up the others.
            search->timer->start(kSightCheckMs);
            (*choose)();
        } else {
            search->giveUp(QStringLiteral("busy"));
        }
    });
    timer->start(std::clamp(timeoutMs, 50, 2000));

    search->waiting = static_cast<int>(toAsk.size());
    for (size_t index = 0; index < toAsk.size(); ++index) {
        LoginFrame const frame = toAsk[index];
        bool const hasFocus = focused.has_value() ? *focused == frame.navigable : frame.isPage;
        QString script = searchScript(manualTrigger ? QStringLiteral("any") : QStringLiteral("focused"));
        // The engine answers for the document that was judged or not at all, and a document keeps its origin, so the
        // answer needs no look at the origin of its own.
        runInFrame(*m_pageView, frame, script, [search, frame, index, hasFocus, choose](FrameAnswer const& answer) {
            --search->waiting;
            QJsonObject const& box = answer.value;
            if (!answer.answered)
                search->someWentAway = true;
            if (box.value(QStringLiteral("readOnly")).toBool())
                search->sawReadOnly = true;
            if (box.value(QStringLiteral("found")).toBool()) {
                bool const clear = box.value(QStringLiteral("clear")).toBool();
                bool const seen = box.value(QStringLiteral("seen")).toBool();
                if (!frame.isPage && !seen) {
                    search->sawHidden = search->sawHidden || clear;
                } else {
                    // The field the person is in, then a login box in the page itself, then one in a frame. A lone
                    // email field, or a box of the page that isn't in sight, comes after a login box that is.
                    int const rank = (hasFocus && box.value(QStringLiteral("focused")).toBool()) ? 6
                        : (frame.isPage && clear && seen)                                        ? 5
                        : frame.isPage                                                           ? 2
                        : box.value(QStringLiteral("password")).toBool()                         ? 4
                        : clear                                                                  ? 3
                                                                                                 : 1;
                    search->found.push_back({ frame, box, rank, index });
                }
            }
            if (search->stage == LoginSearch::Stage::Asking && search->waiting == 0)
                (*choose)();
        });
    }
}

QString RavelWebViewItem::buildSafeFillScript(
    QString const& expectedOrigin,
    QStringView username,
    QStringView password,
    QStringView totp,
    bool totpOnly,
    QString const& targetFieldKind)
{
    Q_UNUSED(targetFieldKind);
    // Encode directly into a bounded, private buffer. Escape UTF-16 code units
    // individually, including line separators and unpaired surrogates.
    SecretString json(128 + 6 * (expectedOrigin.size() + username.size() + password.size() + totp.size()));
    auto* cursor = json.data();
    auto literal = [&](QStringView text) { cursor = std::copy(text.begin(), text.end(), cursor); };
    auto quoted = [&](QStringView text) {
        *cursor++ = '"';
        for (QChar ch : text) {
            *cursor++ = '\\';
            *cursor++ = 'u';
            for (int shift : { 12, 8, 4, 0 })
                *cursor++ = "0123456789abcdef"[(ch.unicode() >> shift) & 15];
        }
        *cursor++ = '"';
    };
    literal(u"{\"origin\":");
    quoted(expectedOrigin);
    literal(u",\"username\":");
    quoted(totpOnly ? QStringView() : username);
    literal(u",\"password\":");
    quoted(totpOnly ? QStringView() : password);
    literal(u",\"totp\":");
    quoted(totpOnly ? totp : QStringView());
    literal(totpOnly ? u",\"totpOnly\":true}" : u",\"totpOnly\":false}");
    QString const suffix = QStringLiteral(R"JS(;
    if (typeof location !== 'object' || !location || location.origin !== p.origin || self.origin !== p.origin)
      return { filled: false, reason: 'origin' };
)JS") + findFieldsJs()
        + QStringLiteral(R"JS(
    const setNative = (el, val) => {
      if (!el || typeof val !== 'string' || val.length === 0 || !isUsable(el) || !isSeen(el) || !safeAction(el)) return false;
      Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, 'value').set.call(el, val);
      __S.call(el,'dispatchEvent',new Event('input', { bubbles: true, cancelable: true }));
      __S.call(el,'dispatchEvent',new Event('change', { bubbles: true, cancelable: true }));
      return true;
    };
    const all = collectInputs(true).filter(isUsable);
    const anchor = fieldNow(all);
    globalThis.ravelLoginField = undefined;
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

    QString script;
    script.reserve(64 + (cursor - json.data()) + suffix.size());
    script.append(QStringLiteral("(() => { try { const p = ")).append(json.data(), cursor - json.data()).append(suffix);
    json.wipe();
    return script;
}

void RavelWebViewItem::runBoostScript(QString script)
{
    if (!m_pageView || !m_pageView->has_traversable() || hasCertificateWarning())
        return;
    auto const& traversable = m_pageView->traversable();
    auto const& document = traversable.active_document();
    if (document.origin().is_opaque() || !CredentialMatcher::originsMatchExactly(
            qstring_from_ak_string(document.origin().serialize()), m_url))
        return;
    LoginFrame frame;
    frame.navigable = traversable.id();
    frame.document = traversable.active_document().id();
    runInFrame(*m_pageView, frame, script, [](FrameAnswer const&) {}, true);
}

bool RavelWebViewItem::hasCertificateWarning() const
{
    return m_pageView && m_pageView->certificate_warning().has_value();
}

void RavelWebViewItem::fillCredentials(
    QString const& expectedOrigin,
    std::shared_ptr<CredentialSecret> secret,
    bool totpOnly,
    QString const& targetFieldKind,
    QString const& fieldToken,
    CredentialFillDone done)
{
    Q_UNUSED(targetFieldKind);
    using Outcome = CredentialFillOutcome;
    if (!m_pageView || hasCertificateWarning() || m_privateSession || !m_pageView->has_traversable()) {
        done(Outcome::Failed, QStringLiteral("Page is not ready for autofill."));
        return;
    }
    QString const changed = QStringLiteral("The page changed before the login was filled in, so nothing was filled.");

    // SECURITY: the frame is judged again, with every frame around it. It must be the very document the login box was
    // found in, on the origin the login was picked for.
    auto mayFillNow = [this, expectedOrigin, fieldToken]() -> std::optional<LoginFrame> {
        if (!m_pageView || hasCertificateWarning() || !m_pageView->has_traversable())
            return {};
        // No frame is allowed in a page that isn't eligible.
        QString const pageOrigin = CredentialMatcher::parseEligibleOrigin(m_url).origin;
        std::optional<LoginFrame> frame;
        if (fieldToken.isEmpty())
            frame = judge(m_pageView->traversable(), pageOrigin);
        else if (auto const named = frameOfToken(fieldToken))
            frame = frameAgain(*m_pageView, *named, pageOrigin);
        if (!frame || frame->trust != FrameTrust::Allowed)
            return {};
        if (!CredentialMatcher::originsMatchExactly(frame->origin, expectedOrigin))
            return {};
        return frame;
    };
    auto const frame = mayFillNow();
    if (!frame) {
        done(Outcome::AbortedOriginMismatch, changed);
        return;
    }

    auto tell = std::make_shared<CredentialFillDone>(std::move(done));
    auto* timer = new QTimer(this);
    timer->setSingleShot(true);
    QPointer<QTimer> safeTimer(timer);
    auto settle = [tell, safeTimer, secret](Outcome outcome, QString const& detail) {
        if (!*tell)
            return;
        secret->wipe();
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

    QPointer<RavelWebViewItem> self(this);
    QString const noBox = QStringLiteral("The login box is no longer on this page, so nothing was filled.");
    auto write = [self, mayFillNow, settle, changed, noBox, tell, expectedOrigin, secret, totpOnly]() {
        if (!*tell)
            return;
        // SECURITY: judged once more, since the page had time to change. The script goes to that document only, and
        // checks for itself that it is on the origin the login was picked for.
        auto const now = self ? mayFillNow() : std::nullopt;
        if (!now) {
            settle(Outcome::AbortedOriginMismatch, changed);
            return;
        }
        ++self->m_fillScriptsSentForTesting;
        QString script = buildSafeFillScript(expectedOrigin, secret->username.view(), secret->password.view(), secret->totp.view(), totpOnly, {});
        secret->wipe();
        runInFrame(*self->m_pageView, *now, script, [settle, changed, noBox](FrameAnswer const& answer) {
            if (answer.value.value(QStringLiteral("filled")).toBool())
                settle(Outcome::Succeeded, {});
            else if (!answer.answered || answer.value.value(QStringLiteral("reason")).toString() == QStringLiteral("origin"))
                settle(Outcome::AbortedOriginMismatch, changed);
            else
                settle(Outcome::Failed, noBox);
        });
    };
    if (frame->isPage) {
        write();
        return;
    }

    // A box in a frame is filled only while the person can see it.
    ViewNow const viewNow = [self]() -> RavelPageView* {
        return self && self->m_pageView && self->m_pageView->has_traversable() ? self->m_pageView.ptr() : nullptr;
    };
    auto const hidden = [settle]() {
        settle(Outcome::Failed, QStringLiteral("The login box isn't in sight any more, so nothing was filled."));
    };
    QString place = fieldPlaceScript();
    runInFrame(*m_pageView, *frame, place, [viewNow, id = frame->navigable, write, settle, hidden, changed, noBox](FrameAnswer const& answer) {
        if (!answer.answered) {
            settle(Outcome::AbortedOriginMismatch, changed);
        } else if (!answer.value.value(QStringLiteral("found")).toBool()) {
            settle(Outcome::Failed, noBox);
        } else if (!answer.value.value(QStringLiteral("seen")).toBool()) {
            hidden();
        } else {
            askWhetherInSight(viewNow, id, rectIn(answer.value), [write, hidden](bool inSight) {
                if (inSight)
                    write();
                else
                    hidden();
            });
        }
    });
}

} // namespace Ravel

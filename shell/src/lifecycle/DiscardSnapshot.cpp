#include "engine/PageExtractScripts.h"
#include "credentials/CredentialTypes.h"
#include <QScopeGuard>
#include "lifecycle/DiscardSnapshot.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUrl>
#include <QUrlQuery>

#include <cmath>

namespace Ravel {

namespace {

// Names and ids of fields that are never captured or restored: passwords, secrets, card and bank
// numbers, one-time and verification codes, PINs, captcha answers. Short codes (otp, pin, csc,
// mfa, 2fa) count only at a word edge, so "shipping" or "footprint" stay ordinary fields. The
// capture and restore scripts get this same pattern (withSensitivePattern).
QString const& sensitiveNamePattern()
{
    static QString const kPattern = QStringLiteral(R"RE(pass|pwd|secret|token|recovery|mnemonic|seed|(?:^|[^a-z0-9])key|api.?key|private.?key|csrf|card|cvv|cvc|ssn|iban|totp|captcha|one.?time|(?:verif\w*|security|auth|sms|access).?code|(?:^|[^a-z0-9])(?:otp|pin|csc|mfa|2fa)|(?:otp|pin|csc|mfa|2fa)(?:[^a-z0-9]|$))RE");
    return kPattern;
}

QString withSensitivePattern(QString script)
{
    return script.replace(QStringLiteral("__RAVEL_SENSITIVE_RE__"), QStringLiteral("/%1/i").arg(sensitiveNamePattern()));
}

bool matchesSensitiveNameOrId(QString const& text)
{
    if (text.isEmpty())
        return false;
    static QRegularExpression const kSensitivePattern(sensitiveNamePattern(), QRegularExpression::CaseInsensitiveOption);
    return kSensitivePattern.match(text).hasMatch();
}

double finiteNonNegative(double v)
{
    return (std::isfinite(v) && v > 0.0) ? v : 0.0;
}

double clampRate(double v)
{
    // HTMLMediaElement accepts far more, but a resume point outside this range is noise.
    return (std::isfinite(v) && v >= 0.0625 && v <= 16.0) ? v : 1.0;
}

double clampVolume(double v)
{
    return (std::isfinite(v) && v >= 0.0 && v <= 1.0) ? v : 1.0;
}

bool matchesSensitiveAutocomplete(QString const& autocomplete)
{
    if (autocomplete.isEmpty())
        return false;
    QString const lower = autocomplete.toLower();
    return lower.contains(QStringLiteral("cc-"))
        || lower.contains(QStringLiteral("password"))
        || lower.contains(QStringLiteral("one-time-code"));
}

#ifdef RAVEL_MEDIA_WAKE_TEST_HOOK
QString& extraYouTubeHostForTesting()
{
    static QString s_host;
    return s_host;
}
#endif

}

#ifdef RAVEL_MEDIA_WAKE_TEST_HOOK
void DiscardSnapshot::setExtraYouTubeHostForTesting(QString const& host)
{
    extraYouTubeHostForTesting() = host.trimmed().toLower();
}
#endif

bool DiscardSnapshot::isSensitiveField(
    QString const& type,
    QString const& autocomplete,
    QString const& name,
    QString const& id)
{
    QString const lowerType = type.trimmed().toLower();
    if (lowerType == QStringLiteral("password")
        || lowerType == QStringLiteral("hidden")
        || lowerType == QStringLiteral("file")) {
        return true;
    }
    if (matchesSensitiveAutocomplete(autocomplete))
        return true;
    if (matchesSensitiveNameOrId(name) || matchesSensitiveNameOrId(id))
        return true;
    return false;
}

QString DiscardSnapshot::normalizeOriginAndPath(QString const& rawUrl)
{
    QUrl const u(rawUrl.trimmed());
    if (!u.isValid() || u.scheme().isEmpty())
        return {};
    QUrl norm;
    norm.setScheme(u.scheme().toLower());
    norm.setHost(u.host().toLower());
    if (u.port() >= 0)
        norm.setPort(u.port());
    QString path = u.path();
    if (path.isEmpty() && (norm.scheme() == QStringLiteral("http") || norm.scheme() == QStringLiteral("https")))
        path = QStringLiteral("/");
    norm.setPath(path);
    return norm.toString(QUrl::RemoveQuery | QUrl::RemoveFragment | QUrl::RemoveUserInfo);
}

bool DiscardSnapshot::matchesUrl(QString const& candidateUrl) const
{
    if (!valid || url.isEmpty())
        return false;
    QString const expected = normalizeOriginAndPath(url);
    QString const actual = normalizeOriginAndPath(candidateUrl);
    return !expected.isEmpty() && expected == actual;
}

DiscardSnapshot DiscardSnapshot::fromCapturedJson(QString const& rawJson, QString const& pageUrl)
{
    DiscardSnapshot snap;
    snap.url = pageUrl.trimmed();

    QByteArray utf8 = rawJson.toUtf8();
    auto wipe = qScopeGuard([&] { secureWipeByteArray(utf8); });
    if (utf8.isEmpty())
        return snap;

    QJsonParseError err {};
    QJsonDocument const doc = QJsonDocument::fromJson(utf8, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return snap;

    QJsonObject const obj = doc.object();
    double const sx = obj.value(QStringLiteral("scrollX")).toDouble(0.0);
    double const sy = obj.value(QStringLiteral("scrollY")).toDouble(0.0);
    snap.scrollX = (std::isfinite(sx) && sx >= 0.0) ? sx : 0.0;
    snap.scrollY = (std::isfinite(sy) && sy >= 0.0) ? sy : 0.0;
    snap.valid = true;

    QJsonArray const rawFields = obj.value(QStringLiteral("fields")).toArray();
    int estimatedBytes = 64; // Base envelope budget (scrollX, scrollY, wrapper)

    for (QJsonValue const& v : rawFields) {
        if (!v.isObject())
            continue;
        QJsonObject const fo = v.toObject();
        QString const tag = fo.value(QStringLiteral("tag")).toString().trimmed().toLower();
        if (tag != QStringLiteral("input")
            && tag != QStringLiteral("textarea")
            && tag != QStringLiteral("select")) {
            continue;
        }
        QString const type = fo.value(QStringLiteral("type")).toString().trimmed().toLower();
        QString const autocomplete = fo.value(QStringLiteral("autocomplete")).toString();
        QString const name = fo.value(QStringLiteral("name")).toString();
        QString const id = fo.value(QStringLiteral("id")).toString();

        if (isSensitiveField(type, autocomplete, name, id))
            continue;

        CapturedFormField entry;
        entry.tag = tag;
        entry.type = type;
        entry.id = id;
        entry.name = name;
        entry.formIndex = fo.value(QStringLiteral("formIndex")).toInt(-1);
        entry.fieldIndex = fo.value(QStringLiteral("fieldIndex")).toInt(-1);
        if (fo.contains(QStringLiteral("checked")) && fo.value(QStringLiteral("checked")).isBool()) {
            entry.hasChecked = true;
            entry.isChecked = fo.value(QStringLiteral("checked")).toBool(false);
        } else {
            entry.value = fo.value(QStringLiteral("value")).toString();
        }

        // Enforce strict <= 16 KiB serialized payload cap across all kept fields.
        QJsonObject sizeProbe;
        sizeProbe.insert(QStringLiteral("tag"), entry.tag);
        if (!entry.type.isEmpty())
            sizeProbe.insert(QStringLiteral("type"), entry.type);
        if (!entry.id.isEmpty())
            sizeProbe.insert(QStringLiteral("id"), entry.id);
        if (!entry.name.isEmpty())
            sizeProbe.insert(QStringLiteral("name"), entry.name);
        sizeProbe.insert(QStringLiteral("formIndex"), entry.formIndex);
        sizeProbe.insert(QStringLiteral("fieldIndex"), entry.fieldIndex);
        if (entry.hasChecked)
            sizeProbe.insert(QStringLiteral("checked"), entry.isChecked);
        else
            sizeProbe.insert(QStringLiteral("value"), entry.value);

        int const entryBytes = static_cast<int>(QJsonDocument(sizeProbe).toJson(QJsonDocument::Compact).size()) + 1;
        if (estimatedBytes + entryBytes > kMaxSerializedBytes)
            break;

        estimatedBytes += entryBytes;
        snap.fields.append(std::move(entry));
    }

    snap.filesPending = obj.value(QStringLiteral("filesPending")).toBool(false);

    QJsonArray const rawMedia = obj.value(QStringLiteral("media")).toArray();
    for (QJsonValue const& v : rawMedia) {
        if (snap.media.size() >= kMaxMedia)
            break;
        if (!v.isObject())
            continue;
        QJsonObject const mo = v.toObject();
        CapturedMedia m;
        m.tag = mo.value(QStringLiteral("tag")).toString().trimmed().toLower();
        if (m.tag != QStringLiteral("video") && m.tag != QStringLiteral("audio"))
            continue;
        m.index = mo.value(QStringLiteral("index")).toInt(-1);
        if (m.index < 0)
            continue;
        m.src = mo.value(QStringLiteral("src")).toString().left(kMaxMediaSrcChars);
        m.currentTime = finiteNonNegative(mo.value(QStringLiteral("time")).toDouble(0.0));
        m.duration = finiteNonNegative(mo.value(QStringLiteral("duration")).toDouble(0.0));
        m.paused = mo.value(QStringLiteral("paused")).toBool(true);
        m.playbackRate = clampRate(mo.value(QStringLiteral("rate")).toDouble(1.0));
        m.volume = clampVolume(mo.value(QStringLiteral("volume")).toDouble(1.0));
        m.muted = mo.value(QStringLiteral("muted")).toBool(false);
        snap.media.append(std::move(m));
    }

    return snap;
}

int DiscardSnapshot::primaryMediaIndex() const
{
    for (QString const& tag : { QStringLiteral("video"), QStringLiteral("audio") }) {
        for (int i = 0; i < media.size(); ++i) {
            if (media[i].tag == tag && media[i].currentTime >= kMinResumeSeconds)
                return i;
        }
    }
    return -1;
}

double DiscardSnapshot::primaryMediaSeconds() const
{
    int const i = primaryMediaIndex();
    return i >= 0 ? media[i].currentTime : -1.0;
}

bool DiscardSnapshot::hasResumePoint() const
{
    return valid && (scrollX > 0.0 || scrollY > 0.0 || primaryMediaSeconds() >= kMinResumeSeconds);
}

QJsonObject DiscardSnapshot::toResumeJson() const
{
    if (!hasResumePoint())
        return {};
    QJsonObject obj;
    obj.insert(QStringLiteral("v"), kSchemaVersion);
    obj.insert(QStringLiteral("scrollX"), std::round(scrollX));
    obj.insert(QStringLiteral("scrollY"), std::round(scrollY));
    QJsonArray arr;
    for (auto const& m : media) {
        if (m.currentTime < kMinResumeSeconds)
            continue;
        QJsonObject mo;
        mo.insert(QStringLiteral("tag"), m.tag);
        mo.insert(QStringLiteral("index"), m.index);
        mo.insert(QStringLiteral("time"), std::round(m.currentTime * 1000.0) / 1000.0);
        if (m.playbackRate != 1.0)
            mo.insert(QStringLiteral("rate"), m.playbackRate);
        if (m.volume != 1.0)
            mo.insert(QStringLiteral("volume"), m.volume);
        if (m.muted)
            mo.insert(QStringLiteral("muted"), true);
        arr.append(mo);
    }
    if (!arr.isEmpty())
        obj.insert(QStringLiteral("media"), arr);
    return obj;
}

DiscardSnapshot DiscardSnapshot::fromResumeJson(QJsonObject const& obj, QString const& pageUrl)
{
    DiscardSnapshot snap;
    snap.url = pageUrl.trimmed();
    if (obj.value(QStringLiteral("v")).toInt(-1) != kSchemaVersion || snap.url.isEmpty())
        return snap;
    snap.scrollX = finiteNonNegative(obj.value(QStringLiteral("scrollX")).toDouble(0.0));
    snap.scrollY = finiteNonNegative(obj.value(QStringLiteral("scrollY")).toDouble(0.0));
    for (QJsonValue const& v : obj.value(QStringLiteral("media")).toArray()) {
        if (snap.media.size() >= kMaxMedia)
            break;
        QJsonObject const mo = v.toObject();
        CapturedMedia m;
        m.tag = mo.value(QStringLiteral("tag")).toString();
        if (m.tag != QStringLiteral("video") && m.tag != QStringLiteral("audio"))
            continue;
        m.index = mo.value(QStringLiteral("index")).toInt(-1);
        if (m.index < 0)
            continue;
        m.currentTime = finiteNonNegative(mo.value(QStringLiteral("time")).toDouble(0.0));
        m.playbackRate = clampRate(mo.value(QStringLiteral("rate")).toDouble(1.0));
        m.volume = clampVolume(mo.value(QStringLiteral("volume")).toDouble(1.0));
        m.muted = mo.value(QStringLiteral("muted")).toBool(false);
        snap.media.append(std::move(m));
    }
    snap.valid = true;
    snap.fromDisk = true;
    if (!snap.hasResumePoint())
        snap.valid = false;
    return snap;
}

QString DiscardSnapshot::urlWithResumeTime(QString const& rawUrl, double seconds)
{
    if (!std::isfinite(seconds) || seconds < kMinResumeSeconds)
        return rawUrl;
    QUrl url(rawUrl.trimmed());
    if (!url.isValid())
        return rawUrl;
    QString const scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("https") && scheme != QStringLiteral("http"))
        return rawUrl;
    QString host = url.host().toLower();
    if (host.startsWith(QStringLiteral("www.")))
        host = host.mid(4);
    else if (host.startsWith(QStringLiteral("m.")))
        host = host.mid(2);
    QString const path = url.path();
    qint64 const whole = static_cast<qint64>(std::floor(seconds));

    auto withQueryItem = [&](QString const& key, QString const& value, QStringList const& alsoDrop) {
        QUrlQuery query(url);
        query.removeAllQueryItems(key);
        for (QString const& drop : alsoDrop)
            query.removeAllQueryItems(drop);
        query.addQueryItem(key, value);
        url.setQuery(query);
        return url.toString(QUrl::FullyEncoded);
    };

    // YouTube: watch?v=ID&t=83s, youtu.be/ID?t=83 (the site's own share links).
#ifdef RAVEL_MEDIA_WAKE_TEST_HOOK
    QString const& testYtHost = extraYouTubeHostForTesting();
    bool const matchesTestYtHost = !testYtHost.isEmpty() && host == testYtHost;
#else
    bool const matchesTestYtHost = false;
#endif
    if ((host == QStringLiteral("youtube.com") || host == QStringLiteral("music.youtube.com") || matchesTestYtHost)
        && path == QStringLiteral("/watch") && QUrlQuery(url).hasQueryItem(QStringLiteral("v"))) {
        return withQueryItem(QStringLiteral("t"), QStringLiteral("%1s").arg(whole), { QStringLiteral("start"), QStringLiteral("time_continue") });
    }
    if (host == QStringLiteral("youtu.be") && path.size() > 1)
        return withQueryItem(QStringLiteral("t"), QString::number(whole), { QStringLiteral("start") });

    // Vimeo: vimeo.com/123456 and player.vimeo.com/video/123456 take #t=83s.
    static QRegularExpression const kVimeoPath(QStringLiteral("^/(?:video/)?\\d+(?:/[^/]*)?/?$"));
    if ((host == QStringLiteral("vimeo.com") || host == QStringLiteral("player.vimeo.com")) && kVimeoPath.match(path).hasMatch()) {
        url.setFragment(QStringLiteral("t=%1s").arg(whole));
        return url.toString(QUrl::FullyEncoded);
    }

    // Twitch VODs: twitch.tv/videos/123456?t=1h2m3s (live channels have no position).
    static QRegularExpression const kTwitchPath(QStringLiteral("^/videos/\\d+/?$"));
    if (host == QStringLiteral("twitch.tv") && kTwitchPath.match(path).hasMatch()) {
        qint64 const h = whole / 3600;
        qint64 const m = (whole % 3600) / 60;
        qint64 const s = whole % 60;
        QString hms;
        if (h > 0)
            hms += QStringLiteral("%1h").arg(h);
        if (h > 0 || m > 0)
            hms += QStringLiteral("%1m").arg(m);
        hms += QStringLiteral("%1s").arg(s);
        return withQueryItem(QStringLiteral("t"), hms, {});
    }
    return rawUrl;
}

QString DiscardSnapshot::resumeUrl() const
{
    return urlWithResumeTime(url, primaryMediaSeconds());
}

QString DiscardSnapshot::buildCaptureScript()
{
    return withSensitivePattern(QStringLiteral(
        "(() => {" RAVEL_SAFE_DOM_JS
        "  try {"
        "    const sensitiveRe = __RAVEL_SENSITIVE_RE__;"
        // Each part is guarded on its own, so a page that trips one part still keeps the others.
        "    let sx = 0, sy = 0;"
        "    try {"
        "      sx = Math.max(0, Number(window.scrollX || __S.get(document,'documentElement').scrollLeft || 0) || 0);"
        "      sy = Math.max(0, Number(window.scrollY || __S.get(document,'documentElement').scrollTop || 0) || 0);"
        "    } catch (_) {}"
        // Files chosen or dropped into a file input (top document and same-origin frames): an
        // upload that hasn't been sent, which an unload would lose.
        "    let filesPending = false;"
        "    try {"
        "    const docs = [document];"
        "    for (const fr of __S.call(document,'querySelectorAll','iframe, frame')) {"
        "      try { if (__S.get(fr,'contentDocument')) docs.push(__S.get(fr,'contentDocument')); } catch (_) {}"
        "    }"
        "    for (const d of docs) {"
        "      for (const inp of __S.call(d,'querySelectorAll','input[type=file]')) {"
        "        if (__S.get(inp,'files') && __S.get(inp,'files').length > 0) { filesPending = true; break; }"
        "      }"
        "      if (filesPending) break;"
        "    }"
        "    } catch (_) {}"
        // Where each video and audio element of the top document was.
        "    const media = [];"
        "    try {"
        "    const mediaEls = __S.call(document,'querySelectorAll','video, audio');"
        "    for (let i = 0; i < mediaEls.length && media.length < 16; ++i) {"
        "      try {"
        "      const m = mediaEls[i];"
        "      const d = Number(m.duration);"
        "      media.push({"
        "        tag: String(m.tagName || '').toLowerCase(),"
        "        index: i,"
        "        src: String(m.currentSrc || m.src || '').slice(0, 2048),"
        "        time: Number(m.currentTime) || 0,"
        "        duration: isFinite(d) ? d : 0,"
        "        paused: Boolean(m.paused),"
        "        rate: Number(m.playbackRate) || 1,"
        "        volume: Number(m.volume),"
        "        muted: Boolean(m.muted)"
        "      });"
        "      } catch (_) {}"
        "    }"
        "    } catch (_) {}"
        "    const fields = [];"
        "    try {"
        "    const forms = Array.from(__S.get(document,'forms') || []);"
        "    const nodes = __S.call(document,'querySelectorAll','input, textarea, select');"
        "    let budget = 64;"
        "    for (let i = 0; i < nodes.length; ++i) {"
        "      const el = nodes[i];"
        "      const tag = (__S.get(el,'tagName') || '').toLowerCase();"
        "      const type = tag === 'input' ? String(__S.get(el,'type') || 'text').toLowerCase() : '';"
        "      if (__S.state.sensitive.has(el) || type === 'password' || type === 'hidden' || type === 'file' || type === 'submit' || type === 'button' || type === 'reset' || type === 'image') continue;"
        "      const ac = String(__S.call(el,'getAttribute','autocomplete') || '').toLowerCase();"
        "      if (ac.includes('cc-') || ac.includes('password') || ac.includes('one-time-code')) continue;"
        "      const name = String(__S.get(el,'name') || '');"
        "      const id = String(__S.get(el,'id') || '');"
        "      if (sensitiveRe.test(name) || sensitiveRe.test(id) || sensitiveRe.test(__S.call(el,'getAttribute','aria-label') || '') || sensitiveRe.test(__S.get(el,'placeholder') || '')) continue;"
        // A short numeric box is almost always a one-time code or a PIN, whatever its name.
        "      if (tag === 'input' && String(__S.call(el,'getAttribute','inputmode') || '').toLowerCase() === 'numeric' && __S.get(el,'maxLength') > 0 && __S.get(el,'maxLength') <= 8) continue;"
        "      const item = {"
        "        tag: tag,"
        "        type: type,"
        "        id: id,"
        "        name: name,"
        "        autocomplete: ac,"
        "        formIndex: __S.get(el,'form') ? forms.indexOf(__S.get(el,'form')) : -1,"
        "        fieldIndex: i"
        "      };"
        "      if (tag === 'input' && (type === 'checkbox' || type === 'radio')) {"
        "        item.checked = Boolean(__S.get(el,'checked'));"
        "      } else {"
        "        const val = String(__S.get(el,'value') || '');"
        "        if (val.length === 0) continue;"
        "        item.value = val;"
        "      }"
        "      const serialized = JSON.stringify(item);"
        "      if (budget + serialized.length + 1 > 16384) break;"
        "      budget += serialized.length + 1;"
        "      fields.push(item);"
        "    }"
        "    } catch (_) {}"
        "    return JSON.stringify({ v: 2, scrollX: sx, scrollY: sy, fields: fields, media: media, filesPending: filesPending });"
        "  } catch (_) {"
        "    return JSON.stringify({ v: 2, scrollX: 0, scrollY: 0, fields: [], media: [], filesPending: false });"
        "  }"
        "})()"));
}

QString DiscardSnapshot::buildEarlyMediaGuardScript(DiscardSnapshot const& snapshot, bool allowAutoResumePlaying)
{
    if (!snapshot.valid || snapshot.media.isEmpty())
        return {};

    int const primaryIdx = snapshot.primaryMediaIndex();
    if (primaryIdx < 0)
        return {};

    // Only allow playback before loadFinished when RAV-30 Play woke the tab or when the user
    // brought a playing tab on screen themselves (background/agent wakes stay paused).
    CapturedMedia const& primary = snapshot.media.at(primaryIdx);
    bool const primaryWantPlay = snapshot.resumePlayback
        || (allowAutoResumePlaying && !snapshot.fromDisk && !primary.paused);

    QJsonObject cfg;
    cfg.insert(QStringLiteral("blockAutoplay"), !primaryWantPlay);
    cfg.insert(QStringLiteral("tag"), primary.tag);
    cfg.insert(QStringLiteral("index"), primary.index);
    cfg.insert(QStringLiteral("src"), primary.src);
    cfg.insert(QStringLiteral("muted"), primary.muted);
    QString const cfgLiteral = QString::fromUtf8(QJsonDocument(cfg).toJson(QJsonDocument::Compact));

    return QStringLiteral(
               "((cfg) => {" RAVEL_SAFE_DOM_JS
               "  try {"
               "    if (window.__ravelEarlyMediaGuardInstalled) return;"
               "    window.__ravelEarlyMediaGuardInstalled = true;"
               "    const markActed = () => {"
               "      try { window.__ravelRestoreUserActed = true; } catch (_) {}"
               "      if (typeof window.__ravelReleaseMediaGuard === 'function') window.__ravelReleaseMediaGuard();"
               "    };"
               "    for (const t of ['pointerdown', 'keydown', 'touchstart'])"
               "      window.addEventListener(t, markActed, { capture: true, once: true, passive: true });"
               "    if (!cfg.blockAutoplay) return;"
               "    const until = performance.now() + 20000;"
               "    let released = false;"
               "    const isBlobLike = (s) => !s || /^(blob|mediastream|data):/i.test(s);"
               "    const srcOf = (el) => {"
               "      if (!el) return '';"
               "      if (el.currentSrc || el.src) return String(el.currentSrc || el.src);"
               "      const s = el.querySelector ? el.querySelector('source[src]') : null;"
               "      return s ? String(s.src) : '';"
               "    };"
               "    const findPrimary = () => {"
               "      const els = Array.from(__S.call(document,'querySelectorAll','video, audio'));"
               "      if (cfg.src && !isBlobLike(cfg.src)) {"
               "        const bySrc = els.find((e) => srcOf(e) === cfg.src);"
               "        if (bySrc) return bySrc;"
               "      }"
               "      const cand = els[cfg.index];"
               "      if (!cand || String(__S.get(cand,'tagName') || '').toLowerCase() !== cfg.tag) return null;"
               "      const s = srcOf(cand);"
               "      return (!cfg.src || isBlobLike(cfg.src) || isBlobLike(s) || s === cfg.src) ? cand : null;"
               "    };"
               "    const isPrimary = (el) => {"
               "      if (!el) return false;"
               "      if (window.__ravelPrimaryMedia && window.__ravelPrimaryMedia.isConnected)"
               "        return el === window.__ravelPrimaryMedia;"
               "      const p = findPrimary();"
               "      return p !== null && p === el;"
               "    };"
               "    const proto = typeof HTMLMediaElement !== 'undefined' ? HTMLMediaElement.prototype : null;"
               "    const origPlay = proto ? proto.play : null;"
               "    const stripAutoplay = (root) => {"
               "      if (!root) return;"
               "      try {"
               "        if (root.tagName === 'VIDEO' || root.tagName === 'AUDIO') {"
               "          root.autoplay = false; root.removeAttribute('autoplay');"
               "        } else if (root.querySelectorAll) {"
               "          for (const el of __S.call(root,'querySelectorAll','video, audio')) {"
               "            el.autoplay = false; el.removeAttribute('autoplay');"
               "          }"
               "        }"
               "      } catch (_) {}"
               "    };"
               "    stripAutoplay(document);"
               "    let mo = null;"
               "    if (typeof MutationObserver !== 'undefined') {"
               "      mo = new MutationObserver((muts) => {"
               "        if (released || window.__ravelRestoreUserActed || window.__ravelPlayAllowed) return;"
               "        for (const m of muts) {"
               "          for (const n of m.addedNodes) { if (n && n.nodeType === 1) stripAutoplay(n); }"
               "        }"
               "      });"
               "      try { mo.observe(__S.get(document,'documentElement') || document, { childList: true, subtree: true }); } catch (_) {}"
               "    }"
               "    const onCapturePlay = (e) => {"
               "      if (released || window.__ravelRestoreUserActed || window.__ravelPlayAllowed || performance.now() >= until) return;"
               "      const el = e && e.target;"
               "      if (el && (__S.get(el,'tagName') === 'VIDEO' || __S.get(el,'tagName') === 'AUDIO')) { try { el.pause(); } catch (_) {} }"
               "    };"
               "    document.addEventListener('play', onCapturePlay, true);"
               "    let guardedPlay = null;"
               "    const release = () => {"
               "      if (released) return;"
               "      released = true;"
               "      if (proto && guardedPlay && proto.play === guardedPlay) proto.play = origPlay;"
               "      if (mo) { try { mo.disconnect(); } catch (_) {} mo = null; }"
               "      document.removeEventListener('play', onCapturePlay, true);"
               "    };"
               "    window.__ravelReleaseMediaGuard = release;"
               "    if (proto && typeof origPlay === 'function') {"
               "      guardedPlay = function (...args) {"
               "        if (!released && !window.__ravelRestoreUserActed && !window.__ravelPlayAllowed && performance.now() < until) {"
               "          try {"
               "            this.autoplay = false;"
               "            this.removeAttribute('autoplay');"
               "            if (isPrimary(this) && this.muted !== Boolean(cfg.muted)) this.muted = Boolean(cfg.muted);"
               "          } catch (_) {}"
               "          return Promise.reject(new DOMException('Playback paused on tab restore', 'NotAllowedError'));"
               "        }"
               "        release();"
               "        return origPlay.apply(this, args);"
               "      };"
               "      proto.play = guardedPlay;"
               "    }"
               "    setTimeout(release, 20500);"
               "  } catch (_) {}"
               "})(")
        + cfgLiteral + QStringLiteral(")");
}

QString DiscardSnapshot::buildRestoreScript(
    DiscardSnapshot const& snapshot,
    bool userAlreadyActed,
    bool allowAutoResumePlaying)
{
    QJsonObject payload;
    payload.insert(QStringLiteral("scrollX"), snapshot.scrollX);
    payload.insert(QStringLiteral("scrollY"), snapshot.scrollY);
    payload.insert(QStringLiteral("timeInUrl"), snapshot.resumeUrl() != snapshot.url);
    if (userAlreadyActed)
        payload.insert(QStringLiteral("mediaUserActed"), true);

    QJsonArray arr;
    for (auto const& f : snapshot.fields) {
        if (isSensitiveField(f.type, QString(), f.name, f.id))
            continue;
        QJsonObject obj;
        obj.insert(QStringLiteral("tag"), f.tag);
        obj.insert(QStringLiteral("type"), f.type);
        obj.insert(QStringLiteral("id"), f.id);
        obj.insert(QStringLiteral("name"), f.name);
        obj.insert(QStringLiteral("formIndex"), f.formIndex);
        obj.insert(QStringLiteral("fieldIndex"), f.fieldIndex);
        if (f.hasChecked)
            obj.insert(QStringLiteral("checked"), f.isChecked);
        else
            obj.insert(QStringLiteral("value"), f.value);
        arr.append(obj);
    }
    payload.insert(QStringLiteral("fields"), arr);

    QJsonArray mediaArr;
    int const primaryIdx = snapshot.primaryMediaIndex();
    int const playIndex = snapshot.resumePlayback ? primaryIdx : -1;
    int playSlot = -1;
    for (int i = 0; i < snapshot.media.size(); ++i) {
        auto const& m = snapshot.media[i];
        if (m.currentTime < kMinResumeSeconds)
            continue;
        if (i == playIndex)
            playSlot = mediaArr.size();
        QJsonObject mo;
        mo.insert(QStringLiteral("tag"), m.tag);
        mo.insert(QStringLiteral("index"), m.index);
        mo.insert(QStringLiteral("src"), m.src);
        mo.insert(QStringLiteral("time"), m.currentTime);
        mo.insert(QStringLiteral("rate"), m.playbackRate);
        mo.insert(QStringLiteral("volume"), m.volume);
        mo.insert(QStringLiteral("muted"), m.muted);
        if (i == primaryIdx)
            mo.insert(QStringLiteral("isPrimary"), true);
        if (allowAutoResumePlaying && !snapshot.fromDisk && !m.paused)
            mo.insert(QStringLiteral("wasPlaying"), true);
        mediaArr.append(mo);
    }
    payload.insert(QStringLiteral("media"), mediaArr);
    if (snapshot.resumePlayback) {
        QJsonObject play;
        play.insert(QStringLiteral("seq"), static_cast<double>(snapshot.resumePlaybackSeq));
        play.insert(QStringLiteral("slot"), playSlot);
        payload.insert(QStringLiteral("play"), play);
    }

    QString const jsonLiteral = QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Compact));
    return withSensitivePattern(QStringLiteral(
               "((snap) => {" RAVEL_SAFE_DOM_JS
               "  try {"
               // Keep post-restore userActed strictly separate from pre-load mediaUserActed: a click
               // or keypress while the page is still loading may allow media playback, but must NEVER
               // disable the form-submit guard for restored fields (POST rule).
               "    let userActed = false;"
               "    let mediaUserActed = Boolean(snap.mediaUserActed || window.__ravelRestoreUserActed);"
               "    const markActed = () => {"
               "      userActed = true;"
               "      mediaUserActed = true;"
               "      try { window.__ravelRestoreUserActed = true; } catch (_) {}"
               "      if (typeof window.__ravelReleaseMediaGuard === 'function') window.__ravelReleaseMediaGuard();"
               "    };"
               "    const markScrollActed = () => { userActed = true; };"
               "    for (const t of ['pointerdown', 'keydown', 'touchstart'])"
               "      window.addEventListener(t, markActed, { capture: true, once: true, passive: true });"
               "    window.addEventListener('wheel', markScrollActed, { capture: true, once: true, passive: true });"
               "    const sensitiveRe = __RAVEL_SENSITIVE_RE__;"
               // Restoring a field must never send its form (a <select onchange="this.form.submit()">
               // would post again): while restoring fields and for 1 s after unless the user acts
               // post-restore, form submission is held.
               "    let restoringFields = false;"
               "    let submitGuardOn = false;"
               "    const armSubmitGuard = () => {"
               "      submitGuardOn = true;"
               "      const until = Date.now() + 1000;"
               "      const held = () => restoringFields || (!userActed && Date.now() < until);"
               "      const proto = HTMLFormElement.prototype;"
               "      const origSubmit = proto.submit;"
               "      const origRequestSubmit = proto.requestSubmit;"
               "      const guardedSubmit = function (...a) { if (held()) return; return origSubmit.apply(this, a); };"
               "      const guardedRequestSubmit = function (...a) { if (held()) return; return origRequestSubmit.apply(this, a); };"
               "      proto.submit = guardedSubmit;"
               "      if (origRequestSubmit) proto.requestSubmit = guardedRequestSubmit;"
               "      const onSubmit = (e) => { if (held()) { e.preventDefault(); e.stopImmediatePropagation(); } };"
               "      window.addEventListener('submit', onSubmit, true);"
               "      setTimeout(() => {"
               "        if (proto.submit === guardedSubmit) proto.submit = origSubmit;"
               "        if (origRequestSubmit && proto.requestSubmit === guardedRequestSubmit) proto.requestSubmit = origRequestSubmit;"
               "        window.removeEventListener('submit', onSubmit, true);"
               "      }, 1100);"
               "    };"
               "    const nodes = __S.call(document,'querySelectorAll','input, textarea, select');"
               "    const forms = Array.from(__S.get(document,'forms') || []);"
               "    restoringFields = true;"
               "    try {"
               "    for (const f of (snap.fields || [])) {"
               "      let el = null;"
               "      if (f.id) el = __S.byId(document,f.id);"
               "      if (!el && f.name) {"
               "        const root = (f.formIndex >= 0 && forms[f.formIndex]) ? forms[f.formIndex] : document;"
               "        const candidates = __S.call(root,'querySelectorAll',f.tag);"
               "        for (const c of candidates) {"
               "          if (__S.get(c,'name') === f.name && (f.tag !== 'input' || String(__S.get(c,'type') || 'text').toLowerCase() === f.type)) {"
               "            el = c; break;"
               "          }"
               "        }"
               "      }"
               "      if (!el && f.fieldIndex >= 0 && f.fieldIndex < nodes.length) {"
               "        const cand = nodes[f.fieldIndex];"
               "        if ((__S.get(cand,'tagName') || '').toLowerCase() === f.tag) el = cand;"
               "      }"
               "      if (!el) continue;"
               "      const curTag = (__S.get(el,'tagName') || '').toLowerCase();"
               "      const curType = curTag === 'input' ? String(__S.get(el,'type') || 'text').toLowerCase() : '';"
               "      if (curTag !== f.tag || curType !== f.type || curType === 'password' || curType === 'hidden' || curType === 'file') continue;"
               "      const ac = String(__S.call(el,'getAttribute','autocomplete') || '').toLowerCase();"
               "      if (ac.includes('cc-') || ac.includes('password') || ac.includes('one-time-code')) continue;"
               "      if (sensitiveRe.test(String(__S.get(el,'name') || '')) || sensitiveRe.test(String(__S.get(el,'id') || ''))) continue;"
               "      if (curTag === 'input' && String(__S.call(el,'getAttribute','inputmode') || '').toLowerCase() === 'numeric' && __S.get(el,'maxLength') > 0 && __S.get(el,'maxLength') <= 8) continue;"
               // Only a value that really changes is written and announced.
               "      let changed = false;"
               "      if (typeof f.checked === 'boolean' && (curType === 'checkbox' || curType === 'radio')) {"
               "        if (__S.get(el,'checked') !== f.checked) { __S.set(el,'checked',f.checked); changed = true; }"
               "      } else if (typeof f.value === 'string') {"
               "        if (__S.get(el,'value') !== f.value) { __S.set(el,'value',f.value); changed = true; }"
               "      }"
               "      if (!changed) continue;"
               "      if (!submitGuardOn) armSubmitGuard();"
               "      __S.call(el,'dispatchEvent',new Event('input', { bubbles: true }));"
               "      __S.call(el,'dispatchEvent',new Event('change', { bubbles: true }));"
               "    }"
               "    } finally { restoringFields = false; }"
               // Scroll: now, and again while the page is still laying out, until the user acts.
               "    const wantScroll = snap.scrollX > 0 || snap.scrollY > 0;"
               "    const applyScroll = () => { if (wantScroll) window.scrollTo(snap.scrollX, snap.scrollY); };"
               "    applyScroll();"
               "    for (const ms of [150, 400, 900]) {"
               "      setTimeout(() => {"
               "        if (userActed || !wantScroll) return;"
               "        if (Math.abs((window.scrollY || 0) - snap.scrollY) > 2 || Math.abs((window.scrollX || 0) - snap.scrollX) > 2) applyScroll();"
               "      }, ms);"
               "    }"
               // Media: back to where it was, resuming playback only when allowed (user brought a
               // playing tab on screen, or RAV-30 Play woke the tab via snap.play). Elements a player
               // script adds later are picked up for 20 s. A page that tries to autoplay a paused
               // video is kept paused for 15 s unless the user acts or presses Play in Ravel's controls.
               "    const media = snap.media || [];"
               "    const playReq = (snap.play && typeof snap.play === 'object') ? snap.play : null;"
               "    const playSlot = playReq && typeof playReq.slot === 'number' ? playReq.slot : -1;"
               "    const timeInUrl = Boolean(snap.timeInUrl);"
               "    const report = (state, t) => { try { Object.defineProperty(window, '__ravelPlayResult', { value: { seq: playReq ? playReq.seq : 0, state: state, at: typeof t === 'number' ? t : null }, writable: true, configurable: true, enumerable: false }); } catch (_) {} };"
               "    if (playReq) report(playSlot >= 0 ? 'pending' : 'no-media');"
               "    if (media.length > 0) {"
               "      const isBlobLike = (s) => !s || /^(blob|mediastream|data):/i.test(s);"
               "      const srcOf = (el) => {"
               "        if (el.currentSrc || el.src) return String(el.currentSrc || el.src);"
               "        const s = el.querySelector ? el.querySelector('source[src]') : null;"
               "        return s ? String(s.src) : '';"
               "      };"
               "      const used = new WeakSet();"
               "      const pick = (m, els) => {"
               "        if (m.src && !isBlobLike(m.src)) {"
               "          const bySrc = els.find((e) => !used.has(e) && srcOf(e) === m.src);"
               "          if (bySrc) return bySrc;"
               "        }"
               "        const cand = els[m.index];"
               "        if (!cand || used.has(cand) || String(__S.get(cand,'tagName') || '').toLowerCase() !== m.tag) return null;"
               "        const s = srcOf(cand);"
               "        return (!m.src || isBlobLike(m.src) || isBlobLike(s) || s === m.src) ? cand : null;"
               "      };"
               "      const apply = (el, m, wantPlay, reportPlay) => {"
               "        const until = performance.now() + 15000;"
               "        let playStarted = false;"
               "        if (wantPlay && typeof window.__ravelReleaseMediaGuard === 'function') window.__ravelReleaseMediaGuard();"
               "        if (!wantPlay) {"
               "          el.addEventListener('play', () => {"
               "            if (mediaUserActed || window.__ravelPlayAllowed || performance.now() >= until) return;"
               "            try { el.pause(); } catch (_) {}"
               "          });"
               "        }"
               "        const startPlay = () => {"
               "          if (!wantPlay || playStarted || window.__ravelPlayCancelled) return;"
               "          playStarted = true;"
               "          if (!el.paused) {"
               "            if (reportPlay) report('playing', Number(el.currentTime));"
               "            return;"
               "          }"
               "          let p = null;"
               "          try { p = el.play(); } catch (e) { if (reportPlay) report('error'); return; }"
               "          if (p && typeof p.then === 'function')"
               "            p.then(() => { if (reportPlay) report('playing', Number(el.currentTime)); }, (e) => { if (reportPlay) report(e && e.name === 'NotAllowedError' ? 'refused' : 'error'); });"
               "          else if (reportPlay) report('playing', Number(el.currentTime));"
               "        };"
               "        const isNearTarget = (cur, target) => {"
               "          if (timeInUrl) {"
               "            const hi = (wantPlay && !el.paused) ? (target + 5.0) : (target + 1.5);"
               "            return cur >= Math.max(0.5, target - 1.5) && cur <= hi;"
               "          }"
               "          if (wantPlay && !el.paused)"
               "            return cur >= Math.max(0.5, target - 1.0) && cur <= target + 5.0;"
               "          return Math.abs(cur - target) <= 0.5;"
               "        };"
               "        const seek = () => {"
               "          if (!wantPlay && !mediaUserActed && !window.__ravelPlayAllowed) {"
               "            if (!el.paused) { try { el.pause(); } catch (_) {} }"
               "          }"
               "          try { if (el.playbackRate !== (m.rate || 1)) el.playbackRate = m.rate || 1; } catch (_) {}"
               "          try { if (typeof m.volume === 'number' && Math.abs(el.volume - m.volume) > 0.005) el.volume = m.volume; } catch (_) {}"
               "          try { if (!mediaUserActed && el.muted !== Boolean(m.muted)) el.muted = Boolean(m.muted); } catch (_) {}"
               "          if (el.readyState < 1) return;"
               "          let target = m.time;"
               "          const dur = Number(el.duration);"
               "          if (isFinite(dur) && dur > 0) target = Math.min(target, Math.max(0, dur - 0.25));"
               "          const cur = Number(el.currentTime) || 0;"
               "          if (!mediaUserActed && !isNearTarget(cur, target)) {"
               "            try { el.currentTime = target; } catch (_) {}"
               "          }"
               "          if (wantPlay) startPlay();"
               "        };"
               "        seek();"
               "        if (el.readyState < 1) el.addEventListener('loadedmetadata', seek, { once: true });"
               "        el.addEventListener('canplay', () => {"
               "          if (mediaUserActed || performance.now() >= until) return;"
               "          const cur = Number(el.currentTime) || 0;"
               "          const tooEarly = cur < Math.max(0.5, m.time - 2.0);"
               "          const driftedWhilePaused = !wantPlay && Math.abs(cur - m.time) > 2.0;"
               "          if (tooEarly || driftedWhilePaused) seek();"
               "        }, { once: true });"
               "      };"
               "      const done = new Set();"
               "      const tryAll = () => {"
               "        const els = Array.from(__S.call(document,'querySelectorAll','video, audio'));"
               "        for (let i = 0; i < media.length; ++i) {"
               "          if (done.has(i)) continue;"
               "          const el = pick(media[i], els);"
               "          if (!el) continue;"
               "          used.add(el);"
               "          done.add(i);"
               "          if (media[i].isPrimary) { try { Object.defineProperty(window, '__ravelPrimaryMedia', { value: el, writable: true, configurable: true, enumerable: false }); } catch (_) {} }"
               "          const wantPlay = (i === playSlot) || (Boolean(media[i].wasPlaying) && !mediaUserActed);"
               "          apply(el, media[i], wantPlay, i === playSlot);"
               "        }"
               "        return done.size === media.length;"
               "      };"
               "      if (!tryAll()) {"
               "        const started = performance.now();"
               "        const timer = setInterval(() => {"
               "          if (tryAll()) { clearInterval(timer); return; }"
               "          if (performance.now() - started > 20000) {"
               "            clearInterval(timer);"
               "            if (playSlot >= 0 && !done.has(playSlot)) report('no-media');"
               "          }"
               "        }, 100);"
               "      }"
               "    }"
               "  } catch (_) {}"
               "})("))
        + jsonLiteral + QStringLiteral(")");
}

}

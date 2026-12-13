#include "lifecycle/DiscardSnapshot.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUrl>

#include <cmath>

namespace Ravel {

namespace {

bool matchesSensitiveNameOrId(QString const& text)
{
    if (text.isEmpty())
        return false;
    static QRegularExpression const kSensitivePattern(
        QStringLiteral("pass|pwd|secret|token|csrf|card|cvv|ssn"),
        QRegularExpression::CaseInsensitiveOption);
    return kSensitivePattern.match(text).hasMatch();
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

}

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

    QByteArray const utf8 = rawJson.toUtf8();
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

    return snap;
}

QString DiscardSnapshot::buildCaptureScript()
{
    return QStringLiteral(
        "(() => {"
        "  try {"
        "    const sensitiveRe = /pass|pwd|secret|token|csrf|card|cvv|ssn/i;"
        "    const sx = Math.max(0, Number(window.scrollX || document.documentElement.scrollLeft || 0) || 0);"
        "    const sy = Math.max(0, Number(window.scrollY || document.documentElement.scrollTop || 0) || 0);"
        "    const forms = Array.from(document.forms || []);"
        "    const nodes = document.querySelectorAll('input, textarea, select');"
        "    const fields = [];"
        "    let budget = 64;"
        "    for (let i = 0; i < nodes.length; ++i) {"
        "      const el = nodes[i];"
        "      const tag = (el.tagName || '').toLowerCase();"
        "      const type = tag === 'input' ? String(el.type || 'text').toLowerCase() : '';"
        "      if (type === 'password' || type === 'hidden' || type === 'file' || type === 'submit' || type === 'button' || type === 'reset' || type === 'image') continue;"
        "      const ac = String(el.getAttribute('autocomplete') || '').toLowerCase();"
        "      if (ac.includes('cc-') || ac.includes('password') || ac.includes('one-time-code')) continue;"
        "      const name = String(el.name || '');"
        "      const id = String(el.id || '');"
        "      if (sensitiveRe.test(name) || sensitiveRe.test(id)) continue;"
        "      const item = {"
        "        tag: tag,"
        "        type: type,"
        "        id: id,"
        "        name: name,"
        "        autocomplete: ac,"
        "        formIndex: el.form ? forms.indexOf(el.form) : -1,"
        "        fieldIndex: i"
        "      };"
        "      if (tag === 'input' && (type === 'checkbox' || type === 'radio')) {"
        "        item.checked = Boolean(el.checked);"
        "      } else {"
        "        const val = String(el.value || '');"
        "        if (val.length === 0) continue;"
        "        item.value = val;"
        "      }"
        "      const serialized = JSON.stringify(item);"
        "      if (budget + serialized.length + 1 > 16384) break;"
        "      budget += serialized.length + 1;"
        "      fields.push(item);"
        "    }"
        "    return JSON.stringify({ scrollX: sx, scrollY: sy, fields: fields });"
        "  } catch (_) {"
        "    return JSON.stringify({ scrollX: 0, scrollY: 0, fields: [] });"
        "  }"
        "})()");
}

QString DiscardSnapshot::buildRestoreScript(DiscardSnapshot const& snapshot)
{
    QJsonObject payload;
    payload.insert(QStringLiteral("scrollX"), snapshot.scrollX);
    payload.insert(QStringLiteral("scrollY"), snapshot.scrollY);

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

    QString const jsonLiteral = QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Compact));
    return QStringLiteral(
               "((snap) => {"
               "  try {"
               "    const sensitiveRe = /pass|pwd|secret|token|csrf|card|cvv|ssn/i;"
               "    const nodes = document.querySelectorAll('input, textarea, select');"
               "    const forms = Array.from(document.forms || []);"
               "    for (const f of (snap.fields || [])) {"
               "      let el = null;"
               "      if (f.id) el = document.getElementById(f.id);"
               "      if (!el && f.name) {"
               "        const root = (f.formIndex >= 0 && forms[f.formIndex]) ? forms[f.formIndex] : document;"
               "        const candidates = root.querySelectorAll(f.tag);"
               "        for (const c of candidates) {"
               "          if (c.name === f.name && (f.tag !== 'input' || String(c.type || 'text').toLowerCase() === f.type)) {"
               "            el = c; break;"
               "          }"
               "        }"
               "      }"
               "      if (!el && f.fieldIndex >= 0 && f.fieldIndex < nodes.length) {"
               "        const cand = nodes[f.fieldIndex];"
               "        if ((cand.tagName || '').toLowerCase() === f.tag) el = cand;"
               "      }"
               "      if (!el) continue;"
               "      const curTag = (el.tagName || '').toLowerCase();"
               "      const curType = curTag === 'input' ? String(el.type || 'text').toLowerCase() : '';"
               "      if (curType === 'password' || curType === 'hidden' || curType === 'file') continue;"
               "      const ac = String(el.getAttribute('autocomplete') || '').toLowerCase();"
               "      if (ac.includes('cc-') || ac.includes('password') || ac.includes('one-time-code')) continue;"
               "      if (sensitiveRe.test(String(el.name || '')) || sensitiveRe.test(String(el.id || ''))) continue;"
               "      if (typeof f.checked === 'boolean' && (curType === 'checkbox' || curType === 'radio')) {"
               "        el.checked = f.checked;"
               "      } else if (typeof f.value === 'string') {"
               "        el.value = f.value;"
               "      }"
               "      el.dispatchEvent(new Event('input', { bubbles: true }));"
               "      el.dispatchEvent(new Event('change', { bubbles: true }));"
               "    }"
               "    const applyScroll = () => {"
               "      if (snap.scrollX > 0 || snap.scrollY > 0) window.scrollTo(snap.scrollX, snap.scrollY);"
               "    };"
               "    const initialHeight = document.documentElement ? document.documentElement.scrollHeight : 0;"
               "    applyScroll();"
               "    setTimeout(() => {"
               "      const laterHeight = document.documentElement ? document.documentElement.scrollHeight : 0;"
               "      if (laterHeight > initialHeight || Math.abs((window.scrollY || 0) - snap.scrollY) > 2) {"
               "        applyScroll();"
               "      }"
               "    }, 150);"
               "  } catch (_) {}"
               "})(")
        + jsonLiteral + QStringLiteral(")");
}

}

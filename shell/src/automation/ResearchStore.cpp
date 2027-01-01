#include "automation/ResearchStore.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <ctime>

namespace Ravel {
namespace {
constexpr qsizetype MiB = 1024 * 1024;

QString token()
{
    quint32 words[4];
    QRandomGenerator::system()->fillRange(words);
    return QString::fromLatin1(QByteArray(reinterpret_cast<char const*>(words), sizeof(words)).toHex());
}

qsizetype size(QJsonObject const& value)
{
    return QJsonDocument(value).toJson(QJsonDocument::Compact).size();
}

// A single contiguous replacement is sufficient even for disjoint changes.
// Prefer full content whenever spanning the unchanged middle costs too much.
QJsonObject delta(ResearchStore::Entry const& base, ResearchStore::Entry const& next)
{
    auto oldMeta = base.page;
    auto newMeta = next.page;
    auto oldLines = oldMeta.take("markdown").toString().split('\n');
    auto newLines = newMeta.take("markdown").toString().split('\n');
    if (oldMeta != newMeta || base.address != next.address || base.destinations != next.destinations)
        return {};
    qsizetype start = 0;
    while (start < oldLines.size() && start < newLines.size() && oldLines[start] == newLines[start])
        ++start;
    qsizetype end = oldLines.size();
    qsizetype to = newLines.size();
    while (end > start && to > start && oldLines[end - 1] == newLines[to - 1]) {
        --end;
        --to;
    }
    QJsonObject edit { { "start", start }, { "delete", end - start },
        { "insert", QJsonArray::fromStringList(newLines.mid(start, to - start)) } };
    QJsonObject diff { { "change", "diff" }, { "base", base.cursor }, { "edits", QJsonArray { edit } } };
    return size(diff) * 2 <= size(next.page) ? diff : QJsonObject {};
}
}

qint64 ResearchStore::now()
{
    timespec ts {};
    if (::clock_gettime(CLOCK_BOOTTIME, &ts))
        return -1;
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

bool ResearchStore::reserve(QObject* job, QString const& space, int count, qint64 time)
{
    if (!job || time < 0 || count < 1 || count > 4)
        return false;
    m_history.removeIf([time](auto const& charge) { return time - charge.time >= 60000; });
    int perJob = count;
    int perSpace = count;
    for (auto const& charge : m_history) {
        perJob += charge.job == job;
        perSpace += charge.space == space;
    }
    if (perJob > 24 || perSpace > 60)
        return false;
    for (int i = 0; i < count; ++i)
        m_history.append({ job, space, time });
    return true;
}

bool ResearchStore::start(Lease* lease, QObject* job, QString const& origin)
{
    if (origin.isEmpty() || !job || m_running.size() >= 4)
        return false;
    int count = 0;
    for (auto* active : m_running) {
        count += active->job == job;
        if (active->origin == origin || count >= 2)
            return false;
    }
    *lease = { job, origin };
    m_running.insert(lease);
    return true;
}

void ResearchStore::release(Lease* lease)
{
    m_running.remove(lease);
}

void ResearchStore::expire(qint64 time)
{
    m_entries.removeIf([time](auto const& e) { return !e.binding.job || time < e.created || time - e.created >= 300000; });
}

std::optional<ResearchStore::Entry> ResearchStore::lookup(QObject* job, QString const& id, qint64 time)
{
    expire(time);
    for (qsizetype i = 0; i < m_entries.size(); ++i) {
        if (m_entries[i].binding.job == job && m_entries[i].readId == id) {
            m_entries.move(i, m_entries.size() - 1);
            return m_entries.last();
        }
    }
    return {};
}

QJsonObject ResearchStore::publish(Binding const& binding, QString const& address, QStringList const& destinations,
    QJsonObject page, QString const& since, QString const& observed, qint64 time)
{
    expire(time);
    auto sameTarget = [&](Entry const& e) {
        return e.binding.job == binding.job && e.binding.space == binding.space
            && e.binding.source == binding.source && e.binding.login == binding.login;
    };
    std::optional<Entry> base;
    std::optional<Entry> identical;
    qsizetype jobBytes = 0;
    qsizetype total = 0;
    int jobCount = 0;
    int targetCount = 0;
    for (auto& e : m_entries) {
        total += e.bytes;
        if (e.binding.job != binding.job)
            continue;
        jobBytes += e.bytes;
        ++jobCount;
        if (!sameTarget(e))
            continue;
        ++targetCount;
        if (e.binding == binding && e.cursor == since)
            base = e;
        if (e.current && e.binding == binding && e.address == address && e.page == page && e.destinations == destinations)
            identical = e;
        else
            e.current = false;
    }
    QJsonObject result { { "ok", true }, { "status", "ok" }, { "observed", observed } };
    Entry next;
    if (identical) {
        next = *identical;
        lookup(binding.job, next.readId, time);
    } else {
        qsizetype bytes = sizeof(Entry) + 1024 + size(page) * 2
            + (address.size() + binding.source.size() + binding.space.size() + binding.login.size()) * 2;
        for (auto const& url : destinations)
            bytes += 128 + 2 * url.size();
        if (bytes > 4 * MiB || time < 0) {
            page.insert("incremental_available", false);
            page.insert("change", "full");
            page.insert("observed", observed);
            if (!since.isEmpty())
                page.insert("reset", true);
            return page;
        }
        // Evict least recently used entries in the narrowest exhausted scope first.
        for (auto it = m_entries.begin(); it != m_entries.end();) {
            bool const mine = it->binding.job == binding.job;
            bool const same = sameTarget(*it);
            bool const remove = targetCount >= 2 ? same
                : (jobCount >= 32 || jobBytes + bytes > 4 * MiB) ? mine : total + bytes > 16 * MiB;
            if (!remove) {
                ++it;
                continue;
            }
            total -= it->bytes;
            jobCount -= mine;
            targetCount -= same;
            if (mine)
                jobBytes -= it->bytes;
            it = m_entries.erase(it);
            it = m_entries.begin();
        }
        next = { binding, token(), token(), address, destinations, page, time, bytes, true };
        m_entries.append(next);
    }
    if (base && base->page == next.page && base->address == next.address && base->destinations == next.destinations) {
        result.insert("change", "unchanged");
    } else {
        auto diff = base ? delta(*base, next) : QJsonObject {};
        if (diff.isEmpty()) {
            diff = page;
            diff.insert("change", "full");
            if (!since.isEmpty() && !base)
                diff.insert("reset", true);
        }
        for (auto it = diff.begin(); it != diff.end(); ++it)
            result.insert(it.key(), it.value());
    }
    result.insert("cursor", next.cursor);
    result.insert("read_id", next.readId);
    return result;
}
}

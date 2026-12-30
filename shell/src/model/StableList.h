#pragma once

#include <QTimer>
#include <QVector>
#include <algorithm>
#include <iterator>
#include <memory>

namespace Ravel {

// Moving a row moves only its handle. Iterators and row numbers still expire on
// mutation, but a slot can finish using a removed object until the next turn.
template<typename T>
class StableList {
    using Handle = std::shared_ptr<T>;
    template<typename Value>
    struct DerefIterator {
        using iterator_category = std::random_access_iterator_tag;
        using value_type = T;
        using reference = Value&;
        using pointer = Value*;
        using difference_type = qsizetype;

        Handle const* pos {};
        reference operator*() const { return **pos; }
        pointer operator->() const { return pos->get(); }
        reference operator[](difference_type n) const { return *pos[n]; }
        DerefIterator& operator++() { ++pos; return *this; }
        DerefIterator& operator--() { --pos; return *this; }
        DerefIterator operator++(int) { auto old = *this; ++pos; return old; }
        DerefIterator operator--(int) { auto old = *this; --pos; return old; }
        DerefIterator& operator+=(difference_type n) { pos += n; return *this; }
        DerefIterator& operator-=(difference_type n) { pos -= n; return *this; }
        DerefIterator operator+(difference_type n) const { return { pos + n }; }
        DerefIterator operator-(difference_type n) const { return { pos - n }; }
        friend DerefIterator operator+(difference_type n, DerefIterator it) { return it + n; }
        difference_type operator-(DerefIterator other) const { return pos - other.pos; }
        auto operator<=>(DerefIterator const&) const = default;
    };

public:
    auto begin() { return DerefIterator<T> { m_items.constData() }; }
    auto end() { return begin() + size(); }
    auto begin() const { return DerefIterator<T const> { m_items.constData() }; }
    auto end() const { return begin() + size(); }
    auto cbegin() const { return begin(); }
    auto cend() const { return end(); }
    qsizetype size() const { return m_items.size(); }
    bool isEmpty() const { return m_items.isEmpty(); }
    T const& at(qsizetype i) const { return *m_items.at(i); }
    T const& first() const { return at(0); }
    T const& operator[](qsizetype i) const { return at(i); }
    T& operator[](qsizetype i) { return *m_items.at(i); }
    T const* ptrAt(qsizetype i) const { return i >= 0 && i < size() ? m_items.at(i).get() : nullptr; }
    T* ptrAt(qsizetype i) { return i >= 0 && i < size() ? m_items.at(i).get() : nullptr; }
    T value(qsizetype i) const { return ptrAt(i) ? at(i) : T {}; }
    // Value snapshots for session encoding and callers that edit during iteration.
    operator QVector<T>() const { return QVector<T>(begin(), end()); }
    void append(T value) { m_items.append(std::make_shared<T>(std::move(value))); }
    void prepend(T value) { insert(0, std::move(value)); }
    void insert(qsizetype i, T value)
    {
        m_items.insert(std::clamp(i, qsizetype(0), size()), std::make_shared<T>(std::move(value)));
    }
    void move(qsizetype from, qsizetype to) { m_items.move(from, to); }
    void removeAt(qsizetype i, QObject* owner)
    {
        if (ptrAt(i))
            retire(m_items.takeAt(i), owner);
    }
    void remove(qsizetype i, QObject* owner) { removeAt(i, owner); }
    T takeAt(qsizetype i, QObject* owner)
    {
        T copy = value(i);
        removeAt(i, owner);
        return copy;
    }
    template<typename Predicate>
    void removeIf(Predicate pred, QObject* owner)
    {
        m_items.removeIf([&](Handle const& item) {
            if (!pred(*item))
                return false;
            retire(item, owner);
            return true;
        });
    }
    void clear(QObject* owner)
    {
        for (auto& item : m_items)
            retire(std::move(item), owner);
        m_items.clear();
    }
    void replace(QVector<T> values, QObject* owner)
    {
        clear(owner);
        m_items.reserve(values.size());
        for (auto& value : values)
            append(std::move(value));
    }
    void drainRetired() { m_retired.clear(); }

private:
    void retire(Handle item, QObject* owner)
    {
        if (m_retired.isEmpty())
            QTimer::singleShot(0, owner, [this] { drainRetired(); });
        m_retired.append(std::move(item));
    }
    QVector<Handle> m_items;
    QVector<Handle> m_retired;
};

}

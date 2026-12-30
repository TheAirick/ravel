#pragma once

#include <QByteArray>
#include <QString>
#include <cstring>
#include <new>
#include <sys/mman.h>
#include <utility>

namespace Ravel {

// Each mapping owns whole pages. There is no implicit sharing, small-string
// buffer, or realloc that can leave an old copy behind.
class SecretBytes {
public:
    SecretBytes() = default;
    explicit SecretBytes(qsizetype length)
        : m_size(length)
    {
        if (!length)
            return;
        void* ptr = ::mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
        if (ptr == MAP_FAILED)
            throw std::bad_alloc();
        m_data = static_cast<char*>(ptr);
        ::madvise(ptr, length, MADV_DONTDUMP);
        ::mlock(ptr, length); // Best effort under the user's locked memory limit.
    }
    explicit SecretBytes(QByteArrayView input)
        : SecretBytes(input.size())
    {
        if (m_size)
            std::memcpy(m_data, input.data(), m_size);
    }
    SecretBytes(SecretBytes const&) = delete;
    SecretBytes& operator=(SecretBytes const&) = delete;
    SecretBytes(SecretBytes&& other) noexcept { *this = std::move(other); }
    SecretBytes& operator=(SecretBytes&& other) noexcept
    {
        if (this != &other) {
            wipe();
            m_data = std::exchange(other.m_data, nullptr);
            m_size = std::exchange(other.m_size, 0);
        }
        return *this;
    }
    ~SecretBytes() { wipe(); }
    void wipe() noexcept
    {
        if (!m_data)
            return;
        ::explicit_bzero(m_data, m_size);
        ::munlock(m_data, m_size);
        ::munmap(m_data, m_size);
        m_data = nullptr;
        m_size = 0;
    }
    char* data() { return m_data; }
    char const* data() const { return m_data; }
    qsizetype size() const { return m_size; }
    bool isEmpty() const { return !m_size; }
    QByteArray borrowed() const & { return QByteArray::fromRawData(m_data, m_size); }

private:
    char* m_data { nullptr };
    qsizetype m_size { 0 };
};

class SecretString {
public:
    SecretString() = default;
    explicit SecretString(qsizetype length)
        : m_storage(length * sizeof(QChar))
    {
    }
    SecretString& operator=(QStringView text)
    {
        m_storage = SecretBytes(QByteArrayView(reinterpret_cast<char const*>(text.data()), text.size() * sizeof(QChar)));
        return *this;
    }
    QChar* data() { return reinterpret_cast<QChar*>(m_storage.data()); }
    QStringView view() const { return QStringView(reinterpret_cast<QChar const*>(m_storage.data()), m_storage.size() / sizeof(QChar)); }
    bool operator==(QStringView text) const { return view() == text; }
    bool isEmpty() const { return m_storage.isEmpty(); }
    void wipe() { m_storage.wipe(); }

private:
    SecretBytes m_storage;
};

}

#pragma once

#include <AK/ByteString.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <AK/Utf16String.h>
#include <AK/Utf16View.h>
#include <LibURL/Parser.h>
#include <LibURL/URL.h>
#include <LibWebView/URL.h>

#include <QByteArray>
#include <QString>
#include <QUrl>

namespace Ravel {

inline AK::ByteString ak_byte_string_from_qstring(QString const& value)
{
    auto const utf8 = value.toUtf8();
    return AK::ByteString(utf8.constData(), static_cast<size_t>(utf8.size()));
}

inline AK::String ak_string_from_qstring(QString const& value)
{
    auto const utf8 = value.toUtf8();
    return MUST(AK::String::from_utf8(AK::StringView(utf8.constData(), static_cast<size_t>(utf8.size()))));
}

inline QString qstring_from_ak_string(AK::StringView value)
{
    return QString::fromUtf8(value.characters_without_null_termination(), static_cast<qsizetype>(value.length()));
}

inline AK::Utf16String utf16_string_from_qstring(QString const& value)
{
    return AK::Utf16String::from_utf16({ reinterpret_cast<char16_t const*>(value.utf16()), static_cast<size_t>(value.size()) });
}

inline QString qstring_from_utf16_view(AK::Utf16View const& value)
{
    if (value.has_latin1_storage()) {
        auto const latin1 = value.latin1_span();
        return QString::fromLatin1(reinterpret_cast<char const*>(latin1.data()), static_cast<qsizetype>(latin1.size()));
    }
    return QString::fromUtf16(value.utf16_span().data(), static_cast<qsizetype>(value.length_in_code_units()));
}

inline Optional<URL::URL> parse_user_url(QString const& raw_input)
{
    auto const trimmed = raw_input.trimmed();
    if (trimmed.isEmpty())
        return {};

    auto const raw_utf8 = ak_byte_string_from_qstring(trimmed);
    if (auto sanitized = WebView::sanitize_url(raw_utf8.view()); sanitized.has_value())
        return sanitized;

    // Fallback for explicit local filesystem paths that do not exist yet on disk.
    if (trimmed.startsWith(QLatin1Char('/'))) {
        auto const file_url = QUrl::fromLocalFile(trimmed).toEncoded();
        return URL::Parser::basic_parse(AK::StringView(file_url.constData(), static_cast<size_t>(file_url.size())));
    }

    return {};
}

}

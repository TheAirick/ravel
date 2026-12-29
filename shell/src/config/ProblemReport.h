#pragma once

#include <QRegularExpression>
#include <QString>

namespace Ravel::ProblemReport {

inline constexpr int maxUrlBytes = 6000;

// Match the entire ASCII wire format, including parameter order and escapes.
// Never normalize a user-supplied address into a trusted destination.
inline bool isDraft(QString const& url)
{
    static QRegularExpression const draft(QStringLiteral(
        R"(\Ahttps://github\.com/TheAirick/ravel/issues/new\?title=(?:[A-Za-z0-9._~-]|%[0-9A-F]{2})+&body=(?:[A-Za-z0-9._~-]|%[0-9A-F]{2})+\z)"));
    return url.size() <= maxUrlBytes && draft.match(url).hasMatch();
}

} // namespace Ravel::ProblemReport

#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <QVector>

namespace Ravel {

struct ContextAction {
    QString id;
    QString label;
    QString kind { QStringLiteral("command") }; // "command", "clipboard", "socket"
    QStringList scopes;                         // subset of: page, link, selection, image, video
    QStringList domains;                        // optional host filter (exact or *.suffix)
    QStringList linkDomains;                    // optional host filter applied when matching non-video scopes
    QStringList command;                        // argv array (never passed through a shell)
    bool stdinJson { true };                    // pipe structured JSON on stdin for command actions
    QString clipboardTemplate;                  // template for kind == "clipboard"
    QString socketPath;                         // local Unix socket path for kind == "socket"
    QString toastMessage;                       // optional custom success toast
    bool enabled { true };                      // per-action TOML enabled flag
    bool isBuiltin { false };
    QString sourceFile;
    QByteArray sourceDigest {};
    QString resolvedProgram;
    QString workingDirectory;

    QVariantMap toVariantMap(bool effectivelyEnabled) const;
};

struct ContextActionPayload {
    bool isPrivate { false };
    QString url;
    QString title;
    QString linkUrl;
    QString linkText;
    QString selectionText;
    QString selectionMarkdown;
    QString pageMarkdown;
    QString imageUrl;
    QString mediaUrl;
    QString space;
    QStringList scopes;
    QJsonObject embedded;

    static ContextActionPayload fromVariantMap(QVariantMap const& map);
};

struct ParseActionsResult {
    QVector<ContextAction> actions;
    QStringList errors;
};

class ContextActionParser {
public:
    static constexpr qint64 kMaxActionFileBytes = 64 * 1024;
    static constexpr int kMaxActionFiles = 128;
    static constexpr int kMaxStdinJsonBytes = 256 * 1024;
    static constexpr int kMaxSocketJsonBytes = 16 * 1024;

    static bool isValidScope(QString const& scope);
    static bool isBlockedInternalPageUrl(QString const& rawUrl);
#if RAVEL_BUILD_TESTS
    static inline bool allowLoopbackForTesting = false;
#endif
    static bool isSafeHttpUrl(QString const& rawUrl, QString& outNormalized);
    static QString sanitizeSingleLineText(QString const& raw, int maxChars = 512);
    static QString sanitizeMultilineText(QString const& raw, int maxChars = 200000);

    // Parses either a single-action TOML file (top-level keys) or multi-action `[[action]]` TOML.
    static ParseActionsResult parseToml(QString const& content, QString const& sourceFile = {});

    // Returns true if `action` matches the right-click context's scopes, domain filters, and safety rules.
    static bool matchesContext(ContextAction const& action, ContextActionPayload const& payload);

    // Picks the most specific safe http(s) URL for `{target_url}`.
    static QString resolveTargetUrl(ContextActionPayload const& payload, QStringList const& actionScopes);

    // Expands placeholders per argv element with zero shell interpolation.
    // Fails if any URL placeholder resolves to a non-http(s) URL or control characters are present.
    static bool expandArgvTemplate(
        QStringList const& commandTemplate,
        ContextActionPayload const& payload,
        QStringList const& actionScopes,
        QStringList& outArgv,
        QString& errorOut);

    // Expands placeholders for built-in or custom clipboard actions (e.g. Copy Markdown Link).
    static bool expandClipboardTemplate(
        QString const& tmpl,
        ContextActionPayload const& payload,
        QStringList const& actionScopes,
        QString& outText,
        QString& errorOut);

    // Builds compact UTF-8 JSON bounded strictly to <= maxBytes (default 256 KiB).
    // Returns an empty QByteArray if the serialized payload still exceeds maxBytes after truncation.
    static QByteArray buildJsonPayload(
        ContextActionPayload const& payload,
        int maxBytes = kMaxStdinJsonBytes);
};

}

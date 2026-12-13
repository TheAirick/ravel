#pragma once

#include <QString>
#include <QVector>

namespace Ravel {

struct CapturedFormField {
    QString tag; // "input" | "textarea" | "select"
    QString type; // lowercase input type (empty for textarea/select)
    QString id;
    QString name;
    int formIndex { -1 };
    int fieldIndex { -1 };
    QString value;
    bool isChecked { false };
    bool hasChecked { false };

    bool operator==(CapturedFormField const& other) const = default;
};

// Strictly in-memory Stage-2 discard snapshot (NEVER written to session.json or disk).
// Captures scroll position + non-sensitive form inputs, capped at <= 16 KiB.
struct DiscardSnapshot {
    static constexpr int kMaxSerializedBytes = 16 * 1024;

    QString url;
    double scrollX { 0.0 };
    double scrollY { 0.0 };
    QVector<CapturedFormField> fields;
    bool valid { false };

    static bool isSensitiveField(
        QString const& type,
        QString const& autocomplete,
        QString const& name,
        QString const& id);

    static QString normalizeOriginAndPath(QString const& rawUrl);
    bool matchesUrl(QString const& candidateUrl) const;

    // Parses and sanitizes raw JSON returned from buildCaptureScript().
    // Enforces sensitive-field exclusion and the <= 16 KiB payload budget in C++ as well as JS.
    static DiscardSnapshot fromCapturedJson(QString const& rawJson, QString const& pageUrl);

    static QString buildCaptureScript();
    static QString buildRestoreScript(DiscardSnapshot const& snapshot);
};

}

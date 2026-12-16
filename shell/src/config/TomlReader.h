#pragma once

#include <QByteArray>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>

// RAV-57 C1/M2: the shell's one real TOML reader (TOML 1.0, via toml++).
//
// `raveld`, the CLI and the Home Manager check read config.toml with Rust's `toml` crate. The
// shell used a hand-written subset that skipped quoted keys, dotted keys and inline tables, so a
// Space set to `"trust" = "off"` was ignored (fail-open). This wrapper gives the shell the same
// document Rust sees. toml++ stays inside TomlReader.cpp; callers get a plain Qt tree.
namespace Ravel::Toml {

class Value {
public:
    enum class Type {
        None,
        String,
        Integer,
        Float,
        Boolean,
        DateTime,
        Array,
        Table,
    };

    Type type { Type::None };
    QString string;
    qint64 integer { 0 };
    double floating { 0.0 };
    bool boolean { false };
    QList<Value> items;                   // Type::Array
    QList<QPair<QString, Value>> entries; // Type::Table, in file order
    // Source positions, 1-based, columns in Unicode code points (0 = unknown). `end*` is the first
    // position after the value. For a table defined by a `[header]` the begin is the `[`; for one
    // made by a dotted key it is that key. `key*` is where this entry's own key component starts.
    int line { 0 };
    int column { 0 };
    int endLine { 0 };
    int endColumn { 0 };
    int keyLine { 0 };
    int keyColumn { 0 };
    bool inlineTable { false };

    bool isString() const { return type == Type::String; }
    bool isTable() const { return type == Type::Table; }
    bool isArray() const { return type == Type::Array; }

    // Short display form for error messages: strings unquoted, other values as TOML-ish text.
    QString display() const;
    // TOML type name ("string", "integer", "table", ...) for error messages.
    QString typeName() const;
};

struct ParseResult {
    bool ok { false };
    Value root; // Type::Table on success
    QString error; // "line L, column C: description" on failure
    int line { 0 };
    int column { 0 };
};

// Parses a UTF-8 TOML 1.0 document. Invalid UTF-8, duplicate keys and tables, and nesting deeper
// than toml++'s limit are errors, as they are for Rust's `toml` crate.
ParseResult parse(QByteArray const& utf8);

// Same, from a QString (encoded back to UTF-8).
ParseResult parse(QString const& text);

// True when `bytes` is well-formed UTF-8 (Rust's `fs::read_to_string` refuses anything else).
bool isValidUtf8(QByteArray const& bytes);

// Splits a TOML key or table header body (`a."b.c".'d'`, with optional whitespace around dots)
// into its components. Returns false when it isn't a well-formed TOML key.
bool splitKey(QString const& raw, QStringList& components);

// Formats a key component for writing: bare when it can be, else a basic quoted string.
QString formatKeyComponent(QString const& component);

}

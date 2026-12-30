#pragma once

// RAV-48 step 5: the shared rules file (~/.config/ravel/rules.toml and rules.d/*.toml).
//
// One declarative file for every "when this site / folder / Space, do that" setting
// (docs/design/rav-48-sleep-levels.md §4, user docs in docs/rules.md). This is the pure,
// Qt-Core-only half: parse a file, combine files, evaluate a target. No file system, no
// watchers (RulesManager does those).
//
// The Rust CLI (crates/ravel-ipc/src/rules.rs) is a line-for-line port of this file. Both
// must produce identical JSON for every fixture in tests/fixtures/rules/ (warnings and
// syntax errors included). Change one, change the other, then run both test suites.
//
// Supported TOML subset: comments, `[[rule]]` and `[table]` headers with bare names,
// bare keys, basic "..." and literal '...' strings (single line), whole numbers, true/false,
// and arrays of those (one level, may span lines). Anything else is a syntax error that says
// "not supported in rules.toml", and the last good rules stay in use.

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QtGlobal>

#include <optional>

namespace Ravel::Rules {

inline constexpr qint64 kMaxFileBytes = 256 * 1024;
inline constexpr int kMaxRules = 1000;
inline constexpr int kMaxPatternsPerKey = 64;
inline constexpr int kMaxPatternChars = 2048;
inline constexpr int kMaxProblemsPerFile = 200; // the rest become one "...and N more" line
inline constexpr int kKnownVersion = 1;

enum class Severity {
    Warning, // one key or setting was skipped
    Error, // a whole rule was skipped
};

struct Problem {
    QString file;
    int line { 0 }; // 0 = the whole file
    Severity severity { Severity::Warning };
    QString message; // a plain sentence, without the "line N:" prefix
};

struct SyntaxError {
    int line { 0 };
    int column { 0 };
    QString message;
};

struct NeverApplies {
    QString key; // "sleep" | "open_in_space" | "rewrite" | "download_to" | "run"
    QString event; // only for "run"
    QString winnerLabel;
    QString winnerFile;
    int winnerLine { 0 };
};

struct Rule {
    QString file;
    int line { 0 }; // the [[rule]] header
    int index { 0 }; // 1-based position among the file's [[rule]] tables
    std::optional<QString> name;

    // Match keys (all must match; any item of a list may match). Unset = not given.
    std::optional<QStringList> host; // "*" or "slack.com" / "*.slack.com" (lowercase)
    std::optional<QStringList> url; // normalized globs
    std::optional<QStringList> folder;
    std::optional<QStringList> space;
    std::optional<QStringList> kind; // "essential" | "pinned" | "today"
    std::optional<QStringList> download; // later: "pdf", "application/epub+zip"

    // Action keys (empty = not set).
    QString sleep; // "always-awake" | "doze" | "freeze" | "unload"
    QString unloadAfter; // "15m" (only with sleep = "unload")
    qint64 unloadAfterMs { 0 };
    QString openInSpace; // later
    QString rewrite; // later
    QString downloadTo; // later
    QStringList run; // later (argv), always with `on`
    QString on; // later

    QVector<NeverApplies> neverApplies;

    QString label() const; // the name, or "Rule 4"
    bool hasRun() const { return !run.isEmpty(); }
    QStringList laterActions() const; // set later-only actions, in key order
    bool setsKey(QString const& key, QString const& event = QString()) const;
};

struct FileResult {
    QString file; // display name, e.g. "rules.toml" or "rules.d/10-pack.toml"
    bool ok { true };
    SyntaxError error; // when !ok
    int version { kKnownVersion };
    QVector<Rule> rules;
    QVector<Problem> problems;
};

struct RuleSet {
    QVector<FileResult> files;
    QVector<Rule> rules; // every file's rules, in reading order, capped at kMaxRules
    QVector<Problem> problems;
};

// What a rule is matched against. Empty fields are unknown and never match a key that needs them.
struct Target {
    QString url;
    QString spaceName;
    QString spaceId;
    QStringList folders; // nearest folder first, then its parents
    QString kind; // "essential" | "pinned" | "today" | ""
    QString downloadExt; // later: "pdf"
    QString downloadMime; // later: "application/pdf"
};

struct Decision {
    QString key; // "sleep" | "open_in_space" | "rewrite" | "download_to" | "run"
    QString event; // "run" only
    bool matched { false };
    QString value; // "doze", "Work", the rewrite template, the folder, argv[0]
    QString unloadAfter; // sleep = "unload" only
    qint64 unloadAfterMs { 0 };
    bool later { false };
    QString ruleLabel;
    QString ruleFile;
    int ruleLine { 0 };
    int ruleIndex { -1 }; // index into the RuleSet's rules
};

// Parses one file. `bytes` is the raw file content (it may be larger than kMaxFileBytes).
// `homeDir` overrides $HOME for O_NOFOLLOW `download_to` directory checks (empty = $HOME).
FileResult parseFile(QByteArray const& bytes, QString const& fileName, QString const& homeDir = QString());

// Joins files in reading order, applies the rule limit and finds rules that can never apply.
RuleSet combine(QVector<FileResult> files);

// For each action key, the first matching rule that sets it. "run" gets one decision per event
// that has a hook (or one unmatched decision).
QVector<Decision> evaluate(QVector<Rule> const& rules, Target const& target);
bool ruleMatches(Rule const& rule, Target const& target);

QJsonObject toJson(RuleSet const& set);
QJsonObject ruleToJson(Rule const& rule);
QJsonObject evaluationToJson(QVector<Decision> const& decisions);

// Helpers shared with RulesManager and the tests.
QString normalizeUrl(QString const& url, QString* hostOut = nullptr);
bool globMatch(QString const& pattern, QString const& text);
bool hostMatches(QString const& pattern, QString const& host);
// PREFIX-06: Lexical + O_NOFOLLOW existing-directory component check beneath `homeDir`.
// Rejects symlinks or non-directories along any existing prefix of ~/Downloads or ~/Documents.
// Missing trailing directories (ENOENT) are permitted while `download_to` remains dormant;
// any eventual write path must re-enforce O_NOFOLLOW at open/create time.
bool downloadToDirectorySafe(QString const& downloadTo, QString const& homeDir);
int editDistance(QString const& a, QString const& b);
QString suggest(QString const& word, QStringList const& choices);
QString severityToString(Severity severity);
QStringList actionKeys(); // sleep, open_in_space, rewrite, download_to, run
QStringList runEvents();
bool isLaterKey(QString const& key);

}

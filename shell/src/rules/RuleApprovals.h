#pragma once

// RAV-48 step 5, Erik's Q8 answer (a): a `run` hook needs BOTH `[rules] allow_run = true` in
// config.toml AND a one-time "Allow?" for each new or changed command.
//
// This is the data model only. Nothing runs hooks yet: `run` is a "later" action, parsed and
// shown in Settings → Rules, never executed. When hooks ship, the runner asks gate() first and
// shows the prompt for NeedsApproval.
//
// Approvals are stored in $XDG_STATE_HOME/ravel/rule-approvals.json, never in a rules file, so a
// file dropped into rules.d/ can't pre-approve itself. An approval is the SHA-256 of the exact
// argv, the event it runs on and the file it is in: change one character, or copy the command
// into another file, and it must be approved again.
//
//   { "version": 1,
//     "approved": [ { "id": "<64 hex>", "program": "notify-send", "event": "download-finished",
//                     "file": "rules.toml", "approved_at": "2026-12-15T14:02:00Z" } ] }

#include <QDateTime>
#include <QString>
#include <QStringList>
#include <QVector>

namespace Ravel::Rules {

struct Rule;

enum class RunGate {
    Ready, // every condition holds (still not executed until hooks ship)
    AutomationOff, // [automation] enabled = false (the hard kill switch)
    AllowRunOff, // [rules] allow_run = false
    SpaceTrustOff, // the tab's Space has automation trust Off
    UnsafeFile, // the rules file can be changed by someone else
    NeedsApproval, // new or changed command: ask once
};

struct RunGateInput {
    bool automationEnabled { false };
    bool allowRun { false };
    bool spaceTrustOff { false };
    bool fileSafe { true };
    bool approved { false };
};

struct RuleApproval {
    QString id;
    QString program;
    QString event;
    QString file;
    QDateTime approvedAt;
};

class RuleApprovals {
public:
    // The approval id of a command: sha256("ravel-rule-run-v2\0" + file + "\0" + event + "\0" +
    // argv joined by "\0"). `file` is the display name (rules.toml, rules.d/20-pack.toml), so a
    // drop-in that copies an approved command (with its own, wider match keys) is asked again.
    static QString commandId(QStringList const& argv, QString const& event, QString const& file);
    static QString commandId(Rule const& rule);
    // Checked in this order, so the message names the first thing to change.
    static RunGate gate(RunGateInput const& in);
    static QString gateToString(RunGate gate);
    // "needs [rules] allow_run" style text for Settings → Rules.
    static QString gateHint(RunGate gate);
    // The prompt text: rules.toml wants to run `notify-send` when downloads finish. Allow?
    static QString promptText(Rule const& rule);
    // A run rule is ignored from a file writable by group/others or owned by anyone but the user
    // or root (root covers /nix/store). Symlinks are followed.
    static bool fileIsSafeForRun(QString const& path);

    static QString defaultPath(); // $XDG_STATE_HOME/ravel/rule-approvals.json

    explicit RuleApprovals(QString path = defaultPath());

    bool load();
    bool save() const; // 0600, atomic
    bool isApproved(QString const& id) const;
    void approve(Rule const& rule, QDateTime const& when = QDateTime::currentDateTimeUtc());
    void revoke(QString const& id);
    QVector<RuleApproval> approvals() const { return m_approvals; }
    QString path() const { return m_path; }

private:
    QString m_path;
    QVector<RuleApproval> m_approvals;
};

}

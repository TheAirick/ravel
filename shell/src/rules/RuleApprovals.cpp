#include "rules/RuleApprovals.h"

#include "config/PrivateFolders.h"
#include "rules/RulesFile.h"

#include <QCryptographicHash>
#include <QHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>
#include <vector>

#include <cerrno>
#include <grp.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Ravel::Rules {

QString RuleApprovals::commandId(QStringList const& argv, QString const& event, QString const& file)
{
    QByteArray data("ravel-rule-run-v2");
    data.append('\0');
    data.append(file.toUtf8());
    data.append('\0');
    data.append(event.toUtf8());
    for (QString const& arg : argv) {
        data.append('\0');
        data.append(arg.toUtf8());
    }
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

QString RuleApprovals::commandId(Rule const& rule)
{
    return commandId(rule.run, rule.on, rule.file);
}

RunGate RuleApprovals::gate(RunGateInput const& in)
{
    if (!in.automationEnabled)
        return RunGate::AutomationOff;
    if (!in.allowRun)
        return RunGate::AllowRunOff;
    if (!in.fileSafe)
        return RunGate::UnsafeFile;
    if (in.spaceTrustOff)
        return RunGate::SpaceTrustOff;
    if (!in.approved)
        return RunGate::NeedsApproval;
    return RunGate::Ready;
}

QString RuleApprovals::gateToString(RunGate gate)
{
    switch (gate) {
    case RunGate::Ready:
        return QStringLiteral("ready");
    case RunGate::AutomationOff:
        return QStringLiteral("automation-off");
    case RunGate::AllowRunOff:
        return QStringLiteral("allow-run-off");
    case RunGate::SpaceTrustOff:
        return QStringLiteral("space-trust-off");
    case RunGate::UnsafeFile:
        return QStringLiteral("unsafe-file");
    case RunGate::NeedsApproval:
        return QStringLiteral("needs-approval");
    }
    return QStringLiteral("allow-run-off");
}

QString RuleApprovals::gateHint(RunGate gate)
{
    switch (gate) {
    case RunGate::Ready:
        return QStringLiteral("allowed");
    case RunGate::AutomationOff:
        return QStringLiteral("needs [automation] enabled");
    case RunGate::AllowRunOff:
        return QStringLiteral("needs [rules] allow_run");
    case RunGate::SpaceTrustOff:
        return QStringLiteral("off in this Space");
    case RunGate::UnsafeFile:
        return QStringLiteral("ignored: others can edit this file");
    case RunGate::NeedsApproval:
        return QStringLiteral("asks once before it runs");
    }
    return {};
}

QString RuleApprovals::promptText(Rule const& rule)
{
    static QHash<QString, QString> const when {
        { QStringLiteral("page-loaded"), QStringLiteral("when a page loads") },
        { QStringLiteral("tab-opened"), QStringLiteral("when a tab opens") },
        { QStringLiteral("tab-slept"), QStringLiteral("when a tab goes to sleep") },
        { QStringLiteral("tab-woke"), QStringLiteral("when a tab wakes up") },
        { QStringLiteral("download-finished"), QStringLiteral("when downloads finish") },
    };
    QString const file = QFileInfo(rule.file).fileName();
    return QStringLiteral("%1 wants to run `%2` %3. Allow?")
        .arg(file.isEmpty() ? QStringLiteral("rules.toml") : file, rule.run.value(0), when.value(rule.on, QStringLiteral("on its event")));
}

bool RuleApprovals::groupIsPrivate(QByteArray const& userName, unsigned userPrimaryGid, unsigned fileGid, GroupInfo const& group)
{
    if (userName.isEmpty() || !group.known || fileGid != userPrimaryGid || group.name != userName)
        return false;
    return std::all_of(group.members.cbegin(), group.members.cend(), [&](QByteArray const& m) { return m == userName; });
}

bool RuleApprovals::groupIsUsersPrivateGroup(unsigned fileGid)
{
    long const hint = std::max(::sysconf(_SC_GETPW_R_SIZE_MAX), ::sysconf(_SC_GETGR_R_SIZE_MAX));
    std::vector<char> buf(static_cast<size_t>(hint > 0 ? hint : 16384));
    struct passwd pw {};
    struct passwd* pwFound = nullptr;
    int rc = 0;
    while ((rc = ::getpwuid_r(::getuid(), &pw, buf.data(), buf.size(), &pwFound)) == ERANGE && buf.size() < (1u << 20))
        buf.resize(buf.size() * 2);
    if (rc != 0 || !pwFound)
        return false;
    QByteArray const userName(pw.pw_name);
    unsigned const primaryGid = pw.pw_gid;

    GroupInfo group;
    struct group gr {};
    struct group* grFound = nullptr;
    while ((rc = ::getgrgid_r(static_cast<gid_t>(fileGid), &gr, buf.data(), buf.size(), &grFound)) == ERANGE && buf.size() < (1u << 20))
        buf.resize(buf.size() * 2);
    if (rc == 0 && grFound) {
        group.known = true;
        group.name = QByteArray(gr.gr_name);
        for (char** m = gr.gr_mem; m && *m; ++m)
            group.members.append(QByteArray(*m));
    }
    return groupIsPrivate(userName, primaryGid, fileGid, group);
}

bool RuleApprovals::fileIsSafeForRun(QString const& path)
{
    // Group write is fine when the group is only the user (the private group of umask 002).
    auto writableByOthers = [](struct stat const& s) {
        if (s.st_mode & S_IWOTH)
            return true;
        return (s.st_mode & S_IWGRP) && !groupIsUsersPrivateGroup(s.st_gid);
    };
    struct stat st {};
    if (::stat(QFile::encodeName(path).constData(), &st) != 0)
        return false;
    if (!S_ISREG(st.st_mode))
        return false;
    if (writableByOthers(st))
        return false;
    if (st.st_uid != ::getuid() && st.st_uid != 0)
        return false;
    // The folders matter too: in a folder others can write to, the file (or a symlink to it) can
    // be swapped. Both the folder of the path as given and the folder of the real file are
    // checked; a sticky folder (like /nix/store) is fine.
    auto folderIsSafe = [&](QString const& file) {
        struct stat dir {};
        QString const folder = QFileInfo(file).absolutePath();
        if (::stat(QFile::encodeName(folder).constData(), &dir) != 0)
            return false;
        if (writableByOthers(dir) && !(dir.st_mode & S_ISVTX))
            return false;
        return dir.st_uid == ::getuid() || dir.st_uid == 0;
    };
    QString const real = QFileInfo(path).canonicalFilePath();
    return folderIsSafe(path) && (real.isEmpty() || folderIsSafe(real));
}

QString RuleApprovals::defaultPath()
{
    QString state = qEnvironmentVariable("XDG_STATE_HOME");
    if (state.isEmpty() || !QDir::isAbsolutePath(state))
        state = QDir::homePath() + QStringLiteral("/.local/state");
    return QDir(state).filePath(QStringLiteral("ravel/rule-approvals.json"));
}

RuleApprovals::RuleApprovals(QString path)
    : m_path(std::move(path))
{
}

bool RuleApprovals::load()
{
    m_approvals.clear();
    QFile f(m_path);
    if (!f.exists())
        return true;
    if (!f.open(QIODevice::ReadOnly))
        return false;
    QJsonParseError err {};
    QJsonDocument const doc = QJsonDocument::fromJson(f.read(1024 * 1024), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return false;
    for (QJsonValue const& v : doc.object().value(QStringLiteral("approved")).toArray()) {
        QJsonObject const o = v.toObject();
        RuleApproval a;
        a.id = o.value(QStringLiteral("id")).toString();
        if (a.id.size() != 64)
            continue;
        a.program = o.value(QStringLiteral("program")).toString();
        a.event = o.value(QStringLiteral("event")).toString();
        a.file = o.value(QStringLiteral("file")).toString();
        a.approvedAt = QDateTime::fromString(o.value(QStringLiteral("approved_at")).toString(), Qt::ISODate);
        m_approvals.append(a);
    }
    return true;
}

bool RuleApprovals::save() const
{
    QJsonArray list;
    for (RuleApproval const& a : m_approvals) {
        QJsonObject o;
        o.insert(QStringLiteral("id"), a.id);
        o.insert(QStringLiteral("program"), a.program);
        o.insert(QStringLiteral("event"), a.event);
        o.insert(QStringLiteral("file"), a.file);
        o.insert(QStringLiteral("approved_at"), a.approvedAt.toUTC().toString(Qt::ISODate));
        list.append(o);
    }
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("approved"), list);
    if (!makePrivateFolder(QFileInfo(m_path).absolutePath()))
        return false;
    QSaveFile f(m_path);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    f.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return f.commit();
}

bool RuleApprovals::isApproved(QString const& id) const
{
    for (RuleApproval const& a : m_approvals) {
        if (a.id == id)
            return true;
    }
    return false;
}

void RuleApprovals::approve(Rule const& rule, QDateTime const& when)
{
    QString const id = commandId(rule);
    if (isApproved(id))
        return;
    m_approvals.append(RuleApproval { id, rule.run.value(0), rule.on, rule.file, when });
}

void RuleApprovals::revoke(QString const& id)
{
    m_approvals.erase(std::remove_if(m_approvals.begin(), m_approvals.end(), [&](RuleApproval const& a) { return a.id == id; }),
        m_approvals.end());
}

}

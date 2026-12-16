#pragma once

// RAV-58 bug 1: off NixOS, the ravel-portable package points libglvnd, the Vulkan loader, VA-API
// and Mesa at the Mesa it ships (shell/src/main.cpp, apply_gl_driver_env). Those variables are for
// Ravel and its Ladybird helpers only. A program Ravel starts on the host (another browser, a
// context action, a password manager CLI, the rules editor, a file opened with xdg-open, or Ravel
// restarting itself after an update) must get the user's own values back: a host app that loaded
// Nix's Mesa would mix two C libraries and could crash.
//
// Every launch goes through this header: startDetached() and openUrl() for Qt launches, Envp for
// posix_spawn. ravel-actions-tests checks each launch path and that no other spawn call exists.
//
// Header-only on purpose, so every target that compiles a launcher gets it without new sources.

#include <QByteArray>
#include <QDesktopServices>
#include <QList>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QString>
#include <QUrl>

#include <unistd.h>
#include <vector>

extern "C" char** environ;

namespace Ravel::HostEnvironment {

struct SavedVariable {
    QByteArray name;
    bool wasSet { false };
    QByteArray value;
};

inline QList<SavedVariable>& savedVariables()
{
    static QList<SavedVariable> saved;
    return saved;
}

// Sets NAME=value for this process (and the Ladybird helpers it starts), remembering what the
// user had. Call before any thread starts (main() does it first thing).
inline void setForRavelOnly(char const* name, QByteArray const& value)
{
    auto& saved = savedVariables();
    bool known = false;
    for (auto const& v : saved)
        known = known || v.name == name;
    if (!known)
        saved.append({ QByteArray(name), qEnvironmentVariableIsSet(name), qgetenv(name) });
    qputenv(name, value);
}

// Reads NAME and removes it from this process, so neither the Ladybird helpers nor host programs
// see it. For RAVEL_FALLBACK_GL_DRIVER_DIR, which ravel-portable's wrapper sets: a Ravel restarted
// through that wrapper after an update must get the new package's Mesa, not this one's.
inline QByteArray takeForRavel(char const* name)
{
    QByteArray const value = qgetenv(name);
    qunsetenv(name);
    return value;
}

// True when Ravel changed its own environment this way (only off NixOS, with the shipped Mesa).
inline bool changed()
{
    return !savedVariables().isEmpty();
}

// Puts the user's own values back into ENV (removing what they never had).
inline void restore(QProcessEnvironment& env)
{
    for (auto const& v : savedVariables()) {
        QString const name = QString::fromLatin1(v.name);
        if (v.wasSet)
            env.insert(name, QString::fromLocal8Bit(v.value));
        else
            env.remove(name);
    }
}

// The environment for a program started on the host: this process's, minus Ravel's own drivers.
inline QProcessEnvironment forHostPrograms()
{
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    restore(env);
    return env;
}

// The envp for posix_spawn/execve of a host program: environ itself when Ravel changed nothing,
// else forHostPrograms(). Keep the object alive until the spawn call returns.
class Envp {
public:
    Envp()
    {
        if (!changed())
            return;
        for (QString const& entry : forHostPrograms().toStringList())
            m_storage.push_back(entry.toLocal8Bit());
        m_pointers.reserve(m_storage.size() + 1);
        for (QByteArray& entry : m_storage)
            m_pointers.push_back(entry.data());
        m_pointers.push_back(nullptr);
    }
    char** get() { return m_pointers.empty() ? environ : m_pointers.data(); }

private:
    std::vector<QByteArray> m_storage;
    std::vector<char*> m_pointers;
};

// Tests only: put this process's own variables back and forget them.
inline void resetForTesting()
{
    for (auto const& v : savedVariables()) {
        if (v.wasSet)
            qputenv(v.name.constData(), v.value);
        else
            qunsetenv(v.name.constData());
    }
    savedVariables().clear();
}

// QProcess::startDetached(program, args, workDir) with the host environment.
inline bool startDetached(QString const& program, QStringList const& args, QString const& workDir = QString())
{
    if (!changed())
        return QProcess::startDetached(program, args, workDir);
    QProcess proc;
    proc.setProgram(program);
    proc.setArguments(args);
    if (!workDir.isEmpty())
        proc.setWorkingDirectory(workDir);
    proc.setProcessEnvironment(forHostPrograms());
    return proc.startDetached();
}

// QDesktopServices::openUrl, except that when Ravel changed its environment the URL goes through
// xdg-open with the host environment (Qt's own launcher would pass Ravel's on).
inline bool openUrl(QUrl const& url)
{
    if (changed()) {
        QString const xdgOpen = QStandardPaths::findExecutable(QStringLiteral("xdg-open"));
        if (!xdgOpen.isEmpty())
            return startDetached(xdgOpen, { url.isLocalFile() ? url.toLocalFile() : url.toString(QUrl::FullyEncoded) });
    }
    return QDesktopServices::openUrl(url);
}

}

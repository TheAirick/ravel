// RAV-471: External desktop app URL scheme validation, XDG .desktop handler validation,
// shell/loopback/missing-binary refusal, bound handler TOCTOU protection, Space-isolated
// private permissions, durable per-(origin, scheme, handler) persistence, fixed safe error
// diagnostics, unambiguous origin+scheme UI, and QML PageQuestions binding checks.

#include "config/ExternalProtocolHandler.h"
#include "config/RavelConfig.h"
#include "engine/RavelWebApplication.h"
#include "engine/RavelWebViewItem.h"
#include "model/DownloadGuard.h"
#include "model/SitePrefsStore.h"
#include "model/TabManager.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QList>
#include <QMetaObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>

#include <cstdio>
#include <iostream>
#include <poll.h>
#include <unistd.h>

namespace {

int g_failures = 0;

void check(bool condition, QString const& message)
{
    if (condition) {
        std::cout << "PASS: " << message.toStdString() << '\n';
    } else {
        std::cerr << "FAIL: " << message.toStdString() << '\n';
        ++g_failures;
    }
}

bool writeTextFile(QString const& path, QString const& content, bool executable = false)
{
    QFileInfo const fi(path);
    if (!QDir().mkpath(fi.path()))
        return false;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    QByteArray const bytes = content.toUtf8();
    if (f.write(bytes) != bytes.size())
        return false;
    f.close();
    if (executable) {
        if (!QFile::setPermissions(path,
                QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
                    | QFileDevice::ReadGroup | QFileDevice::ExeGroup
                    | QFileDevice::ReadOther | QFileDevice::ExeOther)) {
            return false;
        }
    }
    return true;
}

bool createSymlink(QString const& target, QString const& linkPath)
{
    QFileInfo const fi(linkPath);
    if (!QDir().mkpath(fi.path()))
        return false;
    QFile::remove(linkPath);
    return ::symlink(target.toUtf8().constData(), linkPath.toUtf8().constData()) == 0;
}

using Ravel::ExternalProtocolHandler;

void testSchemeClassificationDenyListAndBoundedValidation()
{
    auto* handler = ExternalProtocolHandler::instance();
    handler->resetForTesting();

    int lookupCalls = 0;
    handler->setHandlerLookupHookForTesting([&](QString const&) {
        ++lookupCalls;
        return ExternalProtocolHandler::DesktopHandlerInfo {};
    });

    // 1. Complete deny-list (including devtools and filesystem) + mixed-case variants.
    QStringList const deniedUrls = {
        QStringLiteral("http://example.com/a"),
        QStringLiteral("https://api.unity.com/login"),
        QStringLiteral("HTTP://example.com/a"),
        QStringLiteral("HTTPS://api.unity.com/login"),
        QStringLiteral("about:blank"),
        QStringLiteral("ravel://settings"),
        QStringLiteral("javascript:alert(1)"),
        QStringLiteral("JavaScript:alert(1)"),
        QStringLiteral("file:///etc/passwd"),
        QStringLiteral("filesystem:https://example.com/temporary/a.txt"),
        QStringLiteral("FileSystem:https://example.com/temporary/a.txt"),
        QStringLiteral("devtools://devtools/bundled/inspector.html"),
        QStringLiteral("DevTools://devtools/bundled/inspector.html"),
        QStringLiteral("data:text/html,<h1>hi</h1>"),
        QStringLiteral("blob:https://example.com/123"),
        QStringLiteral("vbscript:msgbox(1)"),
        QStringLiteral("view-source:https://example.com"),
        QStringLiteral("chrome://settings"),
        QStringLiteral("chrome-extension://abcdef/index.html"),
        QStringLiteral("moz-extension://abcdef/index.html"),
        QStringLiteral("ws://example.com/sock"),
        QStringLiteral("wss://example.com/sock"),
        QStringLiteral("ftp://files.example.com/pub"),
    };
    for (QString const& url : deniedUrls) {
        auto const cls = ExternalProtocolHandler::classifyUrl(url);
        auto const res = handler->resolveForUrl(url);
        check(cls == ExternalProtocolHandler::UrlClassification::Denied
                && !ExternalProtocolHandler::isAllowedExternalUrl(url)
                && !res.found,
            QStringLiteral("deny-list blocks '%1'").arg(url));
    }

    // 2. Explicit separate single-letter scheme policy restriction (e.g., Windows drive letters).
    check(ExternalProtocolHandler::isSingleLetterScheme(QStringLiteral("c"))
            && !ExternalProtocolHandler::isSingleLetterScheme(QStringLiteral("unityhub"))
            && ExternalProtocolHandler::classifyUrl(QStringLiteral("c:/windows/system32/cmd.exe"))
                == ExternalProtocolHandler::UrlClassification::Denied,
        QStringLiteral("single-letter scheme restriction documented and enforced separately"));

    // 3. Invalid syntax, C0/DEL/C1 control characters, raw spaces, malformed URI, and >32 KiB cap.
    QString const overlongUrl = QStringLiteral("unityhub://login?code=")
        + QString(ExternalProtocolHandler::kMaxUrlLength, QLatin1Char('a'));
    QStringList const invalidUrls = {
        QString(),
        QStringLiteral("://no-scheme"),
        QStringLiteral("no-colon-at-all"),
        QStringLiteral("unityhub:"),
        QStringLiteral("1app://open"),
        QStringLiteral("my_app://open"),
        QStringLiteral("bad space://open"),
        QString(65, QLatin1Char('a')) + QStringLiteral("://too-long"),
        QStringLiteral("unityhub://login?code=abc\nrm -rf /"),
        QStringLiteral("unityhub://login?code=abc\r\nHeader: bad"),
        QStringLiteral("unityhub://login?code=abc\tdef"),
        QStringLiteral("unityhub://login?code=") + QChar(0x00),
        QStringLiteral("unityhub://login?code=") + QChar(0x1f),
        QStringLiteral("unityhub://login?code=") + QChar(0x7f),
        QStringLiteral("unityhub://login?code=") + QChar(0x80),
        QStringLiteral("unityhub://login?code=") + QChar(0x85),
        QStringLiteral("unityhub://login?code=") + QChar(0x9b) + QStringLiteral("31m"),
        QStringLiteral("unityhub://login?code=") + QChar(0x9f),
        QStringLiteral("unityhub://login with spaces?code=1"),
        QStringLiteral("unityhub://[bad-ipv6]/login"),
        QStringLiteral("app://[1:2]/"),
        QStringLiteral("app:callback#one#two"),
        QStringLiteral("unityhub://"),
        QStringLiteral("unityhub://login?code=%ZZ"),
        overlongUrl,
    };
    for (QString const& url : invalidUrls) {
        auto const cls = ExternalProtocolHandler::classifyUrl(url);
        auto const res = handler->resolveForUrl(url);
        check(cls == ExternalProtocolHandler::UrlClassification::Invalid
                && !ExternalProtocolHandler::isAllowedExternalUrl(url)
                && !res.found,
            QStringLiteral("invalid/control/malformed/overlong URL rejected (len=%1)").arg(url.size()));
    }

    // Zero lookups performed for any denied or invalid URL!
    check(lookupCalls == 0,
        QStringLiteral("zero handler lookups invoked for denied/invalid URLs (calls=%1)").arg(lookupCalls));

    // 4. Valid custom schemes including mixed-case RFC 3986 normalization.
    QStringList const allowedUrls = {
        QStringLiteral("unityhub://login?code=abc&state=xyz"),
        QStringLiteral("UnityHub://login?code=abc&state=xyz"),
        QStringLiteral("VsCode://vscode.github-authentication/did-authenticate?code=123"),
        QStringLiteral("discord://-/channels/1/2"),
        QStringLiteral("slack://open?team=T123"),
        QStringLiteral("steam://rungameid/440"),
        QStringLiteral("obsidian://open?vault=Notes"),
        QStringLiteral("mailto:hello@example.com"),
        QStringLiteral("app://[2001:db8::1]/path?k=v"),
        QStringLiteral("app:callback#one%23two"),
        QStringLiteral("MS-App+1.0://launch"),
        QString(64, QLatin1Char('a')) + QStringLiteral("://max-scheme-length-ok"),
    };
    for (QString const& url : allowedUrls) {
        QString const normScheme = ExternalProtocolHandler::extractScheme(url);
        check(ExternalProtocolHandler::classifyUrl(url) == ExternalProtocolHandler::UrlClassification::Allowed
                && ExternalProtocolHandler::isAllowedExternalUrl(url)
                && !normScheme.isEmpty()
                && normScheme == normScheme.toLower(),
            QStringLiteral("valid external scheme normalized & allowed: %1").arg(normScheme));
    }

    handler->resetForTesting();
}

void testXdgValidationShellMissingBinaryDefaultsAndBoundLaunch()
{
    QTemporaryDir tmp;
    QString const cfgDir = tmp.filePath(QStringLiteral("config"));
    QString const dataDir = tmp.filePath(QStringLiteral("share"));
    QString const appsDir = dataDir + QStringLiteral("/applications");
    QString const binDir = tmp.filePath(QStringLiteral("bin"));
    QString const cwdDir = tmp.filePath(QStringLiteral("cwd"));

    // Real dummy executables inside binDir (no shell scripts executed live in unit tests).
    QString const unityBin = binDir + QStringLiteral("/fake-unityhub");
    QString const unityAltBin = binDir + QStringLiteral("/fake-unityhub-alt");
    QString const codeBin = binDir + QStringLiteral("/code");
    QString const obsidianBin = binDir + QStringLiteral("/obsidian");
    QString const defaultsBin = binDir + QStringLiteral("/fake-defaults-app");
    QString const nonameBin = binDir + QStringLiteral("/noname-bin");
    QString const envBin = binDir + QStringLiteral("/env");
    QString const shBin = binDir + QStringLiteral("/sh");
    QString const bashBin = binDir + QStringLiteral("/bash");
    QString const busyboxBin = binDir + QStringLiteral("/busybox");
    QString const xdgOpenBin = binDir + QStringLiteral("/xdg-open");
    QString const gioBin = binDir + QStringLiteral("/gio");
    QString const ravelShellBin = binDir + QStringLiteral("/ravel-shell");
    QString const cwdOnlyBin = cwdDir + QStringLiteral("/cwd-only-app");
    QString const swapTargetA = binDir + QStringLiteral("/swap-target-a");
    QString const swapTargetB = binDir + QStringLiteral("/swap-target-b");
    QString const swapLink = binDir + QStringLiteral("/swap-link");
    QString const symToBash = binDir + QStringLiteral("/innocent-helper");
    QString const symToXdg = binDir + QStringLiteral("/innocent-open");
    QString const symToSelf = binDir + QStringLiteral("/innocent-browser");

    for (QString const& p : {
             unityBin, unityAltBin, codeBin, obsidianBin, defaultsBin, nonameBin,
             envBin, shBin, bashBin, busyboxBin, xdgOpenBin, gioBin, ravelShellBin,
             cwdOnlyBin, swapTargetA, swapTargetB,
         }) {
        check(writeTextFile(p, QStringLiteral("#!/bin/sh\nexit 0\n"), true),
            QStringLiteral("created executable fixture %1").arg(QFileInfo(p).fileName()));
    }
    check(createSymlink(swapTargetA, swapLink), QStringLiteral("created swap-link -> swap-target-a"));
    check(createSymlink(bashBin, symToBash), QStringLiteral("created symlink to bash"));
    check(createSymlink(xdgOpenBin, symToXdg), QStringLiteral("created symlink to xdg-open"));
    check(createSymlink(ravelShellBin, symToSelf), QStringLiteral("created symlink to ravel-shell"));

    check(writeTextFile(cfgDir + QStringLiteral("/mimeapps.list"),
              QStringLiteral("[Default Applications]\n"
                             "x-scheme-handler/unityhub=unityhub.desktop;\n"
                             "x-scheme-handler/envok=env-unity.desktop;\n"
                             "x-scheme-handler/shellraw=shell-raw.desktop;\n"
                             "x-scheme-handler/shellmeta=shell-unquoted-meta.desktop;\n"
                             "x-scheme-handler/shellenv=shell-env.desktop;\n"
                             "x-scheme-handler/shellenvopts=shell-env-opts.desktop;\n"
                             "x-scheme-handler/shellenvsplit=shell-env-split.desktop;\n"
                             "x-scheme-handler/shellenvchdir=shell-env-chdir.desktop;\n"
                             "x-scheme-handler/shellenvnested=shell-env-nested.desktop;\n"
                             "x-scheme-handler/dupurl=dup-url.desktop;\n"
                             "x-scheme-handler/shellsym=shell-sym.desktop;\n"
                             "x-scheme-handler/shellbusybox=shell-busybox.desktop;\n"
                             "x-scheme-handler/missingexec=missing-exec.desktop;\n"
                             "x-scheme-handler/missingtry=missing-try.desktop;\n"
                             "x-scheme-handler/cwdapp=cwd-app.desktop;\n"
                             "x-scheme-handler/loopself=com.ravelbrowser.ravel.desktop;\n"
                             "x-scheme-handler/loopshort=ravel.desktop;\n"
                             "x-scheme-handler/loopexec=fake-ravel.desktop;\n"
                             "x-scheme-handler/loopsym=sym-ravel.desktop;\n"
                             "x-scheme-handler/loopdisp=dispatcher-wrapper.desktop;\n"
                             "x-scheme-handler/loopsymdisp=sym-disp.desktop;\n"
                             "x-scheme-handler/loopgio=gio-wrapper.desktop;\n"
                             "x-scheme-handler/noname=noname-app.desktop;\n"
                             "x-scheme-handler/termapp=term-app.desktop;\n"
                             "x-scheme-handler/badid=../escape.desktop;\n"
                             "x-scheme-handler/removeddefault=unityhub.desktop;\n"
                             "x-scheme-handler/swapapp=swap-app.desktop;\n"
                             "\n"
                             "[Removed Associations]\n"
                             "x-scheme-handler/removedapp=removed.desktop;\n"
                             "x-scheme-handler/removeddefault=unityhub.desktop;\n")),
        QStringLiteral("wrote test mimeapps.list"));

    check(writeTextFile(appsDir + QStringLiteral("/defaults.list"),
              QStringLiteral("[Default Applications]\n"
                             "x-scheme-handler/defapp=defaults-app.desktop;\n")),
        QStringLiteral("wrote defaults.list"));

    check(writeTextFile(appsDir + QStringLiteral("/mimeinfo.cache"),
              QStringLiteral("[MIME Cache]\n"
                             "x-scheme-handler/vscode=code-url-handler.desktop;\n"
                             "x-scheme-handler/removedapp=removed.desktop;\n")),
        QStringLiteral("wrote mimeinfo.cache"));

    auto writeDesktop = [&](QString const& fileName, QString const& body) {
        return writeTextFile(appsDir + QLatin1Char('/') + fileName, body);
    };

    check(writeDesktop(QStringLiteral("unityhub.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=Unity Hub\nTryExec=%1\nExec=%1 --open %U\nMimeType=x-scheme-handler/unityhub;\n").arg(unityBin)),
        QStringLiteral("wrote unityhub.desktop"));
    check(writeDesktop(QStringLiteral("env-unity.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=Env Unity\nExec=env -i -u BAD FOO=1 -- fake-unityhub %u\n")),
        QStringLiteral("wrote env-unity.desktop"));
    check(writeDesktop(QStringLiteral("code-url-handler.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nNoDisplay=true\nName=Visual Studio Code\nExec=code --open-url %U\nMimeType=x-scheme-handler/vscode;\n")),
        QStringLiteral("wrote code-url-handler.desktop"));
    check(writeDesktop(QStringLiteral("defaults-app.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=Defaults App\nExec=%1 %U\n").arg(defaultsBin)),
        QStringLiteral("wrote defaults-app.desktop"));
    check(writeDesktop(QStringLiteral("obsidian.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=Obsidian\nExec=obsidian %u\nMimeType=x-scheme-handler/obsidian;\n")),
        QStringLiteral("wrote obsidian.desktop"));
    check(writeDesktop(QStringLiteral("removed.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=Removed App\nExec=%1 %U\nMimeType=x-scheme-handler/removedapp;\n").arg(unityBin)),
        QStringLiteral("wrote removed.desktop"));
    check(writeDesktop(QStringLiteral("shell-raw.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=Bad Shell\nExec=%1 -c \"echo hi\" _ %u\n").arg(shBin)),
        QStringLiteral("wrote shell-raw.desktop"));
    check(writeDesktop(QStringLiteral("shell-unquoted-meta.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=Unquoted Meta\nExec=%1 -c 'echo $1' _ %u\n").arg(shBin)),
        QStringLiteral("wrote shell-unquoted-meta.desktop"));
    check(writeDesktop(QStringLiteral("shell-env.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=Env Shell\nExec=env bash -c \"true\" %u\n")),
        QStringLiteral("wrote shell-env.desktop"));
    check(writeDesktop(QStringLiteral("shell-env-opts.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=Env Opts Shell\nExec=%1 -i -u HOME -C /tmp FOO=1 -- %2 %u\n").arg(envBin, bashBin)),
        QStringLiteral("wrote shell-env-opts.desktop"));
    check(writeDesktop(QStringLiteral("shell-env-split.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=Env Split\nExec=%1 -S \"fake-unityhub --open\" %u\n").arg(envBin)),
        QStringLiteral("wrote shell-env-split.desktop"));
    check(writeDesktop(QStringLiteral("shell-env-chdir.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=Env Chdir\nExec=%1 -C /tmp fake-unityhub %u\n").arg(envBin)),
        QStringLiteral("wrote shell-env-chdir.desktop"));
    check(writeDesktop(QStringLiteral("shell-env-nested.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=Env Nested\nExec=%1 FOO=1 %1 fake-unityhub %u\n").arg(envBin)),
        QStringLiteral("wrote shell-env-nested.desktop"));
    check(writeDesktop(QStringLiteral("dup-url.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=Dup Url\nExec=%1 %u %U\n").arg(unityBin)),
        QStringLiteral("wrote dup-url.desktop"));
    check(writeDesktop(QStringLiteral("shell-sym.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=Sym Shell\nExec=%1 %u\n").arg(symToBash)),
        QStringLiteral("wrote shell-sym.desktop"));
    check(writeDesktop(QStringLiteral("shell-busybox.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=Busybox\nExec=%1 sh %u\n").arg(busyboxBin)),
        QStringLiteral("wrote shell-busybox.desktop"));
    check(writeDesktop(QStringLiteral("missing-exec.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=Ghost App\nExec=/nonexistent/ghost-app-471 %U\n")),
        QStringLiteral("wrote missing-exec.desktop"));
    check(writeDesktop(QStringLiteral("missing-try.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=Missing TryExec\nTryExec=/nonexistent/try-471\nExec=%1 %U\n").arg(unityBin)),
        QStringLiteral("wrote missing-try.desktop"));
    check(writeDesktop(QStringLiteral("cwd-app.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=CWD App\nExec=cwd-only-app %U\n")),
        QStringLiteral("wrote cwd-app.desktop"));
    check(writeDesktop(QStringLiteral("fake-ravel.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=Ravel Alias\nExec=%1 %U\n").arg(ravelShellBin)),
        QStringLiteral("wrote fake-ravel.desktop"));
    check(writeDesktop(QStringLiteral("sym-ravel.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=Sym Ravel\nExec=%1 %U\n").arg(symToSelf)),
        QStringLiteral("wrote sym-ravel.desktop"));
    check(writeDesktop(QStringLiteral("dispatcher-wrapper.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=Dispatcher\nExec=%1 FOO=1 xdg-open %u\n").arg(envBin)),
        QStringLiteral("wrote dispatcher-wrapper.desktop"));
    check(writeDesktop(QStringLiteral("sym-disp.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=Sym Disp\nExec=%1 %u\n").arg(symToXdg)),
        QStringLiteral("wrote sym-disp.desktop"));
    check(writeDesktop(QStringLiteral("gio-wrapper.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=GIO Wrapper\nExec=%1 open %u\n").arg(gioBin)),
        QStringLiteral("wrote gio-wrapper.desktop"));
    check(writeDesktop(QStringLiteral("noname-app.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nExec=%1 %U\n").arg(nonameBin)),
        QStringLiteral("wrote noname-app.desktop"));
    check(writeDesktop(QStringLiteral("term-app.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nTerminal=true\nName=Term App\nExec=%1 %U\n").arg(unityBin)),
        QStringLiteral("wrote term-app.desktop"));
    check(writeDesktop(QStringLiteral("swap-app.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=Swap App\nExec=%1 --arg %U\n").arg(swapLink)),
        QStringLiteral("wrote swap-app.desktop"));

    ExternalProtocolHandler::LookupEnv env;
    env.configDirs = { cfgDir };
    env.dataDirs = { dataDir };
    env.pathDirs = { binDir };
    env.locale = QStringLiteral("en_US");
    env.selfDesktopId = QStringLiteral("com.ravelbrowser.ravel.desktop");
    env.selfExecutable = ravelShellBin;

    // 1. Valid handlers resolve with bound handlerId and canonicalExecutable.
    auto const unity = ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("unityhub"), env);
    check(unity.found && !unity.refusedLoopback && !unity.refusedShell && !unity.refusedMissingBinary
            && unity.desktopId == QStringLiteral("unityhub.desktop")
            && unity.appName == QStringLiteral("Unity Hub")
            && !unity.handlerId.isEmpty()
            && unity.canonicalExecutable == QFileInfo(unityBin).canonicalFilePath(),
        QStringLiteral("unityhub.desktop resolves with bound handlerId (%1)").arg(unity.handlerId));

    // env wrapping a real safe binary resolves and binds directly to the canonical final binary + envPlan!
    auto const envOk = ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("envok"), env);
    check(envOk.found
            && envOk.execProgram == QFileInfo(unityBin).canonicalFilePath()
            && envOk.canonicalExecutable == QFileInfo(unityBin).canonicalFilePath()
            && envOk.envPlan.active
            && envOk.envPlan.clearEnvironment
            && envOk.handlerId == ExternalProtocolHandler::makeHandlerId(
                QStringLiteral("env-unity.desktop"), QFileInfo(unityBin).canonicalFilePath()),
        QStringLiteral("env -i -u BAD FOO=1 -- fake-unityhub binds directly to canonical final executable"));

    // defaults.list resolves when mimeapps.list has no entry
    auto const defApp = ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("defapp"), env);
    check(defApp.found && defApp.appName == QStringLiteral("Defaults App"),
        QStringLiteral("defaults.list resolves defaults-app.desktop"));

    // mimeinfo.cache resolves NoDisplay=true handler
    auto const vscode = ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("vscode"), env);
    check(vscode.found && vscode.appName == QStringLiteral("Visual Studio Code"),
        QStringLiteral("mimeinfo.cache resolves NoDisplay=true vscode handler"));

    // Fallback scan resolves obsidian
    auto const obsidian = ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("obsidian"), env);
    check(obsidian.found && obsidian.appName == QStringLiteral("Obsidian"),
        QStringLiteral("fallback .desktop scan resolves obsidian.desktop"));

    // [Removed Associations] suppresses both cache AND [Default Applications]
    check(!ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("removedapp"), env).found,
        QStringLiteral("Removed Associations suppresses mimeinfo.cache entry"));
    check(!ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("removeddefault"), env).found,
        QStringLiteral("Removed Associations suppresses Default Applications entry"));

    // Missing Name= falls back to scheme name
    auto const noname = ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("noname"), env);
    check(noname.found && noname.appName == QStringLiteral("noname"),
        QStringLiteral("missing Name= falls back to scheme name"));

    // 2. Shell wrappers, -C, -S, nested `env env`, symlink to bash, busybox ALL refused!
    for (QString const& sc : {
             QStringLiteral("shellraw"),
             QStringLiteral("shellenv"),
             QStringLiteral("shellenvopts"),
             QStringLiteral("shellenvsplit"),
             QStringLiteral("shellenvchdir"),
             QStringLiteral("shellenvnested"),
             QStringLiteral("shellsym"),
             QStringLiteral("shellbusybox"),
         }) {
        auto const r = ExternalProtocolHandler::resolveHandlerInEnv(sc, env);
        check(!r.found && r.refusedShell,
            QStringLiteral("shell/ambiguous wrapper scheme '%1' refused (refusedShell=%2)").arg(sc).arg(r.refusedShell));
    }
    check(!ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("shellmeta"), env).found,
        QStringLiteral("unquoted XDG shell metacharacters in Exec= are rejected"));
    auto const dupUrlRes = ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("dupurl"), env);
    check(!dupUrlRes.found && dupUrlRes.refusedDuplicateUrlPlaceholder,
        QStringLiteral("duplicate %%u/%%U placeholders in Exec= are rejected"));

    // 3. Missing Exec, missing TryExec, Terminal=true, path-traversal desktopId, and CWD-only binary ALL refused!
    check(!ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("missingexec"), env).found,
        QStringLiteral("missing Exec binary produces no dead prompt"));
    check(!ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("missingtry"), env).found,
        QStringLiteral("missing TryExec binary produces no dead prompt"));
    check(!ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("termapp"), env).found,
        QStringLiteral("Terminal=true desktop entry refused"));
    check(!ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("badid"), env).found,
        QStringLiteral("desktopId containing '/' or '..' refused"));

    QString const savedCwd = QDir::currentPath();
    QDir::setCurrent(cwdDir);
    auto const cwdRes = ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("cwdapp"), env);
    QDir::setCurrent(savedCwd);
    check(!cwdRes.found,
        QStringLiteral("bare Exec binary in CWD (not host PATH) is never resolved"));

    // 4. Loopback & dispatcher protection (including symlinks to ravel-shell and xdg-open)
    for (QString const& sc : {
             QStringLiteral("loopself"),
             QStringLiteral("loopshort"),
             QStringLiteral("loopexec"),
             QStringLiteral("loopsym"),
         }) {
        auto const r = ExternalProtocolHandler::resolveHandlerInEnv(sc, env);
        check(!r.found && r.refusedLoopback && r.isSelfRavel,
            QStringLiteral("self-Ravel loopback refused for '%1'").arg(sc));
    }
    for (QString const& sc : {
             QStringLiteral("loopdisp"),
             QStringLiteral("loopsymdisp"),
             QStringLiteral("loopgio"),
         }) {
        auto const r = ExternalProtocolHandler::resolveHandlerInEnv(sc, env);
        check(!r.found && r.refusedLoopback && !r.isSelfRavel,
            QStringLiteral("dispatcher loopback refused for '%1'").arg(sc));
    }

    // 5. Bound handler launch: exact single-token URL expansion + TOCTOU symlink swap refusal!
    auto* handler = ExternalProtocolHandler::instance();
    handler->resetForTesting();
    handler->setLookupEnvOverrideForTesting(env);

    QString launchedProg;
    QStringList launchedArgs;
    int launchCount = 0;
    handler->setProcessLaunchHookForTesting([&](QString const& prog, QStringList const& args) {
        ++launchCount;
        launchedProg = prog;
        launchedArgs = args;
        return true;
    });

    QString const exactOAuthUrl = QStringLiteral("swapapp://cb?code=A%20B%2BC&state=1#frag=SECRET_99");
    auto const swapInfo = ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("swapapp"), env);
    check(swapInfo.found && handler->launchBoundHandler(swapInfo, exactOAuthUrl)
            && launchCount == 1
            && launchedProg == QFileInfo(swapTargetA).canonicalFilePath()
            && launchedArgs == QStringList({ QStringLiteral("--arg"), exactOAuthUrl }),
        QStringLiteral("bound handler launches canonical executable with exact single-token URL verbatim"));

    // Scheme mismatch refused at launch time (swapapp handler cannot launch a unityhub:// URL)!
    bool const wrongSchemeLaunched = handler->launchBoundHandler(
        swapInfo, QStringLiteral("unityhub://login?code=WRONG_SCHEME"));
    check(!wrongSchemeLaunched && launchCount == 1,
        QStringLiteral("scheme mismatch between URL and bound handler is refused"));

    // TOCTOU: swap symlink target to swapTargetB after resolution -> launchBoundHandler MUST refuse!
    check(createSymlink(swapTargetB, swapLink), QStringLiteral("swapped symlink target for TOCTOU test"));
    bool const toctouLaunched = handler->launchBoundHandler(swapInfo, exactOAuthUrl);
    check(!toctouLaunched && launchCount == 1,
        QStringLiteral("TOCTOU canonical binary swap refused at launch time (launches=%1)").arg(launchCount));

    // Real env-wrapped launch under poisoned PATH: proves canonical approved binary runs directly
    // with explicit child environment and NEVER falls through to a decoy executable on PATH!
    handler->setProcessLaunchHookForTesting({});
    QString const approvedDir = tmp.filePath(QStringLiteral("approved-bin"));
    QString const decoyDir = tmp.filePath(QStringLiteral("decoy-bin"));
    QString const approvedOut = tmp.filePath(QStringLiteral("approved-out.txt"));
    QString const decoyOut = tmp.filePath(QStringLiteral("decoy-out.txt"));
    QString const approvedExe = approvedDir + QStringLiteral("/same-name-app");
    QString const decoyExe = decoyDir + QStringLiteral("/same-name-app");
    check(writeTextFile(approvedExe,
              QStringLiteral("#!/bin/sh\nprintf '%s|%s|%s\\n' \"$#\" \"$1\" \"${KEEP_ME:-}:${DROP_ME:-}\" > '%1'\nprintf 'ok\\n' > '%1.done'\n").arg(approvedOut),
              true),
        QStringLiteral("created real approved dummy recipient"));
    check(writeTextFile(decoyExe,
              QStringLiteral("#!/bin/sh\nprintf 'DECOY\\n' > '%1'\n").arg(decoyOut),
              true),
        QStringLiteral("created real decoy dummy recipient"));
    check(writeDesktop(QStringLiteral("real-env-app.desktop"),
              QStringLiteral("[Desktop Entry]\nType=Application\nName=Real Env App\nExec=env -u DROP_ME KEEP_ME=ok471 -- same-name-app %u\n")),
        QStringLiteral("wrote real-env-app.desktop"));
    check(writeTextFile(cfgDir + QStringLiteral("/mimeapps.list"),
              QStringLiteral("[Default Applications]\nx-scheme-handler/realenv=real-env-app.desktop;\n")),
        QStringLiteral("updated mimeapps.list for realenv"));

    ExternalProtocolHandler::LookupEnv envReal = env;
    envReal.pathDirs = { binDir, approvedDir };
    handler->setLookupEnvOverrideForTesting(envReal);
    auto const realEnvInfo = ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("realenv"), envReal);
    QByteArray const savedPathEnv = qgetenv("PATH");
    QByteArray const savedDropEnv = qgetenv("DROP_ME");
    qputenv("PATH", (decoyDir + QStringLiteral(":") + QString::fromLocal8Bit(savedPathEnv)).toLocal8Bit());
    qputenv("DROP_ME", "should_be_unset");
    QString const realEnvUrl = QStringLiteral("realenv://cb?tok=EXACT_471#f=1%232");
    bool const realEnvStarted = realEnvInfo.found && handler->launchBoundHandler(realEnvInfo, realEnvUrl);
    if (savedPathEnv.isEmpty())
        qunsetenv("PATH");
    else
        qputenv("PATH", savedPathEnv);
    if (savedDropEnv.isEmpty())
        qunsetenv("DROP_ME");
    else
        qputenv("DROP_ME", savedDropEnv);

    QElapsedTimer waitT;
    waitT.start();
    while (waitT.elapsed() < 4000 && !QFileInfo::exists(approvedOut + QStringLiteral(".done")))
        QThread::msleep(15);
    QFile outF(approvedOut);
    QString realEnvGot;
    if (outF.open(QIODevice::ReadOnly))
        realEnvGot = QString::fromUtf8(outF.readAll()).trimmed();
    check(realEnvStarted && realEnvGot == QStringLiteral("1|%1|ok471:").arg(realEnvUrl)
            && !QFileInfo::exists(decoyOut),
        QStringLiteral("env-wrapped real launch executed canonical approved recipient with explicit env, never decoy ('%1')").arg(realEnvGot));

    // Also test expandDesktopArgTemplate directly for %% / %c / %k / %i / missing placeholder / duplicate refusal
    bool okSingle = false;
    QStringList const expanded = ExternalProtocolHandler::expandDesktopArgTemplate(
        { QStringLiteral("--pct=100%%"), QStringLiteral("%i"), QStringLiteral("%c"), QStringLiteral("--url=%u") },
        exactOAuthUrl, QStringLiteral("Unity Hub"), QStringLiteral("/a/unityhub.desktop"), &okSingle);
    check(okSingle && expanded == QStringList({ QStringLiteral("--pct=100%"), QStringLiteral("Unity Hub"), QStringLiteral("--url=") + exactOAuthUrl }),
        QStringLiteral("expandDesktopArgTemplate handles %%, %i, %c, and exact %u"));
    bool okDup = true;
    QStringList const dupExpanded = ExternalProtocolHandler::expandDesktopArgTemplate(
        { QStringLiteral("%u"), QStringLiteral("%U") },
        exactOAuthUrl, QStringLiteral("App"), QString(), &okDup);
    check(!okDup && dupExpanded.isEmpty(),
        QStringLiteral("expandDesktopArgTemplate refuses duplicate %%u/%%U placeholders"));
    QStringList const appended = ExternalProtocolHandler::expandDesktopArgTemplate(
        { QStringLiteral("--no-placeholder") }, exactOAuthUrl, QStringLiteral("App"), QString());
    check(appended == QStringList({ QStringLiteral("--no-placeholder"), exactOAuthUrl }),
        QStringLiteral("expandDesktopArgTemplate appends exact URL when Exec omits %u/%U"));

    // 6. Control/bidi chars in adversarial .desktop Name= are stripped cleanly
    QString const sanitized = ExternalProtocolHandler::sanitizeDisplayName(
        QStringLiteral("Unity\n\t\x1bHub\u202Eevil\u0085x"), QStringLiteral("unityhub"));
    check(!sanitized.contains(QLatin1Char('\n')) && !sanitized.contains(QLatin1Char('\t'))
            && !sanitized.contains(QChar(0x202E)) && !sanitized.contains(QChar(0x0085))
            && sanitized.contains(QStringLiteral("Unity")),
        QStringLiteral("adversarial .desktop Name= strips C0/C1/bidi ('%1')").arg(sanitized));

    handler->resetForTesting();
}

void testOriginKeysIdnResetDurableRevocationAndDiagnostics()
{
    auto* handler = ExternalProtocolHandler::instance();
    handler->resetForTesting();

    // 1. Exact origin keys: trailing dot, www., http vs https, non-default ports stay distinct!
    QString const kHttps = ExternalProtocolHandler::normalizeOriginKey(QStringLiteral("https://example.com/path?x=1#frag"));
    QString const kHttp = ExternalProtocolHandler::normalizeOriginKey(QStringLiteral("http://example.com/path"));
    QString const kWww = ExternalProtocolHandler::normalizeOriginKey(QStringLiteral("https://www.example.com/"));
    QString const kTrailDot = ExternalProtocolHandler::normalizeOriginKey(QStringLiteral("https://example.com./"));
    QString const kPort = ExternalProtocolHandler::normalizeOriginKey(QStringLiteral("https://example.com:8443/"));
    QString const kDefaultPort = ExternalProtocolHandler::normalizeOriginKey(QStringLiteral("https://example.com:443/"));

    check(kHttps == QStringLiteral("https://example.com")
            && kDefaultPort == kHttps
            && kHttp == QStringLiteral("http://example.com")
            && kWww == QStringLiteral("https://www.example.com")
            && kTrailDot == QStringLiteral("https://example.com.")
            && kPort == QStringLiteral("https://example.com:8443")
            && kHttps != kHttp && kHttps != kWww && kHttps != kTrailDot && kHttps != kPort,
        QStringLiteral("normalizeOriginKey keeps scheme, www., trailing dot, and non-default port distinct"));

    // 2. Unambiguous origin + external scheme in formatted UI copy, zero tokens/fragments/userinfo
    QString const promptText = ExternalProtocolHandler::formatPromptText(
        QStringLiteral("https://user:PASS@www.api.unity.com:8443/cb?code=SECRET#frag"),
        QStringLiteral("Unity Hub"),
        QStringLiteral("UnityHub"));
    QString const alwaysText = ExternalProtocolHandler::formatAlwaysAllowText(
        QStringLiteral("https://www.api.unity.com:8443/cb?code=SECRET"),
        QStringLiteral("Unity Hub"),
        QStringLiteral("unityhub"));
    QString const opaqueText = ExternalProtocolHandler::formatPromptText(
        QStringLiteral("null"), QStringLiteral("Unity Hub"), QStringLiteral("unityhub"));

    check(promptText == QStringLiteral("https://www.api.unity.com:8443 wants to open Unity Hub (unityhub://)")
            && !promptText.contains(QStringLiteral("PASS"))
            && !promptText.contains(QStringLiteral("SECRET"))
            && !promptText.contains(QStringLiteral("frag")),
        QStringLiteral("formatPromptText shows unambiguous origin + scheme without credentials/tokens ('%1')").arg(promptText));
    check(alwaysText == QStringLiteral("Always allow https://www.api.unity.com:8443 to open Unity Hub (unityhub://)"),
        QStringLiteral("formatAlwaysAllowText shows unambiguous origin + scheme ('%1')").arg(alwaysText));
    check(opaqueText == QStringLiteral("This page wants to open Unity Hub (unityhub://)")
            && ExternalProtocolHandler::formatAlwaysAllowText(QStringLiteral("null"), QStringLiteral("Unity Hub"), QStringLiteral("unityhub")).isEmpty(),
        QStringLiteral("opaque origin shows 'This page' + scheme and omits Always-allow copy"));

    // 3. Blocker 4: Production RavelWebApplication::sanitize_error_dialog_message ALWAYS returns fixed safe text
    //    (even for standalone tokens with zero URL punctuation like `access_token=redaction-test`).
    QStringList const sensitiveDiagnostics = {
        QStringLiteral("Failed to launch external URL unityhub://login?code=SECRET_CODE_471"),
        QStringLiteral("No external application is registered for app:callback#access_token=SECRET_FRAG_471"),
        QStringLiteral("app:callback#access_token=SECRET_OPAQUE_471"),
        QStringLiteral("Could not open mailto:user:SECRET_PASS@example.com?subject=hi"),
        QStringLiteral("Error with control\nchar SECRET_CTRL_471"),
        QStringLiteral("access_token=redaction-test"),
    };
    for (QString const& raw : sensitiveDiagnostics) {
        QByteArray const utf8 = raw.toUtf8();
        ByteString const safe = Ravel::RavelWebApplication::sanitize_error_dialog_message(
            StringView { utf8.constData(), static_cast<size_t>(utf8.size()) });
        QString const safeQ = QString::fromUtf8(safe.characters(), static_cast<qsizetype>(safe.length()));
        check(safeQ == QStringLiteral("ravel-shell: unable to open external link")
                && !safeQ.contains(QStringLiteral("SECRET"))
                && !safeQ.contains(QStringLiteral("redaction-test"))
                && !safeQ.contains(QStringLiteral("access_token")),
            QStringLiteral("sanitize_error_dialog_message always returns fixed safe diagnostic"));
    }

    // 4. IDN/punycode bucket normalization + durable revocation + failed save error surfacing
    QTemporaryDir prefsTmp;
    QString const prefsPath = prefsTmp.filePath(QStringLiteral("site-prefs.json"));
    Ravel::SitePrefsStore store;
    store.setPrefsPathForTesting(prefsPath);
    store.setPersistenceEnabled(true);
    handler->setSitePrefsStore(&store);

    QString const idnOrigin = QStringLiteral("https://xn--bcher-kva.example");
    QString const hUnity = QStringLiteral("desktop:unityhub.desktop:/opt/unityhub/unityhub");
    QString const hAlt = QStringLiteral("desktop:unityhub-alt.desktop:/opt/alt/alt");

    handler->setAlwaysAllowed(idnOrigin, QStringLiteral("unityhub"), hUnity, false, QString(), true);
    check(handler->isAlwaysAllowed(idnOrigin, QStringLiteral("unityhub"), hUnity, false, QString())
            && !handler->isAlwaysAllowed(idnOrigin, QStringLiteral("unityhub"), hAlt, false, QString()),
        QStringLiteral("Always allow binds to exact handlerId (handler swap invalidates auto-allow)"));

    // Distinct trailing-dot origin is NOT matched by non-trailing-dot grant!
    check(!handler->isAlwaysAllowed(QStringLiteral("https://xn--bcher-kva.example."), QStringLiteral("unityhub"), hUnity, false, QString()),
        QStringLiteral("trailing-dot origin does not match non-trailing-dot grant"));

    check(store.saveNow(), QStringLiteral("persisted IDN Always-allow grant to disk"));
    // Reset using Unicode form (as SiteControlPopover may pass) -> matches punycode bucket and flushes durably!
    bool const resetOk = handler->resetSitePermissions(QStringLiteral("bücher.example"), false, QString());
    check(resetOk && !handler->isAlwaysAllowed(idnOrigin, QStringLiteral("unityhub"), hUnity, false, QString()),
        QStringLiteral("Unicode IDN resetSitePermissions revokes punycode grant"));

    Ravel::SitePrefsStore reloaded;
    reloaded.setPrefsPathForTesting(prefsPath);
    reloaded.setPersistenceEnabled(true);
    check(reloaded.load(), QStringLiteral("reloaded SitePrefsStore after revocation"));
    handler->setSitePrefsStore(&reloaded);
    check(!handler->isAlwaysAllowed(idnOrigin, QStringLiteral("unityhub"), hUnity, false, QString()),
        QStringLiteral("revocation persisted durably across SitePrefsStore reload"));

    // 4b. Blocker 5 double-www. regression: passing original site URL (not pre-stripped downloads key)
    //     normalizes ONCE so resetting https://www.www.example.com clears ONLY www.example.com,
    //     leaving https://www.example.com intact across disk reload!
    QString const doubleWwwOrigin = QStringLiteral("https://www.www.example.com");
    QString const singleWwwOrigin = QStringLiteral("https://www.example.com");
    handler->setAlwaysAllowed(doubleWwwOrigin, QStringLiteral("unityhub"), hUnity, false, QString(), true);
    handler->setAlwaysAllowed(singleWwwOrigin, QStringLiteral("unityhub"), hUnity, false, QString(), true);
    check(reloaded.saveNow(), QStringLiteral("saved both www.www.example.com and www.example.com grants"));
    check(handler->resetSitePermissions(QStringLiteral("https://www.www.example.com/auth/cb"), false, QString()),
        QStringLiteral("resetSitePermissions(site.url) succeeded for www.www.example.com"));
    Ravel::SitePrefsStore reloadedWww;
    reloadedWww.setPrefsPathForTesting(prefsPath);
    reloadedWww.setPersistenceEnabled(true);
    check(reloadedWww.load(), QStringLiteral("reloaded SitePrefsStore after double-www reset"));
    handler->setSitePrefsStore(&reloadedWww);
    check(!handler->isAlwaysAllowed(doubleWwwOrigin, QStringLiteral("unityhub"), hUnity, false, QString())
            && handler->isAlwaysAllowed(singleWwwOrigin, QStringLiteral("unityhub"), hUnity, false, QString()),
        QStringLiteral("Site Controls reset of www.www.example.com revokes only www.www.example.com and preserves www.example.com"));

    // Simulate failed disk flush on revocation -> returns false and emits revocationSaveFailed!
    QString const blockerFile = prefsTmp.filePath(QStringLiteral("not-a-directory"));
    check(writeTextFile(blockerFile, QStringLiteral("x")), QStringLiteral("created file blocking directory creation"));
    Ravel::SitePrefsStore unwritableStore;
    unwritableStore.setPrefsPathForTesting(blockerFile + QStringLiteral("/nested/site-prefs.json"));
    unwritableStore.setPersistenceEnabled(true);
    handler->setSitePrefsStore(&unwritableStore);
    handler->setAlwaysAllowed(QStringLiteral("https://api.unity.com"), QStringLiteral("unityhub"), hUnity, false, QString(), true);

    QString saveErrorMsg;
    auto conn = QObject::connect(handler, &ExternalProtocolHandler::revocationSaveFailed, [&](QString const& msg) {
        saveErrorMsg = msg;
    });
    bool const failedReset = handler->resetSitePermissions(QStringLiteral("api.unity.com"), false, QString());
    QObject::disconnect(conn);
    check(!failedReset && !saveErrorMsg.isEmpty(),
        QStringLiteral("unwritable revocation save returns false and emits revocationSaveFailed ('%1')").arg(saveErrorMsg));

    handler->setSitePrefsStore(nullptr);
    handler->resetForTesting();
}

void testPrivateSpaceIsolationAndScopeRevalidation()
{
    auto* handler = ExternalProtocolHandler::instance();
    handler->resetForTesting();

    QTemporaryDir prefsTmp;
    QString const prefsPath = prefsTmp.filePath(QStringLiteral("site-prefs.json"));
    Ravel::SitePrefsStore store;
    store.setPrefsPathForTesting(prefsPath);
    store.setPersistenceEnabled(true);
    handler->setSitePrefsStore(&store);

    QString const origin = QStringLiteral("https://api.unity.com");
    QString const scheme = QStringLiteral("unityhub");
    QString const hUnity = QStringLiteral("desktop:unityhub.desktop:/opt/unityhub/unityhub");

    // 1. Fail closed when private spaceId is empty.
    handler->setAlwaysAllowed(origin, scheme, hUnity, /*isPrivate=*/true, QString(), true);
    check(!handler->isAlwaysAllowed(origin, scheme, hUnity, true, QString())
            && !handler->isAlwaysAllowed(origin, scheme, hUnity, true, QStringLiteral("space-a")),
        QStringLiteral("private Always allow fails closed when spaceId is empty"));

    // 2. Grant in Private Space A does NOT apply to Private Space B or Normal Space, and writes zero disk prefs.
    handler->setAlwaysAllowed(origin, scheme, hUnity, /*isPrivate=*/true, QStringLiteral("space-a"), true);
    check(handler->isAlwaysAllowed(origin, scheme, hUnity, true, QStringLiteral("space-a"))
            && !handler->isAlwaysAllowed(origin, scheme, hUnity, true, QStringLiteral("space-b"))
            && !handler->isAlwaysAllowed(origin, scheme, hUnity, false, QStringLiteral("space-a"))
            && !handler->isAlwaysAllowed(origin, scheme, hUnity, false, QString())
            && store.sitePrefKeys(QStringLiteral("api.unity.com")).isEmpty(),
        QStringLiteral("Private Space A grant isolated from Space B, Normal Space, and SitePrefsStore"));

    // 3. Grant in Private Space B is independent; resetting Space B leaves Space A intact!
    handler->setAlwaysAllowed(origin, scheme, hUnity, /*isPrivate=*/true, QStringLiteral("space-b"), true);
    check(handler->resetSitePermissions(QStringLiteral("api.unity.com"), true, QStringLiteral("space-b")),
        QStringLiteral("resetSitePermissions scoped to Private Space B succeeded"));
    check(handler->isAlwaysAllowed(origin, scheme, hUnity, true, QStringLiteral("space-a"))
            && !handler->isAlwaysAllowed(origin, scheme, hUnity, true, QStringLiteral("space-b")),
        QStringLiteral("resetting Private Space B leaves Private Space A grant intact"));

    // 4. clearPrivatePermissionsForSpace("space-a") clears Space A only.
    handler->setAlwaysAllowed(origin, scheme, hUnity, /*isPrivate=*/true, QStringLiteral("space-b"), true);
    handler->clearPrivatePermissionsForSpace(QStringLiteral("space-a"));
    check(!handler->isAlwaysAllowed(origin, scheme, hUnity, true, QStringLiteral("space-a"))
            && handler->isAlwaysAllowed(origin, scheme, hUnity, true, QStringLiteral("space-b")),
        QStringLiteral("clearPrivatePermissionsForSpace clears only the target Space"));

    // 5. clearPrivatePermissions() clears remaining Private Spaces.
    handler->clearPrivatePermissions();
    check(!handler->isAlwaysAllowed(origin, scheme, hUnity, true, QStringLiteral("space-b")),
        QStringLiteral("clearPrivatePermissions clears all Private Spaces"));

    // 6. RavelWebViewItem scope snapshot & re-validation across Space switch and Private boundary.
    Ravel::RavelWebViewItem view;
    view.setDeferredLoad(true);
    view.setPrivateSession(true);
    view.setWorkspaceId(QString()); // Unknown Space ID in private mode -> checkbox disabled!

    int cbCalls = 0;
    bool cbAllowed = false;
    view.requestExternalAppConfirmationForTesting(
        QStringLiteral("unityhub://login?code=SECRET_1"),
        origin,
        QStringLiteral("Unity Hub"),
        hUnity,
        [&](bool allow) {
            ++cbCalls;
            cbAllowed = allow;
        });
    check(view.externalAppPromptPending() && !view.externalAppPromptCanAlwaysAllow(),
        QStringLiteral("private view without workspaceId disables Always allow"));
    view.answerExternalAppPrompt(true, true);
    check(cbCalls == 1 && cbAllowed && !handler->isAlwaysAllowed(origin, scheme, hUnity, true, QString()),
        QStringLiteral("approving private prompt with empty workspaceId never persists grant"));

    // Move Space while prompt is open -> cancels & denies, never records!
    view.setWorkspaceId(QStringLiteral("priv-space-1"));
    view.requestExternalAppConfirmationForTesting(
        QStringLiteral("unityhub://login?code=SECRET_2"),
        origin,
        QStringLiteral("Unity Hub"),
        hUnity,
        [&](bool allow) {
            ++cbCalls;
            cbAllowed = allow;
        });
    check(view.externalAppPromptPending() && view.externalAppPromptCanAlwaysAllow(),
        QStringLiteral("private view with workspaceId enables Space-scoped Always allow"));
    view.setWorkspaceId(QStringLiteral("priv-space-2"));
    check(!view.externalAppPromptPending() && cbCalls == 2 && !cbAllowed,
        QStringLiteral("changing workspaceId while prompt is open cancels and denies cleanly"));

    // Approve with Always allow in priv-space-2 -> auto-allows priv-space-2 only, prompts in priv-space-3!
    view.requestExternalAppConfirmationForTesting(
        QStringLiteral("unityhub://login?code=SECRET_3"),
        origin,
        QStringLiteral("Unity Hub"),
        hUnity,
        [&](bool allow) {
            ++cbCalls;
            cbAllowed = allow;
        });
    view.answerExternalAppPrompt(true, true);
    check(cbCalls == 3 && cbAllowed && handler->isAlwaysAllowed(origin, scheme, hUnity, true, QStringLiteral("priv-space-2")),
        QStringLiteral("approving with Always allow in priv-space-2 records Space-scoped grant"));

    // Same Space auto-allows
    view.requestExternalAppConfirmationForTesting(
        QStringLiteral("unityhub://login?code=SECRET_4"),
        origin,
        QStringLiteral("Unity Hub"),
        hUnity,
        [&](bool allow) {
            ++cbCalls;
            cbAllowed = allow;
        });
    check(!view.externalAppPromptPending() && cbCalls == 4 && cbAllowed,
        QStringLiteral("same Private Space auto-allows for matching (origin, scheme, handlerId)"));

    // Different Private Space MUST prompt!
    view.setWorkspaceId(QStringLiteral("priv-space-3"));
    view.requestExternalAppConfirmationForTesting(
        QStringLiteral("unityhub://login?code=SECRET_5"),
        origin,
        QStringLiteral("Unity Hub"),
        hUnity,
        [&](bool allow) {
            ++cbCalls;
            cbAllowed = allow;
        });
    check(view.externalAppPromptPending() && cbCalls == 4,
        QStringLiteral("Private Space 3 still prompts (never inherits Private Space 2 grant)"));
    view.answerExternalAppPrompt(false, false);

    // 7. Blocker 1 deferred staging adoption guards: grant exists ONLY in Private Space B!
    handler->clearPrivatePermissions();
    handler->setAlwaysAllowed(origin, scheme, hUnity, /*isPrivate=*/true, QStringLiteral("priv-b"), true);

    // 7a. Queued delivery scheduled in priv-a while view moves to priv-b before delivery -> DENIED (no auto-allow from priv-b)!
    view.setPrivateSession(true);
    view.setWorkspaceId(QStringLiteral("priv-a"));
    int defCalls = 0;
    bool defAllowed = true;
    view.scheduleDeferredExternalAppConfirmationForTesting(
        QStringLiteral("unityhub://login?code=DEF_1"),
        origin,
        QStringLiteral("Unity Hub"),
        hUnity,
        QStringLiteral("priv-a"),
        true,
        [&](bool allow) {
            ++defCalls;
            defAllowed = allow;
        });
    view.setWorkspaceId(QStringLiteral("priv-b"));
    QCoreApplication::processEvents();
    check(defCalls == 1 && !defAllowed && !view.externalAppPromptPending()
            && !handler->isAlwaysAllowed(origin, scheme, hUnity, true, QStringLiteral("priv-a")),
        QStringLiteral("deferred delivery denied when view moves from Private Space A to B before delivery"));

    // 7b. Queued delivery scheduled in priv-b while view navigates before delivery -> DENIED (even though priv-b has Always-allow)!
    view.setWorkspaceId(QStringLiteral("priv-b"));
    defCalls = 0;
    defAllowed = true;
    view.scheduleDeferredExternalAppConfirmationForTesting(
        QStringLiteral("unityhub://login?code=DEF_2"),
        origin,
        QStringLiteral("Unity Hub"),
        hUnity,
        QStringLiteral("priv-b"),
        true,
        [&](bool allow) {
            ++defCalls;
            defAllowed = allow;
        });
    view.bumpNavigationGenerationForTesting();
    QCoreApplication::processEvents();
    check(defCalls == 1 && !defAllowed && !view.externalAppPromptPending(),
        QStringLiteral("deferred delivery denied when receiver navigates before queued delivery"));

    // 7c. Queued delivery denied if receiver switches privacy session before delivery!
    defCalls = 0;
    defAllowed = true;
    view.scheduleDeferredExternalAppConfirmationForTesting(
        QStringLiteral("unityhub://login?code=DEF_3"),
        origin,
        QStringLiteral("Unity Hub"),
        hUnity,
        QStringLiteral("priv-b"),
        true,
        [&](bool allow) {
            ++defCalls;
            defAllowed = allow;
        });
    view.setPrivateSession(false);
    QCoreApplication::processEvents();
    check(defCalls == 1 && !defAllowed && !view.externalAppPromptPending(),
        QStringLiteral("deferred delivery denied when receiver changes privacy mode before delivery"));

    // 7d. TabManager staged-promotion guard: opener in Private Space A moved to Private Space B or closed!
    Ravel::TabManager tm;
    auto* cfg = Ravel::RavelConfig::instance();
    QString const wsA = tm.createWorkspace(QStringLiteral("StagedPrivA"));
    QString const wsB = tm.createWorkspace(QStringLiteral("StagedPrivB"));
    cfg->setSpaceLoginsMode(wsA, QStringLiteral("sandboxed"));
    cfg->setSpaceLoginsMode(wsB, QStringLiteral("sandboxed"));
    int const openerTab = tm.createTabInWorkspace(wsA, QStringLiteral("https://api.unity.com"), true);
    check(openerTab >= 0 && tm.canPromoteStagedNewTab(openerTab, wsA, true),
        QStringLiteral("staged promotion allowed while opener remains in initiating Private Space A"));
    check(!tm.canPromoteStagedNewTab(openerTab, wsB, true),
        QStringLiteral("staged promotion refused when initiating Space disagrees with opener Space"));
    tm.moveTabToWorkspace(openerTab, wsB);
    check(!tm.canPromoteStagedNewTab(openerTab, wsA, true),
        QStringLiteral("staged promotion refused after opener tab moved from Private Space A to Private Space B"));
    int const closingOpener = tm.createTabInWorkspace(wsA, QStringLiteral("https://api.unity.com"), true);
    check(closingOpener >= 0 && tm.canPromoteStagedNewTab(closingOpener, wsA, true),
        QStringLiteral("second opener eligible in Private Space A before close"));
    tm.closeTab(closingOpener);
    check(!tm.canPromoteStagedNewTab(closingOpener, wsA, true),
        QStringLiteral("staged promotion refused after opener tab closed before promotion"));

    handler->setSitePrefsStore(nullptr);
    handler->resetForTesting();
}

void testQmlPageQuestionsMainNarrowMiniRavelAndKeyboard()
{
    auto* handler = ExternalProtocolHandler::instance();
    handler->resetForTesting();

    QQmlEngine qmlEngine;
    QList<QQmlError> warnings;
    QObject::connect(&qmlEngine, &QQmlEngine::warnings, &qmlEngine, [&](QList<QQmlError> const& list) {
        warnings.append(list);
    });

    qmlRegisterType<Ravel::RavelWebViewItem>("Ravel.Shell", 1, 0, "RavelWebViewItem");
    qmlRegisterSingletonInstance("Ravel.Shell", 1, 0, "RavelConfig", Ravel::RavelConfig::instance());
    qmlRegisterSingletonInstance("Ravel.Shell", 1, 0, "DownloadGuard", Ravel::DownloadGuard::instance());
    qmlRegisterSingletonInstance("Ravel.Shell", 1, 0, "ExternalProtocolHandler", handler);
    qmlRegisterSingletonType(
        QUrl::fromLocalFile(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/Theme.qml")),
        "Ravel.Shell", 1, 0, "Theme");
    qmlRegisterSingletonType(
        QUrl::fromLocalFile(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/Motion.qml")),
        "Ravel.Shell", 1, 0, "Motion");
    qmlRegisterSingletonType(
        QUrl::fromLocalFile(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/RavelToolTipStyle.qml")),
        "Ravel.Shell", 1, 0, "RavelToolTipStyle");
    qmlRegisterSingletonType(
        QUrl::fromLocalFile(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/icons/IconSet.qml")),
        "Ravel.Shell", 1, 0, "IconSet");

    for (char const* comp : {
             "FrostedBackdrop",
             "GlassBackground",
             "PageQuestions",
             "PermissionPromptBar",
             "SoftShadow",
             "WonderIcon",
         }) {
        qmlRegisterType(
            QUrl::fromLocalFile(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/components/%1.qml").arg(QString::fromLatin1(comp))),
            "Ravel.Shell", 1, 0, comp);
    }

    auto verifyHost = [&](int width, int height, bool compact, QString const& prefix, QString const& label) {
        QString const qmlSource = QStringLiteral(
            "import QtQuick\n"
            "import Ravel.Shell\n"
            "Window {\n"
            "    width: %1; height: %2; visible: true\n"
            "    RavelWebViewItem {\n"
            "        id: view\n"
            "        objectName: 'testWebView'\n"
            "        anchors.fill: parent\n"
            "        deferredLoad: true\n"
            "        workspaceId: 'default'\n"
            "    }\n"
            "    PageQuestions {\n"
            "        id: qs\n"
            "        objectName: 'testQuestions'\n"
            "        anchors.fill: parent\n"
            "        view: view\n"
            "        compact: %3\n"
            "        namePrefix: '%4'\n"
            "    }\n"
            "}\n")
                                      .arg(width)
                                      .arg(height)
                                      .arg(compact ? QStringLiteral("true") : QStringLiteral("false"), prefix);

        QQmlComponent component(&qmlEngine);
        component.setData(qmlSource.toUtf8(),
            QUrl::fromLocalFile(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/components/test_external_scheme_host.qml")));
        QScopedPointer<QObject> root(component.create());
        auto* win = qobject_cast<QQuickWindow*>(root.data());
        check(win != nullptr && !component.isError(),
            QStringLiteral("%1: PageQuestions Window loaded cleanly (%2)").arg(label, component.errorString()));
        if (!win)
            return;

        auto* view = win->findChild<Ravel::RavelWebViewItem*>(QStringLiteral("testWebView"));
        auto const named = [&](QString const& base) {
            if (prefix.isEmpty())
                return base;
            return prefix + base.at(0).toUpper() + base.mid(1);
        };
        auto* bar = win->findChild<QQuickItem*>(named(QStringLiteral("externalAppPromptBar")));
        auto* glass = bar ? bar->findChild<QQuickItem*>(QStringLiteral("permissionPromptGlassBackground")) : nullptr;
        auto* siteText = win->findChild<QQuickItem*>(named(QStringLiteral("externalAppPromptSite")));
        auto* msgText = win->findChild<QQuickItem*>(named(QStringLiteral("externalAppPromptMessage")));
        auto* allowBtn = win->findChild<QQuickItem*>(named(QStringLiteral("externalAppPromptAllowButton")));
        auto* cancelBtn = win->findChild<QQuickItem*>(named(QStringLiteral("externalAppPromptCancelButton")));
        auto* rememberItem = win->findChild<QQuickItem*>(named(QStringLiteral("externalAppPromptAlwaysAllowCheck")));

        check(view && bar && glass && siteText && msgText && allowBtn && cancelBtn && rememberItem,
            QStringLiteral("%1: all prompt bar items & frosted GlassBackground exist").arg(label));
        if (!view || !bar || !glass || !siteText || !msgText || !allowBtn || !cancelBtn || !rememberItem)
            return;

        check(!bar->isVisible(), QStringLiteral("%1: bar hidden when idle").arg(label));

        int callbackCount = 0;
        bool lastAccepted = false;
        QString const oauthUrl = QStringLiteral("unityhub://login?code=SECRET_OAUTH_TOKEN_999#frag=SECRET_FRAG_999");
        QString const hUnity = QStringLiteral("desktop:unityhub.desktop:/opt/unityhub/unityhub");
        QString const hAlt = QStringLiteral("desktop:unityhub-alt.desktop:/opt/alt/alt");
        view->requestExternalAppConfirmationForTesting(
            oauthUrl,
            QStringLiteral("https://www.api.unity.com:8443"),
            QStringLiteral("Unity Hub"),
            hUnity,
            [&](bool allow) {
                ++callbackCount;
                lastAccepted = allow;
            });
        QCoreApplication::processEvents();

        QString const shownSite = siteText->property("text").toString();
        QString const shownMsg = msgText->property("text").toString();
        QString const shownAllow = bar->property("allowText").toString();
        QString const shownCancel = bar->property("denyText").toString();
        QString const shownRemember = bar->property("rememberText").toString();

        check(bar->isVisible() && rememberItem->isVisible(),
            QStringLiteral("%1: bar and Always-allow toggle visible when pending").arg(label));
        check(shownSite == QStringLiteral("https://www.api.unity.com:8443")
                && shownMsg == QStringLiteral("wants to open Unity Hub (unityhub://)")
                && shownAllow == QStringLiteral("Open Unity Hub")
                && shownCancel == QStringLiteral("Cancel")
                && shownRemember == QStringLiteral("Always allow https://www.api.unity.com:8443 to open Unity Hub (unityhub://)"),
            QStringLiteral("%1: unambiguous origin + scheme shown ('%2 %3' / '%4' / '%5')")
                .arg(label, shownSite, shownMsg, shownAllow, shownRemember));
        check(!shownSite.contains(QStringLiteral("SECRET_"))
                && !shownMsg.contains(QStringLiteral("SECRET_"))
                && !shownAllow.contains(QStringLiteral("SECRET_"))
                && !shownRemember.contains(QStringLiteral("SECRET_")),
            QStringLiteral("%1: OAuth token & fragment never exposed in QML prompt bindings").arg(label));

        // Keyboard accessibility on Always-allow toggle AND Open/Cancel buttons (Tab focus + Space/Return activation)!
        check(rememberItem->activeFocusOnTab() && allowBtn->activeFocusOnTab() && cancelBtn->activeFocusOnTab(),
            QStringLiteral("%1: Always-allow toggle, Open button, and Cancel button all support keyboard Tab focus").arg(label));
        rememberItem->forceActiveFocus();
        QKeyEvent spacePress(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "));
        QCoreApplication::sendEvent(rememberItem, &spacePress);
        QCoreApplication::processEvents();
        check(bar->property("rememberChecked").toBool(),
            QStringLiteral("%1: Space key toggles Always-allow checkbox").arg(label));
        QKeyEvent spacePress2(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "));
        QCoreApplication::sendEvent(rememberItem, &spacePress2);
        QCoreApplication::processEvents();
        check(!bar->property("rememberChecked").toBool(),
            QStringLiteral("%1: second Space key unchecks Always-allow checkbox").arg(label));

        // Keyboard Tab traversal from Always-allow toggle -> Open button -> Cancel button!
        win->requestActivate();
        rememberItem->forceActiveFocus();
        QCoreApplication::processEvents();
        QKeyEvent tab1(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier);
        QCoreApplication::sendEvent(win, &tab1);
        QCoreApplication::processEvents();
        QQuickItem* focusAfterTab1 = win->activeFocusItem();
        QKeyEvent tab2(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier);
        QCoreApplication::sendEvent(win, &tab2);
        QCoreApplication::processEvents();
        QQuickItem* focusAfterTab2 = win->activeFocusItem();
        check(focusAfterTab1 == allowBtn && focusAfterTab2 == cancelBtn,
            QStringLiteral("%1: real Tab traversal reaches Open then Cancel button").arg(label));

        // Keyboard Return on Cancel button (focused via Tab!) dismisses without launching
        QKeyEvent cancelReturn(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QCoreApplication::sendEvent(cancelBtn, &cancelReturn);
        QCoreApplication::processEvents();
        check(!bar->isVisible() && callbackCount == 1 && !lastAccepted,
            QStringLiteral("%1: keyboard Return on Cancel button hides bar and calls callback(false)").arg(label));

        // Long origin + very long app name: complete origin stays visible without truncation,
        // and buttons stay inside bar bounds without overlap!
        QString const longOrigin = QStringLiteral("https://very-long-oauth-subdomain.accounts.example-enterprise.com:8443");
        view->requestExternalAppConfirmationForTesting(
            oauthUrl,
            longOrigin,
            QStringLiteral("Extremely Long Custom Desktop Application Name That Must Elide Cleanly"),
            hUnity,
            [&](bool allow) {
                ++callbackCount;
                lastAccepted = allow;
            });
        QCoreApplication::processEvents();
        check(siteText->property("text").toString() == longOrigin
                && !siteText->property("truncated").toBool(),
            QStringLiteral("%1: long origin remains completely visible without losing protocol or host (truncated=%2)")
                .arg(label)
                .arg(siteText->property("truncated").toBool()));
        QPointF const allowLeft = allowBtn->mapToItem(bar, QPointF(0, 0));
        QPointF const allowRight = allowBtn->mapToItem(bar, QPointF(allowBtn->width(), 0));
        QPointF const cancelLeft = cancelBtn->mapToItem(bar, QPointF(0, 0));
        QPointF const cancelRight = cancelBtn->mapToItem(bar, QPointF(cancelBtn->width(), 0));
        check(allowLeft.x() >= 0.0
                && allowRight.x() <= cancelLeft.x() + 0.5
                && allowRight.x() <= bar->width() + 1.0
                && cancelRight.x() <= bar->width() + 1.0,
            QStringLiteral("%1: long app name buttons stay inside bar width without overlap (allow=[%2,%3] cancel=[%4,%5] barW=%6)")
                .arg(label)
                .arg(allowLeft.x(), 0, 'f', 1)
                .arg(allowRight.x(), 0, 'f', 1)
                .arg(cancelLeft.x(), 0, 'f', 1)
                .arg(cancelRight.x(), 0, 'f', 1)
                .arg(bar->width(), 0, 'f', 1));

        // Keyboard Return on Open button + Always allow -> remembers exact handlerId; different handlerId STILL prompts!
        bar->setProperty("rememberChecked", true);
        allowBtn->forceActiveFocus();
        QKeyEvent allowReturn(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QCoreApplication::sendEvent(allowBtn, &allowReturn);
        QCoreApplication::processEvents();
        check(!bar->isVisible() && callbackCount == 2 && lastAccepted && !bar->property("rememberChecked").toBool(),
            QStringLiteral("%1: keyboard Return on Open + Always allow accepts and resets checkbox").arg(label));

        // Same handlerId auto-allows
        view->requestExternalAppConfirmationForTesting(
            oauthUrl, longOrigin, QStringLiteral("Unity Hub"), hUnity,
            [&](bool allow) {
                ++callbackCount;
                lastAccepted = allow;
            });
        QCoreApplication::processEvents();
        check(!bar->isVisible() && callbackCount == 3 && lastAccepted,
            QStringLiteral("%1: matching (origin, scheme, handlerId) auto-allows").arg(label));

        // Different handlerId MUST re-prompt instead of auto-launching!
        view->requestExternalAppConfirmationForTesting(
            oauthUrl, longOrigin, QStringLiteral("Alt App"), hAlt,
            [&](bool allow) {
                ++callbackCount;
                lastAccepted = allow;
            });
        QCoreApplication::processEvents();
        check(bar->isVisible() && callbackCount == 3,
            QStringLiteral("%1: changed handlerId re-prompts instead of auto-launching").arg(label));
        QMetaObject::invokeMethod(bar, "denyClicked");
        QCoreApplication::processEvents();

        win->close();
        handler->resetForTesting();
    };

    verifyHost(1024, 720, /*compact=*/false, QString(), QStringLiteral("main-window"));
    verifyHost(380, 480, /*compact=*/true, QStringLiteral("peek"), QStringLiteral("mini-ravel-narrow"));

    for (auto const& w : warnings)
        std::cerr << "QML warning: " << w.toString().toStdString() << '\n';
    check(warnings.isEmpty(), QStringLiteral("zero QML warnings across main window and narrow Mini Ravel (%1)").arg(warnings.size()));
}

} // namespace

int main(int argc, char** argv)
{
    if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");

    QGuiApplication app(argc, argv);

    QTemporaryDir cfgTmp;
    Ravel::RavelConfig::instance()->setPersistenceEnabled(false);
    Ravel::RavelConfig::instance()->loadFromPaths(
        cfgTmp.filePath(QStringLiteral("config.toml")),
        cfgTmp.filePath(QStringLiteral("theme.toml")),
        false);

    testSchemeClassificationDenyListAndBoundedValidation();
    testXdgValidationShellMissingBinaryDefaultsAndBoundLaunch();
    testOriginKeysIdnResetDurableRevocationAndDiagnostics();
    testPrivateSpaceIsolationAndScopeRevalidation();
    testQmlPageQuestionsMainNarrowMiniRavelAndKeyboard();

    if (g_failures > 0) {
        std::cerr << "ravel-external-scheme-tests: FAILED (" << g_failures << " failure(s))\n";
        return 1;
    }
    std::cout << "ravel-external-scheme-tests: OK\n";
    return 0;
}

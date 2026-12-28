// RAV-471: External desktop app URL scheme classification, XDG .desktop lookup,
// loopback refusal, per-(origin, scheme) "Always allow" persistence, OAuth token
// privacy, and QML PageQuestions.qml frosted-glass binding checks (main window + Mini Ravel).

#include "config/ExternalProtocolHandler.h"
#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "model/DownloadGuard.h"
#include "model/SitePrefsStore.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QList>
#include <QMetaObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QUrl>

#include <iostream>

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

bool writeTextFile(QString const& path, QString const& content)
{
    QFileInfo const fi(path);
    if (!QDir().mkpath(fi.path()))
        return false;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    QByteArray const bytes = content.toUtf8();
    return f.write(bytes) == bytes.size();
}

using Ravel::ExternalProtocolHandler;

void testSchemeClassificationAndDenyList()
{
    QStringList const deniedUrls = {
        QStringLiteral("http://example.com/a"),
        QStringLiteral("https://api.unity.com/login"),
        QStringLiteral("about:blank"),
        QStringLiteral("ravel://settings"),
        QStringLiteral("javascript:alert(1)"),
        QStringLiteral("file:///etc/passwd"),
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
        QStringLiteral("c:/windows/system32/cmd.exe"),
    };
    for (QString const& url : deniedUrls) {
        check(ExternalProtocolHandler::classifyUrl(url) == ExternalProtocolHandler::UrlClassification::Denied
                && !ExternalProtocolHandler::isAllowedExternalUrl(url),
            QStringLiteral("deny-list blocks '%1'").arg(url));
    }

    QStringList const invalidUrls = {
        QString(),
        QStringLiteral("://no-scheme"),
        QStringLiteral("no-colon-at-all"),
        QStringLiteral("UnityHub://login"),
        QStringLiteral("HTTP://example.com"),
        QStringLiteral("1app://open"),
        QStringLiteral("my_app://open"),
        QStringLiteral("bad space://open"),
        QString(65, QLatin1Char('a')) + QStringLiteral("://too-long"),
        QStringLiteral("unityhub://login?code=abc\nrm -rf /"),
        QStringLiteral("unityhub://login?code=abc\r\nHeader: bad"),
        QStringLiteral("unityhub://login?code=abc\tdef"),
        QStringLiteral("unityhub://login?code=") + QChar(0x1f),
        QStringLiteral("unityhub://login?code=") + QChar(0x7f),
    };
    for (QString const& url : invalidUrls) {
        check(ExternalProtocolHandler::classifyUrl(url) == ExternalProtocolHandler::UrlClassification::Invalid
                && !ExternalProtocolHandler::isAllowedExternalUrl(url),
            QStringLiteral("invalid syntax / control chars blocked (len=%1)").arg(url.size()));
    }

    QStringList const allowedUrls = {
        QStringLiteral("unityhub://login?code=abc&state=xyz"),
        QStringLiteral("vscode://vscode.github-authentication/did-authenticate?code=123"),
        QStringLiteral("discord://-/channels/1/2"),
        QStringLiteral("slack://open?team=T123"),
        QStringLiteral("steam://rungameid/440"),
        QStringLiteral("obsidian://open?vault=Notes"),
        QStringLiteral("mailto:hello@example.com"),
        QStringLiteral("ms-app+1.0://launch"),
        QString(64, QLatin1Char('a')) + QStringLiteral("://max-scheme-length-ok"),
    };
    for (QString const& url : allowedUrls) {
        check(ExternalProtocolHandler::classifyUrl(url) == ExternalProtocolHandler::UrlClassification::Allowed
                && ExternalProtocolHandler::isAllowedExternalUrl(url),
            QStringLiteral("valid external scheme allowed: %1").arg(ExternalProtocolHandler::extractScheme(url)));
    }
}

void testXdgDesktopResolutionAndLoopbackProtection()
{
    QTemporaryDir tmp;
    QString const cfgDir = tmp.filePath(QStringLiteral("config"));
    QString const dataDir = tmp.filePath(QStringLiteral("share"));
    QString const appsDir = dataDir + QStringLiteral("/applications");

    check(writeTextFile(cfgDir + QStringLiteral("/mimeapps.list"),
              QStringLiteral("[Default Applications]\n"
                             "x-scheme-handler/unityhub=unityhub.desktop;\n"
                             "x-scheme-handler/loopself=com.ravelbrowser.ravel.desktop;\n"
                             "x-scheme-handler/loopshort=ravel.desktop;\n"
                             "x-scheme-handler/loopexec=fake-ravel.desktop;\n"
                             "x-scheme-handler/loopdisp=dispatcher-wrapper.desktop;\n"
                             "x-scheme-handler/loopgio=gio-wrapper.desktop;\n"
                             "x-scheme-handler/noname=noname-app.desktop;\n"
                             "\n"
                             "[Removed Associations]\n"
                             "x-scheme-handler/removedapp=removed.desktop;\n")),
        QStringLiteral("wrote test mimeapps.list"));

    check(writeTextFile(appsDir + QStringLiteral("/unityhub.desktop"),
              QStringLiteral("[Desktop Entry]\n"
                             "Type=Application\n"
                             "Name=Unity Hub\n"
                             "Exec=/opt/unityhub/unityhub %U\n"
                             "MimeType=x-scheme-handler/unityhub;\n")),
        QStringLiteral("wrote unityhub.desktop"));

    check(writeTextFile(appsDir + QStringLiteral("/code-url-handler.desktop"),
              QStringLiteral("[Desktop Entry]\n"
                             "Type=Application\n"
                             "NoDisplay=true\n"
                             "Name=Visual Studio Code\n"
                             "Exec=/usr/bin/code --open-url %U\n"
                             "MimeType=x-scheme-handler/vscode;\n")),
        QStringLiteral("wrote code-url-handler.desktop (NoDisplay=true)"));

    check(writeTextFile(appsDir + QStringLiteral("/mimeinfo.cache"),
              QStringLiteral("[MIME Cache]\n"
                             "x-scheme-handler/vscode=code-url-handler.desktop;\n"
                             "x-scheme-handler/removedapp=removed.desktop;\n")),
        QStringLiteral("wrote mimeinfo.cache"));

    check(writeTextFile(appsDir + QStringLiteral("/removed.desktop"),
              QStringLiteral("[Desktop Entry]\n"
                             "Type=Application\n"
                             "Name=Removed App\n"
                             "Exec=/usr/bin/removed %U\n"
                             "MimeType=x-scheme-handler/removedapp;\n")),
        QStringLiteral("wrote removed.desktop"));

    check(writeTextFile(appsDir + QStringLiteral("/obsidian.desktop"),
              QStringLiteral("[Desktop Entry]\n"
                             "Type=Application\n"
                             "Name=Obsidian\n"
                             "Exec=/usr/bin/obsidian %u\n"
                             "MimeType=x-scheme-handler/obsidian;\n")),
        QStringLiteral("wrote obsidian.desktop (fallback scan without mimeapps/cache)"));

    check(writeTextFile(appsDir + QStringLiteral("/fake-ravel.desktop"),
              QStringLiteral("[Desktop Entry]\n"
                             "Type=Application\n"
                             "Name=Ravel Alias\n"
                             "Exec=/usr/bin/ravel-shell %U\n")),
        QStringLiteral("wrote fake-ravel.desktop"));

    check(writeTextFile(appsDir + QStringLiteral("/dispatcher-wrapper.desktop"),
              QStringLiteral("[Desktop Entry]\n"
                             "Type=Application\n"
                             "Name=Dispatcher\n"
                             "Exec=/usr/bin/env FOO=1 xdg-open %u\n")),
        QStringLiteral("wrote dispatcher-wrapper.desktop"));

    check(writeTextFile(appsDir + QStringLiteral("/gio-wrapper.desktop"),
              QStringLiteral("[Desktop Entry]\n"
                             "Type=Application\n"
                             "Name=GIO Wrapper\n"
                             "Exec=/usr/bin/gio open %u\n")),
        QStringLiteral("wrote gio-wrapper.desktop"));

    check(writeTextFile(appsDir + QStringLiteral("/noname-app.desktop"),
              QStringLiteral("[Desktop Entry]\n"
                             "Type=Application\n"
                             "Exec=/usr/bin/noname %U\n")),
        QStringLiteral("wrote noname-app.desktop"));

    ExternalProtocolHandler::LookupEnv env;
    env.configDirs = { cfgDir };
    env.dataDirs = { dataDir };
    env.locale = QStringLiteral("en_US");
    env.selfDesktopId = QStringLiteral("com.ravelbrowser.ravel.desktop");

    // 1. Default application resolves Name= ("Unity Hub")
    auto const unity = ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("unityhub"), env);
    check(unity.found && !unity.refusedLoopback && unity.desktopId == QStringLiteral("unityhub.desktop")
            && unity.appName == QStringLiteral("Unity Hub"),
        QStringLiteral("unityhub.desktop resolves cleanly to 'Unity Hub' (got '%1')").arg(unity.appName));

    // 2. mimeinfo.cache resolves NoDisplay=true URL handler ("Visual Studio Code")
    auto const vscode = ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("vscode"), env);
    check(vscode.found && !vscode.refusedLoopback && vscode.desktopId == QStringLiteral("code-url-handler.desktop")
            && vscode.appName == QStringLiteral("Visual Studio Code"),
        QStringLiteral("mimeinfo.cache resolves NoDisplay=true vscode handler to 'Visual Studio Code'"));

    // 3. Fallback .desktop scan resolves obsidian without mimeapps.list or mimeinfo.cache entry
    auto const obsidian = ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("obsidian"), env);
    check(obsidian.found && !obsidian.refusedLoopback && obsidian.appName == QStringLiteral("Obsidian"),
        QStringLiteral("fallback .desktop scan resolves obsidian.desktop to 'Obsidian'"));

    // 4. [Removed Associations] prevents removedapp from resolving
    auto const removed = ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("removedapp"), env);
    check(!removed.found && !removed.refusedLoopback,
        QStringLiteral("Removed Associations suppresses removed.desktop"));

    // 5. Missing Name= falls back cleanly to scheme name
    auto const noname = ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("noname"), env);
    check(noname.found && noname.appName == QStringLiteral("noname"),
        QStringLiteral("missing Name= falls back to scheme name ('%1')").arg(noname.appName));

    // 6. Unregistered scheme returns not-found (no dead prompt)
    auto const missing = ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("unregisteredapp"), env);
    check(!missing.found && !missing.refusedLoopback,
        QStringLiteral("unregistered scheme returns not found"));

    // 7. Loopback protection refuses Ravel desktop IDs, Ravel Exec, xdg-open, and gio
    auto const loopSelf = ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("loopself"), env);
    check(!loopSelf.found && loopSelf.refusedLoopback && loopSelf.isSelfRavel,
        QStringLiteral("loopback protection refuses com.ravelbrowser.ravel.desktop"));

    auto const loopShort = ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("loopshort"), env);
    check(!loopShort.found && loopShort.refusedLoopback && loopShort.isSelfRavel,
        QStringLiteral("loopback protection refuses ravel.desktop"));

    auto const loopExec = ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("loopexec"), env);
    check(!loopExec.found && loopExec.refusedLoopback && loopExec.isSelfRavel,
        QStringLiteral("loopback protection refuses Exec=ravel-shell"));

    auto const loopDisp = ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("loopdisp"), env);
    check(!loopDisp.found && loopDisp.refusedLoopback && !loopDisp.isSelfRavel,
        QStringLiteral("loopback protection refuses Exec=env ... xdg-open"));

    auto const loopGio = ExternalProtocolHandler::resolveHandlerInEnv(QStringLiteral("loopgio"), env);
    check(!loopGio.found && loopGio.refusedLoopback && !loopGio.isSelfRavel,
        QStringLiteral("loopback protection refuses Exec=gio open"));

    // 8. Control/bidi chars in adversarial .desktop Name= are stripped cleanly
    QString const sanitized = ExternalProtocolHandler::sanitizeDisplayName(
        QStringLiteral("Unity\n\t\x1bHub\u202Eevil"), QStringLiteral("unityhub"));
    check(!sanitized.contains(QLatin1Char('\n')) && !sanitized.contains(QLatin1Char('\t'))
            && !sanitized.contains(QChar(0x202E)) && sanitized.contains(QStringLiteral("Unity")),
        QStringLiteral("adversarial .desktop Name= is sanitized ('%1')").arg(sanitized));
}

void testPromptFlowPermissionsAndOAuthPrivacy()
{
    auto* handler = ExternalProtocolHandler::instance();
    handler->resetForTesting();

    QTemporaryDir prefsTmp;
    QString const prefsPath = prefsTmp.filePath(QStringLiteral("site-prefs.json"));
    Ravel::SitePrefsStore store;
    store.setPrefsPathForTesting(prefsPath);
    store.setPersistenceEnabled(true);
    handler->setSitePrefsStore(&store);

    handler->setHandlerLookupHookForTesting([](QString const& scheme) {
        ExternalProtocolHandler::DesktopHandlerInfo info;
        if (scheme == QStringLiteral("unityhub")) {
            info.found = true;
            info.desktopId = QStringLiteral("unityhub.desktop");
            info.appName = QStringLiteral("Unity Hub");
            info.execProgram = QStringLiteral("/opt/unityhub/unityhub");
        } else if (scheme == QStringLiteral("vscode")) {
            info.found = true;
            info.desktopId = QStringLiteral("code-url-handler.desktop");
            info.appName = QStringLiteral("Visual Studio Code");
            info.execProgram = QStringLiteral("/usr/bin/code");
        } else if (scheme == QStringLiteral("loopback")) {
            info.found = true;
            info.desktopId = QStringLiteral("com.ravelbrowser.ravel.desktop");
            info.appName = QStringLiteral("Ravel");
            info.execProgram = QStringLiteral("/usr/bin/ravel-shell");
        }
        return info;
    });

    QStringList launchedUrls;
    handler->setUrlLaunchHookForTesting([&](QString const& url) {
        launchedUrls.append(url);
        return true;
    });

    QString const secretToken = QStringLiteral("OAUTH_SECRET_CODE_88421");
    QString const unityUrl = QStringLiteral("unityhub://login?code=%1&state=nonce%2042&token=SUPERSECRET").arg(secretToken);
    QString const unityOrigin = QStringLiteral("https://api.unity.com");

    // 1. Denied scheme never prompts and never launches
    ExternalProtocolHandler::PendingPrompt prompt;
    auto const deniedRes = handler->evaluateRequest(QStringLiteral("javascript:alert(1)"), unityOrigin, false, prompt);
    check(deniedRes == ExternalProtocolHandler::RequestOutcome::Blocked && !prompt.pending && launchedUrls.isEmpty(),
        QStringLiteral("denied scheme blocked without prompt or launch"));

    // 2. Unregistered scheme returns NoHandler (no dead prompt)
    auto const noHandlerRes = handler->evaluateRequest(QStringLiteral("unknownapp://open"), unityOrigin, false, prompt);
    check(noHandlerRes == ExternalProtocolHandler::RequestOutcome::NoHandler && !prompt.pending && launchedUrls.isEmpty(),
        QStringLiteral("unregistered scheme produces no dead prompt"));

    // 3. Loopback handler refused even through lookup hook
    auto const loopRes = handler->evaluateRequest(QStringLiteral("loopback://open"), unityOrigin, false, prompt);
    check(loopRes == ExternalProtocolHandler::RequestOutcome::RefusedLoopback && !prompt.pending && launchedUrls.isEmpty(),
        QStringLiteral("loopback handler refused even via lookup hook"));

    // 4. First request creates pending prompt with plain English & ZERO OAuth token leakage
    auto const pendingRes = handler->evaluateRequest(unityUrl, unityOrigin, false, prompt);
    check(pendingRes == ExternalProtocolHandler::RequestOutcome::PromptPending && prompt.pending && launchedUrls.isEmpty(),
        QStringLiteral("first unityhub request enters PromptPending without auto-launching"));
    check(prompt.promptText == QStringLiteral("api.unity.com wants to open Unity Hub"),
        QStringLiteral("prompt text is plain English: '%1'").arg(prompt.promptText));
    check(prompt.primaryButtonText == QStringLiteral("Open Unity Hub"),
        QStringLiteral("primary button text is 'Open Unity Hub' (got '%1')").arg(prompt.primaryButtonText));
    check(prompt.alwaysAllowText == QStringLiteral("Always allow api.unity.com to open Unity Hub"),
        QStringLiteral("always-allow text is plain English: '%1'").arg(prompt.alwaysAllowText));

    // OAuth token privacy: NEVER in prompt text, site, app name, button, checkbox, or log redaction!
    QString const redacted = ExternalProtocolHandler::redactUrlForLog(unityUrl);
    bool const noTokenLeak = !prompt.promptText.contains(secretToken)
        && !prompt.promptText.contains(QStringLiteral("SUPERSECRET"))
        && !prompt.promptText.contains(QLatin1Char('?'))
        && !prompt.siteDisplay.contains(secretToken)
        && !prompt.appName.contains(secretToken)
        && !prompt.primaryButtonText.contains(secretToken)
        && !prompt.alwaysAllowText.contains(secretToken)
        && !redacted.contains(secretToken)
        && !redacted.contains(QStringLiteral("SUPERSECRET"))
        && redacted == QStringLiteral("unityhub://<redacted>");
    check(noTokenLeak, QStringLiteral("OAuth token & query string never leak into UI text or log redaction ('%1')").arg(redacted));

    // 5. Cancel does NOT launch and does NOT remember
    bool const cancelled = handler->completePrompt(prompt, /*allow=*/false, /*alwaysAllow=*/true);
    check(!cancelled && !prompt.pending && launchedUrls.isEmpty()
            && !handler->isAlwaysAllowed(unityOrigin, QStringLiteral("unityhub"), false),
        QStringLiteral("Cancel does not launch and does not persist Always allow"));

    // 6. Open (without Always allow) launches ONCE with exact URL and does NOT persist
    check(handler->evaluateRequest(unityUrl, unityOrigin, false, prompt) == ExternalProtocolHandler::RequestOutcome::PromptPending,
        QStringLiteral("second request prompts again after Cancel"));
    bool const openedOnce = handler->completePrompt(prompt, /*allow=*/true, /*alwaysAllow=*/false);
    check(openedOnce && !prompt.pending && launchedUrls.size() == 1 && launchedUrls.first() == unityUrl
            && !handler->isAlwaysAllowed(unityOrigin, QStringLiteral("unityhub"), false),
        QStringLiteral("Open launches once with exact URL without persisting Always allow"));

    // 7. Open WITH Always allow persists for exact (origin, scheme) ONLY
    check(handler->evaluateRequest(unityUrl, unityOrigin, false, prompt) == ExternalProtocolHandler::RequestOutcome::PromptPending,
        QStringLiteral("third request prompts again when Always allow was unchecked"));
    bool const openedAlways = handler->completePrompt(prompt, /*allow=*/true, /*alwaysAllow=*/true);
    check(openedAlways && launchedUrls.size() == 2 && launchedUrls.last() == unityUrl
            && handler->isAlwaysAllowed(unityOrigin, QStringLiteral("unityhub"), false),
        QStringLiteral("Open + Always allow launches and persists (https://api.unity.com, unityhub)"));

    // Exact (origin, scheme) auto-launches next time without prompting
    QString const unityUrl2 = QStringLiteral("unityhub://login?code=SECOND_TOKEN");
    auto const autoRes = handler->evaluateRequest(unityUrl2, unityOrigin, false, prompt);
    check(autoRes == ExternalProtocolHandler::RequestOutcome::AutoLaunched && !prompt.pending
            && launchedUrls.size() == 3 && launchedUrls.last() == unityUrl2,
        QStringLiteral("same (origin, scheme) auto-launches without prompting"));

    // Different scheme on same origin MUST still prompt!
    auto const diffSchemeRes = handler->evaluateRequest(QStringLiteral("vscode://file/tmp/a"), unityOrigin, false, prompt);
    check(diffSchemeRes == ExternalProtocolHandler::RequestOutcome::PromptPending && launchedUrls.size() == 3,
        QStringLiteral("different scheme (vscode) on same origin still prompts"));

    // Different origin (host, scheme, or port) for same scheme MUST still prompt!
    for (QString const& otherOrigin : {
             QStringLiteral("https://evil.unity.com"),
             QStringLiteral("http://api.unity.com"),
             QStringLiteral("https://api.unity.com:8443"),
             QStringLiteral("https://other.example.com"),
         }) {
        auto const r = handler->evaluateRequest(unityUrl2, otherOrigin, false, prompt);
        check(r == ExternalProtocolHandler::RequestOutcome::PromptPending && launchedUrls.size() == 3,
            QStringLiteral("other origin '%1' still prompts for unityhub").arg(otherOrigin));
    }

    // 8. Persistence across SitePrefsStore reload + revocation via resetSitePermissions
    check(store.saveNow(), QStringLiteral("SitePrefsStore saved external-app permission"));
    Ravel::SitePrefsStore reloadedStore;
    reloadedStore.setPrefsPathForTesting(prefsPath);
    reloadedStore.setPersistenceEnabled(true);
    check(reloadedStore.load(), QStringLiteral("reloaded SitePrefsStore from disk"));
    handler->setSitePrefsStore(&reloadedStore);
    check(handler->isAlwaysAllowed(unityOrigin, QStringLiteral("unityhub"), false),
        QStringLiteral("Always allow survives SitePrefsStore reload"));
    handler->resetSitePermissions(QStringLiteral("api.unity.com"), false);
    check(!handler->isAlwaysAllowed(unityOrigin, QStringLiteral("unityhub"), false),
        QStringLiteral("resetSitePermissions revokes persisted Always allow"));

    // 9. Private session stays in-memory only and clears on clearPrivatePermissions()
    check(handler->evaluateRequest(unityUrl, unityOrigin, /*isPrivate=*/true, prompt)
            == ExternalProtocolHandler::RequestOutcome::PromptPending,
        QStringLiteral("private session prompts for untrusted (origin, scheme)"));
    check(handler->completePrompt(prompt, true, true),
        QStringLiteral("private session Open + Always allow succeeds"));
    check(handler->isAlwaysAllowed(unityOrigin, QStringLiteral("unityhub"), true)
            && !handler->isAlwaysAllowed(unityOrigin, QStringLiteral("unityhub"), false),
        QStringLiteral("private Always allow never leaks into normal SitePrefsStore"));
    handler->clearPrivatePermissions();
    check(!handler->isAlwaysAllowed(unityOrigin, QStringLiteral("unityhub"), true),
        QStringLiteral("clearPrivatePermissions revokes private Always allow"));

    // 10. Opaque origin shows "This page wants to open Unity Hub" and cannot persist Always allow
    auto const opaqueRes = handler->evaluateRequest(unityUrl, QStringLiteral("null"), false, prompt);
    check(opaqueRes == ExternalProtocolHandler::RequestOutcome::PromptPending
            && prompt.promptText == QStringLiteral("This page wants to open Unity Hub")
            && !prompt.canAlwaysAllow && prompt.alwaysAllowText.isEmpty(),
        QStringLiteral("opaque origin uses 'This page' copy and disables Always allow"));

    handler->setSitePrefsStore(nullptr);
    handler->resetForTesting();
}

void testQmlPageQuestionsMainAndMiniRavel()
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

    auto verifyHost = [&](bool compact, QString const& prefix, QString const& label) {
        QString const qmlSource = QStringLiteral(
            "import QtQuick\n"
            "import Ravel.Shell\n"
            "Item {\n"
            "    width: %1; height: %2\n"
            "    RavelWebViewItem {\n"
            "        id: view\n"
            "        objectName: 'testWebView'\n"
            "        anchors.fill: parent\n"
            "        deferredLoad: true\n"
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
                                      .arg(compact ? 640 : 1024)
                                      .arg(compact ? 480 : 720)
                                      .arg(compact ? QStringLiteral("true") : QStringLiteral("false"), prefix);

        QQmlComponent component(&qmlEngine);
        component.setData(qmlSource.toUtf8(), QUrl::fromLocalFile(QStringLiteral(RAVEL_SHELL_SOURCE_DIR "/qml/components/test_external_scheme_host.qml")));
        QScopedPointer<QObject> root(component.create());
        check(root != nullptr && !component.isError(),
            QStringLiteral("%1: PageQuestions loaded cleanly (%2)").arg(label, component.errorString()));
        if (!root)
            return;

        auto* view = root->findChild<Ravel::RavelWebViewItem*>(QStringLiteral("testWebView"));
        auto const named = [&](QString const& base) {
            if (prefix.isEmpty())
                return base;
            return prefix + base.at(0).toUpper() + base.mid(1);
        };
        auto* bar = root->findChild<QQuickItem*>(named(QStringLiteral("externalAppPromptBar")));
        auto* glass = bar ? bar->findChild<QQuickItem*>(QStringLiteral("permissionPromptGlassBackground")) : nullptr;
        auto* siteText = root->findChild<QQuickItem*>(named(QStringLiteral("externalAppPromptSite")));
        auto* msgText = root->findChild<QQuickItem*>(named(QStringLiteral("externalAppPromptMessage")));
        auto* allowBtn = root->findChild<QQuickItem*>(named(QStringLiteral("externalAppPromptAllowButton")));
        auto* cancelBtn = root->findChild<QQuickItem*>(named(QStringLiteral("externalAppPromptCancelButton")));
        auto* rememberItem = root->findChild<QQuickItem*>(named(QStringLiteral("externalAppPromptAlwaysAllowCheck")));

        check(view && bar && glass && siteText && msgText && allowBtn && cancelBtn && rememberItem,
            QStringLiteral("%1: all prompt bar items & frosted GlassBackground exist").arg(label));
        if (!view || !bar || !glass || !siteText || !msgText || !allowBtn || !cancelBtn || !rememberItem)
            return;

        check(!bar->isVisible(), QStringLiteral("%1: bar hidden when no external app prompt is pending").arg(label));

        // Trigger external app prompt with sensitive OAuth token in URL
        int callbackCount = 0;
        bool lastAccepted = false;
        QString const oauthUrl = QStringLiteral("unityhub://login?code=SECRET_OAUTH_TOKEN_999&state=xyz");
        view->triggerExternalAppPromptForTesting(
            oauthUrl,
            QStringLiteral("https://api.unity.com"),
            QStringLiteral("Unity Hub"),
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
        check(shownSite == QStringLiteral("api.unity.com")
                && shownMsg == QStringLiteral("wants to open Unity Hub")
                && shownAllow == QStringLiteral("Open Unity Hub")
                && shownCancel == QStringLiteral("Cancel")
                && shownRemember == QStringLiteral("Always allow api.unity.com to open Unity Hub"),
            QStringLiteral("%1: plain-English copy matches ('%2 %3' / '%4' / '%5' / '%6')")
                .arg(label, shownSite, shownMsg, shownAllow, shownCancel, shownRemember));
        check(!shownSite.contains(QStringLiteral("SECRET_OAUTH_TOKEN_999"))
                && !shownMsg.contains(QStringLiteral("SECRET_OAUTH_TOKEN_999"))
                && !shownAllow.contains(QStringLiteral("SECRET_OAUTH_TOKEN_999"))
                && !shownRemember.contains(QStringLiteral("SECRET_OAUTH_TOKEN_999")),
            QStringLiteral("%1: OAuth token never exposed in QML prompt bindings").arg(label));

        // Cancel dismisses without launching
        QMetaObject::invokeMethod(bar, "denyClicked");
        QCoreApplication::processEvents();
        check(!bar->isVisible() && callbackCount == 1 && !lastAccepted,
            QStringLiteral("%1: Cancel hides bar and calls callback(false)").arg(label));

        // Re-trigger, check Always allow, click Open
        view->triggerExternalAppPromptForTesting(
            oauthUrl,
            QStringLiteral("https://api.unity.com"),
            QStringLiteral("Unity Hub"),
            [&](bool allow) {
                ++callbackCount;
                lastAccepted = allow;
            });
        QCoreApplication::processEvents();
        bar->setProperty("rememberChecked", true);
        QMetaObject::invokeMethod(bar, "allowClicked");
        QCoreApplication::processEvents();
        check(!bar->isVisible() && callbackCount == 2 && lastAccepted
                && !bar->property("rememberChecked").toBool()
                && handler->isAlwaysAllowed(QStringLiteral("https://api.unity.com"), QStringLiteral("unityhub"), false),
            QStringLiteral("%1: Open + Always allow calls callback(true), resets checkbox, and persists permission").arg(label));

        // Next request for same (origin, scheme) auto-allows immediately without showing bar
        view->triggerExternalAppPromptForTesting(
            oauthUrl,
            QStringLiteral("https://api.unity.com"),
            QStringLiteral("Unity Hub"),
            [&](bool allow) {
                ++callbackCount;
                lastAccepted = allow;
            });
        QCoreApplication::processEvents();
        check(!bar->isVisible() && callbackCount == 3 && lastAccepted,
            QStringLiteral("%1: remembered (origin, scheme) auto-allows without showing bar").arg(label));

        handler->resetForTesting();
    };

    verifyHost(/*compact=*/false, QString(), QStringLiteral("main-window"));
    verifyHost(/*compact=*/true, QStringLiteral("peek"), QStringLiteral("mini-ravel"));

    for (auto const& w : warnings)
        std::cerr << "QML warning: " << w.toString().toStdString() << '\n';
    check(warnings.isEmpty(), QStringLiteral("zero QML warnings across main window and Mini Ravel PageQuestions (%1)").arg(warnings.size()));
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

    testSchemeClassificationAndDenyList();
    testXdgDesktopResolutionAndLoopbackProtection();
    testPromptFlowPermissionsAndOAuthPrivacy();
    testQmlPageQuestionsMainAndMiniRavel();

    if (g_failures > 0) {
        std::cerr << "ravel-external-scheme-tests: FAILED (" << g_failures << " failure(s))\n";
        return 1;
    }
    std::cout << "ravel-external-scheme-tests: OK\n";
    return 0;
}

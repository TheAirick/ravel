#pragma once

#include <QString>

class QQmlApplicationEngine;

namespace Ravel {

struct VerifyContext;

// Return false to abort main() with exit code 1 before app.exec().
bool runVerifySmoke(VerifyContext& ctx);
bool runVerifyRenderCheck(VerifyContext& ctx);

#if RAVEL_BUILD_TESTS
QString defaultRenderCheckUrl(QString const& initialUrl, bool renderCheck, bool verifyHtmlFullscreen, bool verifyUnload, bool verifyMediaMpris);
bool sessionCookiesRestartSandboxOk(QString* why = nullptr);
bool agentLoginsSandboxOk(QString* why = nullptr);
void runVerifyAgentLoginsPhase(QQmlApplicationEngine& engine, QString const& phase, QString const& fixtureBase);
int runVerifyAgentLogins();
bool miniRavelStartSandboxOk(QString* why = nullptr);
int runVerifyMiniRavelStart();
bool runVerifyMiniRavelStartChild(VerifyContext& ctx);
void runVerifySessionCookiesPhase(QQmlApplicationEngine& engine, QString const& phase, QString const& fixtureBase);

bool runVerifyPeek(VerifyContext& ctx);
bool runVerifyLinkRouting(VerifyContext& ctx);
bool runVerifyMiniRavelMove(VerifyContext& ctx);
bool runVerifyMiniRavels(VerifyContext& ctx);
bool runVerifyThemeSync(VerifyContext& ctx);
bool runVerifySettings(VerifyContext& ctx);
bool runVerifyLifecycle(VerifyContext& ctx);
bool runVerifyIcons(VerifyContext& ctx);
bool runVerifyPalette(VerifyContext& ctx);
bool runVerifyContextActions(VerifyContext& ctx);
bool runVerifyAutofill(VerifyContext& ctx);
bool runVerifyEssentials(VerifyContext& ctx);
bool runVerifyAuthRead(VerifyContext& ctx);
bool runVerifyPrivateSession(VerifyContext& ctx);
bool runVerifyScreenShare(VerifyContext& ctx);
bool runVerifyAgentBridge(VerifyContext& ctx);
bool runVerifyClipboard(VerifyContext& ctx);
bool runVerifyRicingOnboarding(VerifyContext& ctx);
bool runVerifyWelcome(VerifyContext& ctx);
bool runVerifyPopouts(VerifyContext& ctx);
bool runVerifyGlass(VerifyContext& ctx);
bool runVerifyTileFolders(VerifyContext& ctx);
bool runVerifyTabDrag(VerifyContext& ctx);
bool runVerifySplitView(VerifyContext& ctx);
bool runVerifyImport(VerifyContext& ctx);
bool runVerifyReader(VerifyContext& ctx);
bool runVerifySpaceOrganizer(VerifyContext& ctx);
bool runVerifySessionCookies(VerifyContext& ctx);
bool zoomRestartSandboxOk(QString* why = nullptr);
void runVerifyZoomPhase(QQmlApplicationEngine& engine, QString const& phase, QString const& fixtureBase);
bool runVerifyZoom(VerifyContext& ctx);
#endif

} // namespace Ravel

#pragma once

#include <QElapsedTimer>
#include <QList>
#include <QString>
#include <QVector>

#include <functional>
#include <vector>

class QApplication;
class QObject;
class QQmlApplicationEngine;
class QQmlError;
class QTemporaryDir;

namespace Ravel {

class AgentBridgeService;
class AuthReadService;
class AutomationServer;
class LoopbackVerifyHttpServer;
class PaletteServer;
class PrivateSessionKeeper;
class RavelConfig;
class RavelWebViewItem;
class ShellHandoff;

struct RealPathSnapshot {
    QString path;
    bool existed { false };
    qint64 mtimeMs { -1 };
};

// Snapshot of real user directories taken before any --verify-* XDG sandbox override,
// so verification gates can assert zero touches to live user state.
struct VerifyUserSnapshots {
    QString realUserRavelConfigDir;
    bool realUserRavelExistedBefore { false };
    qint64 realUserRavelMtimeBefore { -1 };

    QString realUserRavelStateDir;
    bool realUserStateExistedBefore { false };
    qint64 realUserStateMtimeBefore { -1 };

    QString realUserHicolorDir;
    bool realUserHicolorExistedBefore { false };
    qint64 realUserHicolorMtimeBefore { -1 };

    QString realUserScalableIcon;
    bool realUserScalableExistedBefore { false };
    qint64 realUserScalableMtimeBefore { -1 };

    QString realUserAppIconManifest;
    bool realUserAppIconManifestExistedBefore { false };
    qint64 realUserAppIconManifestMtimeBefore { -1 };

    QString realUserDownloadsDir;
    bool realUserDownloadsExistedBefore { false };
    qint64 realUserDownloadsMtimeBefore { -1 };

    QString realUserRavelRuntimeDir;
    bool realRuntimeExistedBefore { false };
    qint64 realRuntimeMtimeBefore { -1 };

    QVector<RealPathSnapshot> realBrowserSnapshotsBefore;

    static VerifyUserSnapshots capture(bool includeBrowserRoots);
};

// Shared references passed from main() into extracted --verify-* / --smoke-test gates.
struct VerifyContext {
    QApplication* app { nullptr };
    QQmlApplicationEngine* engine { nullptr };
    QList<QQmlError>* qmlWarnings { nullptr };
    RavelConfig* config { nullptr };

    ShellHandoff* shellHandoff { nullptr };
    PaletteServer* paletteServer { nullptr };
    AutomationServer* automationServer { nullptr };
    AuthReadService* authReadService { nullptr };
    AgentBridgeService* agentBridgeService { nullptr };
    PrivateSessionKeeper* privateSessionKeeper { nullptr };

    LoopbackVerifyHttpServer* verifyPeekHttpServer { nullptr };
    LoopbackVerifyHttpServer* verifyLifecycleServerB { nullptr };
    LoopbackVerifyHttpServer* verifyLifecycleServerC { nullptr };
    LoopbackVerifyHttpServer* verifyLifecycleServerD { nullptr };
    LoopbackVerifyHttpServer* verifyLifecycleServerE { nullptr };
    LoopbackVerifyHttpServer* verifyLifecycleServerF { nullptr };

    QString peekPage1Url;
    QString peekPage2Url;
    QString themeSyncUrl;
    QString lifecycleSpinUrl;
    QString lifecycleFormUrl;
    QString lifecyclePlainUrl;
    QString lifecyclePlainUrlC;
    QString lifecyclePlainUrlD;
    QString lifecycleHeavyUrlE;
    QString lifecycleHeavyUrlF;
    QString lifecycleUploadUrl;
    QString lifecycleSameSiteUrlF;

    QTemporaryDir* verifyConfigSandboxDir { nullptr };
    QTemporaryDir* verifyPeekTempDir { nullptr };
    QString verifySandboxConfigPath;
    QString verifySandboxThemePath;
    QString verifySandboxSessionPath;
    QString verifySandboxDownloadsDir;
    QString activeHandoffSocketPath;
    QString activePaletteSocketPath;
    QString activeAutomationSocketPath;

    QString renderCheckUrl;
    bool exerciseHoverOverlay { false };
    bool verifyRoundedCorners { false };
    bool verifyFrostedPeek { false };
    bool verifyHtmlFullscreen { false };
    bool verifyUnload { false };
    bool verifyMediaMpris { false };

    VerifyUserSnapshots snapshots;
    std::vector<std::function<void()>> afterExecCleanups;
};

RavelWebViewItem* locateActiveWebView(QObject* rootObj);

// Waits until the engine knows this PC's graphics features: a gate's first click or key must not come
// sooner. main() calls it before every gate but the smoke test and the render check, which calls it itself.
// A gate's profile is new, so the engine has to probe them. On a busy PC the probe can miss the engine's
// 4 s startup deadline: the Compositor starts without its answer and is replaced when the answer comes,
// and a click on its way through the old one is lost (RAV-214).
void waitForEnginePlatformFeatures();

// A stopwatch that leaves out the time the thread using it was ready to run but got no CPU, because
// other programs had it (RAV-235). On a quiet PC it is an ordinary stopwatch. On a busy one it still counts
// everything the thread does or waits for itself.
class UnstarvedTimer {
public:
    struct Reading {
        qint64 ms { 0 };        // the time that counts: working and waiting
        qint64 workedMs { 0 };  // CPU time the thread used
        qint64 waitedMs { 0 };  // it slept: for a timer, an animation, somebody else's answer
        // Left out: ready to run, but other programs had the CPU. When Ravel's own threads and helper
        // processes had it, that is Ravel's doing and counts.
        qint64 starvedMs { 0 };
        // Other programs used half of the CPUs this one may run on, or more. While cores are shared like
        // that, the same work takes more CPU time than it needs.
        bool pcWasBusy { false };
    };

    UnstarvedTimer() { restart(); }
    void restart();
    Reading read() const;
    qint64 elapsed() const { return read().ms; }

private:
    QElapsedTimer m_wall;
    qint64 m_ranNsAtStart { 0 };
    qint64 m_waitedNsAtStart { 0 };
    qint64 m_ownCpuNsAtStart { 0 };
    qint64 m_allCpuNsAtStart { 0 };
};

// Checks a time limit so that a busy PC can't fail it by luck and a slow Ravel can't pass it (RAV-235).
// `pass` does the thing once, from the same start every time, and says how long it took.
//
// Over the limit is a failure at once on a quiet PC. While other programs use half of the CPUs, work and the
// steps between it take longer now and then, and one look can't tell that from a slow Ravel. Then it is done
// twice more and the fastest time decides: what makes Ravel slower makes its fastest time slower too. Twice
// the limit or more is a failure at once, busy or not: the repeats have a warm start, so they would hide a
// first time that is really that slow.
struct TimeLimitResult {
    bool ok { false };
    QString log; // every time that was measured, and why there was more than one
};
TimeLimitResult checkTimeLimit(qint64 limitMs, std::function<UnstarvedTimer::Reading()> const& pass);

} // namespace Ravel

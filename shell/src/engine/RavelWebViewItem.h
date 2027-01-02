#pragma once

#include "BackingStoreRelease.h"
#include "DisplayMetadata.h"
#include "DmaBufTextureImporter.h"
#include "ViewportResizeCoalescer.h"
#include "automation/UploadPolicy.h"
#include "credentials/CredentialTypes.h"
#include "lifecycle/DiscardBlockers.h"
#include "lifecycle/DiscardSnapshot.h"

#include <AK/Function.h>
#include <AK/NonnullRefPtr.h>
#include <AK/OwnPtr.h>
#include <AK/RefPtr.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibWebCommon/PixelUnits.h>
#include <LibWebView/Forward.h>

namespace WebView {
struct ContextMenuRequest;
class ExternalURLHandler;
}

namespace URL {
class URL;
class Origin;
}

namespace Web::UIEvents {
enum MouseButton : u8;
}

namespace Web::HTML {
struct PreparedNavigationDescriptor;
struct FileFilter;
struct WebViewHints;
}

#include <QColor>
#include <QElapsedTimer>
#include <QHash>
#include <QImage>
#include <QJSValue>
#include <QJsonArray>
#include <QPoint>
#include <QPointF>
#include <QPointer>
#include <QRectF>
#include <QQmlEngine>
#include <QQuickItem>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantMap>

#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>

class QFileDialog;
class QScreen;

namespace Ravel {

class RavelPageView;
struct HeldLinkNavigation;
class RavelWebViewRootNode;
class WaylandPageSurface;

class RavelWebViewItem;

// RAV-48: every live RavelWebViewItem, so the lifecycle engine can keep web views that aren't tabs
// (Peek, and any future one) awake: their renderer may be one a hidden, frozen tab also uses.
class RavelWebViewRegistry : public QObject {
    Q_OBJECT

public:
    static RavelWebViewRegistry* instance();
    QList<RavelWebViewItem*> views() const { return m_views; }

signals:
    // After QML set the view's properties (tabId tells a tab's view from the others).
    void viewAdded(Ravel::RavelWebViewItem* view);

private:
    friend class RavelWebViewItem;
    QList<RavelWebViewItem*> m_views;
};

class RavelWebViewItem : public QQuickItem {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(QString url READ url NOTIFY urlChanged)
    // FIX-04 (L4-81): True ONLY when the active view is a verified https:// page with no
    // TLS/certificate warning, no engine error page (about:error), and no renderer crash.
    Q_PROPERTY(bool connectionSecure READ connectionSecure NOTIFY connectionSecureChanged)
    Q_PROPERTY(bool hasTlsOrLoadError READ hasTlsOrLoadError NOTIFY connectionSecureChanged)
    // RAV-57 M6: the engine's id of this view's page view (-1 without one), which the engine's
    // download hook names when a page starts a download. No NOTIFY: DownloadGuard reads it on
    // demand, when a download asks, and never binds to it.
    Q_PROPERTY(qlonglong engineViewId READ engineViewId)
    Q_PROPERTY(QString title READ title NOTIFY titleChanged)
    Q_PROPERTY(QString hoveredUrl READ hoveredUrl NOTIFY hoveredUrlChanged)
    Q_PROPERTY(bool isLoading READ isLoading NOTIFY isLoadingChanged)
    Q_PROPERTY(qreal loadProgress READ loadProgress NOTIFY loadProgressChanged)
    Q_PROPERTY(bool canGoBack READ canGoBack NOTIFY canGoBackChanged)
    Q_PROPERTY(bool canGoForward READ canGoForward NOTIFY canGoForwardChanged)
    Q_PROPERTY(bool hasFrame READ hasFrame NOTIFY hasFrameChanged)
    Q_PROPERTY(QString presentationMode READ presentationMode NOTIFY presentationModeChanged)
    Q_PROPERTY(bool usesWaylandSubsurface READ usesWaylandSubsurface NOTIFY usesWaylandSubsurfaceChanged)
    Q_PROPERTY(bool overlayCovered READ overlayCovered WRITE setOverlayCovered NOTIFY overlayCoveredChanged)
    Q_PROPERTY(bool viewportLocked READ viewportLocked WRITE setViewportLocked NOTIFY viewportLockedChanged)
    Q_PROPERTY(bool resizeThrottleActive READ resizeThrottleActive WRITE setResizeThrottleActive NOTIFY resizeThrottleActiveChanged)
    Q_PROPERTY(QColor edgeFillColor READ edgeFillColor WRITE setEdgeFillColor NOTIFY edgeFillColorChanged)
    Q_PROPERTY(qreal cornerRadius READ cornerRadius WRITE setCornerRadius NOTIFY cornerRadiusChanged)
    Q_PROPERTY(QString faviconSource READ faviconSource NOTIFY faviconSourceChanged)
    Q_PROPERTY(QColor themeColor READ themeColor NOTIFY themeColorChanged)
    Q_PROPERTY(bool sharingDisplay READ sharingDisplay NOTIFY captureChanged)
    Q_PROPERTY(bool usingCamera READ usingCamera NOTIFY captureChanged)
    Q_PROPERTY(bool usingMicrophone READ usingMicrophone NOTIFY captureChanged)
    Q_PROPERTY(bool usingLocation READ usingLocation NOTIFY captureChanged)
    Q_PROPERTY(QVariantMap pageDialog READ pageDialog NOTIFY pageDialogChanged)
    Q_PROPERTY(bool isAudible READ isAudible NOTIFY isAudibleChanged)
    Q_PROPERTY(bool isMuted READ isMuted WRITE setMuted NOTIFY isMutedChanged)
    Q_PROPERTY(bool htmlFullscreen READ htmlFullscreen NOTIFY htmlFullscreenChanged)
    Q_PROPERTY(QString initialUrl READ initialUrl WRITE setInitialUrl NOTIFY initialUrlChanged)
    Q_PROPERTY(int tabId READ tabId WRITE setTabId NOTIFY tabIdChanged)
    Q_PROPERTY(QString workspaceProfileKey READ workspaceProfileKey WRITE setWorkspaceProfileKey NOTIFY workspaceProfileKeyChanged)
    Q_PROPERTY(bool skipInitialStartPage READ skipInitialStartPage WRITE setSkipInitialStartPage NOTIFY skipInitialStartPageChanged)
    Q_PROPERTY(bool deferredLoad READ deferredLoad WRITE setDeferredLoad NOTIFY deferredLoadChanged)
    Q_PROPERTY(bool pipHosted READ pipHosted WRITE setPipHosted NOTIFY pipHostedChanged)
    Q_PROPERTY(bool agentLive READ agentLive WRITE setAgentLive NOTIFY agentLiveChanged)
    Q_PROPERTY(bool privateSession READ privateSession WRITE setPrivateSession NOTIFY privateSessionChanged)
    Q_PROPERTY(bool essentialTab READ essentialTab WRITE setEssentialTab NOTIFY essentialTabChanged)
    Q_PROPERTY(QString workspaceId READ workspaceId WRITE setWorkspaceId NOTIFY workspaceIdChanged)
    Q_PROPERTY(qint64 webContentPid READ webContentPid NOTIFY webContentPidChanged)
    Q_PROPERTY(double zoomLevel READ zoomLevel WRITE setZoomLevel NOTIFY zoomLevelChanged)
    Q_PROPERTY(int findMatchIndex READ findMatchIndex NOTIFY findInPageChanged)
    Q_PROPERTY(int findMatchCount READ findMatchCount NOTIFY findInPageChanged)
    Q_PROPERTY(QString findQuery READ findQuery NOTIFY findInPageChanged)
    Q_PROPERTY(bool pasteConfirmationPending READ pasteConfirmationPending NOTIFY pasteConfirmationChanged)
    Q_PROPERTY(bool beforeUnloadPending READ beforeUnloadPending NOTIFY beforeUnloadChanged)
    // RAV-471: page asked to open a registered external Linux desktop app (unityhub://, vscode://, etc.).
    Q_PROPERTY(bool externalAppPromptPending READ externalAppPromptPending NOTIFY externalAppPromptChanged)
    Q_PROPERTY(QString externalAppPromptSite READ externalAppPromptSite NOTIFY externalAppPromptChanged)
    Q_PROPERTY(QString externalAppPromptAppName READ externalAppPromptAppName NOTIFY externalAppPromptChanged)
    Q_PROPERTY(QString externalAppPromptScheme READ externalAppPromptScheme NOTIFY externalAppPromptChanged)
    Q_PROPERTY(bool externalAppPromptCanAlwaysAllow READ externalAppPromptCanAlwaysAllow NOTIFY externalAppPromptChanged)
    // RAV-92: true while the page's focused element accepts text input (<input>, <textarea>, contenteditable).
    Q_PROPERTY(bool editableFieldFocused READ editableFieldFocused NOTIFY editableFieldFocusedChanged)
    // The page asks for the list of a <select> (or the suggestions of an <input list>) that it doesn't
    // draw itself. QML shows SelectPopup from this and answers with chooseSelectDropdownItem() or
    // dismissSelectDropdown(); until it answers, the page keeps that select open and refuses others.
    Q_PROPERTY(bool selectDropdownOpen READ selectDropdownOpen NOTIFY selectDropdownChanged)
    Q_PROPERTY(QVariantMap selectDropdown READ selectDropdown NOTIFY selectDropdownChanged)
    // The open request's id alone, so QML can check it without copying every row.
    Q_PROPERTY(QString selectDropdownRequestId READ selectDropdownRequestId NOTIFY selectDropdownChanged)
    Q_PROPERTY(bool vimInputBlocked READ vimInputBlocked WRITE setVimInputBlocked NOTIFY vimInputBlockedChanged)
    Q_PROPERTY(int blockedResourceCount READ blockedResourceCount NOTIFY contentBlockingChanged)
    Q_PROPERTY(int blockedSiteCount READ blockedSiteCount NOTIFY contentBlockingChanged)
    Q_PROPERTY(bool blockedSitesCapped READ blockedSitesCapped NOTIFY contentBlockingChanged)
    // RAV-56: the page's renderer crashed (upstream's crash overlay state) or stopped answering.
    Q_PROPERTY(bool crashed READ crashed NOTIFY crashStateChanged)
    Q_PROPERTY(bool crashedForMemory READ crashedForMemory NOTIFY crashStateChanged)
    Q_PROPERTY(QString crashedUrl READ crashedUrl NOTIFY crashStateChanged)
    Q_PROPERTY(QString crashDetails READ crashDetails NOTIFY crashStateChanged)
    Q_PROPERTY(bool unresponsive READ unresponsive NOTIFY unresponsiveChanged)
    // RAV-599: Ravel's own rules for assistants refused the page, so there is nothing on show.
    Q_PROPERTY(bool openRefused READ openRefused NOTIFY openRefusedChanged)

public:
    explicit RavelWebViewItem(QQuickItem* parent = nullptr);
    ~RavelWebViewItem() override;

    QString url() const { return m_url; }
    bool connectionSecure() const { return m_connectionSecure; }
    bool hasTlsOrLoadError() const { return m_hasTlsOrLoadError; }
    void invalidateConnectionSecure();
    void updateConnectionSecure();
#ifdef RAVEL_UNIT_TESTS
    void setConnectionStateForTesting(QString const& url, bool hasCommittedHttps, bool hasErrorOrCertWarning);
#endif
    QString title() const { return m_title; }
    // A new page is titled with its address until it gives a name of its own, if it ever does (RAV-250).
    bool titleIsPageAddress() const { return m_titleIsPageAddress; }
    QString hoveredUrl() const { return m_hoveredUrl; }
    void setHoveredUrl(QString const& url);
    bool isLoading() const { return m_isLoading || m_startupNavigationHeld || m_loadHeldForLookup; }
    qreal loadProgress() const { return m_loadProgress; }
    bool canGoBack() const { return m_canGoBack; }
    bool canGoForward() const { return m_canGoForward; }
    bool hasFrame() const { return m_hasFrame; }
    QString presentationMode() const { return m_presentationMode; }
    void setPresentationModeForTesting(QString const& mode) { setPresentationMode(mode); }
    bool usesWaylandSubsurface() const { return m_usesWaylandSubsurface; }
    void setUsesWaylandSubsurfaceForTesting(bool uses);
    bool isWaylandOverlayShowing() const;
    u64 waylandOverlayCommitCount() const;
    bool overlayCovered() const { return m_overlayCovered; }
    void setOverlayCovered(bool covered);
    bool vimInputBlocked() const { return m_vimInputBlocked; }
    void setVimInputBlocked(bool blocked);
    int blockedResourceCount() const { return m_blockedResourceCount; }
    int blockedSiteCount() const { return m_blockedSiteCount; }
    bool blockedSitesCapped() const { return m_blockedSitesCapped; }
    bool viewportLocked() const { return m_viewportLocked; }
    void setViewportLocked(bool locked);
    bool resizeThrottleActive() const { return m_resizeThrottleActive; }
    void setResizeThrottleActive(bool active);
    QColor edgeFillColor() const { return m_edgeFillColor; }
    void setEdgeFillColor(QColor const& color);
    qreal cornerRadius() const { return m_cornerRadius; }
    void setCornerRadius(qreal radius);
    u64 qtDmaBufImportCount() const;
    u64 qtDmaBufCacheHitCount() const;
    QString faviconSource() const { return m_faviconSource; }
    static QString faviconSiteKey(QString const& rawUrl);
    static bool isSameSiteForFavicon(QString const& urlA, QString const& urlB);
    void setFaviconSourceForTesting(QString const& faviconSource, QString const& forUrl = {});
    QColor themeColor() const { return m_themeColor; }
    bool sharingDisplay() const;
    bool usingCamera() const;
    bool usingMicrophone() const;
    bool usingLocation() const;
    Q_INVOKABLE void stopScreenSharing();
    QVariantMap pageDialog() const { return m_pageDialog; }
    Q_INVOKABLE void answerPageDialog(bool accept, QString const& value);
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;
    bool isAudible() const { return m_isAudible; }
    bool isMuted() const { return m_isMuted; }
    Q_INVOKABLE void setMuted(bool muted);
    bool htmlFullscreen() const { return m_htmlFullscreen; }
    Q_INVOKABLE void exitHtmlFullscreen();
    void setHtmlFullscreenForTesting(bool fullscreen);
    bool isViewportFullscreenForTesting() const;
    void sendSyntheticClickForTesting(
        qreal logicalX,
        qreal logicalY,
        Qt::MouseButton button = Qt::LeftButton,
        Qt::KeyboardModifiers modifiers = Qt::NoModifier);
    void updateCursorFromLadybirdForTesting(int standardCursor);
    void simulatePointerIdleForTesting();
    int hoverEnterCountForTesting() const { return m_hoverEnterCountForTesting; }
    int hoverMoveCountForTesting() const { return m_hoverMoveCountForTesting; }
    bool pointerHoveredForTesting() const { return m_pointerHovered; }
    int tabId() const { return m_tabId; }
    void setTabId(int tabId);
    // Per-Space label forwarded from TabManager's WorkspaceEntry.
    // Not an isolation boundary; see RAV-42 §0.1.
    // Actual cookie/storage isolation uses privateSession (WebView::IsPrivate::Yes/No).
    QString workspaceProfileKey() const { return m_workspaceProfileKey; }
    void setWorkspaceProfileKey(QString const& key);
    bool skipInitialStartPage() const { return m_skipInitialStartPage; }
    void setSkipInitialStartPage(bool skip);
    bool deferredLoad() const { return m_deferredLoad; }
    void setDeferredLoad(bool deferred);
    bool pipHosted() const { return m_pipHosted; }
    void setPipHosted(bool hosted);
    bool agentLive() const { return m_agentLive; }
    void setAgentLive(bool live);
    bool privateSession() const { return m_privateSession; }
    void setPrivateSession(bool isPrivate);
    bool essentialTab() const { return m_essentialTab; }
    void setEssentialTab(bool essential);
    QString workspaceId() const { return m_workspaceId; }
    void setWorkspaceId(QString const& workspaceId);
    Q_INVOKABLE bool isPageViewPrivate() const;
    // The page is still in a private session that was replaced since (Clear Sandbox, Sign out agents).
    bool isInReplacedSession() const;
    Q_INVOKABLE void recreatePageView();
    qint64 webContentPid() const { return m_webContentPid; }
    bool hasLivePageView() const { return m_pageView != nullptr; }
    // RAV-48: every process hosting a page of this tab (the top-level document's renderer plus the
    // renderers of its cross-site iframes), via upstream CanonicalTraversable::for_each_hosting_page.
    QList<qint64> hostingPids() const { return m_hostingPids; }
    // The same set, collected from upstream right now (UI-side, no IPC, no signal). Upstream
    // reports no event when a page gains a frame after it finished loading, so the lifecycle
    // engine never freezes or thaws from the cached hostingPids().
    QList<qint64> collectHostingPids() const;
    // RAV-48: Ravel-side reasons not to unload automatically, which upstream doesn't report:
    // files chosen in a file input (an unload can't bring them back) and a page that is the
    // result of a POST (reloading it with GET would lose it).
    bool hasSelectedFiles() const { return m_filesSelected; }
    bool showsPostResult() const;
    // Upstream's view of what keeps this tab from being unloaded (Ravel::DiscardBlocker bits).
    quint32 discardBlockers(DiscardReason reason) const;
    // Whether unloading this tab would let at least one process exit (so memory really comes back).
    bool discardingEndsAProcess() const;
    Q_INVOKABLE void unloadPageView();
    // RAV-192: gives this view's live page to the view `makeReceiver` creates (a new tab's), so a
    // page that started in Mini Ravel becomes a tab without reloading. The receiver must use the
    // same session; if nothing takes the page it comes straight back here and this returns false.
    Q_INVOKABLE bool canHandOverPage() const;
    // The page brought its zoom from Mini Ravel: the site's saved zoom waits until it navigates.
    bool zoomCameWithPage() const { return m_zoomCameWithPage; }
    // Whether a painted frame is at this view's own size (not still the size of the window the page left).
    Q_INVOKABLE bool frameFitsView(int frameWidth, int frameHeight) const;
    static bool handPageOver(RavelWebViewItem& from, std::function<void()> const& makeReceiver);
    void captureDiscardSnapshot(std::function<void(DiscardSnapshot)> callback, int timeoutMs = 250);
    void applyDiscardMediaGuard(DiscardSnapshot const& snapshot, bool allowAutoResumePlaying = false);
    void applyDiscardSnapshot(DiscardSnapshot const& snapshot, bool allowAutoResumePlaying = false);

    // RAV-48 step 3 (smart resume): upstream's unload flow, through DiscardBridge (design §5.1).
    // The pages save where the user was into the tab's session history, then Ravel's capture
    // script runs. `callback` runs once, on a later event-loop turn, with how that went
    // (DiscardPreparation: nothing to save, ready, upstream never said go within timeoutMs, or the
    // capture timed out); the snapshot is Ravel's own capture. The caller then calls
    // keepDiscardState() and drops the view, or declineDiscard().
    static constexpr int kDiscardRequestTimeoutMs = 2500;
    static constexpr int kDiscardCaptureTimeoutMs = 1000;
    void beginDiscard(
        DiscardReason reason,
        std::function<void(DiscardPreparation preparation, DiscardSnapshot snapshot)> callback,
        int timeoutMs = kDiscardRequestTimeoutMs);
    // Upstream keeps the tab's sessionStorage, mute state and history (snapshot.kept). False when
    // upstream refuses: the unload must not happen, or happens without them (manual unload).
    bool keepDiscardState(DiscardSnapshot& snapshot);
    void declineDiscard();
    // What the next page view restores before it loads anything: the kept state of this tab, and
    // the time-URL fallback for the current history entry. Dropped when the tab is sent elsewhere.
    void setPendingDiscardRestore(std::shared_ptr<KeptDiscardState> kept, QString const& pageUrl, QString const& resumeUrl);
    // Whether the last page view came back from a kept state (history + sessionStorage).
    bool lastLoadRestoredKeptState() const { return m_lastLoadRestoredKeptState; }
    // Verify modes: make upstream really refuse the next keep_state_for_discarding().
    void setRefuseNextKeepStateForTesting(bool refuse) { m_refuseNextKeepStateForTesting = refuse; }
    WebView::ViewImplementation const* pageViewPtr() const;
    qlonglong engineViewId() const;
    String pageViewHandle() const;
    // Whose the link the page is opening now is: a plain middle-click's, or a person's recent plain left-click's,
    // whatever was pressed since. That click then can't open another.
    enum class LinkClick { Other, PlainLeft, PlainMiddle };
    LinkClick takeClickForLink();
    // One new window per fresh activation, independent of where the link is routed.
    bool takePopupGesture();
    bool recentClickHadCtrlOrMiddleModifier() const;
    bool recentUserGestureForLinkRouting() const;
    // Whether the person clicked or pressed Enter or Space here just before the latest load started.
    bool loadStartFollowsPersonInput() const { return m_loadStartFollowsPersonInput; }
    void consumeRecentUserGestureForLinkRouting();
    bool recentAutomationInput() const;
    static void setPendingParentTraversable(
        WebView::CanonicalTraversable* traversable,
        std::optional<bool> parentIsPrivate = std::nullopt,
        bool parentHadUserGesture = false);
    static void setNewWebViewCallback(Function<String(RavelWebViewItem* sourceView, int sourceTabId, bool activate, Web::HTML::WebViewHints const& hints, WebView::CanonicalTraversable&)> callback);
    // The navigation a page started for a link that Ravel opens in Mini Ravel instead (RAV-189). Loading
    // this rather than the bare address keeps what the page sent with the click: the referrer (or
    // rel=noreferrer) and which site the click came from. Null when the page that started it is gone.
    using LinkNavigation = std::shared_ptr<HeldLinkNavigation const>;
    static LinkNavigation makeLinkNavigation(Web::HTML::PreparedNavigationDescriptor navigation);
    // The next Mini Ravel load of url uses navigation, once. A null navigation, or one to another address,
    // clears it, and the address loads as if it had been typed.
    static void targetPendingPeekNavigation(int tabId);
    static void setPendingPeekNavigation(QString const& url, LinkNavigation navigation, bool isPrivate);
    // Links on their way into Mini Ravel, and ended page processes the engine still keeps a record of.
    static int liveLinkNavigationsForTesting();
    static int endedPageProcessesForTesting();
    static String createStagingPageViewForNewTab(
        WebView::CanonicalTraversable& traversable,
        QString const& sourceUrl,
        QString const& sourceSpaceId,
        RavelWebViewItem* sourceView,
        bool isPrivate,
        bool routeSameSiteToPeek,
        bool forceBoundaryFallbackToPeek,
        bool hasOpener,
        bool createdFromUserGesture,
        std::function<void(QString const& targetUrl, LinkNavigation navigation)> onRouteToPeek,
        std::function<void()> onPromoteToTab);
    static void clearStagingNewTabViews();
    using CrossSiteLinkInterceptCallback = std::function<bool(int tabId, QString const& targetUrl, LinkNavigation navigation)>;
    static void setCrossSiteLinkInterceptCallback(CrossSiteLinkInterceptCallback callback);
    QImage const& lastFrameImage() const { return m_frameImage; }
    // Diagnostic-only frame capture (zero-copy presentation never copies frames during normal painting;
    // --render-check calls this once at the end to verify pixel variance on wayland-dmabuf frames).
    QImage captureDisplayedFrameImage() const;
#if RAVEL_BUILD_TESTS
    // Simulate a zero-copy Wayland DMA-BUF hidden tab where captureDisplayedFrameImage() is null.
    void setForceNullDisplayedFrameForTesting(bool force) { m_forceNullDisplayedFrameForTesting = force; }
#endif
    // Async fallback screenshot via Ladybird's take_screenshot(Visible) -> did_receive_screenshot
    // for offscreen/background agent tabs when no CPU backing store is cached.
    void captureScreenshotAsync(std::function<void(QImage)> callback);

    QString initialUrl() const { return m_initialUrl; }
    void setInitialUrl(QString const& url);

    Q_INVOKABLE void loadUrl(QString const& url);
    // RAV-193: the person typed or picked this address in Ravel itself, not in a page. Only such a load
    // has the address of a site that failed before looked up afresh.
    Q_INVOKABLE void loadUrlFromPerson(QString const& url);
    // The same for a tab whose view may not exist yet: its next load, whatever starts it. -1: Mini Ravel.
    static void expectLoadAskedByPerson(int tabId);
    void loadUrlFromAgent(QString const& url);
    void flushPendingStartupNavigation();
    Q_INVOKABLE void loadHtml(QString const& html);
    Q_INVOKABLE void goBack();
    Q_INVOKABLE void goForward();
    Q_INVOKABLE void reload();
    Q_INVOKABLE void stopLoading();

    // RAV-56 / RAV-103: crash card and idle-aware hang notice. A crashed page shows upstream's
    // crash state (the renderer was already replaced; reload() brings the page back). A visible
    // page in an exposed, non-minimised window is watched with a single-shot timer armed for the
    // exact next due time (every kHangHealthyPingMs of silence from the renderer), and stopped
    // whenever the tab is hidden or the window is hidden, unexposed, or minimised. A page that
    // answers no probe for kHangThresholdMs after the first unanswered ping is "not responding":
    // Wait checks again later, Reload ends the stuck renderer and reloads the page in a fresh one.
    static constexpr int kHangThresholdMs = 15000;
    static constexpr int kHangProbeTickMs = 500;
    // A visible exposed page is asked after kHangHealthyPingMs of silence from its renderer.
    static constexpr int kHangHealthyPingMs = 5000;
    static constexpr int kHangRetryPingMs = 2000;
    static constexpr int kHangInitialPingMs = 200;
    bool crashed() const { return m_crashed; }
    bool crashedForMemory() const { return m_crashedForMemory; }
    QString crashedUrl() const { return m_crashedUrl; }
    QString crashDetails() const { return m_crashDetails; }
    bool unresponsive() const { return m_unresponsive; }
    bool openRefused() const { return m_openRefused; }
    Q_INVOKABLE void reloadAfterProblem();
    Q_INVOKABLE void waitForUnresponsivePage();
    Q_INVOKABLE QString crashLogId() const { return m_lastCrashLogId; }
    Q_INVOKABLE bool copyCrashDetails();
    // --verify-crash: show the memory-limit card, which can't be triggered on demand.
    void setCrashStateForTesting(bool crashed, bool forMemory);
    // Tests: the page answered at least one hang probe since its renderer started.
    bool hangProbeHeardFromPageForTesting() const { return m_hangHeardSinceRendererStart; }
    bool hangProbeTimerActiveForTesting() const { return m_hangProbeTimer.isActive(); }
    void syncFromWindowExpose();
    // RAV-69: per-screen display metadata inspection & simulated-screen test hooks.
    int displayMetadataSyncCountForTesting() const { return m_displayMetadataSyncCount; }
    void notifyScreenChangedForTesting();
    void notifyRefreshRateChangedForTesting();
    void notifyScreenScaleChangedForTesting();
    Q_INVOKABLE void findInPage(QString const& query, bool caseSensitive = false);
    Q_INVOKABLE void findNext();
    Q_INVOKABLE void findPrevious();
    Q_INVOKABLE void endFindInPage();
    int findMatchIndex() const { return m_findMatchIndex; }
    int findMatchCount() const { return m_findMatchCount; }
    QString findQuery() const { return m_findQuery; }

    static constexpr double kMinZoomLevel = 0.50;
    static constexpr double kMaxZoomLevel = 3.00;
    static constexpr double kDefaultZoomLevel = 1.00;
    double zoomLevel() const;
    QString committedUrl() const;
    bool isCommittedHostMatching(QString const& targetUrl) const;
    Q_INVOKABLE double zoomIn(QString const& source = QStringLiteral("shortcut"));
    Q_INVOKABLE double zoomOut(QString const& source = QStringLiteral("shortcut"));
    Q_INVOKABLE double resetZoom(QString const& source = QStringLiteral("shortcut"));
    Q_INVOKABLE double setZoomLevel(double zoom, QString const& source = QStringLiteral("api"));
    void applySavedZoomLevel(double zoom, QString const& targetUrl = {});
    Q_INVOKABLE void copySelection();
    Q_INVOKABLE void requestSelectedText(QJSValue callback);
    void requestSelectedText(std::function<void(QString)> callback, int timeoutMs = 200);
    void setSelectedTextOverrideForTesting(QString const& text);
    void clearSelectedTextOverrideForTesting();
    Q_INVOKABLE void cutSelection();
    Q_INVOKABLE void pasteFromClipboard(bool plainTextOnly = false);
    Q_INVOKABLE void selectAll();
    bool pasteConfirmationPending() const { return m_pasteConfirmationPending; }
    Q_INVOKABLE void answerPasteConfirmation(bool allow);
    bool externalAppPromptPending() const { return m_externalAppPromptPending; }
    QString externalAppPromptSite() const { return m_externalAppPromptSite; }
    QString externalAppPromptAppName() const { return m_externalAppPromptAppName; }
    QString externalAppPromptScheme() const { return m_externalAppPromptScheme; }
    bool externalAppPromptCanAlwaysAllow() const { return m_externalAppPromptCanAlwaysAllow; }
    Q_INVOKABLE void answerExternalAppPrompt(bool allow, bool alwaysAllow = false);
    bool isEligibleForegroundPromptSurface() const;
#ifdef RAVEL_UNIT_TESTS
    void requestExternalAppConfirmationForTesting(
        QString const& targetUrl,
        QString const& initiatorOrigin,
        QString const& appName,
        QString const& handlerId,
        std::function<void(bool)> onComplete = {});
    void handleExternalUrlConfirmationRequestForTesting(
        URL::URL const& url,
        URL::Origin const& initiatorOrigin,
        WebView::ExternalURLHandler const& handler,
        Function<void(bool)> onComplete);
#endif
    // FIX-04 (L4-01): Prompts the user before launching a mailto: handler when Ladybird's
    // upstream ExternalURLAction::Launch skips on_request_external_url_confirmation.
    void requestExternalAppConfirmation(
        QString const& targetUrl,
        QString const& initiatorOrigin,
        QString const& appName,
        QString const& handlerId,
        std::function<void(bool)> onComplete);
    // Single production delivery guard shared by adopted staging views (ensurePageView) and unit tests.
    void scheduleAdoptedExternalUrlDelivery(
        std::function<void()> deliverRequest,
        std::function<void()> denyRequest,
        QString const& expectedSpaceId,
        bool expectedPrivate,
        QPointer<RavelWebViewItem> sourceView,
        bool hadSourceView,
        quint64 expectedSourceNavGen,
        std::shared_ptr<std::atomic<quint64>> stagingGenTracker = {},
        quint64 expectedStagingGen = 0);
    // Production WebContent crash handler invoked from m_pageView->on_web_content_crashed.
    void handleWebContentCrashed(QString const& crashReasonName);
    void bumpNavigationGenerationForTesting() { ++m_navigationGeneration; }
#if RAVEL_BUILD_TESTS
    void flushPageMetadataForTesting() { flushPageMetadata(); }
#endif
    bool beforeUnloadPending() const { return m_beforeUnloadPending; }
    bool editableFieldFocused() const { return m_editableFieldFocused; }
    Q_INVOKABLE bool hasLivePage() const;
    Q_INVOKABLE bool needsBeforeUnloadCheck() const;
    Q_INVOKABLE void requestClose();
    void requestCloseWithoutPrompting();
    void requestClosePreflight(std::function<void(bool)> onComplete);
    Q_INVOKABLE void answerBeforeUnload(bool leave);
    Q_INVOKABLE void cancelPendingBeforeUnload(bool sendAnswer, bool answerLeave = false, bool notifyDismissed = true);
    bool selectDropdownOpen() const { return m_selectDropdownRequestId.has_value(); }
    QVariantMap selectDropdown() const { return m_selectDropdown; }
    QString selectDropdownRequestId() const
    {
        return m_selectDropdownRequestId.has_value() ? QString::number(*m_selectDropdownRequestId) : QString();
    }
    // Answers the open request with the item whose id is itemId (the page sets the select's value and
    // fires input and change), or with no choice when itemId < 0.
    Q_INVOKABLE void chooseSelectDropdownItem(int itemId);
    Q_INVOKABLE void dismissSelectDropdown() { chooseSelectDropdownItem(-1); }
    Q_INVOKABLE void copyContextMenuImage();
    // Only --verify-essentials calls this today: no menu item saves a link yet (RAV-277).
    Q_INVOKABLE bool downloadContextUrl(QString const& rawUrl);
    Q_INVOKABLE void toggleContextMediaPlay();
    Q_INVOKABLE void toggleContextMediaMute();
    Q_INVOKABLE void extractReadabilityPayload(
        QJSValue callback,
        qreal contextX = -1,
        qreal contextY = -1,
        bool includeEmbedded = false);
    void extractReadabilityPayload(
        std::function<void(QVariantMap)> callback,
        qreal contextX = -1,
        qreal contextY = -1,
        int timeoutMs = 250,
        bool includeEmbedded = false);
    void extractReaderArticle(
        std::function<void(QString rawJson, quint64 navGen, QString url)> callback);
    void triggerContextMenuForTesting(QVariantMap const& context);
    // Looks for a login box: in the frame that has the focus, or (manualTrigger) in the page and all its frames.
    // The answer has the field's place in this item, the origin of the frame it is in, and a fieldToken that names
    // that very frame and document for fillCredentials(). If nothing can be filled, `reason` says why (with
    // blockedHost): otherSite, notSecure, unverifiable, hidden, loading, busy, readOnly, tooMany or none.
    Q_INVOKABLE void probeAutofillField(bool manualTrigger = false);
    void probeAutofillField(
        bool manualTrigger,
        std::function<void(QVariantMap)> callback,
        int timeoutMs = 600);
    int autofillProbeCountForTesting() const { return m_autofillProbeCountForTesting; }
    // How often a login was sent to a page's process at all.
    int fillScriptsSentForTesting() const { return m_fillScriptsSentForTesting; }
    int vimProbeCountForTesting() const { return m_vimProbeCountForTesting; }
    // Fills the login box of the frame fieldToken names (empty: of the page itself), if its origin is still
    // expectedOrigin and a box in a frame is in sight. `done` is told once the page has answered.
    bool hasCertificateWarning() const;
    void runBoostScript(QString script);
    void fillCredentials(
        QString const& expectedOrigin,
        std::shared_ptr<CredentialSecret> secret,
        bool totpOnly,
        QString const& targetFieldKind,
        QString const& fieldToken,
        CredentialFillDone done);
    // Simulates the pre-commit window after loadUrl() where m_url names a new origin
    // while the previous document is still active in WebContent (M1 navigation-race test).
    void setPendingUrlForNavigationRaceTesting(QString const& pendingUrl);
    void setFilePickerOverrideForTesting(QStringList const& paths);
    void clearFilePickerOverrideForTesting();

    // RAV-178: One-shot per-tab pre-armed file chooser for agent uploads, bound to navigation
    // generation and host, with immediate disarm callbacks and fd-verified delivery.
    enum class AgentFilePickerDisarmReason {
        Expired,
        Navigated,
        UserInput,
        Crashed,
        Closed,
        Cancelled,
    };
    struct ArmedFilePickerResult {
        bool accepted { false };
        bool allowMultiple { false };
        bool rejectedTooMany { false };
        bool rejectedChanged { false };
        QString changeError;
        QStringList deliveredPaths;
        QStringList acceptedTypeWarnings;
    };
    quint64 armAgentFilePicker(
        QVector<ApprovedUploadFile> const& approvedFiles,
        quint64 expectedNavGen,
        QString const& expectedHost,
        int timeoutMs,
        std::function<void(ArmedFilePickerResult const&)> onConsumed,
        std::function<void(AgentFilePickerDisarmReason)> onDisarmed);
    void disarmAgentFilePicker(quint64 token = 0, AgentFilePickerDisarmReason reason = AgentFilePickerDisarmReason::Cancelled);
    bool hasArmedAgentFilePicker() const { return m_armedAgentFilePicker.has_value(); }
    void sendAgentPointerClickCss(qreal cssX, qreal cssY);
    bool hasActiveFileDialog() const { return !m_activeFileDialog.isNull(); }
    int fileDialogOpenedCountForTesting() const { return m_fileDialogOpenedCountForTesting; }
    void resetFileDialogOpenedCountForTesting() { m_fileDialogOpenedCountForTesting = 0; }
    void closeActiveFileDialog();
    Q_INVOKABLE void syncViewportToSize(qreal logicalWidth, qreal logicalHeight);
    Q_INVOKABLE void runJavaScript(QString const& script);
    static constexpr int kDefaultJsEvalTimeoutMs = 1500;
    void evaluateJavaScript(
        QString const& script,
        std::function<void(QString const&)> callback,
        int timeoutMs = kDefaultJsEvalTimeoutMs);
    void evaluateJavaScriptIsolated(QString const& script,
        std::function<void(QString const&)> callback = {},
        int timeoutMs = kDefaultJsEvalTimeoutMs);
    void cancelPendingJsEvaluations();
    // Only the bridge's navigation guard uses this provenance. Discard,
    // Close and the page's own beforeunload protection stay independent.
    void noteAgentEditOnCleanPage() { m_agentOnlyEdits = !m_userInteractedSinceLoadStart; }
    bool hasOnlyAgentEdits() const { return m_agentOnlyEdits && !m_userInteractedSinceLoadStart; }
    quint64 navigationGeneration() const { return m_navigationGeneration; }
    enum class AgentRequest { Network, MainFrame, AwaitCommit, Subresource, NetworkRetry, SubresourceRetry, Popup, Upload, Screenshot };
    using AgentNetworkPolicy = std::function<bool(QString const&, AgentRequest, QString& pendingHost)>;
    void setInteractiveAgentPage(bool enabled) { m_interactiveAgentPage = enabled; }
    bool interactiveAgentPage() const { return m_interactiveAgentPage; }
    // The page on show was refused pictures, fonts or media while it was Interactive.
    bool lacksPageAssets() const { return m_lacksPageAssets; }
    void setAgentNetworkPolicy(AgentNetworkPolicy policy) { m_agentNetworkPolicy = std::move(policy); }
    bool allowsAgentRequest(QString const& url, AgentRequest kind) const
    {
        QString pendingHost;
        return m_agentNetworkPolicy && m_agentNetworkPolicy(url, kind, pendingHost);
    }
    QImage redactAgentFrames(QImage image) const;
    void enableConsoleCapture();
    void setConsoleCaptureAllowed(bool allowed);
    void setConsoleOriginValidator(std::function<bool(QString const& url)> validator);
    QJsonArray consoleMessages() const;
    bool dispatchAutomationKey(QString const& keyName);
    void applyColorScheme(bool dark);
    void syncSystemFocus();

    void shutdown();
    Q_INVOKABLE void detachForCleanClose(int timeoutMs = 3000);
    static void shutdownAllDetachedClosingViews();

    // Maps a Ladybird device-pixel context menu point (already scaled by DPR * zoom)
    // into clamped QML logical item DIPs, and back to CSS pixels for elementFromPoint().
    static QPointF mapDevicePointToLogicalItem(
        QPointF devicePoint,
        double devicePixelRatio,
        qreal itemWidth,
        qreal itemHeight);
    static QPoint mapLogicalItemPointToCss(qreal logicalX, qreal logicalY, double zoomLevel);
    static QStringList buildFilePickerNameFilters(Web::HTML::FileFilter const& acceptedFileTypes);
    static QRectF mapCssRectToLogicalItem(
        QRectF cssRect,
        double zoomLevel,
        qreal itemWidth,
        qreal itemHeight);
    static QString buildSafeFillScript(
        QString const& expectedOrigin,
        QStringView username,
        QStringView password,
        QStringView totp,
        bool totpOnly,
        QString const& targetFieldKind);

signals:
    void urlChanged();
    void connectionSecureChanged();
    void titleChanged();
    void hoveredUrlChanged();
    void isLoadingChanged();
    void loadProgressChanged();
    void canGoBackChanged();
    void canGoForwardChanged();
    void hasFrameChanged();
    void presentationModeChanged();
    void usesWaylandSubsurfaceChanged();
    void overlayCoveredChanged();
    void viewportLockedChanged();
    void resizeThrottleActiveChanged();
    void edgeFillColorChanged();
    void cornerRadiusChanged();
    void faviconSourceChanged();
    void themeColorChanged();
    void captureChanged();
    void pageDialogChanged();
    void isAudibleChanged();
    void isMutedChanged();
    void htmlFullscreenChanged();
    void initialUrlChanged();
    void pageViewUnloaded();
    void tabIdChanged();
    void workspaceProfileKeyChanged();
    void skipInitialStartPageChanged();
    void deferredLoadChanged();
    void pipHostedChanged();
    void agentLiveChanged();
    void agentFrameReady();
    void privateSessionChanged();
    void essentialTabChanged();
    void workspaceIdChanged();
    void webContentPidChanged();
    void crashStateChanged();
    void unresponsiveChanged();
    void openRefusedChanged();
    // The person pressed Reload on a refused page: it has to be theirs before it loads.
    void refusedPageWanted();
    // The set of processes hosting this tab's pages changed (process swap on cross-site navigation,
    // a new cross-site iframe process, a crash).
    void processSetChanged();
    // Emitted (synchronously) right before Ravel asks the page to load, reload or go back or
    // forward, so a sleeping tab is woken before the request reaches its renderer.
    void aboutToNavigate();
    void zoomLevelChanged();
    void zoomChangedByUser(double zoomLevel);
    void zoomActionCompleted(double zoomLevel, QString const& source);
    void findInPageChanged();
    void activateRequested();
    void closeRequested();
    void navigationStarted();
    void navigationCommitted(QString const& url);
    // The page's own request for `url` was allowed or refused.
    void mainFrameDecided(QString const& url);
    void userInteracted();
    void pointerPressed();
    // RAV-57 M6: the user left-clicked, or pressed Enter or Space outside a text field, in this view
    // (DownloadGuard's gesture signal).
    void userGesture();
    void loadFinished(QString const& url);
    // RAV-192: this view took over a live page that had already finished loading elsewhere, so no
    // loadFinished follows for it. For what a tab does once per page (History, Boosts).
    void pageAdopted(QString const& url);
    void framePainted(int width, int height);
    void contextMenuRequested(QVariantMap context);
    void autofillFieldDetected(QVariantMap context);
    void inlineAutofillDismissRequested();
    void pasteConfirmationChanged();
    void externalAppPromptChanged();
    void beforeUnloadChanged();
    void beforeUnloadRequested();
    void beforeUnloadAnswered(bool leave);
    void beforeUnloadDismissed();
    void editableFieldFocusedChanged();
    void selectDropdownChanged();
    void vimInputBlockedChanged();
    void contentBlockingChanged();

protected:
    void componentComplete() override;
    QSGNode* updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData* data) override;
    void geometryChange(QRectF const& newGeometry, QRectF const& oldGeometry) override;
    void itemChange(ItemChange change, ItemChangeData const& value) override;

    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseUngrabEvent() override;
    void hoverEnterEvent(QHoverEvent* event) override;
    void hoverMoveEvent(QHoverEvent* event) override;
    void hoverLeaveEvent(QHoverEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void inputMethodEvent(QInputMethodEvent* event) override;

private:
    friend class RavelPageView;
    QElapsedTimer m_primarySelectionGesture;
    QElapsedTimer m_middleClick;
    QVariantMap m_pageDialog;
    int m_pageDialogCount { 0 };
    void clearPageDialog();
    void cancelPageInteractions();
    void requestPageDialog(QString const& kind, QString const& origin, QString const& message, QString const& value = {});
    friend class RavelWebViewRootNode;
    friend struct DmaBufPresentationTest;

    void ensurePageView();
    void dispatchInitialOrPendingNavigation();
    bool isNavigationOnHold() const;
    void setStartupNavigationHeld(bool held);
    void setLoadHeldForLookup(bool held);
    void initWaylandPageSurface();
    void unloadPageViewInternal(OwnPtr<RavelPageView>* handover);
    void destroyWaylandPageSurface();
    void hideWaylandPageSurface();
    void syncHoverOverlay();
    void updateUsesWaylandSubsurface();
    void fallbackFromQtDmaBuf(QString const& reason);
    void fallbackFromWaylandSurface(char const* reason);
    void releaseCompletedQtDmaBufStores(Vector<BackingStoreId> const& completed);
    void releaseRetiredBackingStoresNoLongerPainted();
    void releaseAllRetiredBackingStores();
    QSize presentCurrentFrame(bool hasNewContent);
    void setPresentationMode(QString const& mode);
    void syncViewportGeometry();
    double effectiveDisplayDpr() const;
    bool isActiveForDisplaySync() const;
    void syncScreenConnections(QScreen* screen);
    void syncDisplayMetadata(bool force = false);
    void handleScreenChange(QScreen* screen);
    void handleScreenScaleChanged();
    void handleScreenGeometryChanged();
    void flushDirtyScreenRects();
    void dispatchViewportResize(ViewportResizeCoalescer::DispatchRequest const& request);
    void flushPendingViewportResizeAfterFrame(QSize presentedPixelSize);
    QColor effectiveBackgroundColor() const;
    void syncWindowConnections(QQuickWindow* window);
    void handleFrameReady();
    void handleScreenshotBitmap(QImage const& image);
    void cancelPendingScreenshots();
    void handleParentWindowCommitted();
    bool deferBackingStoreReleaseIfHeld(u64 pageId, u64 compositorContextId, i32 bitmapId);
    void setCanGoBack(bool value);
    void setCanGoForward(bool value);
    void setLoadProgress(qreal value);
    friend struct PageMetadataTest;
    friend struct PopupGestureTest;
    void queuePageTitle(Utf16String const&, QString const& address);
    void queuePageUrl(QString const&);
    void queueFavicon(Optional<Gfx::Bitmap const&>);
    void flushPageTitle();
    void flushPageUrl();
    void flushFavicon();
    void flushPageMetadata();
    void updateCursorFromLadybird(int standardCursor);
    void applyWebCursor(Qt::CursorShape shape);
    void resetHiddenCursor();
    void handleEnterHtmlFullscreen();
    void handleExitHtmlFullscreenFromWeb();
    void handleContextMenuRequest(WebView::ContextMenuRequest const& request);
    void emitContextMenuWithSelection(QVariantMap ctx, QString const& rawSelectedText);
    void fetchSelectedTextAsync(int timeoutMs, std::function<void(QString)> callback);
    bool handleBrowserKeyPreFilter(QKeyEvent* event, Qt::KeyboardModifiers* cleanModsOut = nullptr);
    bool applyUrlChange(QString const& serialized);
    void scheduleAutofillFocusProbe();
    void dispatchNextJsEvaluation();
    void updateWebContentPid();
    bool refreshHostingPids();
    void resetFindState();
    void setZoomLevelInternal(double zoom, bool notifyUser, QString const& source, QString const& targetUrl = {});
    void handleEngineZoomChanged();
    void syncEngineHostZoomSetting(double zoom);
    void cancelPendingPasteConfirmation(bool answerDeny = false);
    void handleExternalUrlConfirmationRequest(
        URL::URL const& url,
        URL::Origin const& initiatorOrigin,
        WebView::ExternalURLHandler const& handler,
        Function<void(bool)> onComplete);
    void handleExternalUrlConfirmationInternal(
        QString const& targetUrl,
        QString const& rawOrigin,
        QString const& appName,
        QString const& handlerId,
        Function<void(bool)> onComplete,
        WebView::ExternalURLHandler const* engineHandler = nullptr);
    void cancelPendingExternalAppPrompt(bool answerDeny = false);
    void loadUrlInternal(QString const& url, bool fromAgent);
    LinkNavigation takePendingPeekNavigation(QString const& url) const;
    void releaseSettledLinkNavigationsSoon();
    void shutdownInternal(bool detachForCleanClose, int detachedCloseTimeoutMs);
    void resetPendingPageWorkForTeardown();
    void teardownPageViewState();
    void replayBufferedVimKeys();
    void cancelPendingVimProbe(bool replayKeys);

    struct BufferedVimKey {
        bool isPress { true };
        int key { 0 };
        Qt::KeyboardModifiers modifiers { Qt::NoModifier };
        QString text;
        bool autoRepeat { false };
    };

    struct PendingJsEvaluation {
        quint64 requestId { 0 };
        quint64 generation { 0 };
        int timeoutMs { kDefaultJsEvalTimeoutMs };
        QString script;
        std::function<void(QString const&)> callback;
    };

    struct ConsoleEntry {
        QString origin;
        QString level;
        QString text;
        qint64 timestampMs { 0 };
    };
    static constexpr size_t kMaxConsoleEntries = 100;
    static QString normalizedOriginKey(QString const& rawUrl);
    void clearFaviconIfCrossSite(QString const& prevUrl, QString const& nextUrl);

    struct PendingBackingStoreRelease {
        u64 page_id { 0 };
        u64 compositor_context_id { 0 };
        i32 bitmap_id { -1 };
        bool qtDmaBuf { false };
        std::chrono::steady_clock::time_point queuedAt { std::chrono::steady_clock::now() };
        bool stallReported { false };
    };
    void syncDmaBufReleaseTimer();
    void retryDmaBufReleases(bool fromExpose);
    void discardPendingDmaBufFrame();
    void retireDmaBufStores(u64 pageId, ReadonlySpan<i32> ids, bool all);
    void releaseBackingStoreEntry(PendingBackingStoreRelease const& entry);
    void flushUnheldBackingStoreReleases();
    bool installHeldDmaBufNodeForTesting(QSGNode* rootNode, QSGTexture* texture, QSizeF contentSize);
    bool hasHeldDmaBufNodeForTesting(QSGNode* rootNode, QSGTexture* expectedTexture = nullptr, QSizeF* contentSizeOut = nullptr) const;
    DmaBufTextureImporter* ensureImporterForTesting(QSGNode* rootNode);

    struct RetiredBackingStore {
        u64 page_id { 0 };
        i32 bitmap_id { -1 };
        u64 device { 0 };
        u64 inode { 0 };
        NonnullRefPtr<BackingStoreRelease> release;
    };

    struct PendingQtDmaBufFrame {
        Gfx::SharedImageBuffer const* shared_image_buffer { nullptr };
        u64 page_id { 0 };
        u64 compositor_context_id { 0 };
        i32 bitmap_id { -1 };
        u64 device { 0 };
        u64 inode { 0 };
        int buf_w { 0 };
        int buf_h { 0 };
        int frame_w { 0 };
        int frame_h { 0 };
        u32 drm_format { 0 };
        u64 modifier { 0 };
        double dpr { 1.0 };
        bool valid { false };
    };

    struct RenderSideState;
    static void postQtDmaBufReleasesToGui(
        std::shared_ptr<RenderSideState> state,
        Vector<BackingStoreId> completed,
        bool requestWindowUpdate);

    OwnPtr<RavelPageView> m_pageView;
    OwnPtr<WaylandPageSurface> m_pageSurface;
    QTimer m_dmaBufReleaseTimer;
    Vector<PendingBackingStoreRelease> m_backingStoresWaitingForRelease;
    Vector<RetiredBackingStore> m_retiredBackingStores;
    PendingQtDmaBufFrame m_pendingQtDmaBufFrame;
    std::shared_ptr<QtDmaBufLeaseTracker> m_qtDmaBufLeaseTracker;
    std::shared_ptr<RenderSideState> m_renderState;
    bool m_qtDmaBufEnabled { false };
    bool m_qtDmaBufFailed { false };
    bool m_waylandSurfaceFailed { false };
    bool m_usesWaylandSubsurface { false };
    bool m_usesWaylandSubsurfaceOverride { false };
    bool m_waylandPendingNewContent { false };
    bool m_overlayCovered { false };
    qreal m_cornerRadius { 0.0 };
    u64 m_synchronizedCommitCount { 0 };
    QPoint m_lastSyncedSceneOrigin;
    std::atomic<bool> m_waylandDmaBufActive { false };
    std::atomic<bool> m_sceneOriginResyncPending { false };

    QString m_overlayUrl;
    QPoint m_overlaySurfaceOrigin;
    QSize m_overlayViewSize;
    QSize m_overlayPillSize;
    int m_overlayMaxPillWidth { 0 };
    double m_overlayDpr { 0.0 };

    QString m_url;
    QString m_title;
    bool m_titleIsPageAddress { false };
    QString m_hoveredUrl;
    QString m_lastContextSelectedText;
    quint64 m_contextMenuRequestGeneration { 0 };
    std::optional<QString> m_selectedTextOverrideForTesting;
    QTimer m_titleTimer;
    QTimer m_urlTimer;
    QTimer m_faviconTimer;
    QString m_queuedTitle;
    bool m_queuedTitleIsAddress { false };
    QString m_queuedUrl;
    RefPtr<Gfx::Bitmap const> m_queuedFavicon;
    QString m_faviconSource;
    QString m_faviconUrl;
    QColor m_themeColor;
    QString m_initialUrl;
    QString m_pendingUrl;
    QString m_pendingHtml;
    bool m_pendingUrlFromAgent { false };
    bool m_pendingStartupReload { false };
    bool m_hasDispatchedInitialNavigation { false };
    bool m_agentOnlyEdits { false };
    bool m_userInteractedSinceLoadStart { false };
    bool m_startupNavigationHeld { false };
    bool m_loadStartFollowsPersonInput { false };
    bool m_loadHeldForLookup { false }; // RAV-193: a retry waits for a fresh address lookup
    QString m_presentationMode { QStringLiteral("none") };
    int m_tabId { -1 };
    QString m_workspaceProfileKey { QStringLiteral("space-default") };
    qreal m_loadProgress { 0.0 };
    bool m_isLoading { false };
    bool m_isAudible { false };
    bool m_isMuted { false };
    bool m_htmlFullscreen { false };
    bool m_swallowNextEscapeKeyUp { false };
    bool m_canGoBack { false };
    bool m_canGoForward { false };
    bool m_hasFrame { false };
    bool m_skipInitialStartPage { false };
    bool m_deferredLoad { false };
    bool m_pipHosted { false };
    bool m_agentLive { false };
    bool m_privateSession { false };
    bool m_essentialTab { false };
    QString m_workspaceId;
    std::deque<std::function<void(QImage)>> m_pendingScreenshots;
    quint64 m_activeScreenshotRequestId { 0 };
    qint64 m_webContentPid { 0 };
    QList<qint64> m_hostingPids;
    bool m_filesSelected { false };
    enum class DiscardPhase {
        Idle,
        WaitingForUpstream,
        Capturing,
        AwaitingDecision,
    };
    void handleUpstreamReadyToDiscard();
    void finishDiscardRequest(DiscardPreparation preparation, DiscardSnapshot snapshot);
    DiscardPhase m_discardPhase { DiscardPhase::Idle };
    quint64 m_discardGeneration { 0 };
    std::function<void(DiscardPreparation, DiscardSnapshot)> m_discardCallback;
    std::shared_ptr<KeptDiscardState> m_pendingRestore;
    QString m_pendingRestorePageUrl;
    QString m_pendingRestoreResumeUrl;
    bool m_lastLoadRestoredKeptState { false };
    bool m_refuseNextKeepStateForTesting { false };
    bool m_viewportLocked { false };
    bool m_viewportSyncDeferred { false };
    bool m_resizeThrottleActive { false };
    ViewportResizeCoalescer m_resizeCoalescer;
    QTimer m_resizeWatchdogTimer;
    QTimer m_dragResizeThrottleTimer;
    void clearPendingLateAutofillProbe();
    QTimer m_autofillFocusProbeTimer;
    bool m_pendingLateAutofillProbe { false };
    QElapsedTimer m_pendingLateAutofillProbeTimer;
    quint64 m_pendingLateAutofillProbeGen { 0 };
    quint64 m_pendingLateAutofillProbeNavGen { 0 };
    quint64 m_inlineAutofillGeneration { 0 };
    int m_autofillProbeCountForTesting { 0 };
    int m_fillScriptsSentForTesting { 0 };
    int m_vimProbeCountForTesting { 0 };
    QTimer m_jsEvalTimeoutTimer;
    void syncCrashStateFromPageView(bool active);
    void refreshCrashDetails();
    void releaseCrashDiagnostics();
    void clearCrashAndHangState();
    void scheduleCrashRecoveryRepresent();
    bool shouldProbeForHang() const;
    void scheduleNextHangProbe();
    void noteHangRendererMessage();
    void hangProbeTick();
    void resetHangProbe(bool rendererChanged = true);
    void syncHangProbeTimer();
    void setUnresponsive(bool unresponsive);
    bool blockIfDisallowedAboutWebUi(QString const& serializedUrl);
    enum class PeekInterceptSource {
        LoadingState,
        ViewLoadStart,
        ListenerLoadStart,
    };
    bool maybeInterceptUncommittedNavigationForPeek(PeekInterceptSource source);
    void clearPeekLoadStartSwallow();
    u64 m_navigationListenerId { 0 };
    bool m_blockingAboutWebUi { false };
    bool m_interceptingNavigationForPeek { false };
    bool m_swallowViewLoadStartAfterPeekIntercept { false };
    bool m_swallowListenerLoadStartAfterPeekIntercept { false };
    quint64 m_peekInterceptSwallowGen { 0 };
    bool m_crashed { false };
    bool m_connectionSecure { false };
    bool m_hasTlsOrLoadError { false };
    bool m_pendingNavigationUnverified { true };
    bool m_crashedForMemory { false };
    QString m_crashedUrl;
    QString m_crashDetails;
    QString m_lastCrashReason;
    QString m_lastCrashLogId;
    qint64 m_lastCrashedPid { 0 };
    qint64 m_lastCrashTimestampMs { -1 };
    quint64 m_crashDetailsSerial { 0 };
    bool m_crashDiagnosticsRegistered { false };
    bool m_crashDiagnosticsRegisteredPrivate { false };
    bool m_unresponsive { false };
    bool m_reloadWhenCrashStateShows { false };
    quint64 m_reloadKillSerial = 0;
    quint64 m_crashRepresentSerial = 0;
    QTimer m_hangProbeTimer;
    bool m_interactiveAgentPage { false };
    bool m_lacksPageAssets { false };
    bool m_openRefused { false };
    void setOpenRefused(bool refused);
    AgentNetworkPolicy m_agentNetworkPolicy;
    QElapsedTimer m_consoleWindow;
    int m_consoleCount { 0 };
    QElapsedTimer m_hangClock;
    quint64 m_nextHangPingId { 1 };
    int m_hangPingsOutstanding { 0 };
    qint64 m_hangUnansweredSinceMs { -1 };
    qint64 m_hangLastPingSentMs { -1 };
    qint64 m_hangLastReplyMs { -1 };
    bool m_hangHeardSinceRendererStart { false };
    qint64 m_hangWaitUntilMs { -1 };
    QHash<quint64, std::function<void(QString const&)>> m_isolatedEvaluations;
    std::deque<PendingJsEvaluation> m_jsEvalQueue;
    bool m_jsEvalInFlight { false };
    quint64 m_jsEvalGeneration { 0 };
    quint64 m_nextJsEvalId { 1 };
    quint64 m_jsEvalInFlightId { 0 };
    quint64 m_navigationGeneration { 0 };

    QColor m_edgeFillColor { QColor(0x11, 0x13, 0x18) };
    QColor m_backgroundColor { QColor(0x11, 0x13, 0x18) };
    bool m_hasPageBackgroundColor { false };
    QImage m_frameImage;
    double m_frameDevicePixelRatio { 1.0 };
    bool m_frameDirty { false };

    quint64 m_lastClickTimestamp { 0 };
    QPointF m_lastClickPosition;
    Qt::MouseButton m_lastClickButton { Qt::NoButton };
    Qt::MouseButtons m_mouseButtonsPressed { Qt::NoButton };
    Qt::KeyboardModifiers m_lastMouseModifiers { Qt::NoModifier };
    Qt::MouseButton m_lastMouseButton { Qt::NoButton };
    QElapsedTimer m_lastMouseEventTimer;
    // RAV-357: the clicks the page has yet to answer, oldest first, and those it answered lately that can still open a
    // link. The engine sends a page its input in order and says when the page is done with each part.
    struct PageClick {
        Web::UIEvents::MouseButton button {};
        bool plain { false }; // no modifier key
        bool onLink { false };
        bool otherInputSince { false };
        bool opened { false };
        quint64 press { 0 };
        quint64 release { 0 }; // 0 while the button is held
        QElapsedTimer age; // since the press, the release, or the page's answer to it
        QElapsedTimer linkGesture; // m_lastLinkGestureTimer at the release
        QElapsedTimer popupGesture; // starts once at the press, never renewed by release
        bool isPlain(Web::UIEvents::MouseButton which) const { return plain && button == which; }
    };
    void notePagePress(Web::UIEvents::MouseButton button, Qt::KeyboardModifiers modifiers);
    void notePageRelease(Web::UIEvents::MouseButton button, Qt::KeyboardModifiers modifiers);
    void notePageAnswered(Web::UIEvents::MouseButton button, bool release);
    void noteOtherPageInput();
    void dropPressedPageClicks();
    void dropAnsweredPageClicks();
    bool pageStillAnswers(PageClick const& click) const;
    QList<PageClick>::iterator clickForLink();
    void notePopupKeyPress(QKeyEvent const& event);
    void clearPopupGestures();
    QList<PageClick> m_pageClicks;
    quint64 m_pageClickInputs { 0 };
    quint64 m_pageClickInputsAnswered { 0 };
    quint64 m_lastPopupInput { 0 };
    quint64 m_consumedPopupInput { 0 };
    QElapsedTimer m_lastPopupGesture;
    QElapsedTimer m_lastLinkGestureTimer;
    QElapsedTimer m_lastAutomationKeyTimer;
    int m_clickCount { 0 };
    bool m_pointerHovered { false };
    bool m_hasLastHoverPosition { false };
    QPointF m_lastHoverPosition;
    QElapsedTimer m_lastHoverMoveTimer;
    int m_hoverEnterCountForTesting { 0 };
    int m_hoverMoveCountForTesting { 0 };
    QMetaObject::Connection m_screenChangedConnection;
    QMetaObject::Connection m_screenRefreshRateConnection;
    QMetaObject::Connection m_screenDpiConnection;
    QMetaObject::Connection m_screenGeometryConnection;
    QMetaObject::Connection m_screenDestroyedConnection;
    QPointer<QScreen> m_observedScreen;
    bool m_hasAppliedDisplayMetadata { false };
    Optional<u64> m_appliedDisplayId;
    double m_appliedRefreshRate { DisplayMetadataRegistry::kDefaultRefreshRate };
    Optional<float> m_appliedHdrHeadroom;
    bool m_screenRectsDirty { false };
    int m_displayMetadataSyncCount { 0 };
    QMetaObject::Connection m_windowVisibleConnection;
    QMetaObject::Connection m_windowVisibilityConnection;
    QMetaObject::Connection m_windowActiveConnection;
    QMetaObject::Connection m_beforeSynchronizingConnection;
    QMetaObject::Connection m_afterRenderingConnection;
    QMetaObject::Connection m_renderFrameSwappedConnection;
    QMetaObject::Connection m_frameSwappedConnection;
    QMetaObject::Connection m_darkModeConnection;
    QMetaObject::Connection m_configAccentConnection;
    bool m_lastAppliedDarkMode { true };
    QColor m_lastAppliedAccent;
    bool m_hasAppliedColorScheme { false };
    QPointer<QQuickWindow> m_lastWindow;
    double m_zoomLevel { kDefaultZoomLevel };
    bool m_zoomCameWithPage { false };
    bool m_syncingEngineZoom { false };
    bool m_inShellZoomCall { false };
    bool m_applyingSavedZoom { false };
    bool m_hasRecentCtrlWheel { false };
    QElapsedTimer m_lastCtrlWheelTimer;
    int m_findMatchIndex { -1 };
    int m_findMatchCount { 0 };
    QString m_findQuery;
    QPointer<QFileDialog> m_activeFileDialog;
    int m_fileDialogOpenedCountForTesting { 0 };
    std::optional<QStringList> m_filePickerOverrideForTesting;
    struct ArmedAgentFilePicker {
        quint64 token { 0 };
        QVector<ApprovedUploadFile> files;
        quint64 expectedNavGen { 0 };
        QString expectedHost;
        QString origin;
        QElapsedTimer age;
        std::function<void(ArmedFilePickerResult const&)> onConsumed;
        std::function<void(AgentFilePickerDisarmReason)> onDisarmed;
    };
    std::optional<ArmedAgentFilePicker> m_armedAgentFilePicker;
    quint64 m_nextAgentFilePickerToken { 1 };
    QTimer m_armedAgentFilePickerTimer;
    Function<void(bool)> m_pendingPasteConfirmationCallback;
    bool m_pasteConfirmationPending { false };
    Function<void(bool)> m_pendingExternalUrlCallback;
    WebView::ExternalURLHandler const* m_pendingExternalUrlEngineHandler { nullptr };
    QString m_pendingExternalUrlTarget;
    bool m_externalAppPromptPending { false };
    QString m_externalAppPromptOrigin;
    QString m_externalAppPromptSite;
    QString m_externalAppPromptAppName;
    QString m_externalAppPromptScheme;
    QString m_externalAppPromptHandlerId;
    QString m_externalAppPromptSpaceId;
    bool m_externalAppPromptIsPrivate { false };
    bool m_externalAppPromptCanAlwaysAllow { false };
    quint64 m_externalAppPromptNavGen { 0 };
    Function<void(bool)> m_pendingBeforeUnloadCallback;
    bool m_beforeUnloadPending { false };
    bool m_editableFieldFocused { false };
    bool m_visibilityBoostedForCloseCheck { false };
    bool m_closeBeforeUnloadInFlight { false };
    bool m_autoAcceptAgentNavigationBeforeUnload { false };
    QTimer m_agentNavBeforeUnloadTimer;
    void restoreVisibilityAfterCloseCheck();
    std::optional<u64> m_selectDropdownRequestId;
    u64 m_lastSelectDropdownRequestId { 0 };
    QVariantMap m_selectDropdown;
    int m_selectDropdownSerial { 0 };
    QRectF m_selectDropdownLastAnchor;
    bool m_selectDropdownJustDismissed { false };
    bool m_selectDropdownIsDataList { false };
    bool m_swallowSelectAnchorRelease { false };
    void showSelectDropdown(u64 requestId, QVariantMap request);
    void clearSelectDropdown();
    std::deque<ConsoleEntry> m_consoleEntries;
    bool m_consoleCaptureActive { false };
    bool m_consoleCaptureAllowed { false };
    QString m_lastConsoleOrigin;
    std::function<bool(QString const& url)> m_consoleOriginValidator;
    bool m_vimInputBlocked { false };
    int m_blockedResourceCount { 0 };
    int m_blockedSiteCount { 0 };
    bool m_blockedSitesCapped { false };
    bool m_vimProbeInFlight { false };
    quint64 m_vimProbeGeneration { 0 };
    QTimer m_vimProbeTimeoutTimer;
    std::deque<BufferedVimKey> m_vimBufferedKeys;
    QSet<int> m_swallowNextVimKeyUps;
#if RAVEL_BUILD_TESTS
    bool m_forceNullDisplayedFrameForTesting { false };
#endif
};

}

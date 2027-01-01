#pragma once

#include "DmaBufTextureImporter.h"
#include "RavelWebViewItem.h"

#include <LibGfx/Bitmap.h>
#include <LibURL/Origin.h>
#include <LibURL/URL.h>
#include <LibWebView/ExternalURLHandler.h>

#include <QPointer>
#include <QQuickWindow>
#include <QString>

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#ifdef RAVEL_SCROLL_BENCH
#include <chrono>
#endif

namespace Ravel {

// Shared by the RavelWebViewItem*.cpp files only.

struct RavelWebViewItem::RenderSideState {
    std::mutex mutex;
    std::weak_ptr<DmaBufTextureImporter> importer;
    std::atomic<bool> alive { true };
    // Only read/written on the GUI thread! Render-thread callbacks post to QCoreApplication::instance()
    // capturing std::shared_ptr<RenderSideState> by value and never touch these pointers off the GUI thread.
    QPointer<RavelWebViewItem> owner;
    QPointer<QQuickWindow> window;
};

namespace RavelWebViewItemInternal {

// Shared visibility and Space checks for page prompts and the user's file picker.
bool isForegroundPage(RavelWebViewItem const&);

// Raw incoming favicon bitmap limits shared across on_favicon_change, queueFavicon,
// and encode_favicon_data_url (RAV-569). Allows standard high-res site icons (e.g. 192x192,
// 256x256, 512x512, up to 1024x1024 @ 32bpp = 4 MiB) to reach the 64x64 downscaler while
// rejecting oversized backing stores before retaining or encoding.
inline constexpr int kMaxRawFaviconDim = 1024;
inline constexpr u64 kMaxRawFaviconBytes = 4ULL * 1024ULL * 1024ULL;

inline bool isBoundedRawFavicon(Gfx::Bitmap const& bitmap)
{
    int const width = bitmap.width();
    int const height = bitmap.height();
    return width > 0 && height > 0
        && width <= kMaxRawFaviconDim && height <= kMaxRawFaviconDim
        && static_cast<u64>(bitmap.pitch()) <= kMaxRawFaviconBytes / static_cast<u64>(height);
}

#ifdef RAVEL_SCROLL_BENCH
inline double scroll_bench_trace_ms()
{
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}
#endif

// Takes every callback off a page view before something else takes it over (RavelWebViewItemPage.cpp).
void clearAllPageViewCallbacks(RavelPageView& view);

// A page view on its way to the next item that starts one: a new tab from a link, or a page handed over
// (RavelWebViewItemPage.cpp).
extern OwnPtr<RavelPageView> s_pendingAdoptedPageView;
extern std::optional<bool> s_pendingAdoptedIsPrivate;
extern std::optional<QString> s_pendingAdoptedSpaceId;

// RAV-471: external-app confirmation requested on a hidden staging view before tab adoption.
struct PendingAdoptedExternalUrlRequest {
    URL::URL url;
    URL::Origin initiatorOrigin;
    NonnullRefPtr<WebView::ExternalURLHandler> handler;
    Function<void(bool)> onComplete;
    QString sourceSpaceId;
    bool isPrivate { false };
    QPointer<RavelWebViewItem> sourceView;
    bool hadSourceView { false };
    quint64 sourceNavigationGeneration { 0 };
    std::shared_ptr<std::atomic<quint64>> stagingGenTracker;
    quint64 expectedStagingGen { 0 };
};
extern std::optional<PendingAdoptedExternalUrlRequest> s_pendingAdoptedExternalUrl;

// RAV-189: the link Mini Ravel is about to load (RavelWebViewItemNavigation.cpp).
struct PendingPeekNavigation {
    int tabId { -1 };
    QString url;
    RavelWebViewItem::LinkNavigation navigation;
    bool isPrivate { false };
    quint64 generation { 0 };
};
extern PendingPeekNavigation s_pendingPeekNavigation;

} // namespace RavelWebViewItemInternal

} // namespace Ravel

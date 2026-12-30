#pragma once

#include "FailedHostLookups.h"
#include "RavelWebApplication.h"
#include "RavelWebViewItem.h"
#include "WaylandGpu.h"
#include "lifecycle/DiscardBridge.h"

#include <AK/kmalloc.h>
#include <AK/NeverDestroyed.h>
#include <AK/NonnullOwnPtr.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/ShareableBitmap.h>
#include <LibGfx/SharedImageBuffer.h>
#include <LibGfx/VulkanContext.h>
#include <LibGfx/VulkanImage.h>
#include <LibWebCommon/Clipboard/SystemClipboard.h>
#include <LibWebCommon/HTML/PreparedNavigationDescriptor.h>
#include <LibWebView/Application.h>
#include <LibWebView/CanonicalNavigation.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/ContextMenuRequest.h>
#include <LibWebView/NavigationLoader.h>
#include <LibWebView/ViewImplementation.h>
#include <LibWebView/WebContentPage.h>

#include <QGuiApplication>
#include <QPointer>
#include <QScreen>

#include <algorithm>
#include <cmath>

namespace Ravel {

// What a RavelWebViewItem::LinkNavigation keeps while the link is on its way into Mini Ravel. The tab it was
// clicked in may close meanwhile.
struct HeldLinkNavigation {
    // With the page the link is from, and the blob URL it names, if any.
    WebView::WebContentPage::NavigationFromPage from_page;
    // `from_page` names the page's process only weakly, and the engine still asks for that process once Mini
    // Ravel's page agrees to unload. This doesn't keep the process itself running.
    NonnullRefPtr<WebView::WebContentClient> client;
};

// The engine's own view of one page (Ladybird's ViewImplementation), and what it tells its RavelWebViewItem.
class RavelPageView final : public WebView::ViewImplementation {
public:
    AK_ALLOC_WITH_KMALLOC;

    static ErrorOr<NonnullOwnPtr<RavelPageView>> try_create(
        RavelWebViewItem* owner,
        Core::AnonymousBuffer theme,
        Gfx::IntSize initial_viewport,
        double initial_dpr,
        WebView::IsPrivate is_private,
        bool prefer_cpu_memory,
        Web::HTML::VisibilityState initial_visibility,
        Optional<WebView::CanonicalTraversable&> parent_traversable)
    {
        auto view = adopt_own(*new RavelPageView(owner, move(theme), initial_viewport, initial_dpr, is_private));
        TRY(view->initialize_tab(initial_visibility, parent_traversable));
        view->set_presents_from_cpu_memory(prefer_cpu_memory);
        view->set_window_size(initial_viewport);
        view->handle_resize();
        view->watch_for_failed_hosts();
        return view;
    }

    ~RavelPageView() override
    {
        live_views().remove(this);
    }

    // RAV-193: runs `load` once the address of `url` has been looked up afresh. Only for what the person
    // does in Ravel itself or on the engine's error page: a page must not be able to tell which sites
    // failed before, so its own navigations always go ahead as they are.
    void load_after_fresh_lookup(URL::URL const& url, std::function<void()> load)
    {
        drop_held_load();
        auto held = std::make_shared<std::function<void()>>(std::move(load));
        m_held_load = held;
        notify_held_load_changed();
        Ravel::FailedHostLookups::askAgain(session(), url, [this, weak = std::weak_ptr(held)]() {
            // The view owns the held load: gone once the view is, or something else was started.
            auto const current = weak.lock();
            if (!current || current != m_held_load)
                return;
            m_held_load.reset();
            (*current)();
            notify_held_load_changed();
        });
    }

    bool drop_held_load()
    {
        if (!m_held_load)
            return false;
        m_held_load.reset();
        notify_held_load_changed();
        return true;
    }

    // RAV-471: Propagate an opener tab's real user-click gesture to a newly opened target="_blank"
    // child view so OAuth 302 redirects to custom desktop schemes reach the confirmation prompt
    // (never auto-launching without explicit user confirmation).
    void allow_next_external_url_from_user_gesture()
    {
        m_external_url_request_policy.allow_next_request();
    }

    // FIX-04 (L4-01 / L4-51): Identify the exact RavelPageView synchronously resolving an
    // external URL request in ViewImplementation::handle_external_url(). Never falls back
    // to the displayed URL; returns std::nullopt (failing closed) when ownership is missing,
    // ambiguous across views, lacks a live traversable, or contains cross-origin subframes
    // that could prevent attributing a Launch-path request to a verified initiating origin.
    struct PendingExternalUrlRequester {
        QPointer<RavelWebViewItem> view;
        QString initiatorOrigin;
    };
    static bool allDescendantFramesSameOrigin(WebView::CanonicalNavigable const& nav, URL::Origin const& topOrigin)
    {
        for (auto const& child : nav.children()) {
            if (!child->active_document().origin().is_same_origin(topOrigin))
                return false;
            if (!allDescendantFramesSameOrigin(*child, topOrigin))
                return false;
        }
        return true;
    }
    static std::optional<PendingExternalUrlRequester> findResolvingExternalUrlRequester()
    {
        RavelPageView* matched = nullptr;
        for (RavelPageView* pv : live_views()) {
            if (!pv || !pv->m_external_url_confirmation_pending)
                continue;
            if (pv->m_owner && pv->m_owner->externalAppPromptPending())
                continue;
            if (matched)
                return std::nullopt;
            matched = pv;
        }
        if (!matched || !matched->m_owner || !matched->has_traversable())
            return std::nullopt;
        auto const& traversable = matched->traversable();
        auto const& topOrigin = traversable.active_document().origin();
        if (!allDescendantFramesSameOrigin(traversable, topOrigin))
            return std::nullopt;
        auto const serialized = topOrigin.serialize();
        auto const sv = serialized.bytes_as_string_view();
        QString const origin = QString::fromUtf8(sv.characters_without_null_termination(), static_cast<qsizetype>(sv.length())).trimmed();
        if (origin.isEmpty())
            return std::nullopt;
        return PendingExternalUrlRequester { matched->m_owner, origin };
    }

    // Whether a load of the host failed before, or is getting no answer right now.
    bool failed_before(URL::URL const& url) const
    {
        if (Ravel::FailedHostLookups::isNoted(session(), url))
            return true;
        for (auto const* view : live_views()) {
            if (&view->session() != &session())
                continue;
            if (auto unanswered = view->unanswered_url(); unanswered.has_value() && unanswered->host() == url.host())
                return true;
        }
        return false;
    }

    // The engine's own "Can't reach" page is showing.
    bool shows_unreachable_page() const
    {
        return has_traversable() && traversable().active_document().creation_url() == URL::about_error()
            && !certificate_warning().has_value();
    }

    // The person gives up on the current load.
    void note_load_abandoned()
    {
        if (auto url = unanswered_url(); url.has_value())
            Ravel::FailedHostLookups::noteFailed(session(), *url);
    }

    // RAV-48: every upstream discard call goes through the bridge. Upstream only answers views that
    // support discarding, and claiming that permanently would let upstream's own TabDiscarder
    // unload tabs behind the sleep levels' back, so the view claims it only while Ravel asks about
    // blockers or runs its own unload request (DiscardBridge::claimsDiscardSupport()).
    Ravel::DiscardBridge& discard_bridge() { return m_discard_bridge; }
    Ravel::DiscardBridge const& discard_bridge() const { return m_discard_bridge; }

    // RAV-189: load a link's navigation, and keep what it needs (LinkNavigation) until the engine is done
    // with it. The view owns it, so it also lasts while a closed Mini Ravel's page view is closing.
    void load_link(RavelWebViewItem::LinkNavigation navigation)
    {
        m_link_navigations.push_back(navigation);
        // The engine gets its own copy; `navigation` keeps hold of the blob URL.
        load(WebView::WebContentPage::NavigationFromPage { navigation->from_page.descriptor, navigation->from_page.source, {} });
        release_settled_link_navigations();
    }

    bool holds_link_navigations() const { return !m_link_navigations.empty(); }

    // Lets go of the ones that committed, failed, were canceled or were replaced by a newer load.
    void release_settled_link_navigations()
    {
        std::erase_if(m_link_navigations, [this](auto const& link) {
            if (!has_traversable())
                return true;
            // The engine queues navigations while the tab moves to another process, and doesn't list them yet.
            if (traversable().is_being_handed_over())
                return false;
            auto const navigation = traversable().navigation_with_id(link->from_page.descriptor.navigation_id);
            return !navigation || navigation->is_finalizing();
        });
    }

    // Runs a script in the page; `on_script_result` gets its value. Nothing is told of a script the page never
    // answered because it was replaced or closed: whoever asked has a time limit.
    void run_script(String const& script)
    {
        js_console_input(script, [weak = make_weak_ptr<RavelPageView>()](ErrorOr<WebView::DebuggerValue> result) {
            // An unanswered script is reported while the view is destroyed too, so check for that first.
            if (result.is_error() || !weak || !weak->on_script_result)
                return;
            weak->on_script_result(result.release_value());
        });
    }
    Function<void(WebView::DebuggerValue)> on_script_result;

    bool supports_discarding() const override { return m_discard_bridge.claimsDiscardSupport(); }
    void did_request_discard() override { m_discard_bridge.upstreamAskedToDiscard(); }

    struct FrameSnapshot {
        QImage image;
        double device_pixel_ratio { 1.0 };
    };

    u64 current_page_id() const
    {
        return has_traversable() ? page().id().value() : 0;
    }

    u64 current_compositor_context_id() const
    {
        return has_traversable() ? page().compositor_context_id().value() : 0;
    }

    void release_backing_store_now(i32 bitmap_id)
    {
        if (bitmap_id >= 0 && has_traversable())
            WebView::ViewImplementation::release_backing_store(bitmap_id);
    }

    Optional<FrameSnapshot> capture_cpu_frame() const
    {
        auto const frame = backing_stores().displayed_frame();
        if (!frame.has_value() || !frame->shared_image_buffer)
            return {};

        auto bitmap = frame->shared_image_buffer->bitmap_if_present();
        if (!bitmap || bitmap->width() <= 0 || bitmap->height() <= 0)
            return {};

        return snapshot_from_bitmap(*bitmap, frame->size, frame->device_pixel_ratio);
    }

    // Returns the displayed frame as a QImage for CPU/QSG fallback painting (e.g. while an
    // overlay covers the page before ladybird-gpu finishes reallocating CPU backing stores).
    // Uses zero-overhead bitmap_if_present() when available, and caches a single Vulkan
    // dma-buf readback per SharedImageBuffer only during the brief overlay transition.
    Optional<FrameSnapshot> capture_frame_for_cpu_paint() const
    {
        if (auto cpu = capture_cpu_frame(); cpu.has_value())
            return cpu;

#if defined(USE_VULKAN_DMABUF_IMAGES)
        auto const frame = backing_stores().displayed_frame();
        if (!frame.has_value() || !frame->shared_image_buffer)
            return {};
        auto const* dmabuf = frame->shared_image_buffer->linux_dmabuf_handle();
        if (!dmabuf)
            return {};

        if (m_cached_readback_buffer == frame->shared_image_buffer && !m_cached_readback_image.isNull()) {
            return FrameSnapshot {
                .image = m_cached_readback_image,
                .device_pixel_ratio = frame->device_pixel_ratio > 0.0 ? frame->device_pixel_ratio : 1.0,
            };
        }

        static NeverDestroyed<Optional<Gfx::VulkanContext>> readback_ctx = []() -> Optional<Gfx::VulkanContext> {
            auto ctx = Gfx::create_vulkan_context(presentation_gpu_device());
            if (ctx.is_error())
                return {};
            return ctx.release_value();
        }();
        if (!readback_ctx->has_value())
            return {};

        auto bitmap_or_error = Gfx::read_linux_dmabuf_into_bitmap(readback_ctx->value(), *dmabuf);
        if (bitmap_or_error.is_error())
            return {};

        auto snapshot = snapshot_from_bitmap(*bitmap_or_error.value(), frame->size, frame->device_pixel_ratio);
        m_cached_readback_buffer = frame->shared_image_buffer;
        m_cached_readback_image = snapshot.image;
        return snapshot;
#else
        return {};
#endif
    }

    QImage capture_frame_for_diagnostics() const
    {
        if (auto snapshot = capture_frame_for_cpu_paint(); snapshot.has_value())
            return snapshot->image;
        return {};
    }

    Compositing::ScreenshotRequestId request_document_screenshot(std::function<void(QImage)> callback)
    {
        if (!has_traversable() || !WebView::Application::is_initialized()) {
            if (callback)
                callback({});
            return {};
        }
        auto& p = page();
        double const dpr = m_device_pixel_ratio > 0.0 ? m_device_pixel_ratio : 1.0;
        auto const request_id = WebView::Application::the().request_screenshot(
            p,
            [cb = std::move(callback), dpr](Optional<Gfx::ShareableBitmap> screenshot) mutable {
                QImage img;
                if (screenshot.has_value()) {
                    if (auto const* bmp = screenshot->bitmap(); bmp && bmp->width() > 0 && bmp->height() > 0)
                        img = snapshot_from_bitmap(*bmp, bmp->size(), dpr).image;
                }
                if (cb)
                    cb(img);
            });
        p.async_take_document_screenshot(request_id, /*from_the_viewport=*/true);
        return request_id;
    }

    void clear_readback_cache()
    {
        m_cached_readback_buffer = nullptr;
        m_cached_readback_image = {};
    }

    void update_viewport(Gfx::IntSize size, double dpr)
    {
        double const clamped_dpr = dpr > 0.0 ? dpr : 1.0;
        if (m_viewport_size == size && std::abs(m_device_pixel_ratio - clamped_dpr) < 0.001)
            return;

        m_viewport_size = size;
        m_device_pixel_ratio = clamped_dpr;
        set_window_size(size);
        handle_resize();
    }

    void set_system_theme(Core::AnonymousBuffer theme)
    {
        m_theme = move(theme);
        update_system_theme(m_theme);
    }

    void attach_owner(RavelWebViewItem& owner)
    {
        m_owner = &owner;
    }

    void detach_owner()
    {
        m_held_load.reset(); // it would load into the owner's view
        m_owner = nullptr;
    }

    bool has_committed_document { false };

private:
    Ravel::DiscardBridge m_discard_bridge { *this };
    static FrameSnapshot snapshot_from_bitmap(Gfx::Bitmap const& bitmap, Gfx::IntSize painted_size, double dpr)
    {
        int const copy_w = std::clamp(
            painted_size.width() > 0 ? painted_size.width() : bitmap.width(),
            1,
            bitmap.width());
        int const copy_h = std::clamp(
            painted_size.height() > 0 ? painted_size.height() : bitmap.height(),
            1,
            bitmap.height());

        QImage const view_image(
            bitmap.scanline_u8(0),
            bitmap.width(),
            bitmap.height(),
            static_cast<qsizetype>(bitmap.pitch()),
            QImage::Format_RGB32);

        return FrameSnapshot {
            .image = view_image.copy(0, 0, copy_w, copy_h),
            .device_pixel_ratio = dpr > 0.0 ? dpr : 1.0,
        };
    }

    // ViewImplementation's allocation notifications aren't virtual, but it delegates
    // the actual installation and retirement to PageBackingStores.
    class BackingStores final : public WebView::PageBackingStores {
    public:
        explicit BackingStores(RavelPageView& view)
            : m_view(view)
        {
        }

        ErrorOr<void> install(Vector<i32> ids, Vector<Gfx::SharedImage> images) override
        {
            TRY(PageBackingStores::install(move(ids), move(images)));
            if (m_view.m_owner)
                m_view.m_owner->retireDmaBufStores(m_view.current_page_id(), {}, true);
            return {};
        }

        void retire(ReadonlySpan<i32> ids) override
        {
            if (refuses_backing_stores())
                return;
            PageBackingStores::retire(ids);
            if (m_view.m_owner)
                m_view.m_owner->retireDmaBufStores(m_view.current_page_id(), ids, false);
        }

    private:
        RavelPageView& m_view;
    };

    explicit RavelPageView(
        RavelWebViewItem* owner,
        Core::AnonymousBuffer theme,
        Gfx::IntSize initial_viewport,
        double initial_dpr,
        WebView::IsPrivate is_private)
        : WebView::ViewImplementation(is_private)
        , m_owner(owner)
        , m_theme(move(theme))
        , m_viewport_size(initial_viewport)
    {
        m_backing_stores = make<BackingStores>(*this);
        m_device_pixel_ratio = initial_dpr > 0.0 ? initial_dpr : 1.0;
    }

    void release_backing_store(i32 bitmap_id) override
    {
        if (bitmap_id < 0)
            return;
        if (m_owner && m_owner->deferBackingStoreReleaseIfHeld(current_page_id(), current_compositor_context_id(), bitmap_id))
            return;
        WebView::ViewImplementation::release_backing_store(bitmap_id);
    }

    void did_change_state() override
    {
        if (!m_owner)
            return;
        m_owner->setCanGoBack(can_navigate_back());
        m_owner->setCanGoForward(can_navigate_forward());
    }

    void update_zoom() override
    {
        WebView::ViewImplementation::update_zoom();
        if (m_owner)
            m_owner->handleEngineZoomChanged();
    }

    void did_request_context_menu(WebView::ContextMenuRequest request) override
    {
        if (m_owner)
            m_owner->handleContextMenuRequest(request);
    }

    Web::Clipboard::SystemClipboardItem clipboard_item() const override
    {
        return RavelWebApplication::read_qt_clipboard_item();
    }

    void read_clipboard_item(Function<void(Web::Clipboard::SystemClipboardItem)> callback) const override
    {
        if (!callback)
            return;
        callback(clipboard_item());
    }

    void insert_clipboard_item(Web::Clipboard::SystemClipboardItem item) override
    {
        RavelWebApplication::write_qt_clipboard_item(item);
    }

    Core::AnonymousBuffer system_theme() override
    {
        return m_theme;
    }

    Optional<ScreenRects> screen_rects() const override
    {
        auto const screens = QGuiApplication::screens();
        if (screens.isEmpty())
            return {};

        ScreenRects result;
        for (auto const* screen : screens) {
            auto const dpr = screen->devicePixelRatio();
            auto to_device_rect = [dpr](QRect const& r) {
                return Web::DevicePixelRect(
                    static_cast<int>(std::lround(r.x() * dpr)),
                    static_cast<int>(std::lround(r.y() * dpr)),
                    static_cast<int>(std::lround(r.width() * dpr)),
                    static_cast<int>(std::lround(r.height() * dpr)));
            };
            result.rects.append(to_device_rect(screen->geometry()));
            result.available_rects.append(to_device_rect(screen->availableGeometry()));
        }
        result.main_screen_index = 0;
        return result;
    }

    Web::DevicePixelSize viewport_size() const override
    {
        return { m_viewport_size.width(), m_viewport_size.height() };
    }

    Gfx::IntPoint to_content_position(Gfx::IntPoint widget_position) const override
    {
        return widget_position;
    }

    Gfx::IntPoint to_widget_position(Gfx::IntPoint content_position) const override
    {
        return content_position;
    }

    static QSet<RavelPageView*>& live_views()
    {
        static QSet<RavelPageView*> s_views;
        return s_views;
    }

    // A load this old whose site hasn't answered anything counts as failed when the person tries
    // again: the address the engine remembers may be a wrong one.
    static constexpr int kUnansweredLoadMs = 5000;

    // Where the navigation is by now, after redirects.
    static URL::URL current_url_of(WebView::CanonicalNavigation const& navigation)
    {
        if (auto const* populating = navigation.state.get_pointer<WebView::CanonicalNavigation::Populating>())
            return populating->loader->request().history_entry.url;
        return navigation.url;
    }

    Optional<URL::URL> unanswered_url() const
    {
        if (!has_traversable() || !m_load_started.isValid() || m_load_started.elapsed() < kUnansweredLoadMs)
            return {};
        auto const navigation = traversable().uncommitted_navigation();
        if (!navigation)
            return {};
        return current_url_of(*navigation);
    }

    void watch_for_failed_hosts()
    {
        live_views().insert(this);
        add_navigation_listener({
            .on_load_start = [this](URL::URL const&) {
                m_load_started.start();
                page_may_have_started_load();
            },
            .on_load_finish = [this](URL::URL const& finished_url) {
                if (!has_traversable())
                    return;
                if (shows_unreachable_page())
                    Ravel::FailedHostLookups::noteFailed(session(), finished_url);
                else if (!certificate_warning().has_value())
                    Ravel::FailedHostLookups::noteLoaded(session(), finished_url);
            },
        });
    }

    void page_may_have_started_load()
    {
        if (!has_traversable())
            return;
        auto const navigation = traversable().uncommitted_navigation();
        if (!navigation || navigation->started_in_browser_ui == WebView::StartedInBrowserUI::Yes)
            return;
        // Whatever the page starts now takes the place of what was held before.
        drop_held_load();

        // "Try again" is a script on the error page. Only that page itself, not one that opened this
        // window, and only with the person's own click or key. There is no other page left to notice.
        if (!shows_unreachable_page() || !navigation->retry.has_value()
            || navigation->retry->source_page_id != page().id()
            || !m_owner || !m_owner->loadStartFollowsPersonInput()) {
            return;
        }
        auto const url = navigation->url;
        traversable().did_cancel_navigation(navigation->navigation_id);
        load_after_fresh_lookup(url, [this, url]() {
            load_from_browser_ui(url, Web::Bindings::NavigationHistoryBehavior::Replace);
        });
    }

    void notify_held_load_changed()
    {
        if (m_owner)
            m_owner->setLoadHeldForLookup(m_held_load != nullptr);
    }

    QPointer<RavelWebViewItem> m_owner;
    std::vector<RavelWebViewItem::LinkNavigation> m_link_navigations;
    Core::AnonymousBuffer m_theme;
    Gfx::IntSize m_viewport_size;
    QElapsedTimer m_load_started;
    std::shared_ptr<std::function<void()>> m_held_load;
    mutable Gfx::SharedImageBuffer const* m_cached_readback_buffer { nullptr };
    mutable QImage m_cached_readback_image;
};

} // namespace Ravel

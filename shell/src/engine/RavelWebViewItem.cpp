#include "RavelWebViewItem.h"

#include "AgentSessionGate.h"
#include "ContentBlockerBridge.h"
#include "CrashDiagnostics.h"
#include "CrashLogStore.h"
#include "EmbeddedMetadata.h"
#include "FailedHostLookups.h"
#include "HoverOverlayRenderer.h"
#include "RavelWebApplication.h"
#include "RoundedWebViewNode.h"
#include "StringUtils.h"
#include "WaylandGpu.h"
#include "WaylandPageSurface.h"
#include "WheelInput.h"
#include "config/FallbackLauncher.h"
#include "config/RavelConfig.h"
#include "credentials/CredentialMatcher.h"
#include "model/DownloadGuard.h"
#include "model/UrlDisplayParts.h"
#include "model/TabManager.h"
#include "reader/ReaderExtractor.h"
#include "vim/VimHintController.h"
#include "credentials/CredentialTypes.h"
#include "lifecycle/DiscardBridge.h"

#include <AK/ByteString.h>
#include <AK/NeverDestroyed.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/ScopeGuard.h>
#include <AK/kmalloc.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/Cursor.h>
#include <LibGfx/ShareableBitmap.h>
#include <LibGfx/SharedImageBuffer.h>
#include <LibGfx/VulkanContext.h>
#include <LibGfx/VulkanImage.h>
#include <LibIPC/File.h>
#include <LibWebCommon/CSS/PreferredColorScheme.h>
#include <LibWebCommon/Clipboard/SystemClipboard.h>
#include <LibWebCommon/ContentSecurityPolicy/Directives/NavigationType.h>
#include <LibWebCommon/HTML/FileFilter.h>
#include <LibWebCommon/HTML/SelectItem.h>
#include <LibWebCommon/HTML/SelectedFile.h>
#include <LibWebCommon/HTML/UserNavigationInvolvement.h>
#include <LibWebCommon/Page/InputEvent.h>
#include <LibWebCommon/Page/ViewportIsFullscreen.h>
#include <LibWebCommon/UIEvents/KeyCode.h>
#include <LibWebCommon/UIEvents/MouseButton.h>
#include <LibWebCommon/WebView/ConsoleOutput.h>
#include <LibWebCommon/HTML/POSTResource.h>
#include <LibWebCommon/HTML/PreparedNavigationDescriptor.h>
#include <LibWebView/CanonicalNavigation.h>
#include <LibWebView/CanonicalSessionHistoryEntry.h>
#include <LibWebView/Application.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/ContextMenuRequest.h>
#include <LibWebView/NavigationLoader.h>
#include <LibWebView/Process.h>
#include <LibWebView/ProcessManager.h>
#include <LibWebView/Settings.h>
#include <LibWebView/Utilities.h>
#include <LibWebView/ViewImplementation.h>
#include <LibWebView/WebContentPage.h>

#include <QApplication>
#include <QBuffer>
#include <QByteArray>
#include <QClipboard>
#include <QCoreApplication>
#include <QCursor>
#include <QFile>
#include <QFileDialog>
#include <QGuiApplication>
#include <QHoverEvent>
#include <QInputDevice>
#include <QInputMethodEvent>
#include <QJSEngine>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMetaObject>
#include <QMimeData>
#include <QMimeDatabase>
#include <QMimeType>
#include <QMouseEvent>
#include <QOpenGLContext>
#include <QPointer>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSGSimpleRectNode>
#include <QSGSimpleTextureNode>
#include <QSGTexture>
#include <QScreen>
#include <QStyleHints>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <csignal>
#include <iostream>
#include <sys/stat.h>
#include <unordered_map>
#ifdef RAVEL_SCROLL_BENCH
#include <chrono>
#include <iomanip>
#endif

namespace Ravel {

namespace {

Web::UIEvents::MouseButton to_web_mouse_button(Qt::MouseButton button)
{
    switch (button) {
    case Qt::LeftButton:
        return Web::UIEvents::MouseButton::Primary;
    case Qt::RightButton:
        return Web::UIEvents::MouseButton::Secondary;
    case Qt::MiddleButton:
        return Web::UIEvents::MouseButton::Middle;
    case Qt::BackButton:
        return Web::UIEvents::MouseButton::Backward;
    case Qt::ForwardButton:
        return Web::UIEvents::MouseButton::Forward;
    default:
        return Web::UIEvents::MouseButton::None;
    }
}

Web::UIEvents::MouseButton to_web_mouse_buttons(Qt::MouseButtons buttons)
{
    auto result = Web::UIEvents::MouseButton::None;
    if (buttons.testFlag(Qt::LeftButton))
        result |= Web::UIEvents::MouseButton::Primary;
    if (buttons.testFlag(Qt::RightButton))
        result |= Web::UIEvents::MouseButton::Secondary;
    if (buttons.testFlag(Qt::MiddleButton))
        result |= Web::UIEvents::MouseButton::Middle;
    if (buttons.testFlag(Qt::BackButton))
        result |= Web::UIEvents::MouseButton::Backward;
    if (buttons.testFlag(Qt::ForwardButton))
        result |= Web::UIEvents::MouseButton::Forward;
    return result;
}

Web::UIEvents::KeyModifier to_web_modifiers(Qt::KeyboardModifiers modifiers)
{
    auto result = Web::UIEvents::KeyModifier::Mod_None;
    if (modifiers.testFlag(Qt::AltModifier))
        result |= Web::UIEvents::KeyModifier::Mod_Alt;
    if (modifiers.testFlag(Qt::ShiftModifier))
        result |= Web::UIEvents::KeyModifier::Mod_Shift;
    if (modifiers.testFlag(Qt::ControlModifier))
        result |= Web::UIEvents::KeyModifier::Mod_Ctrl;
    if (modifiers.testFlag(Qt::MetaModifier))
        result |= Web::UIEvents::KeyModifier::Mod_Super;
    if (modifiers.testFlag(Qt::KeypadModifier))
        result |= Web::UIEvents::KeyModifier::Mod_Keypad;
    return result;
}

Web::UIEvents::KeyCode to_web_keycode(QKeyEvent const& event)
{
    struct Mapping {
        Qt::Key qt_key;
        Web::UIEvents::KeyCode web_key;
    };

    static constexpr Mapping mappings[] = {
        { Qt::Key_0, Web::UIEvents::Key_0 },
        { Qt::Key_1, Web::UIEvents::Key_1 },
        { Qt::Key_2, Web::UIEvents::Key_2 },
        { Qt::Key_3, Web::UIEvents::Key_3 },
        { Qt::Key_4, Web::UIEvents::Key_4 },
        { Qt::Key_5, Web::UIEvents::Key_5 },
        { Qt::Key_6, Web::UIEvents::Key_6 },
        { Qt::Key_7, Web::UIEvents::Key_7 },
        { Qt::Key_8, Web::UIEvents::Key_8 },
        { Qt::Key_9, Web::UIEvents::Key_9 },
        { Qt::Key_A, Web::UIEvents::Key_A },
        { Qt::Key_Alt, Web::UIEvents::Key_LeftAlt },
        { Qt::Key_Ampersand, Web::UIEvents::Key_Ampersand },
        { Qt::Key_Apostrophe, Web::UIEvents::Key_Apostrophe },
        { Qt::Key_AsciiCircum, Web::UIEvents::Key_Circumflex },
        { Qt::Key_AsciiTilde, Web::UIEvents::Key_Tilde },
        { Qt::Key_Asterisk, Web::UIEvents::Key_Asterisk },
        { Qt::Key_At, Web::UIEvents::Key_AtSign },
        { Qt::Key_B, Web::UIEvents::Key_B },
        { Qt::Key_Backslash, Web::UIEvents::Key_Backslash },
        { Qt::Key_Backspace, Web::UIEvents::Key_Backspace },
        { Qt::Key_Bar, Web::UIEvents::Key_Pipe },
        { Qt::Key_BraceLeft, Web::UIEvents::Key_LeftBrace },
        { Qt::Key_BraceRight, Web::UIEvents::Key_RightBrace },
        { Qt::Key_BracketLeft, Web::UIEvents::Key_LeftBracket },
        { Qt::Key_BracketRight, Web::UIEvents::Key_RightBracket },
        { Qt::Key_C, Web::UIEvents::Key_C },
        { Qt::Key_CapsLock, Web::UIEvents::Key_CapsLock },
        { Qt::Key_Colon, Web::UIEvents::Key_Colon },
        { Qt::Key_Comma, Web::UIEvents::Key_Comma },
        { Qt::Key_Control, Web::UIEvents::Key_LeftControl },
        { Qt::Key_D, Web::UIEvents::Key_D },
        { Qt::Key_Delete, Web::UIEvents::Key_Delete },
        { Qt::Key_Dollar, Web::UIEvents::Key_Dollar },
        { Qt::Key_Down, Web::UIEvents::Key_Down },
        { Qt::Key_E, Web::UIEvents::Key_E },
        { Qt::Key_End, Web::UIEvents::Key_End },
        { Qt::Key_Equal, Web::UIEvents::Key_Equal },
        { Qt::Key_Enter, Web::UIEvents::Key_Return },
        { Qt::Key_Escape, Web::UIEvents::Key_Escape },
        { Qt::Key_Exclam, Web::UIEvents::Key_ExclamationPoint },
        { Qt::Key_F, Web::UIEvents::Key_F },
        { Qt::Key_F1, Web::UIEvents::Key_F1 },
        { Qt::Key_F2, Web::UIEvents::Key_F2 },
        { Qt::Key_F3, Web::UIEvents::Key_F3 },
        { Qt::Key_F4, Web::UIEvents::Key_F4 },
        { Qt::Key_F5, Web::UIEvents::Key_F5 },
        { Qt::Key_F6, Web::UIEvents::Key_F6 },
        { Qt::Key_F7, Web::UIEvents::Key_F7 },
        { Qt::Key_F8, Web::UIEvents::Key_F8 },
        { Qt::Key_F9, Web::UIEvents::Key_F9 },
        { Qt::Key_F10, Web::UIEvents::Key_F10 },
        { Qt::Key_F11, Web::UIEvents::Key_F11 },
        { Qt::Key_F12, Web::UIEvents::Key_F12 },
        { Qt::Key_G, Web::UIEvents::Key_G },
        { Qt::Key_Greater, Web::UIEvents::Key_GreaterThan },
        { Qt::Key_H, Web::UIEvents::Key_H },
        { Qt::Key_Home, Web::UIEvents::Key_Home },
        { Qt::Key_I, Web::UIEvents::Key_I },
        { Qt::Key_Insert, Web::UIEvents::Key_Insert },
        { Qt::Key_J, Web::UIEvents::Key_J },
        { Qt::Key_K, Web::UIEvents::Key_K },
        { Qt::Key_L, Web::UIEvents::Key_L },
        { Qt::Key_Left, Web::UIEvents::Key_Left },
        { Qt::Key_Less, Web::UIEvents::Key_LessThan },
        { Qt::Key_M, Web::UIEvents::Key_M },
        { Qt::Key_Menu, Web::UIEvents::Key_Menu },
        { Qt::Key_Meta, Web::UIEvents::Key_LeftSuper },
        { Qt::Key_Minus, Web::UIEvents::Key_Minus },
        { Qt::Key_N, Web::UIEvents::Key_N },
        { Qt::Key_NumberSign, Web::UIEvents::Key_Hashtag },
        { Qt::Key_NumLock, Web::UIEvents::Key_NumLock },
        { Qt::Key_O, Web::UIEvents::Key_O },
        { Qt::Key_P, Web::UIEvents::Key_P },
        { Qt::Key_PageDown, Web::UIEvents::Key_PageDown },
        { Qt::Key_PageUp, Web::UIEvents::Key_PageUp },
        { Qt::Key_ParenLeft, Web::UIEvents::Key_LeftParen },
        { Qt::Key_ParenRight, Web::UIEvents::Key_RightParen },
        { Qt::Key_Percent, Web::UIEvents::Key_Percent },
        { Qt::Key_Period, Web::UIEvents::Key_Period },
        { Qt::Key_Plus, Web::UIEvents::Key_Plus },
        { Qt::Key_Print, Web::UIEvents::Key_PrintScreen },
        { Qt::Key_Q, Web::UIEvents::Key_Q },
        { Qt::Key_Question, Web::UIEvents::Key_QuestionMark },
        { Qt::Key_QuoteDbl, Web::UIEvents::Key_DoubleQuote },
        { Qt::Key_QuoteLeft, Web::UIEvents::Key_Backtick },
        { Qt::Key_R, Web::UIEvents::Key_R },
        { Qt::Key_Return, Web::UIEvents::Key_Return },
        { Qt::Key_Right, Web::UIEvents::Key_Right },
        { Qt::Key_S, Web::UIEvents::Key_S },
        { Qt::Key_ScrollLock, Web::UIEvents::Key_ScrollLock },
        { Qt::Key_Semicolon, Web::UIEvents::Key_Semicolon },
        { Qt::Key_Shift, Web::UIEvents::Key_LeftShift },
        { Qt::Key_Slash, Web::UIEvents::Key_Slash },
        { Qt::Key_Space, Web::UIEvents::Key_Space },
        { Qt::Key_Super_L, Web::UIEvents::Key_LeftSuper },
        { Qt::Key_Super_R, Web::UIEvents::Key_RightSuper },
        { Qt::Key_SysReq, Web::UIEvents::Key_SysRq },
        { Qt::Key_T, Web::UIEvents::Key_T },
        { Qt::Key_Tab, Web::UIEvents::Key_Tab },
        { Qt::Key_U, Web::UIEvents::Key_U },
        { Qt::Key_Underscore, Web::UIEvents::Key_Underscore },
        { Qt::Key_Up, Web::UIEvents::Key_Up },
        { Qt::Key_V, Web::UIEvents::Key_V },
        { Qt::Key_W, Web::UIEvents::Key_W },
        { Qt::Key_X, Web::UIEvents::Key_X },
        { Qt::Key_Y, Web::UIEvents::Key_Y },
        { Qt::Key_Z, Web::UIEvents::Key_Z },
    };

    for (auto const& mapping : mappings) {
        if (event.key() == mapping.qt_key)
            return mapping.web_key;
    }
    return Web::UIEvents::Key_Invalid;
}

#ifdef RAVEL_SCROLL_BENCH
double scroll_bench_trace_ms()
{
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}
#endif

}

struct RavelWebViewItem::RenderSideState {
    std::mutex mutex;
    std::weak_ptr<DmaBufTextureImporter> importer;
    std::atomic<bool> alive { true };
    // Only read/written on the GUI thread! Render-thread callbacks post to QCoreApplication::instance()
    // capturing std::shared_ptr<RenderSideState> by value and never touch these pointers off the GUI thread.
    QPointer<RavelWebViewItem> owner;
    QPointer<QQuickWindow> window;
};

void RavelWebViewItem::postQtDmaBufReleasesToGui(
    std::shared_ptr<RenderSideState> state,
    Vector<BackingStoreId> completed,
    bool requestWindowUpdate)
{
    if (!state || !state->alive.load(std::memory_order_acquire))
        return;
    if (completed.is_empty() && !requestWindowUpdate)
        return;
    if (auto* app = QCoreApplication::instance()) {
        QMetaObject::invokeMethod(
            app,
            [state = std::move(state), completed = move(completed), requestWindowUpdate]() {
                if (!state->owner)
                    return;
                if (!completed.is_empty())
                    state->owner->releaseCompletedQtDmaBufStores(completed);
                if (requestWindowUpdate && state->window && state->window->isVisible())
                    state->window->update();
            },
            Qt::QueuedConnection);
    }
}

class RavelWebViewRootNode final : public QSGNode {
public:
    RavelWebViewRootNode(
        std::shared_ptr<QtDmaBufLeaseTracker> leaseTracker,
        std::shared_ptr<RavelWebViewItem::RenderSideState> renderState)
        : m_leaseTracker(std::move(leaseTracker))
        , m_renderState(std::move(renderState))
    {
    }

    ~RavelWebViewRootNode() override
    {
        retireQtDmaBufImporter();
    }

    std::shared_ptr<DmaBufTextureImporter> ensureImporter()
    {
        if (!importer)
            importer = std::make_shared<DmaBufTextureImporter>(m_leaseTracker);
        return importer;
    }

    void retireQtDmaBufImporter()
    {
        if (roundedNode && !roundedNode->ownsTexture())
            roundedNode->setTexture(nullptr, false);
        if (!importer)
            return;

        auto oldImporter = std::move(importer);
        auto released = oldImporter->destroy_all_resources();
        if (m_renderState) {
            {
                std::lock_guard<std::mutex> lock(m_renderState->mutex);
                if (m_renderState->importer.lock() == oldImporter)
                    m_renderState->importer.reset();
            }
            RavelWebViewItem::postQtDmaBufReleasesToGui(m_renderState, move(released), false);
        }
    }

    void clearRoundedNode()
    {
        if (!roundedNode)
            return;
        if (!roundedNode->ownsTexture())
            roundedNode->setTexture(nullptr, false);
        removeChildNode(roundedNode);
        delete roundedNode;
        roundedNode = nullptr;
    }

    void clearSoftwareNodes()
    {
        if (softwareTexNode) {
            if (softwareBgNode)
                softwareBgNode->removeChildNode(softwareTexNode);
            else
                removeChildNode(softwareTexNode);
            delete softwareTexNode;
            softwareTexNode = nullptr;
        }
        if (softwareBgNode) {
            removeChildNode(softwareBgNode);
            delete softwareBgNode;
            softwareBgNode = nullptr;
        }
    }

    std::shared_ptr<QtDmaBufLeaseTracker> m_leaseTracker;
    std::shared_ptr<RavelWebViewItem::RenderSideState> m_renderState;
    std::shared_ptr<DmaBufTextureImporter> importer;
    RoundedWebViewNode* roundedNode { nullptr };
    QSGSimpleRectNode* softwareBgNode { nullptr };
    QSGSimpleTextureNode* softwareTexNode { nullptr };
};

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
        load(*navigation);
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
            auto const navigation = traversable().navigation_with_id(link->navigation_id);
            return !navigation || navigation->is_finalizing();
        });
    }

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

namespace {

struct DetachedClosingView {
    OwnPtr<RavelPageView> view;
    QPointer<QTimer> timer;
    bool destroying { false };
};

quint64 s_nextDetachedClosingId = 0;

std::unordered_map<quint64, std::unique_ptr<DetachedClosingView>>& detachedClosingViews()
{
    static std::unordered_map<quint64, std::unique_ptr<DetachedClosingView>> s_views;
    return s_views;
}

void clearAllPageViewCallbacks(RavelPageView& view)
{
    view.discard_bridge().setOnReadyToDiscard({});
    view.on_ready_to_paint = nullptr;
    view.on_new_web_view = nullptr;
    view.on_activate_tab = nullptr;
    view.on_close = nullptr;
    view.on_url_change = nullptr;
    view.on_title_change = nullptr;
    view.on_load_start = nullptr;
    view.on_loading_state_change = nullptr;
    view.on_load_finish = nullptr;
    view.on_top_level_navigation_commit = nullptr;
    view.on_content_blocking_change = nullptr;
    view.on_favicon_change = nullptr;
    view.on_theme_color_change = nullptr;
    view.on_link_hover = nullptr;
    view.on_link_unhover = nullptr;
    view.on_cursor_change = nullptr;
    view.on_page_background_color_change = nullptr;
    view.on_tab_indicator_change = nullptr;
    view.on_fullscreen_window = nullptr;
    view.on_exit_fullscreen_window = nullptr;
    view.on_received_js_console_result = nullptr;
    view.on_console_message = nullptr;
    view.on_web_content_process_change_for_cross_site_navigation = nullptr;
    view.on_web_content_crashed = nullptr;
    view.on_crash_overlay_state_change = nullptr;
    view.on_find_in_page = nullptr;
    view.on_request_paste_confirmation = nullptr;
    view.on_cancel_paste_confirmation = nullptr;
    view.on_request_before_unload = nullptr;
    view.on_input_method_state_change = nullptr;
    view.on_request_select_dropdown = nullptr;
    view.on_close_select_dropdown = nullptr;
    view.on_request_file_picker = nullptr;
}

void releaseDetachedClosingEntry(std::unique_ptr<DetachedClosingView> entry)
{
    if (!entry)
        return;
    if (entry->timer) {
        entry->timer->stop();
        entry->timer->deleteLater();
        entry->timer.clear();
    }
    if (entry->view) {
        entry->view->on_close = nullptr;
        entry->view->on_web_content_crashed = nullptr;
        entry->view->on_request_before_unload = nullptr;
        entry->view.clear();
    }
}

void destroyDetachedClosingViewNow(quint64 id)
{
    auto node = detachedClosingViews().extract(id);
    if (node.empty())
        return;
    releaseDetachedClosingEntry(std::move(node.mapped()));
}

void scheduleDestroyDetachedClosingView(quint64 id)
{
    auto& map = detachedClosingViews();
    auto it = map.find(id);
    if (it == map.end() || !it->second || it->second->destroying)
        return;
    auto& entry = *it->second;
    entry.destroying = true;
    if (entry.timer)
        entry.timer->stop();
    if (entry.view) {
        entry.view->on_close = nullptr;
        entry.view->on_web_content_crashed = nullptr;
        entry.view->on_request_before_unload = nullptr;
    }
    QCoreApplication* app = QCoreApplication::instance();
    if (!app) {
        destroyDetachedClosingViewNow(id);
        return;
    }
    QTimer::singleShot(0, app, [id]() {
        destroyDetachedClosingViewNow(id);
    });
}

void enqueueDetachedCleanClose(OwnPtr<RavelPageView> view, int timeoutMs)
{
    if (!view)
        return;
    clearAllPageViewCallbacks(*view);
    view->detach_owner();

    QCoreApplication* app = QCoreApplication::instance();
    if (!app || !view->has_traversable()) {
        view.clear();
        return;
    }

    quint64 const id = ++s_nextDetachedClosingId;
    auto entry = std::make_unique<DetachedClosingView>();
    entry->view = move(view);

    auto* timer = new QTimer(app);
    timer->setSingleShot(true);
    QObject::connect(timer, &QTimer::timeout, app, [id]() {
        destroyDetachedClosingViewNow(id);
    });
    entry->timer = timer;

    RavelPageView* rawView = entry->view.ptr();
    rawView->on_request_before_unload = [](String const&, Function<void(bool)> on_complete) {
        if (on_complete)
            on_complete(true);
    };
    rawView->on_close = [id]() {
        scheduleDestroyDetachedClosingView(id);
    };
    rawView->on_web_content_crashed = [id](WebView::ViewImplementation::WebContentCrashReason) {
        scheduleDestroyDetachedClosingView(id);
    };

    detachedClosingViews().emplace(id, std::move(entry));
    timer->start((timeoutMs > 0) ? timeoutMs : 3000);

    if (rawView->has_traversable()) {
        auto closeFn = rawView->prepare_for_close_without_prompting();
        if (closeFn)
            closeFn();
    } else {
        scheduleDestroyDetachedClosingView(id);
    }
}

WebView::CanonicalTraversable* s_pendingParentTraversable = nullptr;
std::optional<bool> s_pendingParentIsPrivate;
OwnPtr<RavelPageView> s_pendingAdoptedPageView;
std::optional<bool> s_pendingAdoptedIsPrivate;

// RAV-192: what a view knows about its page beyond what the page can tell its next view.
struct PageHandover {
    QString url;
    QString title;
    QString faviconSource;
    QString faviconUrl;
    QColor themeColor;
    QColor backgroundColor;
    QColor edgeFillColor;
    bool hasPageBackgroundColor { false };
    double zoomLevel { 1.0 };
    qreal loadProgress { 0.0 };
    bool isMuted { false };
    bool isAudible { false };
    bool filesSelected { false };
    bool userInteractedSinceLoadStart { false };
    bool committedDocument { false };
    int blockedResourceCount { 0 };
    int blockedSiteCount { 0 };
    bool blockedSitesCapped { false };
    Gfx::IntSize viewport;
};
std::optional<PageHandover> s_pendingHandover;
QPointer<RavelWebViewItem> s_handoverReceiver;

Function<String(RavelWebViewItem*, int, bool, Web::HTML::WebViewHints const&, WebView::CanonicalTraversable&)> s_newWebViewCallback;
RavelWebViewItem::CrossSiteLinkInterceptCallback s_crossSiteLinkInterceptCallback;

struct InspectedNavigation {
    Utf16String navigationId;
    QString targetUrl;
    bool userActivation { false };
    bool isFormSubmission { false };
    bool hasDocumentResource { false };
    // The same navigation, to make again in another view.
    Optional<Web::HTML::PreparedNavigationDescriptor> retry;
};

struct PendingPeekNavigation {
    QString url;
    RavelWebViewItem::LinkNavigation navigation;
    bool isPrivate { false };
    quint64 generation { 0 };
};
PendingPeekNavigation s_pendingPeekNavigation;
// RAV-193: tabs (-1: Mini Ravel) whose next load the person asked for in Ravel itself.
QSet<int> s_loadsAskedByPerson;
int s_liveLinkNavigations = 0;

std::optional<InspectedNavigation> inspectUncommittedNavigation(WebView::CanonicalTraversable& traversable)
{
    auto nav = traversable.uncommitted_navigation();
    if (!nav || nav->started_in_browser_ui == WebView::StartedInBrowserUI::Yes)
        return std::nullopt;

    bool inspectable = false;
    auto userInvolvement = Web::HTML::UserNavigationInvolvement::None;
    auto cspNavType = Web::ContentSecurityPolicy::Directives::NavigationType::Other;
    bool hasDocumentResource = false;

    nav->state.visit(
        [&](WebView::CanonicalNavigation::CheckingIfUnloadingIsCanceled const& s) {
            inspectable = true;
            userInvolvement = s.start_request.user_involvement;
            cspNavType = s.start_request.csp_navigation_type;
            hasDocumentResource = !s.start_request.document_resource.has<Empty>();
        },
        [&](WebView::CanonicalNavigation::WaitingForWorker const& s) {
            inspectable = true;
            userInvolvement = s.start_request.user_involvement;
            cspNavType = s.start_request.csp_navigation_type;
            hasDocumentResource = !s.start_request.document_resource.has<Empty>();
        },
        [&](WebView::CanonicalNavigation::Populating const& s) {
            inspectable = true;
            auto const& req = s.loader->request();
            userInvolvement = req.user_involvement;
            cspNavType = req.csp_navigation_type;
            hasDocumentResource = !req.history_entry.document_state.resource.has<Empty>();
        },
        [&](WebView::CanonicalNavigation::EvaluatingJavaScriptURL const&) {},
        [&](WebView::CanonicalNavigation::Finalizing const&) {});

    if (!inspectable)
        return std::nullopt;

    return InspectedNavigation {
        .navigationId = nav->navigation_id,
        .targetUrl = qstring_from_ak_string(nav->url.serialize()),
        .userActivation = (userInvolvement == Web::HTML::UserNavigationInvolvement::Activation),
        .isFormSubmission = (cspNavType == Web::ContentSecurityPolicy::Directives::NavigationType::FormSubmission),
        .hasDocumentResource = hasDocumentResource,
        .retry = nav->retry,
    };
}

struct StagingNewTabView {
    OwnPtr<RavelPageView> view;
    u64 navigationListenerId { 0 };
    QPointer<QTimer> fallbackTimer;
    QString sourceUrl;
    bool isPrivate { false };
    bool routeSameSiteToPeek { false };
    bool forceBoundaryFallbackToPeek { false };
    bool hasOpener { false };
    bool createdFromUserGesture { false };
    bool decided { false };
    RavelWebViewItem::LinkNavigation linkNavigation;
    std::function<void(QString const& targetUrl, RavelWebViewItem::LinkNavigation navigation)> onRouteToPeek;
    std::function<void()> onPromoteToTab;
};

quint64 s_nextStagingNewTabId = 0;

std::unordered_map<quint64, std::unique_ptr<StagingNewTabView>>& stagingNewTabViews()
{
    static std::unordered_map<quint64, std::unique_ptr<StagingNewTabView>> s_views;
    return s_views;
}

void clearStagingEntryCallbacks(StagingNewTabView& entry)
{
    if (entry.fallbackTimer) {
        entry.fallbackTimer->stop();
        entry.fallbackTimer->deleteLater();
        entry.fallbackTimer.clear();
    }
    if (entry.view) {
        if (entry.navigationListenerId != 0) {
            entry.view->remove_navigation_listener(entry.navigationListenerId);
            entry.navigationListenerId = 0;
        }
        clearAllPageViewCallbacks(*entry.view);
        entry.view->detach_owner();
    }
}

void releaseStagingNewTabEntry(std::unique_ptr<StagingNewTabView> entry)
{
    if (!entry)
        return;
    clearStagingEntryCallbacks(*entry);
    entry->view.clear();
}

void scheduleDropStagingView(quint64 id)
{
    QCoreApplication* app = QCoreApplication::instance();
    if (!app) {
        auto node = stagingNewTabViews().extract(id);
        if (!node.empty())
            releaseStagingNewTabEntry(std::move(node.mapped()));
        return;
    }
    QTimer::singleShot(0, app, [id]() {
        auto node = stagingNewTabViews().extract(id);
        if (!node.empty())
            releaseStagingNewTabEntry(std::move(node.mapped()));
    });
}

void schedulePromoteStagingView(quint64 id)
{
    QCoreApplication* app = QCoreApplication::instance();
    if (!app)
        return;
    QTimer::singleShot(0, app, [id]() {
        auto node = stagingNewTabViews().extract(id);
        if (node.empty() || !node.mapped())
            return;
        auto entry = std::move(node.mapped());
        auto promoteCb = std::move(entry->onPromoteToTab);
        entry->onRouteToPeek = nullptr;
        clearStagingEntryCallbacks(*entry);
        if (entry->view) {
            s_pendingAdoptedPageView = move(entry->view);
            s_pendingAdoptedIsPrivate = entry->isPrivate;
        }
        if (promoteCb)
            promoteCb();
        if (s_pendingAdoptedPageView) {
            s_pendingAdoptedPageView.clear();
            s_pendingAdoptedIsPrivate.reset();
        }
    });
}

void scheduleRouteStagingView(quint64 id, QString const& targetUrl)
{
    QCoreApplication* app = QCoreApplication::instance();
    if (!app)
        return;
    QTimer::singleShot(0, app, [id, targetUrl]() {
        auto node = stagingNewTabViews().extract(id);
        if (node.empty() || !node.mapped())
            return;
        auto entry = std::move(node.mapped());
        auto routeCb = std::move(entry->onRouteToPeek);
        auto navigation = std::move(entry->linkNavigation);
        entry->onPromoteToTab = nullptr;
        releaseStagingNewTabEntry(std::move(entry));
        if (routeCb)
            routeCb(targetUrl, std::move(navigation));
    });
}

void decideStagingNewTabView(quint64 id)
{
    auto& map = stagingNewTabViews();
    auto it = map.find(id);
    if (it == map.end() || !it->second || it->second->decided)
        return;
    auto& entry = *it->second;
    if (!entry.view || !entry.view->has_traversable())
        return;
    auto inspected = inspectUncommittedNavigation(entry.view->traversable());
    if (!inspected.has_value())
        return;

    // Decide on the wrapper hop itself so link wrappers (e.g. google.com/url?q=...) never load
    // the destination twice, and ordinary same-site links (e.g. sign-in/SSO 302s) promote cleanly.
    QString const unwrapped = RavelConfig::unwrapCrossSiteRedirectWrapper(entry.sourceUrl, inspected->targetUrl);
    QString const effectiveUrl = unwrapped.isEmpty() ? inspected->targetUrl : unwrapped;
    QString const lowerTarget = effectiveUrl.trimmed().toLower();
    if (lowerTarget.isEmpty()
        || lowerTarget == QStringLiteral("about:blank")
        || lowerTarget.startsWith(QStringLiteral("about:blank#"))
        || lowerTarget.startsWith(QStringLiteral("about:blank?"))) {
        return;
    }

    entry.decided = true;
    if (entry.fallbackTimer)
        entry.fallbackTimer->stop();

    if (RavelConfig::registrableDomainForUrl(effectiveUrl).isEmpty()
        || inspected->isFormSubmission
        || inspected->hasDocumentResource) {
        schedulePromoteStagingView(id);
        return;
    }

    bool const isCrossSite = RavelConfig::isCrossSiteWebNavigation(entry.sourceUrl, effectiveUrl);
    // RAV-113: Protect sign-in / OAuth / SSO flows (unless forced by no-shared-Space sandbox boundary):
    // - Unnamed opener window navigating to an auth/OAuth URL stays a normal tab so window.opener works.
    // - Same-site Sign-In/SSO target=_blank links (e.g. /sso-start -> 302 IdP) stay in a normal tab.
    bool const openerStillAttached = entry.hasOpener
        && entry.view->traversable().active_browsing_context().opener_browsing_context() != nullptr;
    bool const looksAuth = RavelConfig::isLikelyAuthOrOAuthUrl(inspected->targetUrl)
        || (!unwrapped.isEmpty() && RavelConfig::isLikelyAuthOrOAuthUrl(effectiveUrl));
    if (!entry.forceBoundaryFallbackToPeek && looksAuth && (openerStillAttached || !isCrossSite)) {
        schedulePromoteStagingView(id);
        return;
    }

    bool const hasGesture = inspected->userActivation || entry.createdFromUserGesture;
    bool const shouldRoute = entry.forceBoundaryFallbackToPeek
        || (hasGesture && (isCrossSite || entry.routeSameSiteToPeek));

    if (shouldRoute) {
        if (inspected->retry.has_value())
            entry.linkNavigation = RavelWebViewItem::makeLinkNavigation(inspected->retry.release_value());
        entry.view->traversable().did_cancel_navigation(inspected->navigationId);
        scheduleRouteStagingView(id, effectiveUrl);
    } else {
        schedulePromoteStagingView(id);
    }
}

// A select's option text as one line of at most kSelectRowTextLimit UTF-16 units. The answer is the
// option's id, so nothing needs the full text, and a page can't make the shell measure or draw a
// megabyte-long label. Line breaks (which datalist values keep) become spaces, so one row can't
// paint over its neighbours.
constexpr qsizetype kSelectRowTextLimit = 512;

QString select_row_text(Utf16String const& value)
{
    auto view = value.utf16_view();
    bool const cut = view.length_in_code_units() > static_cast<size_t>(kSelectRowTextLimit);
    QString text = qstring_from_utf16_view(cut ? view.substring_view(0, static_cast<size_t>(kSelectRowTextLimit)) : view);
    if (cut && !text.isEmpty() && text.back().isHighSurrogate())
        text.chop(1);
    for (QChar& ch : text) {
        char16_t const c = ch.unicode();
        if (c == u'\n' || c == u'\r' || c == u'\t' || c == u'\v' || c == u'\f' || c == 0x2028 || c == 0x2029 || c == 0x85)
            ch = QLatin1Char(' ');
    }
    if (cut)
        text.append(QChar(0x2026));
    return text;
}

QVariantMap select_option_to_variant(Web::HTML::SelectItemOption const& option, bool grouped)
{
    QVariantMap row;
    row.insert(QStringLiteral("type"), QStringLiteral("option"));
    row.insert(QStringLiteral("id"), static_cast<int>(option.id));
    row.insert(QStringLiteral("label"), select_row_text(option.label));
    row.insert(QStringLiteral("value"), select_row_text(option.value));
    row.insert(QStringLiteral("selected"), option.selected);
    row.insert(QStringLiteral("disabled"), option.disabled);
    row.insert(QStringLiteral("grouped"), grouped);
    return row;
}

// The rows of a select's drop-down box for SelectPopup.qml, flat: an option group is a "group"
// heading row followed by its options (grouped: true).
QVariantList selectDropdownItemsToVariant(Vector<Web::HTML::SelectItem> const& items)
{
    QVariantList rows;
    for (auto const& item : items) {
        item.visit(
            [&](Web::HTML::SelectItemOption const& option) {
                rows.append(select_option_to_variant(option, false));
            },
            [&](Web::HTML::SelectItemOptionGroup const& group) {
                QVariantMap heading;
                heading.insert(QStringLiteral("type"), QStringLiteral("group"));
                heading.insert(QStringLiteral("label"), select_row_text(group.label));
                rows.append(heading);
                for (auto const& option : group.items)
                    rows.append(select_option_to_variant(option, true));
            },
            [&](Web::HTML::SelectItemSeparator const&) {
                QVariantMap separator;
                separator.insert(QStringLiteral("type"), QStringLiteral("separator"));
                rows.append(separator);
            },
            [&](Web::HTML::DataListSuggestion const& suggestion) {
                QVariantMap row;
                row.insert(QStringLiteral("type"), QStringLiteral("suggestion"));
                row.insert(QStringLiteral("id"), static_cast<int>(suggestion.id));
                row.insert(QStringLiteral("label"), select_row_text(suggestion.label));
                row.insert(QStringLiteral("value"), select_row_text(suggestion.value));
                row.insert(QStringLiteral("highlighted"), suggestion.highlighted);
                rows.append(row);
            });
    }
    return rows;
}

QString encode_favicon_data_url(Gfx::Bitmap const& bitmap)
{
    if (bitmap.width() <= 0 || bitmap.height() <= 0)
        return {};

    QImage::Format format = QImage::Format_Invalid;
    switch (bitmap.format()) {
    case Gfx::BitmapFormat::BGRA8888:
        format = QImage::Format_ARGB32;
        break;
    case Gfx::BitmapFormat::BGRx8888:
        format = QImage::Format_RGB32;
        break;
    case Gfx::BitmapFormat::RGBA8888:
        format = QImage::Format_RGBA8888;
        break;
    case Gfx::BitmapFormat::RGBx8888:
        format = QImage::Format_RGBX8888;
        break;
    default:
        return {};
    }

    QImage view(
        bitmap.scanline_u8(0),
        bitmap.width(),
        bitmap.height(),
        static_cast<qsizetype>(bitmap.pitch()),
        format);
    QImage image = view.copy();
    if (image.width() > 64 || image.height() > 64)
        image = image.scaled(32, 32, Qt::KeepAspectRatio, Qt::SmoothTransformation);

    QByteArray pngBytes;
    QBuffer buffer(&pngBytes);
    if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG"))
        return {};

    return QStringLiteral("data:image/png;base64,") + QString::fromLatin1(pngBytes.toBase64());
}

}

void RavelWebViewItem::setPendingParentTraversable(
    WebView::CanonicalTraversable* traversable,
    std::optional<bool> parentIsPrivate)
{
    s_pendingParentTraversable = traversable;
    s_pendingParentIsPrivate = traversable ? parentIsPrivate : std::nullopt;
}

void RavelWebViewItem::setNewWebViewCallback(Function<String(RavelWebViewItem* sourceView, int sourceTabId, bool activate, Web::HTML::WebViewHints const& hints, WebView::CanonicalTraversable&)> callback)
{
    s_newWebViewCallback = move(callback);
}

RavelWebViewItem::LinkNavigation RavelWebViewItem::makeLinkNavigation(Web::HTML::PreparedNavigationDescriptor navigation)
{
    // The engine makes no request for a navigation whose source document it can't find, so check now and
    // hold the source: the tab may close before Mini Ravel loads.
    auto const& fetchClient = navigation.source_snapshot_params.fetch_client;
    if (!fetchClient.has_value() || !navigation.source_page_id.has_value())
        return nullptr;
    auto sourcePage = WebView::WebContentPage::page_with_id(*navigation.source_page_id);
    if (!sourcePage || !WebView::WebContentPage::find_source_of_navigation(sourcePage->client(), *fetchClient).has_value())
        return nullptr;

    // It replaced the new tab's blank page; in a Mini Ravel that is already open it is a new page.
    navigation.history_handling = Web::Bindings::NavigationHistoryBehavior::Auto;
    WebView::WebContentPage::hold_source_of_navigation(navigation);
    ++s_liveLinkNavigations;
    // The held source names its process only weakly, but the engine still asks for that process once Mini
    // Ravel's page agrees to unload, and aborts the whole browser if it is gone. So hold the process's client
    // too. It doesn't keep the process itself running.
    return LinkNavigation(
        new Web::HTML::PreparedNavigationDescriptor(move(navigation)),
        [client = NonnullRefPtr<WebView::WebContentClient>(sourcePage->client())](Web::HTML::PreparedNavigationDescriptor const* held) {
            WebView::WebContentPage::release_held_source_of_navigation(held->navigation_id);
            delete held;
            --s_liveLinkNavigations;
        });
}

int RavelWebViewItem::liveLinkNavigationsForTesting()
{
    return s_liveLinkNavigations;
}

int RavelWebViewItem::endedPageProcessesForTesting()
{
    int ended = 0;
    WebView::WebContentClient::for_each_client([&](WebView::WebContentClient& client) {
        ended += client.is_open() ? 0 : 1;
        return IterationDecision::Continue;
    });
    return ended;
}

void RavelWebViewItem::setPendingPeekNavigation(QString const& url, LinkNavigation navigation, bool isPrivate)
{
    quint64 const generation = s_pendingPeekNavigation.generation + 1;
    // An unwrapped redirect link opens an address the page never named, so it gets no referrer.
    if (navigation && qstring_from_ak_string(navigation->url.serialize()) != url)
        navigation = nullptr;
    bool const pending = navigation != nullptr;
    s_pendingPeekNavigation = {
        .url = pending ? url : QString(),
        .navigation = std::move(navigation),
        .isPrivate = isPrivate,
        .generation = generation,
    };
    s_loadsAskedByPerson.remove(-1);
    if (QCoreApplication* app = QCoreApplication::instance(); app && pending) {
        // Mini Ravel loads it at once; don't keep the source page around if it never does.
        QTimer::singleShot(10000, app, [generation]() {
            if (s_pendingPeekNavigation.generation == generation)
                s_pendingPeekNavigation.navigation = nullptr;
        });
    }
}

RavelWebViewItem::LinkNavigation RavelWebViewItem::takePendingPeekNavigation(QString const& url) const
{
    // Tabs have an id; Mini Ravel doesn't.
    if (m_tabId >= 0)
        return nullptr;
    auto navigation = std::exchange(s_pendingPeekNavigation.navigation, nullptr);
    if (!navigation || s_pendingPeekNavigation.url != url
        || s_pendingPeekNavigation.isPrivate != isPageViewPrivate()) {
        return nullptr;
    }
    return navigation;
}

void RavelWebViewItem::releaseSettledLinkNavigationsSoon()
{
    if (!m_pageView || !m_pageView->holds_link_navigations())
        return;
    // Not from inside the engine's callback: this can destroy the client of a process that is gone.
    QTimer::singleShot(0, this, [this]() {
        if (m_pageView)
            m_pageView->release_settled_link_navigations();
    });
}

String RavelWebViewItem::createStagingPageViewForNewTab(
    WebView::CanonicalTraversable& traversable,
    QString const& sourceUrl,
    bool isPrivate,
    bool routeSameSiteToPeek,
    bool forceBoundaryFallbackToPeek,
    bool hasOpener,
    bool createdFromUserGesture,
    std::function<void(QString const& targetUrl, LinkNavigation navigation)> onRouteToPeek,
    std::function<void()> onPromoteToTab)
{
    if (!WebView::Application::is_initialized())
        return {};
    auto* cfg = RavelConfig::instance();
    bool const darkMode = cfg ? cfg->darkMode() : true;
    QColor const accentColor = cfg ? cfg->accent() : QColor(QStringLiteral("#7AA2F7"));
    auto theme_or_error = RavelWebApplication::load_system_theme(darkMode, accentColor);
    if (theme_or_error.is_error())
        return {};

    auto view_or_error = RavelPageView::try_create(
        /*owner=*/nullptr,
        theme_or_error.release_value(),
        Gfx::IntSize(1280, 720),
        1.0,
        isPrivate ? WebView::IsPrivate::Yes : WebView::IsPrivate::No,
        /*prefer_cpu_memory=*/true,
        Web::HTML::VisibilityState::Hidden,
        traversable);
    if (view_or_error.is_error())
        return {};

    quint64 const id = ++s_nextStagingNewTabId;
    auto entry = std::make_unique<StagingNewTabView>();
    entry->view = view_or_error.release_value();
    entry->sourceUrl = sourceUrl;
    entry->isPrivate = isPrivate;
    entry->routeSameSiteToPeek = routeSameSiteToPeek;
    entry->forceBoundaryFallbackToPeek = forceBoundaryFallbackToPeek;
    entry->hasOpener = hasOpener;
    entry->createdFromUserGesture = createdFromUserGesture;
    entry->onRouteToPeek = std::move(onRouteToPeek);
    entry->onPromoteToTab = std::move(onPromoteToTab);
    String const handle = entry->view->handle();

    if (QCoreApplication* app = QCoreApplication::instance()) {
        auto* timer = new QTimer(app);
        timer->setSingleShot(true);
        QObject::connect(timer, &QTimer::timeout, app, [id]() {
            auto& map = stagingNewTabViews();
            auto it = map.find(id);
            if (it == map.end() || !it->second || it->second->decided)
                return;
            it->second->decided = true;
            schedulePromoteStagingView(id);
        });
        entry->fallbackTimer = timer;
        timer->start(750);
    }

    RavelPageView* rawView = entry->view.ptr();
    entry->navigationListenerId = rawView->add_navigation_listener({
        .on_load_start = [id](URL::URL const&) { decideStagingNewTabView(id); },
        .on_load_finish = [](URL::URL const&) {},
    });
    rawView->on_load_start = [id]() { decideStagingNewTabView(id); };
    rawView->on_loading_state_change = [id](bool loading) {
        if (loading)
            decideStagingNewTabView(id);
    };
    rawView->on_close = [id]() {
        auto& map = stagingNewTabViews();
        auto it = map.find(id);
        if (it == map.end() || !it->second || it->second->decided)
            return;
        it->second->decided = true;
        scheduleDropStagingView(id);
    };
    rawView->on_web_content_crashed = [id](WebView::ViewImplementation::WebContentCrashReason) {
        auto& map = stagingNewTabViews();
        auto it = map.find(id);
        if (it == map.end() || !it->second || it->second->decided)
            return;
        it->second->decided = true;
        scheduleDropStagingView(id);
    };

    stagingNewTabViews().emplace(id, std::move(entry));
    return handle;
}

void RavelWebViewItem::clearStagingNewTabViews()
{
    s_pendingPeekNavigation.navigation = nullptr;
    if (s_pendingAdoptedPageView) {
        s_pendingAdoptedPageView.clear();
        s_pendingAdoptedIsPrivate.reset();
    }
    auto& map = stagingNewTabViews();
    while (!map.empty()) {
        auto node = map.extract(map.begin());
        releaseStagingNewTabEntry(std::move(node.mapped()));
    }
}

void RavelWebViewItem::setCrossSiteLinkInterceptCallback(CrossSiteLinkInterceptCallback callback)
{
    s_crossSiteLinkInterceptCallback = std::move(callback);
}

bool RavelWebViewItem::recentClickHadCtrlOrMiddleModifier() const
{
    if (!m_lastMouseEventTimer.isValid() || m_lastMouseEventTimer.elapsed() > 1500)
        return false;
    return (m_lastMouseModifiers & (Qt::ControlModifier | Qt::ShiftModifier))
        || m_lastMouseButton == Qt::MiddleButton;
}

bool RavelWebViewItem::recentUserGestureForLinkRouting() const
{
    return m_lastLinkGestureTimer.isValid()
        && m_lastLinkGestureTimer.elapsed() <= 2000
        && !recentAutomationInput();
}

void RavelWebViewItem::consumeRecentUserGestureForLinkRouting()
{
    m_lastLinkGestureTimer.invalidate();
}

bool RavelWebViewItem::recentAutomationInput() const
{
    return m_lastAutomationKeyTimer.isValid() && m_lastAutomationKeyTimer.elapsed() <= 2000;
}

void RavelWebViewItem::clearPeekLoadStartSwallow()
{
    m_swallowViewLoadStartAfterPeekIntercept = false;
    m_swallowListenerLoadStartAfterPeekIntercept = false;
    ++m_peekInterceptSwallowGen;
}

bool RavelWebViewItem::maybeInterceptUncommittedNavigationForPeek(PeekInterceptSource source)
{
    if (!m_pageView || !m_pageView->has_traversable() || m_tabId < 0
        || !s_crossSiteLinkInterceptCallback || m_interceptingNavigationForPeek
        || recentAutomationInput()) {
        return false;
    }
    auto inspected = inspectUncommittedNavigation(m_pageView->traversable());
    if (!inspected.has_value())
        return false;
    if (!inspected->userActivation || inspected->isFormSubmission || inspected->hasDocumentResource)
        return false;
    if (recentClickHadCtrlOrMiddleModifier())
        return false;

    // Decide on the wrapper hop itself so link wrappers (e.g. google.com/url?q=...) open the
    // destination once without fetching the wrapper or reloading the source tab, while plain
    // same-site links (e.g. sign-in/SSO 302s) stay in the tab.
    QString const unwrapped = RavelConfig::unwrapCrossSiteRedirectWrapper(m_url, inspected->targetUrl);
    QString const effectiveUrl = unwrapped.isEmpty() ? inspected->targetUrl : unwrapped;
    if (RavelConfig::registrableDomainForUrl(effectiveUrl).isEmpty())
        return false;

    auto navigation = inspected->retry.has_value() ? makeLinkNavigation(inspected->retry.release_value()) : nullptr;
    if (!s_crossSiteLinkInterceptCallback(m_tabId, effectiveUrl, std::move(navigation)))
        return false;

    auto const navigationId = inspected->navigationId;
    struct Guard {
        bool& flag;
        explicit Guard(bool& f)
            : flag(f)
        {
            flag = true;
        }
        ~Guard() { flag = false; }
    } guard(m_interceptingNavigationForPeek);
    m_pageView->traversable().did_cancel_navigation(navigationId);
    if (source == PeekInterceptSource::LoadingState) {
        m_swallowViewLoadStartAfterPeekIntercept = true;
        m_swallowListenerLoadStartAfterPeekIntercept = true;
    } else if (source == PeekInterceptSource::ListenerLoadStart) {
        m_swallowViewLoadStartAfterPeekIntercept = true;
    } else if (source == PeekInterceptSource::ViewLoadStart) {
        m_swallowListenerLoadStartAfterPeekIntercept = true;
    }
    quint64 const swallowGen = ++m_peekInterceptSwallowGen;
    QPointer<RavelWebViewItem> safeThis(this);
    QTimer::singleShot(0, this, [safeThis, swallowGen]() {
        if (safeThis && safeThis->m_peekInterceptSwallowGen == swallowGen)
            safeThis->clearPeekLoadStartSwallow();
    });
    if (m_isLoading) {
        m_isLoading = false;
        emit isLoadingChanged();
    }
    return true;
}

WebView::ViewImplementation const* RavelWebViewItem::pageViewPtr() const
{
    return m_pageView.ptr();
}

qlonglong RavelWebViewItem::engineViewId() const
{
    return m_pageView ? static_cast<qlonglong>(m_pageView->view_id()) : -1;
}

String RavelWebViewItem::pageViewHandle() const
{
    if (!m_pageView)
        return {};
    return m_pageView->handle();
}

void RavelWebViewItem::setTabId(int tabId)
{
    if (m_tabId == tabId)
        return;
    m_tabId = tabId;
    emit tabIdChanged();
}

void RavelWebViewItem::setWorkspaceProfileKey(QString const& key)
{
    QString const normalized = key.trimmed().isEmpty() ? QStringLiteral("space-default") : key.trimmed();
    if (m_workspaceProfileKey == normalized)
        return;
    m_workspaceProfileKey = normalized;
    emit workspaceProfileKeyChanged();
}

void RavelWebViewItem::setSkipInitialStartPage(bool skip)
{
    if (m_skipInitialStartPage == skip)
        return;
    m_skipInitialStartPage = skip;
    emit skipInitialStartPageChanged();
}

void RavelWebViewItem::setDeferredLoad(bool deferred)
{
    if (m_deferredLoad == deferred)
        return;
    m_deferredLoad = deferred;
    emit deferredLoadChanged();
    if (m_deferredLoad) {
        unloadPageView();
    } else if (isComponentComplete() && !m_pageView) {
        ensurePageView();
    }
    syncHangProbeTimer();
}

void RavelWebViewItem::setPipHosted(bool hosted)
{
    if (m_pipHosted == hosted)
        return;
    m_pipHosted = hosted;
    emit pipHostedChanged();
    syncHangProbeTimer();
    if (m_pageView) {
        if (m_pipHosted || isVisible()) {
            m_pageView->set_system_visibility_state(Web::HTML::VisibilityState::Visible);
            syncScreenConnections(window() ? window()->screen() : nullptr);
            syncDisplayMetadata();
            flushDirtyScreenRects();
            syncViewportGeometry();
            presentCurrentFrame(false);
        } else {
            m_pageView->set_system_visibility_state(
                m_agentLive ? Web::HTML::VisibilityState::Visible : Web::HTML::VisibilityState::Hidden);
        }
    }
    update();
}

void RavelWebViewItem::setAgentLive(bool live)
{
    if (m_agentLive == live)
        return;
    m_agentLive = live;
    emit agentLiveChanged();
    if (m_pageView && !isVisible() && !m_pipHosted) {
        // RAV-42 §1.3: Keep hidden agent views in Visible visibility state so layout/rendering
        // proceeds offscreen. NEVER call set_active_view or forceActiveFocus here!
        m_pageView->set_system_visibility_state(
            m_agentLive ? Web::HTML::VisibilityState::Visible : Web::HTML::VisibilityState::Hidden);
        if (m_agentLive) {
            syncDisplayMetadata();
            flushDirtyScreenRects();
        }
    }
}

void RavelWebViewItem::setPrivateSession(bool isPrivate)
{
    if (m_privateSession == isPrivate)
        return;
    m_privateSession = isPrivate;
    emit privateSessionChanged();
    if (m_pageView)
        recreatePageView();
}

void RavelWebViewItem::setEssentialTab(bool essential)
{
    if (m_essentialTab == essential)
        return;
    m_essentialTab = essential;
    emit essentialTabChanged();
}

void RavelWebViewItem::setWorkspaceId(QString const& workspaceId)
{
    QString const clean = workspaceId.trimmed();
    if (m_workspaceId == clean)
        return;
    m_workspaceId = clean;
    emit workspaceIdChanged();
}

bool RavelWebViewItem::isPageViewPrivate() const
{
    if (m_pageView)
        return m_pageView->is_private() == WebView::IsPrivate::Yes;
    return m_privateSession;
}

static bool isInCurrentSession(RavelPageView const& page)
{
    return page.is_private() == WebView::IsPrivate::No || WebView::Application::private_session_if_open().ptr() == &page.session();
}

bool RavelWebViewItem::isInReplacedSession() const
{
    return m_pageView && !isInCurrentSession(*m_pageView);
}

void RavelWebViewItem::recreatePageView()
{
    if (!m_pageView)
        return;
    unloadPageView();
    if (!m_deferredLoad)
        ensurePageView();
}

bool RavelWebViewItem::frameFitsView(int frameWidth, int frameHeight) const
{
    double const dpr = effectiveDisplayDpr();
    return std::abs(frameWidth - std::lround(width() * dpr)) <= 1
        && std::abs(frameHeight - std::lround(height() * dpr)) <= 1;
}

bool RavelWebViewItem::canHandOverPage() const
{
    return hasLivePage() && !m_beforeUnloadPending && !m_closeBeforeUnloadInFlight && !m_startupNavigationHeld
        && !m_loadHeldForLookup;
}

bool RavelWebViewItem::handPageOver(RavelWebViewItem& from, std::function<void()> const& makeReceiver)
{
    if (!makeReceiver || !from.canHandOverPage() || s_pendingAdoptedPageView)
        return false;

    PageHandover state;
    state.url = from.m_url;
    state.title = from.m_title;
    state.faviconSource = from.m_faviconSource;
    state.faviconUrl = from.m_faviconUrl;
    state.themeColor = from.m_themeColor;
    state.backgroundColor = from.m_backgroundColor;
    state.edgeFillColor = from.m_edgeFillColor;
    state.hasPageBackgroundColor = from.m_hasPageBackgroundColor;
    state.zoomLevel = from.m_zoomLevel;
    state.loadProgress = from.m_loadProgress;
    state.isMuted = from.m_isMuted;
    state.isAudible = from.m_isAudible;
    state.filesSelected = from.m_filesSelected;
    state.userInteractedSinceLoadStart = from.m_userInteractedSinceLoadStart;
    state.committedDocument = from.m_pageView->has_committed_document;
    state.blockedResourceCount = from.m_blockedResourceCount;
    state.blockedSiteCount = from.m_blockedSiteCount;
    state.blockedSitesCapped = from.m_blockedSitesCapped;
    auto const viewport = static_cast<WebView::ViewImplementation const&>(*from.m_pageView).viewport_size();
    state.viewport = { viewport.width().value(), viewport.height().value() };
    bool const isPrivate = from.isPageViewPrivate();

    // Answer an open list first, so the page's other selects keep working.
    if (from.selectDropdownOpen())
        from.dismissSelectDropdown();

    QPointer<RavelWebViewItem> safeFrom(&from);
    OwnPtr<RavelPageView> page;
    from.unloadPageViewInternal(&page);
    if (!page)
        return false;
    s_handoverReceiver = nullptr;
    s_pendingHandover = std::move(state);
    s_pendingAdoptedPageView = move(page);
    s_pendingAdoptedIsPrivate = isPrivate;

    makeReceiver();

    bool const taken = !s_pendingAdoptedPageView;
    if (!taken && safeFrom)
        safeFrom->ensurePageView();
    s_pendingAdoptedPageView.clear();
    s_pendingAdoptedIsPrivate.reset();
    s_pendingHandover.reset();
    QPointer<RavelWebViewItem> receiver = std::exchange(s_handoverReceiver, nullptr);
    if (!receiver || !receiver->m_pageView)
        return taken;
    if (!receiver->isVisible() && !receiver->m_pipHosted && !receiver->m_agentLive)
        receiver->m_pageView->set_system_visibility_state(Web::HTML::VisibilityState::Hidden);
    if (safeFrom)
        DownloadGuard::instance()->movePage(safeFrom, receiver);
    // A page still loading reports loadFinished here once it is done.
    if (receiver && receiver->m_pageView && receiver->m_pageView->has_committed_document && !receiver->m_pageView->is_loading())
        emit receiver->pageAdopted(receiver->m_url);
    return taken;
}

void RavelWebViewItem::unloadPageView()
{
    unloadPageViewInternal(nullptr);
}

void RavelWebViewItem::unloadPageViewInternal(OwnPtr<RavelPageView>* handover)
{
    clearPeekLoadStartSwallow();
    cancelPendingJsEvaluations();
    cancelPendingScreenshots();
    m_agentFrameDirty = false;
    m_resizeWatchdogTimer.stop();
    m_dragResizeThrottleTimer.stop();
    m_autofillFocusProbeTimer.stop();
    clearPendingLateAutofillProbe();
    m_agentNavBeforeUnloadTimer.stop();
    m_autoAcceptAgentNavigationBeforeUnload = false;
    m_closeBeforeUnloadInFlight = false;
    if (m_editableFieldFocused) {
        m_editableFieldFocused = false;
        emit editableFieldFocusedChanged();
    }
    m_resizeCoalescer.reset();
    m_viewportSyncDeferred = false;
    m_hasAppliedDisplayMetadata = false;
    m_appliedDisplayId = {};
    m_appliedRefreshRate = DisplayMetadataRegistry::kDefaultRefreshRate;
    m_appliedHdrHeadroom = {};
    m_screenRectsDirty = false;
    m_hasDispatchedInitialNavigation = false;
    m_userInteractedSinceLoadStart = false;
    m_lastLinkGestureTimer.invalidate();
    m_pendingStartupReload = false;
    m_pointerHovered = false;
    m_hasLastHoverPosition = false;
    resetHiddenCursor();
    resetFindState();
    closeActiveFileDialog();

    if (!m_url.isEmpty()) {
        if (m_initialUrl != m_url) {
            m_initialUrl = m_url;
            emit initialUrlChanged();
        }
    }

    if (!m_hoveredUrl.isEmpty()) {
        m_hoveredUrl.clear();
        emit hoveredUrlChanged();
    }
    bool const wasLoading = isLoading();
    m_isLoading = false;
    m_startupNavigationHeld = false;
    m_loadHeldForLookup = false;
    if (wasLoading)
        emit isLoadingChanged();
    setLoadProgress(0.0);
    if (m_isAudible) {
        m_isAudible = false;
        emit isAudibleChanged();
    }
    if (m_hasFrame) {
        m_hasFrame = false;
        emit hasFrameChanged();
    }

    m_overlayUrl.clear();
    m_pendingQtDmaBufFrame = {};
    m_frameImage = {};
    m_frameDirty = true;
    if (m_qtDmaBufLeaseTracker)
        m_qtDmaBufLeaseTracker->clear_pending_store();

    destroyWaylandPageSurface();
    releaseAllRetiredBackingStores();

    if (m_pageView) {
        if (m_navigationListenerId != 0) {
            m_pageView->remove_navigation_listener(m_navigationListenerId);
            m_navigationListenerId = 0;
        }
        m_blockingAboutWebUi = false;
        m_pageView->on_fullscreen_window = nullptr;
        m_pageView->on_exit_fullscreen_window = nullptr;
        m_pageView->on_web_content_process_change_for_cross_site_navigation = nullptr;
        m_pageView->on_web_content_crashed = nullptr;
        m_pageView->on_top_level_navigation_commit = nullptr;
        m_pageView->on_crash_overlay_state_change = nullptr;
        m_pageView->on_request_paste_confirmation = nullptr;
        m_pageView->on_cancel_paste_confirmation = nullptr;
        m_pageView->on_request_before_unload = nullptr;
        m_pageView->on_input_method_state_change = nullptr;
        m_pageView->on_console_message = nullptr;
        m_pageView->on_request_select_dropdown = nullptr;
        m_pageView->on_close_select_dropdown = nullptr;
        cancelPendingPasteConfirmation(false);
        cancelPendingBeforeUnload(false);
        m_visibilityBoostedForCloseCheck = false;
        m_closeBeforeUnloadInFlight = false;
        m_autoAcceptAgentNavigationBeforeUnload = false;
        m_agentNavBeforeUnloadTimer.stop();
        clearSelectDropdown();
        m_consoleCaptureActive = false;
        m_consoleEntries.clear();
        m_lastConsoleOrigin.clear();
        ++m_navigationGeneration;
        if (m_htmlFullscreen) {
            m_htmlFullscreen = false;
            if (m_pageView->has_traversable()) {
                m_pageView->exit_fullscreen();
                m_pageView->set_is_fullscreen(Web::ViewportIsFullscreen::No);
            }
            emit htmlFullscreenChanged();
        }
        if (WebView::Application::is_initialized())
            RavelWebApplication::the().clear_active_view(m_pageView.ptr());
        if (handover) {
            clearAllPageViewCallbacks(*m_pageView);
            m_pageView->detach_owner();
            *handover = move(m_pageView);
        } else {
            m_pageView.clear();
        }
        emit pageViewUnloaded();
    } else if (m_htmlFullscreen) {
        m_htmlFullscreen = false;
        emit htmlFullscreenChanged();
    }

    clearCrashAndHangState();
    updateWebContentPid();
    setPresentationMode(QStringLiteral("none"));
    update();
}

void RavelWebViewItem::setViewportLocked(bool locked)
{
    if (m_viewportLocked == locked)
        return;
    m_viewportLocked = locked;
    emit viewportLockedChanged();
    auto pending = m_resizeCoalescer.setLocked(locked);
    if (!m_viewportLocked) {
        if (pending.has_value()) {
            m_viewportSyncDeferred = false;
            dispatchViewportResize(*pending);
        } else if (m_viewportSyncDeferred) {
            m_viewportSyncDeferred = false;
            syncViewportGeometry();
        }
        if ((m_pageSurface && m_pageSurface->is_showing()) || m_presentationMode == QStringLiteral("qt-dmabuf"))
            presentCurrentFrame(false);
    }
}

void RavelWebViewItem::setResizeThrottleActive(bool active)
{
    if (m_resizeThrottleActive == active)
        return;
    m_resizeThrottleActive = active;
    emit resizeThrottleActiveChanged();
    if (!m_resizeThrottleActive) {
        m_dragResizeThrottleTimer.stop();
        syncViewportGeometry();
    }
}

void RavelWebViewItem::setEdgeFillColor(QColor const& color)
{
    if (!color.isValid())
        return;
    QColor const opaque(color.red(), color.green(), color.blue(), 255);
    if (m_edgeFillColor == opaque)
        return;
    m_edgeFillColor = opaque;
    emit edgeFillColorChanged();
    if (!m_hasPageBackgroundColor)
        update();
}

QColor RavelWebViewItem::effectiveBackgroundColor() const
{
    return m_hasPageBackgroundColor ? m_backgroundColor : m_edgeFillColor;
}

void RavelWebViewItem::setCornerRadius(qreal radius)
{
    qreal const clamped = std::max<qreal>(0.0, radius);
    if (std::abs(m_cornerRadius - clamped) < 0.001)
        return;
    m_cornerRadius = clamped;
    emit cornerRadiusChanged();
    update();
}

u64 RavelWebViewItem::qtDmaBufImportCount() const
{
    return m_qtDmaBufLeaseTracker ? m_qtDmaBufLeaseTracker->import_count.load(std::memory_order_relaxed) : 0;
}

u64 RavelWebViewItem::qtDmaBufCacheHitCount() const
{
    return m_qtDmaBufLeaseTracker ? m_qtDmaBufLeaseTracker->cache_hit_count.load(std::memory_order_relaxed) : 0;
}

void RavelWebViewItem::syncViewportToSize(qreal logicalWidth, qreal logicalHeight)
{
    if (!m_pageView || logicalWidth < 2.0 || logicalHeight < 2.0)
        return;
    double const dpr = window() ? window()->effectiveDevicePixelRatio() : 1.0;
    int const pixel_w = std::max(1, static_cast<int>(std::lround(logicalWidth * dpr)));
    int const pixel_h = std::max(1, static_cast<int>(std::lround(logicalHeight * dpr)));
    if (auto req = m_resizeCoalescer.requestResize({ pixel_w, pixel_h }, dpr, /*forceImmediate=*/true))
        dispatchViewportResize(*req);
}

void RavelWebViewItem::setLoadProgress(qreal value)
{
    qreal const clamped = std::clamp(value, 0.0, 1.0);
    if (std::abs(m_loadProgress - clamped) < 0.0001)
        return;
    m_loadProgress = clamped;
    emit loadProgressChanged();
}

void RavelWebViewItem::updateFaviconFromBitmap(Optional<Gfx::Bitmap const&> bitmap)
{
    QString nextSource;
    if (bitmap.has_value())
        nextSource = encode_favicon_data_url(*bitmap);
    m_faviconUrl = nextSource.isEmpty() ? QString() : m_url;
    if (m_faviconSource == nextSource)
        return;
    m_faviconSource = nextSource;
    emit faviconSourceChanged();
}

void RavelWebViewItem::setFaviconSourceForTesting(QString const& faviconSource, QString const& forUrl)
{
    m_faviconUrl = faviconSource.isEmpty() ? QString() : (forUrl.isEmpty() ? m_url : forUrl);
    if (m_faviconSource == faviconSource)
        return;
    m_faviconSource = faviconSource;
    emit faviconSourceChanged();
}

void RavelWebViewItem::clearFaviconIfCrossSite(QString const& prevUrl, QString const& nextUrl)
{
    if (m_faviconSource.isEmpty())
        return;
    QString const sourceUrl = !m_faviconUrl.isEmpty() ? m_faviconUrl : prevUrl;
    if (sourceUrl.isEmpty() || isSameSiteForFavicon(sourceUrl, nextUrl))
        return;
    m_faviconSource.clear();
    m_faviconUrl.clear();
    emit faviconSourceChanged();
}

RavelWebViewRegistry* RavelWebViewRegistry::instance()
{
    static RavelWebViewRegistry* s_instance = new RavelWebViewRegistry;
    return s_instance;
}

RavelWebViewItem::RavelWebViewItem(QQuickItem* parent)
    : QQuickItem(parent)
    , m_qtDmaBufLeaseTracker(std::make_shared<QtDmaBufLeaseTracker>())
    , m_renderState(std::make_shared<RenderSideState>())
{
    RavelWebViewRegistry::instance()->m_views.append(this);
    DownloadGuard::instance()->registerView(this);
    m_renderState->owner = this;
    setFlag(QQuickItem::ItemHasContents, true);
    setFlag(QQuickItem::ItemAcceptsInputMethod, true);
    setAcceptedMouseButtons(Qt::AllButtons);
    setAcceptHoverEvents(true);
    setActiveFocusOnTab(true);
    setCursor(Qt::ArrowCursor);

    m_resizeWatchdogTimer.setSingleShot(true);
    m_resizeWatchdogTimer.setInterval(150);
    QObject::connect(&m_resizeWatchdogTimer, &QTimer::timeout, this, [this]() {
        if (auto req = m_resizeCoalescer.onWatchdogTimeout())
            dispatchViewportResize(*req);
    });

    m_dragResizeThrottleTimer.setSingleShot(true);
    m_dragResizeThrottleTimer.setInterval(50);
    QObject::connect(&m_dragResizeThrottleTimer, &QTimer::timeout, this, [this]() {
        syncViewportGeometry();
    });

    m_autofillFocusProbeTimer.setSingleShot(true);
    m_autofillFocusProbeTimer.setInterval(65);
    QObject::connect(&m_autofillFocusProbeTimer, &QTimer::timeout, this, [this]() {
        if (!m_pageView || !isVisible()) {
            clearPendingLateAutofillProbe();
            return;
        }
        auto* cfg = RavelConfig::instance();
        if (!cfg || !cfg->credentialsEnabled() || !cfg->credentialsInlinePopup()) {
            clearPendingLateAutofillProbe();
            return;
        }
        if (m_privateSession || !CredentialMatcher::isOriginEligible(m_url)) {
            clearPendingLateAutofillProbe();
            return;
        }
        // RAV-160: skip JS IPC + DOM scan when no editable element is focused (e.g. clicking links,
        // buttons, or posts on X). If the page is still busy running a slow mousedown/Tab handler
        // and focuses an input shortly afterwards, arm a short late-probe window so
        // on_input_method_state_change still triggers the inline popup with zero cost on non-input clicks.
        if (!m_editableFieldFocused) {
            m_pendingLateAutofillProbe = true;
            m_pendingLateAutofillProbeGen = m_inlineAutofillGeneration;
            m_pendingLateAutofillProbeNavGen = m_navigationGeneration;
            m_pendingLateAutofillProbeTimer.restart();
            emit inlineAutofillDismissRequested();
            return;
        }
        clearPendingLateAutofillProbe();
        probeAutofillField(false);
    });

    m_jsEvalTimeoutTimer.setSingleShot(true);
    m_jsEvalTimeoutTimer.setInterval(1500);
    QObject::connect(&m_jsEvalTimeoutTimer, &QTimer::timeout, this, [this]() {
        if (!m_jsEvalInFlight || m_jsEvalQueue.empty())
            return;
        auto timedOut = std::move(m_jsEvalQueue.front());
        m_jsEvalQueue.pop_front();
        m_jsEvalInFlight = false;
        m_jsEvalInFlightId = 0;
        if (timedOut.callback)
            timedOut.callback(QString());
        dispatchNextJsEvaluation();
    });

    m_hangClock.start();
    m_hangProbeTimer.setSingleShot(true);
    QObject::connect(&m_hangProbeTimer, &QTimer::timeout, this, &RavelWebViewItem::hangProbeTick);
    // Runs only while the view is visible in an exposed, non-minimised window.
    syncHangProbeTimer();

    m_vimProbeTimeoutTimer.setSingleShot(true);
    m_vimProbeTimeoutTimer.setInterval(200);
    QObject::connect(&m_vimProbeTimeoutTimer, &QTimer::timeout, this, [this]() {
        if (m_vimProbeInFlight)
            cancelPendingVimProbe(/*replayKeys=*/true);
    });

    m_agentNavBeforeUnloadTimer.setSingleShot(true);
    m_agentNavBeforeUnloadTimer.setInterval(5000);
    QObject::connect(&m_agentNavBeforeUnloadTimer, &QTimer::timeout, this, [this]() {
        m_autoAcceptAgentNavigationBeforeUnload = false;
    });

    m_armedAgentFilePickerTimer.setSingleShot(true);
    QObject::connect(&m_armedAgentFilePickerTimer, &QTimer::timeout, this, [this]() {
        disarmAgentFilePicker(0, AgentFilePickerDisarmReason::Expired);
    });

    QObject::connect(this, &QQuickItem::activeFocusChanged, this, [this](bool focused) {
        if (!focused) {
            clearPendingLateAutofillProbe();
            cancelPendingVimProbe(/*replayKeys=*/false);
            if (VimHintController::instance()->isActiveForView(this))
                VimHintController::instance()->dismiss();
        }
        syncSystemFocus();
    });

    QObject::connect(this, &QQuickItem::visibleChanged, this, [this]() {
        bool const nowVisible = isVisible();
        if (!nowVisible) {
            clearPendingLateAutofillProbe();
            cancelPendingVimProbe(/*replayKeys=*/false);
            if (VimHintController::instance()->isActiveForView(this))
                VimHintController::instance()->dismiss();
            m_pointerHovered = false;
            m_hasLastHoverPosition = false;
            resetHiddenCursor();
            if (m_htmlFullscreen) {
                QPointer<RavelWebViewItem> safeSelf(this);
                QTimer::singleShot(0, this, [safeSelf]() {
                    if (safeSelf && !safeSelf->isVisible() && safeSelf->m_htmlFullscreen)
                        safeSelf->exitHtmlFullscreen();
                });
            }
            // Immediately unmap both page and hover-overlay Wayland subsurfaces so inactive
            // background tabs never paint over the active tab.
            hideWaylandPageSurface();
            m_visibilityBoostedForCloseCheck = false;
            if (m_pageView) {
                m_pageView->set_system_visibility_state(
                    (m_pipHosted || m_agentLive)
                        ? Web::HTML::VisibilityState::Visible
                        : Web::HTML::VisibilityState::Hidden);
                if (WebView::Application::is_initialized())
                    RavelWebApplication::the().clear_active_view(m_pageView.ptr());
            }
            return;
        }

        resetHiddenCursor();
        m_visibilityBoostedForCloseCheck = false;
        if (m_pageView) {
            if (WebView::Application::is_initialized())
                RavelWebApplication::the().set_active_view(m_pageView.ptr());
            m_pageView->set_system_visibility_state(Web::HTML::VisibilityState::Visible);
            syncSystemFocus();
            syncScreenConnections(window() ? window()->screen() : nullptr);
            syncDisplayMetadata();
            flushDirtyScreenRects();
            syncViewportGeometry();
            presentCurrentFrame(false);
            update();
        }
    });

    auto repositionSubsurface = [this]() {
        if (isVisible() && m_pageSurface && m_pageSurface->is_showing())
            presentCurrentFrame(false);
    };
    QObject::connect(this, &QQuickItem::xChanged, this, repositionSubsurface);
    QObject::connect(this, &QQuickItem::yChanged, this, repositionSubsurface);

    m_darkModeConnection = QObject::connect(
        RavelConfig::instance(),
        &RavelConfig::darkModeChanged,
        this,
        [this]() {
            applyColorScheme(RavelConfig::instance()->darkMode());
        });
    m_configAccentConnection = QObject::connect(
        RavelConfig::instance(),
        &RavelConfig::configChanged,
        this,
        [this]() {
            if (auto* cfg = RavelConfig::instance()) {
                if (cfg->accent() != m_lastAppliedAccent || cfg->darkMode() != m_lastAppliedDarkMode)
                    applyColorScheme(cfg->darkMode());
                if (WebView::Application::is_initialized())
                    RavelWebApplication::the().sync_preferred_motion(cfg->reducesMotion());
            }
        });
}

RavelWebViewItem::~RavelWebViewItem()
{
    RavelWebViewRegistry::instance()->m_views.removeAll(this);
    shutdown();
}

void RavelWebViewItem::shutdown()
{
    shutdownInternal(/*detachForCleanClose=*/false, 0);
}

void RavelWebViewItem::detachForCleanClose(int timeoutMs)
{
    shutdownInternal(/*detachForCleanClose=*/true, timeoutMs);
}

void RavelWebViewItem::shutdownAllDetachedClosingViews()
{
    auto remaining = std::exchange(detachedClosingViews(), {});
    for (auto& kv : remaining)
        releaseDetachedClosingEntry(std::move(kv.second));
}

void RavelWebViewItem::shutdownInternal(bool detachForCleanClose, int detachedCloseTimeoutMs)
{
    disarmAgentFilePicker(0, AgentFilePickerDisarmReason::Closed);
    closeActiveFileDialog();
    // RAV-48: a closing tab ends any unload in progress and lets go of what upstream kept for it
    // (its sessionStorage), so the UI process doesn't hold it after the tab is gone.
    if (m_discardPhase != DiscardPhase::Idle)
        declineDiscard();
    setPendingDiscardRestore(nullptr, QString(), QString());
    cancelPendingVimProbe(/*replayKeys=*/false);
    clearPendingLateAutofillProbe();
    if (VimHintController::instance()->isActiveForView(this))
        VimHintController::instance()->dismiss();
    cancelPendingJsEvaluations();
    cancelPendingScreenshots();
    m_agentFrameDirty = false;
    m_resizeWatchdogTimer.stop();
    m_dragResizeThrottleTimer.stop();
    m_autofillFocusProbeTimer.stop();
    clearPendingLateAutofillProbe();
    m_agentNavBeforeUnloadTimer.stop();
    m_autoAcceptAgentNavigationBeforeUnload = false;
    m_closeBeforeUnloadInFlight = false;
    if (m_editableFieldFocused) {
        m_editableFieldFocused = false;
        emit editableFieldFocusedChanged();
    }
    m_resizeCoalescer.reset();
    if (m_screenChangedConnection) {
        QObject::disconnect(m_screenChangedConnection);
        m_screenChangedConnection = {};
    }
    syncScreenConnections(nullptr);
    if (m_windowVisibleConnection) {
        QObject::disconnect(m_windowVisibleConnection);
        m_windowVisibleConnection = {};
    }
    if (m_windowVisibilityConnection) {
        QObject::disconnect(m_windowVisibilityConnection);
        m_windowVisibilityConnection = {};
    }
    if (m_windowActiveConnection) {
        QObject::disconnect(m_windowActiveConnection);
        m_windowActiveConnection = {};
    }
    m_pointerHovered = false;
    m_hasLastHoverPosition = false;
    resetHiddenCursor();
    if (m_beforeSynchronizingConnection) {
        QObject::disconnect(m_beforeSynchronizingConnection);
        m_beforeSynchronizingConnection = {};
    }
    if (m_afterRenderingConnection) {
        QObject::disconnect(m_afterRenderingConnection);
        m_afterRenderingConnection = {};
    }
    if (m_renderFrameSwappedConnection) {
        QObject::disconnect(m_renderFrameSwappedConnection);
        m_renderFrameSwappedConnection = {};
    }
    if (m_frameSwappedConnection) {
        QObject::disconnect(m_frameSwappedConnection);
        m_frameSwappedConnection = {};
    }
    if (m_darkModeConnection) {
        QObject::disconnect(m_darkModeConnection);
        m_darkModeConnection = {};
    }
    if (m_configAccentConnection) {
        QObject::disconnect(m_configAccentConnection);
        m_configAccentConnection = {};
    }
    m_overlayUrl.clear();
    m_pendingQtDmaBufFrame = {};
    if (m_qtDmaBufLeaseTracker)
        m_qtDmaBufLeaseTracker->clear_pending_store();
    if (m_renderState) {
        m_renderState->alive.store(false, std::memory_order_release);
        m_renderState->owner = nullptr;
        m_renderState->window = nullptr;
        std::lock_guard<std::mutex> lock(m_renderState->mutex);
        m_renderState->importer.reset();
    }

    destroyWaylandPageSurface();
    releaseAllRetiredBackingStores();

    OwnPtr<RavelPageView> detachedPageView;
    if (m_pageView) {
        if (m_navigationListenerId != 0) {
            m_pageView->remove_navigation_listener(m_navigationListenerId);
            m_navigationListenerId = 0;
        }
        m_blockingAboutWebUi = false;
        clearAllPageViewCallbacks(*m_pageView);
        cancelPendingPasteConfirmation(false);
        cancelPendingBeforeUnload(false);
        m_visibilityBoostedForCloseCheck = false;
        clearSelectDropdown();
        m_consoleCaptureActive = false;
        m_consoleEntries.clear();
        m_lastConsoleOrigin.clear();
        ++m_navigationGeneration;
        if (m_htmlFullscreen) {
            m_htmlFullscreen = false;
            if (m_pageView->has_traversable()) {
                m_pageView->exit_fullscreen();
                m_pageView->set_is_fullscreen(Web::ViewportIsFullscreen::No);
            }
            emit htmlFullscreenChanged();
        }
        if (WebView::Application::is_initialized())
            RavelWebApplication::the().clear_active_view(m_pageView.ptr());
        if (detachForCleanClose && m_pageView->has_traversable() && WebView::Application::is_initialized()) {
            detachedPageView = move(m_pageView);
        } else {
            m_pageView->detach_owner();
            m_pageView.clear();
        }
    } else if (m_htmlFullscreen) {
        m_htmlFullscreen = false;
        emit htmlFullscreenChanged();
    }
    clearCrashAndHangState();
    updateWebContentPid();
    if (detachedPageView)
        enqueueDetachedCleanClose(move(detachedPageView), detachedCloseTimeoutMs);
}

void RavelWebViewItem::setHoveredUrl(QString const& url)
{
    if (m_hoveredUrl == url)
        return;
    m_hoveredUrl = url;
    emit hoveredUrlChanged();
    syncHoverOverlay();
}

bool RavelWebViewItem::isWaylandOverlayShowing() const
{
    return m_pageSurface && m_pageSurface->is_overlay_showing();
}

u64 RavelWebViewItem::waylandOverlayCommitCount() const
{
    return m_pageSurface ? m_pageSurface->overlay_commit_count() : 0;
}

void RavelWebViewItem::setOverlayCovered(bool covered)
{
    if (m_overlayCovered == covered)
        return;
    m_overlayCovered = covered;
    emit overlayCoveredChanged();

    // In qt-dmabuf mode, Qt Quick composites QML overlays natively above the web canvas
    // with zero GPU<->CPU readback or subsurface toggling.
    if (m_qtDmaBufEnabled && !m_qtDmaBufFailed)
        return;

    // Always hide the Wayland subsurface immediately when covered, even if displayed_frame()
    // is currently empty.
    if (m_overlayCovered)
        hideWaylandPageSurface();

    if (!m_pageView)
        return;

    if (m_pageSurface && !m_waylandSurfaceFailed) {
        m_pageView->set_presents_from_cpu_memory(m_overlayCovered);
        presentCurrentFrame(false);
    }
}

QImage RavelWebViewItem::captureDisplayedFrameImage() const
{
    if (isVisible() && !m_frameImage.isNull())
        return m_frameImage;
    if (m_pageView)
        return m_pageView->capture_frame_for_diagnostics();
    return {};
}

void RavelWebViewItem::captureScreenshotAsync(std::function<void(QImage)> callback)
{
    if (!callback)
        return;
    if (!m_pageView || !m_pageView->has_traversable()) {
        callback({});
        return;
    }
    bool const shouldTrigger = m_pendingScreenshots.empty();
    m_pendingScreenshots.push_back(std::move(callback));
    if (shouldTrigger) {
        QPointer<RavelWebViewItem> safeThis(this);
        auto const reqId = m_pageView->request_document_screenshot(
            [safeThis](QImage img) {
                if (!safeThis)
                    return;
                safeThis->m_activeScreenshotRequestId = 0;
                safeThis->handleScreenshotBitmap(img);
            });
        m_activeScreenshotRequestId = reqId.value();
    }
}

void RavelWebViewItem::handleScreenshotBitmap(QImage const& image)
{
    auto pending = std::move(m_pendingScreenshots);
    m_pendingScreenshots.clear();
    for (auto& cb : pending) {
        if (cb)
            cb(image);
    }
}

void RavelWebViewItem::cancelPendingScreenshots()
{
    if (m_activeScreenshotRequestId != 0 && WebView::Application::is_initialized()) {
        WebView::Application::the().cancel_screenshot(
            Compositing::ScreenshotRequestId { m_activeScreenshotRequestId });
        m_activeScreenshotRequestId = 0;
    }
    auto pending = std::move(m_pendingScreenshots);
    m_pendingScreenshots.clear();
    for (auto& cb : pending) {
        if (cb)
            cb({});
    }
}

void RavelWebViewItem::initWaylandPageSurface()
{
    if (m_pageSurface || m_waylandSurfaceFailed || !WaylandPageSurface::is_supported())
        return;

    m_pageSurface = WaylandPageSurface::create();
    if (!m_pageSurface)
        return;

    m_pageSurface->on_backing_store_released = [this](u64 pageId, i32 bitmapId) {
        auto index = m_backingStoresWaitingForRelease.find_first_index_if([&](auto const& entry) {
            return entry.page_id == pageId && entry.bitmap_id == bitmapId;
        });
        if (!index.has_value())
            return;
        auto entry = m_backingStoresWaitingForRelease.take(*index);
#ifdef RAVEL_SCROLL_BENCH
        std::cerr << "SCROLL_TRACE release_sent " << std::fixed << std::setprecision(3) << scroll_bench_trace_ms()
                  << " bmp=" << entry.bitmap_id << " deferred=1\n";
#endif
        if (m_pageView && m_pageView->current_page_id() == entry.page_id) {
            m_pageView->release_backing_store_now(entry.bitmap_id);
        } else if (WebView::Application::is_initialized() && entry.compositor_context_id != 0) {
            WebView::Application::the().notify_compositor_presented_bitmap_ready_to_paint(
                Web::CompositorContextId { entry.compositor_context_id }, entry.bitmap_id);
        }
    };

    m_pageSurface->on_ready_to_present = [this]() {
        bool const hasNew = m_waylandPendingNewContent;
        m_waylandPendingNewContent = false;
        presentCurrentFrame(hasNew);
    };
    updateUsesWaylandSubsurface();
}

void RavelWebViewItem::destroyWaylandPageSurface()
{
    if (m_pageSurface) {
        m_pageSurface->retire_buffers([this](WaylandPageSurface::HeldBackingStore const& held) -> Function<void()> {
            bool viewFinishedReading = false;
            u64 contextId = 0;
            if (auto index = m_backingStoresWaitingForRelease.find_first_index_if([&](auto const& entry) {
                    return entry.page_id == held.page_id && entry.bitmap_id == held.bitmap_id;
                });
                index.has_value()) {
                auto entry = m_backingStoresWaitingForRelease.take(*index);
                contextId = entry.compositor_context_id;
                viewFinishedReading = true;
            } else if (m_pageView && m_pageView->current_page_id() == held.page_id) {
                contextId = m_pageView->current_compositor_context_id();
            }

            if (held.bitmap_id < 0 || contextId == 0)
                return {};

            auto release = make_ref_counted<BackingStoreRelease>([contextId, bitmapId = held.bitmap_id]() {
                if (WebView::Application::is_initialized()) {
                    WebView::Application::the().notify_compositor_presented_bitmap_ready_to_paint(
                        Web::CompositorContextId { contextId }, bitmapId);
                }
            });
            if (viewFinishedReading) {
                release->view_finished_reading();
            } else {
                m_retiredBackingStores.append({
                    .page_id = held.page_id,
                    .bitmap_id = held.bitmap_id,
                    .device = static_cast<u64>(held.device),
                    .inode = static_cast<u64>(held.inode),
                    .release = release,
                });
            }
            return [release = move(release)]() { release->compositor_finished_reading(); };
        });
        m_pageSurface.clear();
    }
    updateUsesWaylandSubsurface();

    // Unheld pending releases do not need to wait for a Wayland wl_buffer.release event.
    for (auto const& entry : exchange(m_backingStoresWaitingForRelease, {})) {
        if (m_pageView && m_pageView->current_page_id() == entry.page_id) {
            m_pageView->release_backing_store_now(entry.bitmap_id);
        } else if (WebView::Application::is_initialized() && entry.compositor_context_id != 0) {
            WebView::Application::the().notify_compositor_presented_bitmap_ready_to_paint(
                Web::CompositorContextId { entry.compositor_context_id }, entry.bitmap_id);
        }
    }

    releaseRetiredBackingStoresNoLongerPainted();
}

void RavelWebViewItem::releaseRetiredBackingStoresNoLongerPainted()
{
    m_retiredBackingStores.remove_all_matching([](auto const& store) { return store.release->is_released(); });
    if (m_retiredBackingStores.is_empty())
        return;

    auto const displayed = m_pageView ? m_pageView->backing_stores().displayed_frame() : Optional<WebView::PageBackingStores::Frame> {};
    auto const* dmabuf = (displayed.has_value() && displayed->shared_image_buffer)
        ? displayed->shared_image_buffer->linux_dmabuf_handle()
        : nullptr;
    struct stat object_stat {};
    bool const hasIdentity = dmabuf && !dmabuf->objects.is_empty() && fstat(dmabuf->objects.first().fd(), &object_stat) == 0;
    if (dmabuf && !hasIdentity)
        return;

    for (size_t i = m_retiredBackingStores.size(); i-- > 0;) {
        auto const& store = m_retiredBackingStores[i];
        if (hasIdentity && store.device == static_cast<u64>(object_stat.st_dev) && store.inode == static_cast<u64>(object_stat.st_ino))
            continue;
        store.release->view_finished_reading();
        if (store.release->is_released())
            m_retiredBackingStores.remove(i);
    }
}

void RavelWebViewItem::releaseAllRetiredBackingStores()
{
    for (auto const& store : exchange(m_retiredBackingStores, {}))
        store.release->view_finished_reading();
}

void RavelWebViewItem::hideWaylandPageSurface()
{
    if (!m_pageSurface)
        return;
    bool changed = false;
    if (m_pageSurface->is_overlay_showing()) {
        m_pageSurface->hide_overlay();
        m_overlayUrl.clear();
        changed = true;
    }
    if (m_pageSurface->is_showing()) {
        m_pageSurface->set_synchronized(true);
        m_pageSurface->hide();
        m_synchronizedCommitCount = m_pageSurface->commit_count();
        changed = true;
    }
    if (changed) {
        update();
        if (auto* win = window())
            win->update();
    }
}

void RavelWebViewItem::syncHoverOverlay()
{
    auto* win = window();
    bool const canShowOverlay = m_pageSurface
        && !m_waylandSurfaceFailed
        && !m_overlayCovered
        && m_presentationMode == QStringLiteral("wayland-dmabuf")
        && isVisible()
        && win
        && win->isVisible()
        && !m_hoveredUrl.isEmpty();

    if (!canShowOverlay) {
        if (m_pageSurface && m_pageSurface->is_overlay_showing()) {
            m_pageSurface->hide_overlay();
            m_overlayUrl.clear();
            update();
            if (win)
                win->update();
        }
        return;
    }

    int const viewW = static_cast<int>(std::lround(width()));
    int const viewH = static_cast<int>(std::lround(height()));
    if (viewW < HoverOverlayMetrics::min_logical_width + 2 * HoverOverlayMetrics::margin
        || viewH < HoverOverlayMetrics::height) {
        if (m_pageSurface->is_overlay_showing()) {
            m_pageSurface->hide_overlay();
            m_overlayUrl.clear();
            update();
            win->update();
        }
        return;
    }

    QPointF const sceneOrigin = mapToScene(QPointF(0.0, 0.0));
    QPoint const roundedSceneOrigin(
        static_cast<int>(std::lround(sceneOrigin.x())),
        static_cast<int>(std::lround(sceneOrigin.y())));
    QMargins const frameMargins = win->frameMargins();
    QPoint const surfaceOrigin(
        roundedSceneOrigin.x() + frameMargins.left(),
        roundedSceneOrigin.y() + frameMargins.top());
    QSize const viewSize(viewW, viewH);
    double const dpr = win->effectiveDevicePixelRatio() > 0.0 ? win->effectiveDevicePixelRatio() : 1.0;

    if (m_pageSurface->is_overlay_showing()
        && m_overlayUrl == m_hoveredUrl
        && m_overlaySurfaceOrigin == surfaceOrigin
        && m_overlayViewSize == viewSize
        && std::abs(m_overlayDpr - dpr) < 0.001) {
        return;
    }

    int const maxPillWidth = viewW - 2 * HoverOverlayMetrics::margin;

    // Fast path: when only the subsurface origin/height changed (e.g. sidebar animation or
    // vertical window resize) and the rendered pill image is unchanged, reposition the
    // existing wl_subsurface without re-rasterizing or reallocating wl_shm.
    if (m_pageSurface->is_overlay_showing()
        && m_overlayUrl == m_hoveredUrl
        && m_overlayMaxPillWidth == maxPillWidth
        && !m_overlayPillSize.isEmpty()
        && std::abs(m_overlayDpr - dpr) < 0.001) {
        QPoint const overlayPos = hover_preview_pill_position(surfaceOrigin, viewSize, m_overlayPillSize);
        if (m_pageSurface->move_overlay(overlayPos)) {
            m_overlaySurfaceOrigin = surfaceOrigin;
            m_overlayViewSize = viewSize;
            update();
            win->update();
        }
        return;
    }

    QImage const pillImage = render_hover_preview_pill(m_hoveredUrl, maxPillWidth, dpr);
    if (pillImage.isNull()) {
        if (m_pageSurface->is_overlay_showing()) {
            m_pageSurface->hide_overlay();
            m_overlayUrl.clear();
            m_overlayPillSize = {};
            m_overlayMaxPillWidth = 0;
            update();
            win->update();
        }
        return;
    }

    QSize const pillLogicalSize(
        static_cast<int>(std::lround(pillImage.deviceIndependentSize().width())),
        static_cast<int>(std::lround(pillImage.deviceIndependentSize().height())));
    QPoint const overlayPos = hover_preview_pill_position(surfaceOrigin, viewSize, pillLogicalSize);

    if (m_pageSurface->show_overlay(*win, pillImage, overlayPos)) {
        m_overlayUrl = m_hoveredUrl;
        m_overlaySurfaceOrigin = surfaceOrigin;
        m_overlayViewSize = viewSize;
        m_overlayPillSize = pillLogicalSize;
        m_overlayMaxPillWidth = maxPillWidth;
        m_overlayDpr = dpr;
        update();
        win->update();
    }
}

void RavelWebViewItem::updateUsesWaylandSubsurface()
{
    if (m_usesWaylandSubsurfaceOverride)
        return;
    bool const next = (m_pageSurface != nullptr)
        && !m_waylandSurfaceFailed
        && (!m_qtDmaBufEnabled || m_qtDmaBufFailed);
    if (m_usesWaylandSubsurface == next)
        return;
    m_usesWaylandSubsurface = next;
    emit usesWaylandSubsurfaceChanged();
}

void RavelWebViewItem::setUsesWaylandSubsurfaceForTesting(bool uses)
{
    m_usesWaylandSubsurfaceOverride = true;
    if (m_usesWaylandSubsurface == uses)
        return;
    m_usesWaylandSubsurface = uses;
    emit usesWaylandSubsurfaceChanged();
}

void RavelWebViewItem::fallbackFromQtDmaBuf(QString const& reason)
{
    if (m_qtDmaBufFailed)
        return;
    m_qtDmaBufFailed = true;
    m_qtDmaBufEnabled = false;
    m_pendingQtDmaBufFrame = {};
    if (m_qtDmaBufLeaseTracker)
        m_qtDmaBufLeaseTracker->clear_pending_store();

    if (debug_graphics_enabled()) {
        std::cerr << "ravel-shell: qt-dmabuf EGL import unavailable ("
                  << reason.toStdString()
                  << "), falling back to wayland-dmabuf / qsg-texture\n";
    }

    // Release any pending backing store leases no longer held by the render thread.
    for (size_t i = m_backingStoresWaitingForRelease.size(); i-- > 0;) {
        auto const& entry = m_backingStoresWaitingForRelease[i];
        bool const stillHeld = (m_qtDmaBufLeaseTracker && m_qtDmaBufLeaseTracker->holds(entry.page_id, entry.bitmap_id))
            || (m_pageSurface && m_pageSurface->holds_backing_store(entry.page_id, entry.bitmap_id));
        if (stillHeld)
            continue;
        auto taken = m_backingStoresWaitingForRelease.take(i);
        if (m_pageView && m_pageView->current_page_id() == taken.page_id) {
            m_pageView->release_backing_store_now(taken.bitmap_id);
        } else if (WebView::Application::is_initialized() && taken.compositor_context_id != 0) {
            WebView::Application::the().notify_compositor_presented_bitmap_ready_to_paint(
                Web::CompositorContextId { taken.compositor_context_id }, taken.bitmap_id);
        }
    }

    initWaylandPageSurface();
    updateUsesWaylandSubsurface();
    if (!m_pageSurface || m_waylandSurfaceFailed || m_overlayCovered) {
        if (m_pageView)
            m_pageView->set_presents_from_cpu_memory(true);
    }

    presentCurrentFrame(true);
    update();
}

void RavelWebViewItem::releaseCompletedQtDmaBufStores(Vector<BackingStoreId> const& completed)
{
    for (auto const& id : completed) {
        if (m_qtDmaBufLeaseTracker && m_qtDmaBufLeaseTracker->holds(id.page_id, id.bitmap_id))
            continue;
        if (m_pageSurface && m_pageSurface->holds_backing_store(id.page_id, id.bitmap_id))
            continue;
        auto index = m_backingStoresWaitingForRelease.find_first_index_if([&](auto const& entry) {
            return entry.page_id == id.page_id && entry.bitmap_id == id.bitmap_id;
        });
        if (!index.has_value())
            continue;
        auto entry = m_backingStoresWaitingForRelease.take(*index);
#ifdef RAVEL_SCROLL_BENCH
        std::cerr << "SCROLL_TRACE release_sent " << std::fixed << std::setprecision(3) << scroll_bench_trace_ms()
                  << " bmp=" << entry.bitmap_id << " deferred=1\n";
#endif
        if (m_pageView && m_pageView->current_page_id() == entry.page_id) {
            m_pageView->release_backing_store_now(entry.bitmap_id);
        } else if (WebView::Application::is_initialized() && entry.compositor_context_id != 0) {
            WebView::Application::the().notify_compositor_presented_bitmap_ready_to_paint(
                Web::CompositorContextId { entry.compositor_context_id }, entry.bitmap_id);
        }
    }
}

void RavelWebViewItem::fallbackFromWaylandSurface(char const* reason)
{
    if (m_waylandSurfaceFailed)
        return;
    m_waylandSurfaceFailed = true;
    updateUsesWaylandSubsurface();

    if (debug_graphics_enabled())
        std::cerr << "ravel-shell: Wayland dma-buf presentation unavailable (" << reason << "), falling back to qsg-texture\n";

    hideWaylandPageSurface();
    if (m_pageView)
        m_pageView->set_presents_from_cpu_memory(true);

    // Defer destroying m_pageSurface so any active Wayland listener callback on the stack returns safely.
    QTimer::singleShot(0, this, [this]() {
        destroyWaylandPageSurface();
        presentCurrentFrame(true);
    });
}

void RavelWebViewItem::setPresentationMode(QString const& mode)
{
    if (m_presentationMode == mode)
        return;
    m_presentationMode = mode;
    m_waylandDmaBufActive.store(mode == QStringLiteral("wayland-dmabuf"), std::memory_order_release);
    if (debug_graphics_enabled())
        std::cerr << "ravel-shell: presentationMode=" << mode.toStdString() << '\n';
    emit presentationModeChanged();
}

bool RavelWebViewItem::deferBackingStoreReleaseIfHeld(u64 pageId, u64 compositorContextId, i32 bitmapId)
{
    if (auto index = m_retiredBackingStores.find_first_index_if([&](auto const& store) {
            return store.page_id == pageId && store.bitmap_id == bitmapId;
        });
        index.has_value()) {
        auto& release = *m_retiredBackingStores[*index].release;
        bool const handled = release.view_finished_reading();
        if (release.is_released())
            m_retiredBackingStores.remove(*index);
        if (handled)
            return true;
    }

    bool const heldByWayland = m_pageSurface && m_pageSurface->holds_backing_store(pageId, bitmapId);
    bool const heldByQtDmaBuf = m_qtDmaBufLeaseTracker && m_qtDmaBufLeaseTracker->holds(pageId, bitmapId);
    if (!heldByWayland && !heldByQtDmaBuf) {
#ifdef RAVEL_SCROLL_BENCH
        std::cerr << "SCROLL_TRACE release_sent " << std::fixed << std::setprecision(3) << scroll_bench_trace_ms()
                  << " bmp=" << bitmapId << " deferred=0\n";
#endif
        return false;
    }

#ifdef RAVEL_SCROLL_BENCH
    std::cerr << "SCROLL_TRACE defer_release " << std::fixed << std::setprecision(3) << scroll_bench_trace_ms()
              << " bmp=" << bitmapId << " qt=" << (heldByQtDmaBuf ? 1 : 0) << " wl=" << (heldByWayland ? 1 : 0) << '\n';
#endif

    if (!m_backingStoresWaitingForRelease.contains([&](auto const& entry) {
            return entry.page_id == pageId && entry.bitmap_id == bitmapId;
        })) {
        m_backingStoresWaitingForRelease.append({
            .page_id = pageId,
            .compositor_context_id = compositorContextId,
            .bitmap_id = bitmapId,
        });
    }
    return true;
}

void RavelWebViewItem::handleParentWindowCommitted()
{
    if (m_pageSurface && m_pageSurface->is_synchronized() && m_pageSurface->commit_count() == m_synchronizedCommitCount)
        m_pageSurface->set_synchronized(false);
}

void RavelWebViewItem::componentComplete()
{
    QQuickItem::componentComplete();
    emit RavelWebViewRegistry::instance()->viewAdded(this);
    if (!m_deferredLoad)
        ensurePageView();
}

void RavelWebViewItem::ensurePageView()
{
    if (m_pageView || !WebView::Application::is_initialized())
        return;

    bool const darkMode = RavelConfig::instance()->darkMode();
    QColor const accentColor = RavelConfig::instance()->accent();
    auto const scheme = darkMode
        ? Web::CSS::PreferredColorScheme::Dark
        : Web::CSS::PreferredColorScheme::Light;
    RavelWebApplication::the().set_preferred_color_scheme(scheme);
    if (auto* cfg = RavelConfig::instance())
        RavelWebApplication::the().sync_preferred_motion(cfg->reducesMotion());

    auto theme_or_error = RavelWebApplication::load_system_theme(darkMode, accentColor);
    if (theme_or_error.is_error()) {
        std::cerr << "ravel-shell: failed to load default Ladybird system theme: "
                  << theme_or_error.error().string_literal().characters_without_null_termination() << '\n';
        return;
    }

    m_qtDmaBufEnabled = is_qt_dmabuf_enabled_for_platform() && !m_qtDmaBufFailed;
    if (!m_qtDmaBufEnabled)
        initWaylandPageSurface();
    updateUsesWaylandSubsurface();
    bool const canUseGpuDmaBuf = m_qtDmaBufEnabled || (m_pageSurface && !m_waylandSurfaceFailed && !m_overlayCovered);
    bool const preferCpuMemory = !canUseGpuDmaBuf;

    double const dpr = effectiveDisplayDpr();
    // A handed-over page keeps its size until this view has one, so it isn't laid out twice.
    bool const handedOver = s_pendingAdoptedPageView && s_pendingHandover.has_value();
    int const default_w = handedOver ? s_pendingHandover->viewport.width() : 1280;
    int const default_h = handedOver ? s_pendingHandover->viewport.height() : 720;
    int const init_w = width() >= 2.0 ? static_cast<int>(std::lround(width() * dpr)) : default_w;
    int const init_h = height() >= 2.0 ? static_cast<int>(std::lround(height() * dpr)) : default_h;

    Optional<WebView::CanonicalTraversable&> parentTraversable;
    bool adopted = false;
    if (s_pendingAdoptedPageView) {
        bool const adoptedMatchesPrivacy = (!s_pendingAdoptedIsPrivate.has_value()
                                               || *s_pendingAdoptedIsPrivate == m_privateSession)
            && ((s_pendingAdoptedPageView->is_private() == WebView::IsPrivate::Yes) == m_privateSession)
            && isInCurrentSession(*s_pendingAdoptedPageView);
        if (!adoptedMatchesPrivacy) {
            // Never show a page in the other session. A handed-over one stays pending: handPageOver
            // gives it back to the view it came from.
            if (!handedOver) {
                s_pendingAdoptedPageView.clear();
                s_pendingAdoptedIsPrivate.reset();
            }
            QPointer<RavelWebViewItem> safeThis(this);
            QTimer::singleShot(0, this, [safeThis]() {
                if (safeThis)
                    emit safeThis->closeRequested();
            });
            return;
        }
        m_pageView = s_pendingAdoptedPageView.release_nonnull();
        s_pendingAdoptedIsPrivate.reset();
        m_pageView->attach_owner(*this);
        if (handedOver) {
            s_handoverReceiver = this;
            m_isMuted = s_pendingHandover->isMuted;
            m_zoomLevel = s_pendingHandover->zoomLevel;
            m_zoomCameWithPage = true;
            m_filesSelected = s_pendingHandover->filesSelected;
            m_userInteractedSinceLoadStart = s_pendingHandover->userInteractedSinceLoadStart;
            m_backgroundColor = s_pendingHandover->backgroundColor;
            m_edgeFillColor = s_pendingHandover->edgeFillColor;
            m_hasPageBackgroundColor = s_pendingHandover->hasPageBackgroundColor;
        }
        m_pageView->set_presents_from_cpu_memory(preferCpuMemory);
        m_pageView->update_viewport(Gfx::IntSize(init_w, init_h), dpr);
        m_pageView->set_system_theme(theme_or_error.release_value());
        // A handed-over page stays visible until handPageOver() knows whether its new pane shows it.
        m_pageView->set_system_visibility_state(
            (isVisible() || m_pipHosted || m_agentLive || handedOver)
                ? Web::HTML::VisibilityState::Visible
                : Web::HTML::VisibilityState::Hidden);
        adopted = true;
    } else {
        if (s_pendingParentTraversable) {
            if (s_pendingParentIsPrivate.has_value() && *s_pendingParentIsPrivate != m_privateSession) {
                // RAV-42 §2.1 rule 3: fail closed if popup opener privacy disagrees with target Space.
                s_pendingParentTraversable = nullptr;
                s_pendingParentIsPrivate.reset();
                QPointer<RavelWebViewItem> safeThis(this);
                QTimer::singleShot(0, this, [safeThis]() {
                    if (safeThis)
                        emit safeThis->closeRequested();
                });
                return;
            }
            parentTraversable = *s_pendingParentTraversable;
            s_pendingParentTraversable = nullptr;
            s_pendingParentIsPrivate.reset();
        }

        auto page_view_or_error = RavelPageView::try_create(
            this,
            theme_or_error.release_value(),
            Gfx::IntSize(init_w, init_h),
            dpr,
            m_privateSession ? WebView::IsPrivate::Yes : WebView::IsPrivate::No,
            preferCpuMemory,
            (isVisible() || m_pipHosted || m_agentLive)
                ? Web::HTML::VisibilityState::Visible
                : Web::HTML::VisibilityState::Hidden,
            parentTraversable);
        if (page_view_or_error.is_error()) {
            std::cerr << "ravel-shell: failed to initialize Ladybird page view: "
                      << page_view_or_error.error().string_literal().characters_without_null_termination() << '\n';
            return;
        }
        m_pageView = page_view_or_error.release_value();
    }
    m_pageView->has_committed_document = handedOver
        ? s_pendingHandover->committedDocument
        : (adopted || parentTraversable.has_value());
    m_hasAppliedDisplayMetadata = false;
    m_appliedDisplayId = {};
    m_appliedRefreshRate = DisplayMetadataRegistry::kDefaultRefreshRate;
    m_appliedHdrHeadroom = {};
    m_screenRectsDirty = false;
    m_pageView->set_preferred_color_scheme(scheme);
    m_pageView->update_interface_color_scheme();
    m_lastAppliedDarkMode = darkMode;
    m_lastAppliedAccent = accentColor;
    m_hasAppliedColorScheme = true;
    m_resizeCoalescer.setInitialViewport({ init_w, init_h }, dpr);
    m_resizeCoalescer.setLocked(m_viewportLocked);
    syncDisplayMetadata(/*force=*/true);
    if (isVisible())
        RavelWebApplication::the().set_active_view(m_pageView.ptr());
    syncSystemFocus();

    m_pageView->on_ready_to_paint = [this]() {
        handleFrameReady();
    };

    m_pageView->on_new_web_view = [this](Web::HTML::ActivateTab activate_tab, Web::HTML::WebViewHints hints, WebView::CanonicalTraversable& traversable) -> String {
        if (s_newWebViewCallback)
            return s_newWebViewCallback(this, m_tabId, activate_tab == Web::HTML::ActivateTab::Yes, hints, traversable);
        return {};
    };

    m_pageView->on_activate_tab = [this]() {
        emit activateRequested();
    };

    m_pageView->on_close = [this]() {
        m_closeBeforeUnloadInFlight = false;
        emit closeRequested();
    };

    QPointer<RavelWebViewItem> safeNavThis(this);
    m_navigationListenerId = m_pageView->add_navigation_listener({
        .on_load_start = [safeNavThis](URL::URL const& starting_url) {
            if (!safeNavThis || safeNavThis->m_interceptingNavigationForPeek)
                return;
            if (safeNavThis->m_swallowListenerLoadStartAfterPeekIntercept) {
                safeNavThis->m_swallowListenerLoadStartAfterPeekIntercept = false;
                return;
            }
            if (safeNavThis->maybeInterceptUncommittedNavigationForPeek(PeekInterceptSource::ListenerLoadStart))
                return;
            safeNavThis->blockIfDisallowedAboutWebUi(qstring_from_ak_string(starting_url.serialize()));
        },
        .on_load_finish = [safeNavThis](URL::URL const& finished_url) {
            if (!safeNavThis || safeNavThis->m_interceptingNavigationForPeek)
                return;
            safeNavThis->blockIfDisallowedAboutWebUi(qstring_from_ak_string(finished_url.serialize()));
        },
    });

    m_pageView->on_url_change = [this](URL::URL const& new_url) {
        auto const serialized = qstring_from_ak_string(new_url.serialize());
        if (blockIfDisallowedAboutWebUi(serialized))
            return;
        if (m_url != serialized) {
            QString const prevUrl = m_url;
            QString const prevOrigin = normalizedOriginKey(m_url);
            QString const nextOrigin = normalizedOriginKey(serialized);
            if (prevOrigin != nextOrigin) {
                m_consoleEntries.clear();
                m_lastConsoleOrigin = nextOrigin;
            }
            ++m_navigationGeneration;
            m_hasRecentCtrlWheel = false;
            m_url = serialized;
            clearFaviconIfCrossSite(prevUrl, serialized);
            emit urlChanged();
        }
    };

    m_pageView->on_title_change = [this](Utf16String const& new_title) {
        noteHangRendererMessage();
        if (m_blockingAboutWebUi)
            return;
        if (m_pageView && m_pageView->has_traversable()) {
            bool const hasCertWarning = m_pageView->certificate_warning().has_value();
            if (is_blocked_about_webui_url(qstring_from_ak_string(m_pageView->url().serialize()), hasCertWarning))
                return;
        }
        auto const qt_title = qstring_from_ak_string(new_title.to_utf8());
        if (m_title != qt_title) {
            m_title = qt_title;
            emit titleChanged();
        }
    };

    m_pageView->on_load_start = [this]() {
        releaseSettledLinkNavigationsSoon();
        m_loadStartFollowsPersonInput = recentUserGestureForLinkRouting();
        if (m_interceptingNavigationForPeek)
            return;
        if (m_swallowViewLoadStartAfterPeekIntercept) {
            m_swallowViewLoadStartAfterPeekIntercept = false;
            return;
        }
        if (maybeInterceptUncommittedNavigationForPeek(PeekInterceptSource::ViewLoadStart))
            return;
        // A new document: files chosen on the previous one are gone (or were just submitted).
        m_filesSelected = false;
        disarmAgentFilePicker(0, AgentFilePickerDisarmReason::Navigated);
        // An open select list belongs to the page being left. Answer it (the engine sends the
        // answer to the page that asked, or drops it if that page is gone) rather than leave the
        // old page's options over the new one; no press is being delivered, so none is swallowed.
        if (selectDropdownOpen()) {
            dismissSelectDropdown();
            m_selectDropdownJustDismissed = false;
        }
        m_autofillFocusProbeTimer.stop();
        clearPendingLateAutofillProbe();
        m_autoAcceptAgentNavigationBeforeUnload = false;
        m_agentNavBeforeUnloadTimer.stop();
        cancelPendingBeforeUnload(false);
        if (m_editableFieldFocused) {
            m_editableFieldFocused = false;
            emit editableFieldFocusedChanged();
        }
        cancelPendingVimProbe(/*replayKeys=*/false);
        if (VimHintController::instance()->isActiveForView(this))
            VimHintController::instance()->dismiss();
        ++m_navigationGeneration;
        m_userInteractedSinceLoadStart = false;
        m_lastLinkGestureTimer.invalidate();
        m_consoleEntries.clear();
        cancelPendingJsEvaluations();
        if (m_blockedResourceCount != 0 || m_blockedSiteCount != 0 || m_blockedSitesCapped) {
            m_blockedResourceCount = 0;
            m_blockedSiteCount = 0;
            m_blockedSitesCapped = false;
            emit contentBlockingChanged();
        }
        resetHiddenCursor();
        resetFindState();
        setLoadProgress(0.0);
        emit navigationStarted();
    };

    m_pageView->on_loading_state_change = [this](bool loading) {
        releaseSettledLinkNavigationsSoon();
        if (m_interceptingNavigationForPeek)
            return;
        if (loading && maybeInterceptUncommittedNavigationForPeek(PeekInterceptSource::LoadingState))
            return;
        bool const wasLoading = isLoading();
        m_isLoading = loading;
        m_startupNavigationHeld = false;
        if (isLoading() != wasLoading)
            emit isLoadingChanged();
        // New cross-site iframe processes appear while a page loads.
        refreshHostingPids();
        setLoadProgress(loading ? 0.0 : 1.0);
        syncHangProbeTimer();
    };

    m_pageView->on_load_finish = [this](URL::URL const& loaded_url) {
        releaseSettledLinkNavigationsSoon();
        if (m_interceptingNavigationForPeek)
            return;
        setStartupNavigationHeld(false);
        if (!m_hangHeardSinceRendererStart && m_hangPingsOutstanding >= 4) {
            // A slow first load finally committed a document: probe it once now.
            m_hangPingsOutstanding = 0;
            m_hangUnansweredSinceMs = -1;
            m_hangLastPingSentMs = -1;
        }
        noteHangRendererMessage();
        auto const serialized = qstring_from_ak_string(loaded_url.serialize());
        if (blockIfDisallowedAboutWebUi(serialized))
            return;
        if (m_pageView)
            m_pageView->has_committed_document = true;
        if (m_url != serialized) {
            QString const prevUrl = m_url;
            QString const prevOrigin = normalizedOriginKey(m_url);
            QString const nextOrigin = normalizedOriginKey(serialized);
            if (prevOrigin != nextOrigin) {
                m_consoleEntries.clear();
                m_lastConsoleOrigin = nextOrigin;
            }
            ++m_navigationGeneration;
            m_hasRecentCtrlWheel = false;
            m_url = serialized;
            clearFaviconIfCrossSite(prevUrl, serialized);
            emit urlChanged();
        } else {
            clearFaviconIfCrossSite(m_url, serialized);
        }
        m_autoAcceptAgentNavigationBeforeUnload = false;
        m_agentNavBeforeUnloadTimer.stop();
        updateWebContentPid();
        setLoadProgress(1.0);
        resetHiddenCursor();
        if (isVisible() || m_pipHosted) {
            if (m_pageView) {
                if (WebView::Application::is_initialized())
                    RavelWebApplication::the().set_active_view(m_pageView.ptr());
                if (!m_hasFrame) {
                    m_pageView->set_system_visibility_state(Web::HTML::VisibilityState::Visible);
                    presentCurrentFrame(false);
                    update();
                }
            }
            if (auto* win = window(); win && win->isActive()) {
                auto* focused = win->activeFocusItem();
                if (!focused || !focused->isVisible() || !focused->isEnabled())
                    forceActiveFocus(Qt::OtherFocusReason);
            }
            syncSystemFocus();
        }
        emit loadFinished(serialized);
        if (m_pageView && m_pageView->crash_overlay_active())
            scheduleCrashRecoveryRepresent();
        syncHangProbeTimer();
    };

    QPointer<RavelWebViewItem> safeCommitThis(this);
    m_pageView->on_top_level_navigation_commit = [safeCommitThis]() {
        if (!safeCommitThis || !safeCommitThis->m_pageView)
            return;
        safeCommitThis->releaseSettledLinkNavigationsSoon();
        QString committed;
        if (safeCommitThis->m_pageView->has_traversable()) {
            committed = qstring_from_ak_string(safeCommitThis->m_pageView->url().serialize());
            if (safeCommitThis->blockIfDisallowedAboutWebUi(committed))
                return;
        }
        safeCommitThis->m_hasRecentCtrlWheel = false;
        safeCommitThis->m_pageView->has_committed_document = true;
        safeCommitThis->m_zoomCameWithPage = false;
        if (!committed.isEmpty())
            emit safeCommitThis->navigationCommitted(committed);
    };

    m_pageView->on_content_blocking_change = [this](WebView::ContentBlockingSnapshot const& snapshot) {
        auto const summary = ContentBlockerBridge::summarizeBlockedSnapshot(snapshot);
        if (m_blockedResourceCount != summary.pairCount
            || m_blockedSiteCount != summary.distinctSiteCount
            || m_blockedSitesCapped != summary.capped) {
            m_blockedResourceCount = summary.pairCount;
            m_blockedSiteCount = summary.distinctSiteCount;
            m_blockedSitesCapped = summary.capped;
            emit contentBlockingChanged();
        }
    };

    m_pageView->on_favicon_change = [this](Optional<Gfx::Bitmap const&> bitmap, Optional<URL::URL const&>) {
        updateFaviconFromBitmap(bitmap);
    };

    m_pageView->on_theme_color_change = [this](Gfx::Color color) {
        QColor const next(color.red(), color.green(), color.blue(), color.alpha());
        if (m_themeColor != next) {
            m_themeColor = next;
            emit themeColorChanged();
        }
    };

    m_pageView->on_link_hover = [this](URL::URL const& hovered) {
        setHoveredUrl(qstring_from_ak_string(hovered.serialize()));
    };

    m_pageView->on_link_unhover = [this]() {
        setHoveredUrl({});
    };

    m_pageView->on_cursor_change = [this](Gfx::Cursor const& cursor) {
        cursor.visit(
            [this](Gfx::StandardCursor standard_cursor) {
                updateCursorFromLadybird(static_cast<int>(standard_cursor));
            },
            [this](Gfx::ImageCursor const&) {
                applyWebCursor(Qt::ArrowCursor);
            });
    };

    m_pageView->on_page_background_color_change = [this](Gfx::Color color) {
        if (color.alpha() > 0) {
            m_backgroundColor = QColor(color.red(), color.green(), color.blue(), 255);
            m_hasPageBackgroundColor = true;
        } else {
            m_hasPageBackgroundColor = false;
        }
        update();
    };

    m_pageView->on_tab_indicator_change = [this](WebView::TabIndicator indicator, bool visible) {
        if (indicator != WebView::TabIndicator::PlayingAudio)
            return;
        if (m_isAudible == visible)
            return;
        m_isAudible = visible;
        emit isAudibleChanged();
    };

    QPointer<RavelWebViewItem> safeThis(this);
    m_pageView->on_fullscreen_window = [safeThis]() {
        if (!safeThis || !safeThis->m_pageView)
            return;
        if (!safeThis->isVisible()) {
            if (safeThis->m_pageView->has_traversable())
                safeThis->m_pageView->deny_fullscreen_window();
            return;
        }
        safeThis->handleEnterHtmlFullscreen();
    };

    m_pageView->on_exit_fullscreen_window = [safeThis]() {
        if (!safeThis)
            return;
        safeThis->handleExitHtmlFullscreenFromWeb();
    };

    m_pageView->on_received_js_console_result = [safeThis](WebView::DebuggerValue value) {
        if (!safeThis)
            return;
        struct HangSyncGuard {
            QPointer<RavelWebViewItem> view;
            ~HangSyncGuard()
            {
                if (view)
                    view->syncHangProbeTimer();
            }
        } hangSyncGuard { safeThis };
        // RAV-56 hang probe: any console answer means the page's event loop is running. A
        // document with scripting off (CSP `sandbox`) answers every probe with `undefined`, so
        // this must come before the string check.
        safeThis->m_hangPingsOutstanding = 0;
        safeThis->m_hangUnansweredSinceMs = -1;
        safeThis->m_hangLastPingSentMs = -1;
        safeThis->m_hangLastReplyMs = safeThis->m_hangClock.elapsed();
        safeThis->m_hangWaitUntilMs = -1;
        safeThis->m_hangHeardSinceRendererStart = true;
        safeThis->setUnresponsive(false);
        if (value.type != WebView::DebuggerValueType::String)
            return;
        QString const rawText = qstring_from_ak_string(value.text.to_utf8());
        static QString const kPingPrefix = QStringLiteral("\x1eRAVEL_PING:");
        if (rawText.startsWith(kPingPrefix))
            return;
        if (!safeThis->m_jsEvalInFlight || safeThis->m_jsEvalQueue.empty())
            return;
        static QString const kPrefix = QStringLiteral("\x1eRAVEL_EVAL:");
        if (!rawText.startsWith(kPrefix))
            return;
        qsizetype const sep = rawText.indexOf(QLatin1Char(':'), kPrefix.size());
        if (sep <= kPrefix.size())
            return;
        bool okId = false;
        quint64 const replyId = rawText.mid(kPrefix.size(), sep - kPrefix.size()).toULongLong(&okId);
        // S4: Strictly match replyId against the active in-flight eval; late results from
        // timed-out or cancelled evals are discarded and NEVER misattributed to the next callback!
        if (!okId || replyId == 0 || replyId != safeThis->m_jsEvalInFlightId)
            return;
        QString const payload = rawText.mid(sep + 1);
        safeThis->m_jsEvalTimeoutTimer.stop();
        auto current = std::move(safeThis->m_jsEvalQueue.front());
        safeThis->m_jsEvalQueue.pop_front();
        safeThis->m_jsEvalInFlight = false;
        safeThis->m_jsEvalInFlightId = 0;
        if (current.generation == safeThis->m_jsEvalGeneration && current.callback)
            current.callback(payload);
        if (safeThis)
            safeThis->dispatchNextJsEvaluation();
    };

    m_pageView->on_console_message = [safeThis](WebView::ConsoleOutput output) {
        if (!safeThis)
            return;
        safeThis->noteHangRendererMessage();
        if (!safeThis->m_consoleCaptureAllowed)
            return;
        auto* cfg = RavelConfig::instance();
        if (!cfg || !cfg->automationEnabled()) {
            safeThis->m_consoleEntries.clear();
            return;
        }
        if (safeThis->m_url.isEmpty())
            return;
        if (safeThis->m_consoleOriginValidator && !safeThis->m_consoleOriginValidator(safeThis->m_url))
            return;
        QString const curOrigin = normalizedOriginKey(safeThis->m_url);
        if (curOrigin.isEmpty())
            return;
        if (safeThis->m_lastConsoleOrigin != curOrigin) {
            safeThis->m_consoleEntries.clear();
            safeThis->m_lastConsoleOrigin = curOrigin;
        }
        ConsoleEntry entry;
        entry.origin = curOrigin;
        entry.timestampMs = static_cast<qint64>(output.timestamp.milliseconds_since_epoch());
        output.output.visit(
            [&entry](WebView::ConsoleLog const& log) {
                switch (log.level) {
                case WebView::ConsoleLogLevel::Error:
                case WebView::ConsoleLogLevel::Assert:
                    entry.level = QStringLiteral("error");
                    break;
                case WebView::ConsoleLogLevel::Warn:
                    entry.level = QStringLiteral("warn");
                    break;
                case WebView::ConsoleLogLevel::Info:
                    entry.level = QStringLiteral("info");
                    break;
                case WebView::ConsoleLogLevel::Debug:
                    entry.level = QStringLiteral("debug");
                    break;
                default:
                    entry.level = QStringLiteral("log");
                    break;
                }
                QStringList parts;
                for (auto const& arg : log.arguments) {
                    if (arg.is_string())
                        parts.append(qstring_from_ak_string(arg.as_string()));
                    else
                        parts.append(qstring_from_ak_string(arg.serialized()));
                }
                entry.text = parts.join(QLatin1Char(' '));
            },
            [&entry](WebView::ConsoleError const& err) {
                entry.level = QStringLiteral("error");
                QString const name = qstring_from_ak_string(err.name);
                QString const msg = qstring_from_ak_string(err.message);
                entry.text = name.isEmpty() ? msg : (name + QStringLiteral(": ") + msg);
            },
            [&entry](WebView::ConsoleTrace const& trace) {
                entry.level = QStringLiteral("trace");
                entry.text = qstring_from_ak_string(trace.label);
            },
            [](WebView::ConsoleGroupEnd const&) {});
        if (entry.level.isEmpty())
            return;
        if (entry.text.size() > 2048)
            entry.text = entry.text.left(2048);
        if (safeThis->m_consoleEntries.size() >= kMaxConsoleEntries)
            safeThis->m_consoleEntries.pop_front();
        safeThis->m_consoleEntries.push_back(std::move(entry));
    };
    if (m_consoleCaptureAllowed)
        enableConsoleCapture();

    m_pageView->on_web_content_process_change_for_cross_site_navigation = [safeThis]() {
        if (!safeThis)
            return;
        safeThis->resetHangProbe();
        safeThis->m_consoleEntries.clear();
        safeThis->m_lastConsoleOrigin.clear();
        ++safeThis->m_navigationGeneration;
        safeThis->updateWebContentPid();
        safeThis->syncHangProbeTimer();
        if (safeThis->m_pageView) {
            bool const visibleNow = safeThis->isVisible() || safeThis->m_pipHosted;
            bool const engineVisible = visibleNow || safeThis->m_agentLive;
            safeThis->m_pageView->set_system_visibility_state(
                engineVisible ? Web::HTML::VisibilityState::Visible : Web::HTML::VisibilityState::Hidden);
            if (visibleNow && WebView::Application::is_initialized())
                RavelWebApplication::the().set_active_view(safeThis->m_pageView.ptr());
            safeThis->syncSystemFocus();
            if (visibleNow) {
                safeThis->syncViewportGeometry();
                safeThis->presentCurrentFrame(false);
                safeThis->update();
            }
        }
    };

    m_pageView->on_web_content_crashed = [safeThis](WebView::ViewImplementation::WebContentCrashReason reason) {
        if (!safeThis)
            return;
        safeThis->releaseSettledLinkNavigationsSoon();
        safeThis->releaseCrashDiagnostics();
        safeThis->m_lastCrashedPid = safeThis->m_webContentPid;
        safeThis->m_lastCrashTimestampMs = CrashDiagnostics::nowMonotonicMs();
        if (safeThis->m_lastCrashedPid > 0) {
            CrashDiagnostics::noteCrashedView(
                safeThis->m_lastCrashedPid,
                safeThis->m_lastCrashTimestampMs,
                safeThis->m_privateSession);
            safeThis->m_crashDiagnosticsRegistered = true;
            safeThis->m_crashDiagnosticsRegisteredPrivate = safeThis->m_privateSession;
        }
        switch (reason) {
        case WebView::ViewImplementation::WebContentCrashReason::ProcessCrash:
            safeThis->m_lastCrashReason = QStringLiteral("ProcessCrash");
            break;
        case WebView::ViewImplementation::WebContentCrashReason::RejectedIPC:
            safeThis->m_lastCrashReason = QStringLiteral("RejectedIPC");
            break;
        case WebView::ViewImplementation::WebContentCrashReason::ExceededMemoryLimit:
            safeThis->m_lastCrashReason = QStringLiteral("ExceededMemoryLimit");
            break;
        }
        safeThis->setStartupNavigationHeld(false);
        if (safeThis->m_pageView)
            safeThis->m_pageView->has_committed_document = false;
        safeThis->m_closeBeforeUnloadInFlight = false;
        safeThis->m_autoAcceptAgentNavigationBeforeUnload = false;
        safeThis->m_agentNavBeforeUnloadTimer.stop();
        safeThis->disarmAgentFilePicker(0, AgentFilePickerDisarmReason::Crashed);
        safeThis->cancelPendingBeforeUnload(false);
        safeThis->m_autofillFocusProbeTimer.stop();
        safeThis->clearPendingLateAutofillProbe();
        if (safeThis->m_editableFieldFocused) {
            safeThis->m_editableFieldFocused = false;
            emit safeThis->editableFieldFocusedChanged();
        }
        safeThis->clearSelectDropdown();
        safeThis->resetHangProbe();
        safeThis->updateWebContentPid();
        safeThis->syncHangProbeTimer();
        if (safeThis->m_crashed)
            safeThis->refreshCrashDetails();
    };

    // RAV-56: upstream replaced the crashed renderer and keeps a crash state until the page is
    // reloaded and presents a frame again; QML shows the crash card from it.
    m_pageView->on_crash_overlay_state_change = [safeThis](bool active) {
        if (!safeThis)
            return;
        safeThis->syncCrashStateFromPageView(active);
    };

    m_pageView->on_find_in_page = [safeThis](size_t current_match_index, Optional<size_t> const& total_match_count) {
        if (!safeThis)
            return;
        int nextCount = safeThis->m_findMatchCount;
        if (total_match_count.has_value())
            nextCount = static_cast<int>(*total_match_count);
        int const nextIndex = nextCount > 0 ? static_cast<int>(current_match_index) : -1;
        if (safeThis->m_findMatchCount != nextCount || safeThis->m_findMatchIndex != nextIndex) {
            safeThis->m_findMatchCount = nextCount;
            safeThis->m_findMatchIndex = nextIndex;
            emit safeThis->findInPageChanged();
        }
    };

    m_pageView->on_request_paste_confirmation = [safeThis](Function<void(bool)> on_answer) {
        if (!safeThis || !safeThis->m_pageView) {
            if (on_answer)
                on_answer(false);
            return;
        }
        safeThis->cancelPendingPasteConfirmation(true);
        safeThis->m_pendingPasteConfirmationCallback = move(on_answer);
        if (!safeThis->m_pasteConfirmationPending) {
            safeThis->m_pasteConfirmationPending = true;
            emit safeThis->pasteConfirmationChanged();
        }
    };

    m_pageView->on_cancel_paste_confirmation = [safeThis]() {
        if (!safeThis)
            return;
        safeThis->cancelPendingPasteConfirmation(false);
    };

    m_pageView->on_request_before_unload = [safeThis](String const& source, Function<void(bool)> on_complete) {
        if (!safeThis || !safeThis->m_pageView) {
            if (on_complete)
                on_complete(true);
            return;
        }
        if (!safeThis->m_closeBeforeUnloadInFlight) {
            if (safeThis->m_autoAcceptAgentNavigationBeforeUnload) {
                safeThis->m_autoAcceptAgentNavigationBeforeUnload = false;
                safeThis->m_agentNavBeforeUnloadTimer.stop();
                if (on_complete)
                    on_complete(true);
                return;
            }
            if (!safeThis->isVisible()) {
                if (on_complete)
                    on_complete(false);
                return;
            }
        }
        if (safeThis->m_beforeUnloadPending || safeThis->m_pendingBeforeUnloadCallback)
            safeThis->cancelPendingBeforeUnload(true, false, /*notifyDismissed=*/false);
        safeThis->m_pendingBeforeUnloadCallback = move(on_complete);
        safeThis->m_beforeUnloadSource = qstring_from_ak_string(source.bytes_as_string_view());
        safeThis->m_beforeUnloadPending = true;
        emit safeThis->beforeUnloadChanged();
        emit safeThis->beforeUnloadRequested();
    };

    m_pageView->on_input_method_state_change = [safeThis]() {
        if (!safeThis || !safeThis->m_pageView)
            return;
        bool const editableNow = safeThis->m_pageView->input_method_state().is_enabled;
        bool const becameEditable = !safeThis->m_editableFieldFocused && editableNow;
        if (safeThis->m_editableFieldFocused != editableNow) {
            safeThis->m_editableFieldFocused = editableNow;
            emit safeThis->editableFieldFocusedChanged();
        }
        if (becameEditable && safeThis->m_pendingLateAutofillProbe) {
            constexpr qint64 kLateAutofillProbeWindowMs = 1500;
            bool const withinWindow = safeThis->m_pendingLateAutofillProbeTimer.isValid()
                && safeThis->m_pendingLateAutofillProbeTimer.elapsed() <= kLateAutofillProbeWindowMs;
            bool const sameGeneration = safeThis->m_pendingLateAutofillProbeGen == safeThis->m_inlineAutofillGeneration
                && safeThis->m_pendingLateAutofillProbeNavGen == safeThis->m_navigationGeneration;
            safeThis->clearPendingLateAutofillProbe();
            auto* cfg = RavelConfig::instance();
            if (withinWindow
                && sameGeneration
                && safeThis->isVisible()
                && safeThis->hasActiveFocus()
                && cfg
                && cfg->credentialsEnabled()
                && cfg->credentialsInlinePopup()
                && !safeThis->m_privateSession
                && CredentialMatcher::isOriginEligible(safeThis->m_url)) {
                safeThis->probeAutofillField(false);
            }
        }
    };

    // A <select> drawn as a drop-down box (and an <input list>'s suggestions) asks the browser to
    // show its options. The page keeps that select open, and refuses every other select of the tab,
    // until select_dropdown_closed() answers, so a request must always get an answer.
    m_pageView->on_request_select_dropdown = [safeThis](u64 request_id, Gfx::IntRect select_rect, float item_font_size, Vector<Web::HTML::SelectItem> items) {
        if (!safeThis || !safeThis->m_pageView)
            return;
        // The rect is in the page's device pixels, relative to this item (iframe and scroll offsets
        // already applied by the engine); QML wants item coordinates.
        double const dpr = safeThis->m_pageView->device_pixel_ratio() > 0.0 ? safeThis->m_pageView->device_pixel_ratio() : 1.0;
        QVariantMap request;
        request.insert(QStringLiteral("x"), select_rect.x() / dpr);
        request.insert(QStringLiteral("y"), select_rect.y() / dpr);
        request.insert(QStringLiteral("width"), select_rect.width() / dpr);
        request.insert(QStringLiteral("height"), select_rect.height() / dpr);
        request.insert(QStringLiteral("fontSize"), static_cast<double>(item_font_size));
        request.insert(QStringLiteral("items"), selectDropdownItemsToVariant(items));
        bool const isDataList = !items.is_empty() && items.first().has<Web::HTML::DataListSuggestion>();
        request.insert(QStringLiteral("kind"), isDataList ? QStringLiteral("datalist") : QStringLiteral("select"));
        safeThis->showSelectDropdown(request_id, move(request));
    };

    // The page closed the box itself (the select went away, the page navigated, script blurred it).
    m_pageView->on_close_select_dropdown = [safeThis]() {
        if (!safeThis)
            return;
        safeThis->clearSelectDropdown();
    };

    m_pageView->on_request_file_picker = [safeThis](Web::HTML::FileFilter const& accepted_file_types, Web::HTML::AllowMultipleFiles allow_multiple) {
        if (!safeThis || !safeThis->m_pageView)
            return;

        auto deliverPaths = [safeThis, allow_multiple](QStringList const& rawPaths) {
            if (!safeThis || !safeThis->m_pageView)
                return;
            Vector<Web::HTML::SelectedFile> selected;
            qsizetype const limit = (allow_multiple == Web::HTML::AllowMultipleFiles::Yes)
                ? rawPaths.size()
                : std::min<qsizetype>(rawPaths.size(), 1);
            for (qsizetype i = 0; i < limit; ++i) {
                QByteArray const encoded = QFile::encodeName(rawPaths.at(i));
                if (encoded.isEmpty())
                    continue;
                auto created = WebView::create_selected_file(ByteString(encoded.constData(), static_cast<size_t>(encoded.size())));
                if (!created.is_error())
                    selected.append(created.release_value());
            }
            // RAV-48: an automatic unload can't restore chosen files, so it waits until the page
            // is left (DiscardBlocker::FileSelected).
            if (!selected.is_empty())
                safeThis->m_filesSelected = true;
            safeThis->m_pageView->file_picker_closed(move(selected));
        };

        if (safeThis->m_armedAgentFilePicker.has_value()) {
            ArmedAgentFilePicker armed = std::move(*safeThis->m_armedAgentFilePicker);
            safeThis->m_armedAgentFilePicker.reset();
            safeThis->m_armedAgentFilePickerTimer.stop();

            // Must-fix 1: Bind consumption strictly to the armed navigation generation and host.
            QUrl const curParsedUrl(safeThis->m_url, QUrl::TolerantMode);
            QString const curHost = curParsedUrl.host().trimmed().toLower();
            if (safeThis->m_navigationGeneration != armed.expectedNavGen
                || armed.expectedHost.isEmpty()
                || curHost != armed.expectedHost) {
                QTimer::singleShot(0, safeThis, [safeThis, onDisarmed = std::move(armed.onDisarmed)]() {
                    if (safeThis && safeThis->m_pageView)
                        safeThis->m_pageView->file_picker_closed({});
                    if (onDisarmed)
                        onDisarmed(AgentFilePickerDisarmReason::Navigated);
                });
                return;
            }

            bool const multipleAllowed = (allow_multiple == Web::HTML::AllowMultipleFiles::Yes);
            if (!multipleAllowed && armed.files.size() > 1) {
                ArmedFilePickerResult res;
                res.accepted = false;
                res.allowMultiple = false;
                res.rejectedTooMany = true;
                QTimer::singleShot(0, safeThis, [safeThis, onConsumed = std::move(armed.onConsumed), res]() {
                    if (safeThis && safeThis->m_pageView)
                        safeThis->m_pageView->file_picker_closed({});
                    if (onConsumed)
                        onConsumed(res);
                });
                return;
            }

            // Cheap non-blocking check against the page's accepted file types.
            QStringList warnings;
            QStringList deliveredPaths;
            deliveredPaths.reserve(armed.files.size());
            if (!accepted_file_types.filters.is_empty()) {
                QMimeDatabase mimeDb;
                for (ApprovedUploadFile const& file : armed.files) {
                    deliveredPaths.append(file.resolvedPath);
                    QFileInfo const fi(file.resolvedPath);
                    QString const extLower = fi.suffix().toLower();
                    QMimeType const detectedMime = mimeDb.mimeTypeForFile(file.resolvedPath, QMimeDatabase::MatchExtension);
                    QString const mimeLower = detectedMime.isValid() ? detectedMime.name().toLower() : QString();
                    bool matched = false;
                    for (auto const& filter : accepted_file_types.filters) {
                        filter.visit(
                            [&](Web::HTML::FileFilter::FileType fileType) {
                                switch (fileType) {
                                case Web::HTML::FileFilter::FileType::Audio:
                                    if (mimeLower.startsWith(QStringLiteral("audio/")))
                                        matched = true;
                                    break;
                                case Web::HTML::FileFilter::FileType::Image:
                                    if (mimeLower.startsWith(QStringLiteral("image/")))
                                        matched = true;
                                    break;
                                case Web::HTML::FileFilter::FileType::Video:
                                    if (mimeLower.startsWith(QStringLiteral("video/")))
                                        matched = true;
                                    break;
                                }
                            },
                            [&](Web::HTML::FileFilter::MimeType const& mime) {
                                QString const filterMime = qstring_from_ak_string(mime.value.to_utf8()).trimmed().toLower();
                                if (filterMime.isEmpty() || filterMime == QStringLiteral("*/*")) {
                                    matched = true;
                                } else if (filterMime.endsWith(QStringLiteral("/*"))) {
                                    QString const prefix = filterMime.left(filterMime.size() - 1);
                                    if (mimeLower.startsWith(prefix))
                                        matched = true;
                                } else if (mimeLower == filterMime || (detectedMime.isValid() && detectedMime.inherits(filterMime))) {
                                    matched = true;
                                }
                            },
                            [&](Web::HTML::FileFilter::Extension const& ext) {
                                QString cleaned = qstring_from_ak_string(ext.value.to_utf8()).trimmed().toLower();
                                while (cleaned.startsWith(QLatin1Char('.')))
                                    cleaned.remove(0, 1);
                                if (!cleaned.isEmpty() && extLower == cleaned)
                                    matched = true;
                            });
                        if (matched)
                            break;
                    }
                    if (!matched) {
                        warnings.append(QStringLiteral("'%1' may not match the file types this page accepts.").arg(file.fileName));
                    }
                }
            } else {
                for (ApprovedUploadFile const& file : armed.files)
                    deliveredPaths.append(file.resolvedPath);
            }

            // Must-fix 3 (TOCTOU): open each file via O_NOFOLLOW, verify identical (dev, ino, size)
            // and size <= 100 MiB, and hand the verified fd directly to Web::HTML::SelectedFile.
            QTimer::singleShot(0, safeThis, [safeThis, files = std::move(armed.files), multipleAllowed, deliveredPaths = std::move(deliveredPaths), warnings = std::move(warnings), onConsumed = std::move(armed.onConsumed)]() mutable {
                if (!safeThis || !safeThis->m_pageView)
                    return;
                Vector<Web::HTML::SelectedFile> selected;
                QString changeErr;
                for (ApprovedUploadFile const& file : files) {
                    int const fd = UploadPolicy::openVerifiedFileForDelivery(file, &changeErr);
                    if (fd < 0) {
                        selected.clear();
                        safeThis->m_pageView->file_picker_closed({});
                        ArmedFilePickerResult failRes;
                        failRes.accepted = false;
                        failRes.allowMultiple = multipleAllowed;
                        failRes.rejectedChanged = true;
                        failRes.changeError = changeErr.isEmpty()
                            ? QStringLiteral("Upload cancelled because the file changed after it was checked.")
                            : changeErr;
                        if (onConsumed)
                            onConsumed(failRes);
                        return;
                    }
                    auto const nameUtf8 = ak_byte_string_from_qstring(file.fileName);
                    selected.append(Web::HTML::SelectedFile(
                        Utf16String::from_utf8(nameUtf8.view()),
                        IPC::File::adopt_fd(fd),
                        Optional<i64>(file.lastModifiedMs)));
                }
                if (!selected.is_empty())
                    safeThis->m_filesSelected = true;
                safeThis->m_pageView->file_picker_closed(move(selected));

                ArmedFilePickerResult okRes;
                okRes.accepted = true;
                okRes.allowMultiple = multipleAllowed;
                okRes.deliveredPaths = std::move(deliveredPaths);
                okRes.acceptedTypeWarnings = std::move(warnings);
                if (onConsumed)
                    onConsumed(okRes);
            });
            return;
        }

        if (safeThis->m_filePickerOverrideForTesting.has_value()) {
            QStringList const overridePaths = *safeThis->m_filePickerOverrideForTesting;
            QTimer::singleShot(0, safeThis, [deliverPaths, overridePaths]() {
                deliverPaths(overridePaths);
            });
            return;
        }

        if (!qobject_cast<QApplication*>(QCoreApplication::instance())) {
            safeThis->m_pageView->file_picker_closed({});
            return;
        }

        safeThis->closeActiveFileDialog();

        QStringList const filters = buildFilePickerNameFilters(accepted_file_types);

        auto* dialog = new QFileDialog();
        ++safeThis->m_fileDialogOpenedCountForTesting;
        dialog->setAttribute(Qt::WA_DeleteOnClose, true);
        dialog->setAcceptMode(QFileDialog::AcceptOpen);
        dialog->setFileMode(allow_multiple == Web::HTML::AllowMultipleFiles::Yes
                ? QFileDialog::ExistingFiles
                : QFileDialog::ExistingFile);
        dialog->setNameFilters(filters);
        dialog->setWindowTitle(allow_multiple == Web::HTML::AllowMultipleFiles::Yes
                ? QStringLiteral("Select Files")
                : QStringLiteral("Select File"));

        // Attach to the host QQuickWindow so Wayland/Hyprland portals parent the dialog to Ravel.
        if (QQuickWindow* hostWin = safeThis->window()) {
            dialog->setAttribute(Qt::WA_NativeWindow, true);
            dialog->winId();
            if (QWindow* dlgWin = dialog->windowHandle())
                dlgWin->setTransientParent(hostWin);
        }

        safeThis->m_activeFileDialog = dialog;
        auto completed = std::make_shared<bool>(false);

        QObject::connect(dialog, &QFileDialog::filesSelected, dialog, [safeThis, deliverPaths, completed](QStringList const& selectedPaths) {
            if (*completed)
                return;
            *completed = true;
            if (safeThis)
                safeThis->m_activeFileDialog = nullptr;
            deliverPaths(selectedPaths);
        });

        QObject::connect(dialog, &QDialog::rejected, dialog, [safeThis, completed]() {
            if (*completed)
                return;
            *completed = true;
            if (safeThis) {
                safeThis->m_activeFileDialog = nullptr;
                if (safeThis->m_pageView)
                    safeThis->m_pageView->file_picker_closed({});
            }
        });

        QObject::connect(dialog, &QObject::destroyed, dialog, [safeThis, completed]() {
            if (*completed)
                return;
            *completed = true;
            if (safeThis) {
                safeThis->m_activeFileDialog = nullptr;
                if (safeThis->m_pageView)
                    safeThis->m_pageView->file_picker_closed({});
            }
        });

        dialog->open();
    };

    updateWebContentPid();

    if (m_isMuted)
        m_pageView->set_page_mute_state(Web::HTML::MuteState::Muted);
    if (std::abs(m_zoomLevel - kDefaultZoomLevel) >= 0.005) {
        m_syncingEngineZoom = true;
        m_pageView->set_zoom(m_zoomLevel);
        m_syncingEngineZoom = false;
        double const synced = std::round(std::clamp(m_pageView->zoom_level(), kMinZoomLevel, kMaxZoomLevel) * 100.0) / 100.0;
        if (std::abs(m_zoomLevel - synced) >= 0.001) {
            m_zoomLevel = synced;
            emit zoomLevelChanged();
        }
    }

    setCanGoBack(m_pageView->can_navigate_back());
    setCanGoForward(m_pageView->can_navigate_forward());

    if (handedOver) {
        PageHandover const state = *std::exchange(s_pendingHandover, std::nullopt);
        m_url = state.url;
        m_title = state.title;
        m_faviconSource = state.faviconSource;
        m_faviconUrl = state.faviconUrl;
        m_themeColor = state.themeColor;
        m_isAudible = state.isAudible;
        m_blockedResourceCount = state.blockedResourceCount;
        m_blockedSiteCount = state.blockedSiteCount;
        m_blockedSitesCapped = state.blockedSitesCapped;
        emit urlChanged();
        emit titleChanged();
        emit faviconSourceChanged();
        emit themeColorChanged();
        emit isAudibleChanged();
        emit isMutedChanged();
        emit zoomLevelChanged();
        emit contentBlockingChanged();
        setLoadProgress(state.loadProgress);
    }

    if (adopted) {
        QString const adoptedUrl = qstring_from_ak_string(m_pageView->url().serialize());
        if (!adoptedUrl.isEmpty() && adoptedUrl != QStringLiteral("about:blank") && m_url != adoptedUrl) {
            QString const prevUrl = m_url;
            m_url = adoptedUrl;
            clearFaviconIfCrossSite(prevUrl, adoptedUrl);
            emit urlChanged();
        }
        QString const adoptedTitle = qstring_from_ak_string(m_pageView->title().to_utf8());
        if (!adoptedTitle.isEmpty() && m_title != adoptedTitle) {
            m_title = adoptedTitle;
            emit titleChanged();
        }
        bool const wasLoading = isLoading();
        m_isLoading = m_pageView->is_loading();
        m_startupNavigationHeld = false;
        if (isLoading() != wasLoading)
            emit isLoadingChanged();
        refreshHostingPids();
        presentCurrentFrame(false);
        update();
        syncHangProbeTimer();
        m_hasDispatchedInitialNavigation = true;
        return;
    }

    if (isNavigationOnHold()) {
        // RAV-103: hold the first navigation until the deferred startup content-blocker policy
        // has been installed after the first window frame, while keeping the address bar URL
        // populated and reporting isLoading=true so callers wait for the actual page load.
        QString const previewUrl = !m_pendingUrl.isEmpty() ? m_pendingUrl : m_initialUrl.trimmed();
        if (!previewUrl.isEmpty() && m_url.isEmpty()) {
            m_url = previewUrl;
            emit urlChanged();
        }
        if (!m_pendingHtml.isEmpty() || !m_pendingUrl.isEmpty() || m_pendingRestore
            || !m_initialUrl.isEmpty() || !m_url.isEmpty()) {
            setStartupNavigationHeld(true);
        }
        return;
    }

    dispatchInitialOrPendingNavigation();
}

bool RavelWebViewItem::isNavigationOnHold() const
{
    // RAV-130: pages with the agents' logins also wait until those are unlocked.
    return ContentBlockerBridge::isStartupPolicyPending() || (m_privateSession && AgentSessionGate::isPending());
}

void RavelWebViewItem::setLoadHeldForLookup(bool held)
{
    if (m_loadHeldForLookup == held)
        return;
    bool const wasLoading = isLoading();
    m_loadHeldForLookup = held;
    if (isLoading() != wasLoading)
        emit isLoadingChanged();
}

void RavelWebViewItem::setStartupNavigationHeld(bool held)
{
    if (m_startupNavigationHeld == held)
        return;
    bool const wasLoading = isLoading();
    m_startupNavigationHeld = held;
    if (isLoading() != wasLoading)
        emit isLoadingChanged();
}

void RavelWebViewItem::dispatchInitialOrPendingNavigation()
{
    if (!m_pageView || isNavigationOnHold())
        return;

    m_hasDispatchedInitialNavigation = true;

    // RAV-48 smart resume: a tab Ravel unloaded comes back from what upstream kept for it (its
    // sessionStorage, mute state and back/forward history, with where the user was in each
    // entry), unless it is being sent somewhere else.
    auto pendingRestore = std::exchange(m_pendingRestore, nullptr);
    QString const restorePageUrl = std::exchange(m_pendingRestorePageUrl, QString());
    QString const restoreResumeUrl = std::exchange(m_pendingRestoreResumeUrl, QString());
    m_lastLoadRestoredKeptState = false;
    bool const restoreStillWanted = pendingRestore && m_pendingHtml.isEmpty() && m_pendingUrl.isEmpty()
        && (m_initialUrl.isEmpty()
            || DiscardSnapshot::normalizeOriginAndPath(m_initialUrl) == DiscardSnapshot::normalizeOriginAndPath(restorePageUrl));

    if (!m_pendingHtml.isEmpty()) {
        auto html = m_pendingHtml;
        m_pendingHtml.clear();
        m_pendingUrlFromAgent = false;
        loadHtml(html);
    } else if (!m_pendingUrl.isEmpty()) {
        auto url = m_pendingUrl;
        bool const fromAgent = std::exchange(m_pendingUrlFromAgent, false);
        m_pendingUrl.clear();
        loadUrlInternal(url, fromAgent);
    } else if (restoreStillWanted && m_pageView->discard_bridge().restore(*pendingRestore, restoreResumeUrl)) {
        m_pageView->has_committed_document = true;
        m_lastLoadRestoredKeptState = true;
        // Ravel's own mute setting is the tab's; upstream restored the page's earlier one.
        m_pageView->set_page_mute_state(m_isMuted ? Web::HTML::MuteState::Muted : Web::HTML::MuteState::Unmuted);
        setCanGoBack(m_pageView->can_navigate_back());
        setCanGoForward(m_pageView->can_navigate_forward());
    } else if (!m_initialUrl.isEmpty()) {
        loadUrl(m_initialUrl);
    } else if (!m_url.isEmpty()) {
        loadUrl(m_url);
    } else {
        setStartupNavigationHeld(false);
    }
}

void RavelWebViewItem::flushPendingStartupNavigation()
{
    if (!m_pageView || isNavigationOnHold())
        return;
    if (std::exchange(m_pendingStartupReload, false)) {
        if (m_pendingHtml.isEmpty() && m_pendingUrl.isEmpty() && !m_pendingRestore) {
            reload();
            return;
        }
    }
    if (!m_pendingHtml.isEmpty() || !m_pendingUrl.isEmpty() || m_pendingRestore
        || (!m_hasDispatchedInitialNavigation && (!m_initialUrl.isEmpty() || !m_url.isEmpty()))) {
        dispatchInitialOrPendingNavigation();
    } else {
        setStartupNavigationHeld(false);
    }
}

void RavelWebViewItem::setInitialUrl(QString const& url)
{
    if (m_initialUrl == url)
        return;
    m_initialUrl = url;
    emit initialUrlChanged();
    if (m_pageView && !m_initialUrl.isEmpty() && !m_hasDispatchedInitialNavigation)
        loadUrl(m_initialUrl);
}

void RavelWebViewItem::loadUrl(QString const& url)
{
    loadUrlInternal(url, /*fromAgent=*/false);
}

void RavelWebViewItem::loadUrlFromPerson(QString const& url)
{
    expectLoadAskedByPerson(m_tabId);
    loadUrl(url);
}

void RavelWebViewItem::expectLoadAskedByPerson(int tabId)
{
    s_loadsAskedByPerson.insert(tabId);
}

void RavelWebViewItem::loadUrlFromAgent(QString const& url)
{
    loadUrlInternal(url, /*fromAgent=*/true);
}

bool RavelWebViewItem::blockIfDisallowedAboutWebUi(QString const& serializedUrl)
{
    bool const hasCertWarning = m_pageView && m_pageView->certificate_warning().has_value();
    if (!is_blocked_about_webui_url(serializedUrl, hasCertWarning))
        return false;
    if (m_pageView)
        m_pageView->stop_loading();
    if (!m_blockingAboutWebUi) {
        m_blockingAboutWebUi = true;
        QPointer<RavelWebViewItem> safeThis(this);
        QTimer::singleShot(0, this, [safeThis]() {
            if (!safeThis)
                return;
            safeThis->m_blockingAboutWebUi = false;
            if (safeThis->m_pageView && safeThis->m_pageView->has_traversable()) {
                safeThis->m_pageView->load_from_browser_ui(
                    URL::about_blank(),
                    Web::Bindings::NavigationHistoryBehavior::Replace);
            }
        });
    }
    return true;
}

void RavelWebViewItem::loadUrlInternal(QString const& url, bool fromAgent)
{
    clearPeekLoadStartSwallow();
    auto const trimmed = url.trimmed();
    if (trimmed.isEmpty())
        return;

    auto parsed = parse_user_url(trimmed);
    // Any Mini Ravel load uses up the waiting link, so a later load can't.
    auto linkNavigation = takePendingPeekNavigation(parsed.has_value() ? qstring_from_ak_string(parsed->serialize()) : QString());
    bool const askedByPerson = s_loadsAskedByPerson.remove(m_tabId);

    bool const hasCertWarning = m_pageView && m_pageView->certificate_warning().has_value();
    if (is_blocked_about_webui_url(trimmed, hasCertWarning)) {
        setStartupNavigationHeld(false);
        return;
    }

    if (!m_pageView || isNavigationOnHold()) {
        // This same load comes back here once the page view is ready.
        if (linkNavigation)
            s_pendingPeekNavigation.navigation = std::move(linkNavigation);
        if (askedByPerson)
            s_loadsAskedByPerson.insert(m_tabId);
        m_pendingUrl = trimmed;
        m_pendingHtml.clear();
        m_pendingUrlFromAgent = fromAgent;
        if (m_pageView && isNavigationOnHold())
            setStartupNavigationHeld(true);
        QString const prevUrl = m_url;
        if (m_url != trimmed) {
            m_url = trimmed;
            clearFaviconIfCrossSite(prevUrl, trimmed);
            emit urlChanged();
        } else {
            clearFaviconIfCrossSite(prevUrl, trimmed);
        }
        return;
    }

    if (!parsed.has_value()) {
        setStartupNavigationHeld(false);
        std::cerr << "ravel-shell: could not parse URL: " << trimmed.toStdString() << '\n';
        return;
    }

    if (!fromAgent && !isVisible() && !m_pipHosted && needsBeforeUnloadCheck()) {
        // Upstream LibWeb skips beforeunload prompts whenever VisibilityState is Hidden and
        // navigates silently. Refuse hidden non-agent navigations on a dirty page rather than
        // discarding unsaved work without asking.
        return;
    }

    emit aboutToNavigate();
    disarmAgentFilePicker(0, AgentFilePickerDisarmReason::Navigated);
    if (!m_pageView)
        return;
    if (fromAgent) {
        m_autoAcceptAgentNavigationBeforeUnload = true;
        m_agentNavBeforeUnloadTimer.start();
    } else {
        m_autoAcceptAgentNavigationBeforeUnload = false;
        m_agentNavBeforeUnloadTimer.stop();
    }
    auto const normalized = qstring_from_ak_string(parsed->serialize());
    QString const prevUrl = m_url;
    if (m_url != normalized) {
        m_url = normalized;
        clearFaviconIfCrossSite(prevUrl, normalized);
        emit urlChanged();
    } else {
        clearFaviconIfCrossSite(prevUrl, normalized);
    }
    if (linkNavigation && !fromAgent) {
        m_pageView->drop_held_load();
        m_pageView->load_link(std::move(linkNavigation));
        return;
    }
    if (askedByPerson && !fromAgent && m_pageView->failed_before(*parsed)) {
        m_pageView->load_after_fresh_lookup(*parsed, [this, target = *parsed]() {
            m_pageView->load_from_browser_ui(target);
        });
        return;
    }
    m_pageView->drop_held_load();
    m_pageView->load_from_browser_ui(*parsed);
}

void RavelWebViewItem::loadHtml(QString const& html)
{
    clearPeekLoadStartSwallow();
    takePendingPeekNavigation({});
    if (!m_faviconSource.isEmpty()) {
        m_faviconSource.clear();
        m_faviconUrl.clear();
        emit faviconSourceChanged();
    }

    if (!m_pageView || isNavigationOnHold()) {
        m_pendingHtml = html;
        m_pendingUrl.clear();
        m_pendingUrlFromAgent = false;
        if (m_pageView && isNavigationOnHold())
            setStartupNavigationHeld(true);
        return;
    }

    emit aboutToNavigate();
    disarmAgentFilePicker(0, AgentFilePickerDisarmReason::Navigated);
    if (!m_pageView)
        return;
    m_autoAcceptAgentNavigationBeforeUnload = false;
    m_agentNavBeforeUnloadTimer.stop();
    m_pageView->drop_held_load();
    auto const utf8 = ak_byte_string_from_qstring(html);
    m_pageView->load_html(utf8.view());
}

void RavelWebViewItem::goBack()
{
    clearPeekLoadStartSwallow();
    takePendingPeekNavigation({});
    if (!m_pageView || !m_canGoBack)
        return;
    emit aboutToNavigate();
    disarmAgentFilePicker(0, AgentFilePickerDisarmReason::Navigated);
    if (m_pageView) {
        m_autoAcceptAgentNavigationBeforeUnload = false;
        m_agentNavBeforeUnloadTimer.stop();
        m_pageView->drop_held_load();
        m_pageView->traverse_the_history_by_delta(-1);
    }
}

void RavelWebViewItem::goForward()
{
    clearPeekLoadStartSwallow();
    takePendingPeekNavigation({});
    if (!m_pageView || !m_canGoForward)
        return;
    emit aboutToNavigate();
    disarmAgentFilePicker(0, AgentFilePickerDisarmReason::Navigated);
    if (m_pageView) {
        m_autoAcceptAgentNavigationBeforeUnload = false;
        m_agentNavBeforeUnloadTimer.stop();
        m_pageView->drop_held_load();
        m_pageView->traverse_the_history_by_delta(1);
    }
}

void RavelWebViewItem::reload()
{
    clearPeekLoadStartSwallow();
    takePendingPeekNavigation({});
    if (!m_pageView)
        return;
    if (isNavigationOnHold()) {
        m_pendingStartupReload = true;
        setStartupNavigationHeld(true);
        return;
    }
    emit aboutToNavigate();
    disarmAgentFilePicker(0, AgentFilePickerDisarmReason::Navigated);
    if (m_pageView) {
        m_autoAcceptAgentNavigationBeforeUnload = false;
        m_agentNavBeforeUnloadTimer.stop();
        if (m_pageView->shows_unreachable_page()) {
            m_pageView->load_after_fresh_lookup(m_pageView->url(), [this]() { m_pageView->reload(); });
            return;
        }
        m_pageView->drop_held_load();
        m_pageView->reload();
    }
}

void RavelWebViewItem::syncCrashStateFromPageView(bool active)
{
    if (active && m_reloadWhenCrashStateShows) {
        // Reload on a hung page ended its renderer: go straight to the fresh one, no crash card.
        m_reloadWhenCrashStateShows = false;
        setUnresponsive(false);
        QPointer<RavelWebViewItem> safeThis(this);
        QTimer::singleShot(0, this, [safeThis]() {
            if (safeThis)
                safeThis->reload();
        });
        return;
    }
    bool const nextForMemory = active && m_pageView && m_pageView->crash_overlay_is_for_memory_limit();
    QString const nextUrl = (active && m_pageView)
        ? qstring_from_ak_string(m_pageView->crash_overlay_failed_url())
        : QString();
    if (active)
        resetHangProbe();
    if (m_crashed == active && m_crashedForMemory == nextForMemory && m_crashedUrl == nextUrl)
        return;
    bool const wasCrashed = m_crashed;
    m_crashed = active;
    m_crashedForMemory = nextForMemory;
    m_crashedUrl = nextUrl;
    if (active) {
        if (m_lastCrashTimestampMs < 0)
            m_lastCrashTimestampMs = CrashDiagnostics::nowMonotonicMs();
        if (!m_crashDiagnosticsRegistered && m_lastCrashedPid > 0) {
            CrashDiagnostics::noteCrashedView(m_lastCrashedPid, m_lastCrashTimestampMs, m_privateSession);
            m_crashDiagnosticsRegistered = true;
            m_crashDiagnosticsRegisteredPrivate = m_privateSession;
        }
        if (nextForMemory)
            m_lastCrashReason = QStringLiteral("ExceededMemoryLimit");
        else if (m_lastCrashReason.isEmpty())
            m_lastCrashReason = QStringLiteral("ProcessCrash");
        QString const reportUrl = !nextUrl.isEmpty() ? nextUrl : m_url;
        bool const hideSite = m_privateSession || m_essentialTab;
        QStringList const engineLines = CrashDiagnostics::recentCrashLinesForPid(
            m_lastCrashedPid,
            m_lastCrashTimestampMs);
        if (wasCrashed && !m_lastCrashLogId.isEmpty()) {
            CrashLogStore::instance()->updateCrashDetails(
                m_lastCrashLogId,
                m_lastCrashReason,
                engineLines,
                hideSite);
        } else {
            m_lastCrashLogId = CrashLogStore::instance()->recordCrash(
                m_lastCrashReason,
                reportUrl,
                engineLines,
                hideSite,
                -1,
                m_workspaceId,
                m_essentialTab,
                m_privateSession);
        }
        m_crashDetails = CrashDiagnostics::formatCrashDetails(
            m_lastCrashReason,
            reportUrl,
            m_lastCrashedPid,
            m_lastCrashTimestampMs,
            m_privateSession);
        std::cerr << "ravel-shell: tab " << m_tabId << ": page "
                  << (nextForMemory ? "ended for its memory use" : "crashed")
                  << "; showing the crash card\n";
        // Refresh shortly after crash so any stderr lines still flushing from the dying
        // renderer are included in crashDetails even before the user clicks Copy.
        quint64 const serial = ++m_crashDetailsSerial;
        QPointer<RavelWebViewItem> safeThis(this);
        QTimer::singleShot(150, this, [safeThis, serial]() {
            if (safeThis && safeThis->m_crashDetailsSerial == serial && safeThis->m_crashed)
                safeThis->refreshCrashDetails();
        });
    } else {
        ++m_crashDetailsSerial;
        releaseCrashDiagnostics();
        m_crashDetails.clear();
        m_lastCrashReason.clear();
        m_lastCrashLogId.clear();
        m_lastCrashedPid = 0;
        m_lastCrashTimestampMs = -1;
    }
    emit crashStateChanged();
    syncHangProbeTimer();
}

void RavelWebViewItem::releaseCrashDiagnostics()
{
    if (m_crashDiagnosticsRegistered) {
        CrashDiagnostics::releaseCrashedView(
            m_lastCrashedPid,
            m_lastCrashTimestampMs,
            m_crashDiagnosticsRegisteredPrivate || m_privateSession);
        m_crashDiagnosticsRegistered = false;
        m_crashDiagnosticsRegisteredPrivate = false;
    } else if (m_privateSession && m_lastCrashedPid > 0) {
        CrashDiagnostics::releaseCrashedView(m_lastCrashedPid, m_lastCrashTimestampMs, true);
    }
}

void RavelWebViewItem::refreshCrashDetails()
{
    if (!m_crashed)
        return;
    QString const reason = m_lastCrashReason.isEmpty()
        ? (m_crashedForMemory ? QStringLiteral("ExceededMemoryLimit") : QStringLiteral("ProcessCrash"))
        : m_lastCrashReason;
    QString const reportUrl = !m_crashedUrl.isEmpty() ? m_crashedUrl : m_url;
    qint64 const refTs = m_lastCrashTimestampMs >= 0 ? m_lastCrashTimestampMs : CrashDiagnostics::nowMonotonicMs();
    if (!m_lastCrashLogId.isEmpty()) {
        bool const hideSite = m_privateSession || m_essentialTab;
        QStringList const engineLines = CrashDiagnostics::recentCrashLinesForPid(m_lastCrashedPid, refTs);
        CrashLogStore::instance()->updateCrashDetails(m_lastCrashLogId, reason, engineLines, hideSite);
    }
    QString const updated = CrashDiagnostics::formatCrashDetails(
        reason,
        reportUrl,
        m_lastCrashedPid,
        refTs,
        m_privateSession);
    // Keep already-captured engine lines on the live crash card even if the global
    // 30 s retention window has since expired while the card stayed open.
    bool const hadCapturedLines = !m_crashDetails.isEmpty()
        && !m_crashDetails.contains(QStringLiteral("Engine output: (none captured)"));
    bool const updatedEmpty = updated.contains(QStringLiteral("Engine output: (none captured)"));
    if (hadCapturedLines && updatedEmpty)
        return;
    if (updated != m_crashDetails) {
        m_crashDetails = updated;
        emit crashStateChanged();
    }
}

bool RavelWebViewItem::copyCrashDetails()
{
    if (!m_crashed)
        return false;
    refreshCrashDetails();
    if (m_crashDetails.isEmpty())
        return false;
    if (auto* clipboard = QGuiApplication::clipboard()) {
        clipboard->setText(m_crashDetails, QClipboard::Clipboard);
        return true;
    }
    return false;
}

void RavelWebViewItem::scheduleCrashRecoveryRepresent()
{
    // Upstream keeps its crash state (and so the card) until the recovering page presents a
    // frame. After a crash the reload runs in a new renderer that only displays the tab once its
    // document commits; a frame it painted just before that is dropped, and a page that never
    // repaints would keep the card up for good. Ask the compositor to present the page's current
    // frame again (a change to scales-frames-to-fit does that), a few times while the state
    // lasts. The first present after the reload clears it, as upstream intends.
    quint64 const serial = ++m_crashRepresentSerial;
    QPointer<RavelWebViewItem> safeThis(this);
    for (int const delayMs : { 100, 400, 1200, 3000 }) {
        QTimer::singleShot(delayMs, this, [safeThis, serial, delayMs]() {
            if (!safeThis || safeThis->m_crashRepresentSerial != serial || !safeThis->m_pageView
                || !safeThis->m_pageView->crash_overlay_active() || safeThis->m_isLoading)
                return;
            if (debug_graphics_enabled())
                std::cerr << "ravel-shell: tab " << safeThis->m_tabId << ": crash state still up " << delayMs
                          << " ms after the reload finished; asking for the current frame again\n";
            bool const scales = safeThis->m_pageView->scales_frames_to_fit();
            safeThis->m_pageView->set_scales_frames_to_fit(!scales);
            safeThis->m_pageView->set_scales_frames_to_fit(scales);
        });
    }
}

void RavelWebViewItem::clearCrashAndHangState()
{
    m_reloadWhenCrashStateShows = false;
    ++m_crashDetailsSerial;
    releaseCrashDiagnostics();
    if (m_privateSession && m_webContentPid > 1)
        CrashDiagnostics::purgeProcess(m_webContentPid);
    resetHangProbe();
    if (m_crashed || m_crashedForMemory || !m_crashedUrl.isEmpty() || !m_crashDetails.isEmpty() || !m_lastCrashLogId.isEmpty()) {
        m_crashed = false;
        m_crashedForMemory = false;
        m_crashedUrl.clear();
        m_crashDetails.clear();
        m_lastCrashLogId.clear();
        m_lastCrashReason.clear();
        m_lastCrashedPid = 0;
        m_lastCrashTimestampMs = -1;
        emit crashStateChanged();
    }
    syncHangProbeTimer();
}

bool RavelWebViewItem::shouldProbeForHang() const
{
    auto* win = window();
    // Only a page the user can see, in an exposed non-minimised window, with a live renderer
    // that isn't already known to be gone.
    return m_pageView && !m_crashed && !m_reloadWhenCrashStateShows && !m_deferredLoad
        && m_webContentPid > 1 && (isVisible() || m_pipHosted)
        && win && win->isVisible() && win->isExposed()
        && win->visibility() != QWindow::Minimized;
}

void RavelWebViewItem::scheduleNextHangProbe()
{
    if (!shouldProbeForHang()) {
        m_hangProbeTimer.stop();
        return;
    }

    qint64 const now = m_hangClock.elapsed();
    qint64 nextDueMs = -1;

    if (m_hangPingsOutstanding == 0) {
        if (m_hangLastReplyMs < 0) {
            // Confirm liveness quickly right after renderer start or becoming visible/exposed.
            nextDueMs = now + kHangInitialPingMs;
        } else {
            // Single-shot ping after kHangHealthyPingMs (5 s) of silence from the renderer.
            nextDueMs = m_hangLastReplyMs + kHangHealthyPingMs;
        }
    } else {
        if (m_hangPingsOutstanding < 4 && m_hangLastPingSentMs >= 0)
            nextDueMs = m_hangLastPingSentMs + kHangRetryPingMs;
        if (m_hangHeardSinceRendererStart && !m_unresponsive && m_hangUnansweredSinceMs >= 0) {
            // Count the 15 s threshold from the first unanswered ping so a 5 s silent interval
            // never shows the notice early.
            qint64 thresholdDueMs = m_hangUnansweredSinceMs + kHangThresholdMs;
            if (m_hangWaitUntilMs >= 0)
                thresholdDueMs = std::max(thresholdDueMs, m_hangWaitUntilMs);
            nextDueMs = (nextDueMs < 0) ? thresholdDueMs : std::min(nextDueMs, thresholdDueMs);
        }
    }

    if (nextDueMs < 0) {
        // All retries sent and either already showing the notice (waiting for Wait/Reload or
        // renderer recovery) or the renderer has never answered yet (slow first load).
        m_hangProbeTimer.stop();
        return;
    }

    int const delayMs = static_cast<int>(std::max<qint64>(0, nextDueMs - now));
    m_hangProbeTimer.start(delayMs);
}

void RavelWebViewItem::noteHangRendererMessage()
{
    // Only a renderer that has already answered a console probe (proving a document exists)
    // and is not awaiting its initial post-show confirmation ping counts general renderer IPC
    // messages as proof of life.
    if (!m_hangHeardSinceRendererStart || m_hangLastReplyMs < 0)
        return;
    m_hangPingsOutstanding = 0;
    m_hangUnansweredSinceMs = -1;
    m_hangLastPingSentMs = -1;
    m_hangLastReplyMs = m_hangClock.elapsed();
    m_hangWaitUntilMs = -1;
    setUnresponsive(false);
    if (shouldProbeForHang())
        scheduleNextHangProbe();
}

void RavelWebViewItem::syncHangProbeTimer()
{
    if (!shouldProbeForHang()) {
        m_hangProbeTimer.stop();
        bool const rendererGone = !m_pageView || m_webContentPid <= 1 || m_deferredLoad;
        if (m_hangPingsOutstanding > 0 || m_hangUnansweredSinceMs >= 0 || m_hangLastReplyMs >= 0
            || m_hangWaitUntilMs >= 0 || m_unresponsive || rendererGone) {
            resetHangProbe(/*rendererChanged=*/rendererGone);
        }
        return;
    }
    scheduleNextHangProbe();
}

void RavelWebViewItem::resetHangProbe(bool rendererChanged)
{
    // A page that has answered once since its renderer started can hang later, even while hidden.
    // Only a new renderer (crash, cross-site process change, unload) forgets that it answered.
    m_hangProbeTimer.stop();
    if (rendererChanged)
        m_hangHeardSinceRendererStart = false;
    m_hangPingsOutstanding = 0;
    m_hangUnansweredSinceMs = -1;
    m_hangLastPingSentMs = -1;
    m_hangLastReplyMs = -1;
    m_hangWaitUntilMs = -1;
    setUnresponsive(false);
}

void RavelWebViewItem::setUnresponsive(bool unresponsive)
{
    if (m_unresponsive == unresponsive)
        return;
    m_unresponsive = unresponsive;
    if (unresponsive)
        std::cerr << "ravel-shell: tab " << m_tabId << ": page is not responding; showing the notice\n";
    emit unresponsiveChanged();
}

void RavelWebViewItem::hangProbeTick()
{
    if (!shouldProbeForHang()) {
        syncHangProbeTimer();
        return;
    }
    qint64 const now = m_hangClock.elapsed();
    // Not responding: an unanswered probe has waited kHangThresholdMs (15 s) with no reply from
    // the page. A healthy page answers in milliseconds, so only a page whose event loop is
    // blocked gets here. A page that has never answered since its renderer started (a slow or
    // failing first load has no document to answer yet) is never "not responding".
    if (m_hangPingsOutstanding > 0 && m_hangHeardSinceRendererStart && m_hangUnansweredSinceMs >= 0
        && now - m_hangUnansweredSinceMs >= kHangThresholdMs
        && (m_hangWaitUntilMs < 0 || now >= m_hangWaitUntilMs))
        setUnresponsive(true);
    // A visible exposed page is asked after kHangHealthyPingMs (5 s) of silence; while a
    // question is unanswered, ask again every kHangRetryPingMs (a probe lost in a navigation must
    // not look like a hang), at most 4 at a time.
    bool const due = (m_hangPingsOutstanding == 0)
        ? (m_hangLastReplyMs < 0 || now - m_hangLastReplyMs >= kHangHealthyPingMs)
        : (m_hangPingsOutstanding < 4 && now - m_hangLastPingSentMs >= kHangRetryPingMs);
    if (due) {
        auto script = AK::String::formatted("\"\\u001eRAVEL_PING:{}\"", m_nextHangPingId++);
        if (!script.is_error()) {
            m_pageView->js_console_input(script.release_value());
            ++m_hangPingsOutstanding;
            m_hangLastPingSentMs = now;
            if (m_hangUnansweredSinceMs < 0)
                m_hangUnansweredSinceMs = now;
        }
    }
    scheduleNextHangProbe();
}

void RavelWebViewItem::reloadAfterProblem()
{
    clearPeekLoadStartSwallow();
    if (!m_pageView)
        return;
    if (m_unresponsive && !m_crashed) {
        // The stuck renderer can't run a reload: end it (upstream replaces it like after a crash),
        // then reload the page in the new one.
        pid_t const pid = m_pageView->web_content_pid();
        if (pid > 1) {
            m_reloadWhenCrashStateShows = true;
            std::cerr << "ravel-shell: tab " << m_tabId << ": ending the page's stuck renderer (pid " << pid << ") to reload it\n";
            if (::kill(pid, SIGKILL) == 0) {
                // If no crash state follows (the renderer didn't come back), don't leave hang
                // probing off and a later real crash reloading silently: give up after 5 s.
                quint64 const serial = ++m_reloadKillSerial;
                QPointer<RavelWebViewItem> safeThis(this);
                QTimer::singleShot(5000, this, [safeThis, serial]() {
                    if (!safeThis || safeThis->m_reloadKillSerial != serial || !safeThis->m_reloadWhenCrashStateShows)
                        return;
                    safeThis->m_reloadWhenCrashStateShows = false;
                    safeThis->syncHangProbeTimer();
                    safeThis->reload();
                });
                return;
            }
            m_reloadWhenCrashStateShows = false;
        }
    }
    reload();
}

void RavelWebViewItem::setCrashStateForTesting(bool crashed, bool forMemory)
{
    m_crashed = crashed;
    m_crashedForMemory = crashed && forMemory;
    if (crashed) {
        m_lastCrashReason = forMemory ? QStringLiteral("ExceededMemoryLimit") : QStringLiteral("ProcessCrash");
        if (m_lastCrashTimestampMs < 0)
            m_lastCrashTimestampMs = CrashDiagnostics::nowMonotonicMs();
        QString const reportUrl = !m_crashedUrl.isEmpty() ? m_crashedUrl : m_url;
        m_crashDetails = CrashDiagnostics::formatCrashDetails(
            m_lastCrashReason,
            reportUrl,
            m_lastCrashedPid,
            m_lastCrashTimestampMs,
            m_privateSession);
    } else {
        m_crashDetails.clear();
        m_lastCrashReason.clear();
        m_lastCrashedPid = 0;
        m_lastCrashTimestampMs = -1;
    }
    emit crashStateChanged();
}

void RavelWebViewItem::waitForUnresponsivePage()
{
    if (!m_unresponsive)
        return;
    // Hide the notice and give the page twice as long again before asking.
    m_hangWaitUntilMs = m_hangClock.elapsed() + 2 * kHangThresholdMs;
    setUnresponsive(false);
    syncHangProbeTimer();
}

void RavelWebViewItem::stopLoading()
{
    if (!m_pageView || m_pageView->drop_held_load())
        return;
    m_pageView->note_load_abandoned();
    m_pageView->stop_loading();
}

void RavelWebViewItem::resetFindState()
{
    if (m_findMatchIndex == -1 && m_findMatchCount == 0 && m_findQuery.isEmpty())
        return;
    m_findMatchIndex = -1;
    m_findMatchCount = 0;
    m_findQuery.clear();
    emit findInPageChanged();
}

void RavelWebViewItem::findInPage(QString const& query, bool caseSensitive)
{
    if (query.isEmpty()) {
        endFindInPage();
        return;
    }
    m_findQuery = query;
    m_findMatchIndex = -1;
    m_findMatchCount = 0;
    emit findInPageChanged();
    if (!m_pageView)
        return;
    auto const sensitivity = caseSensitive
        ? CaseSensitivity::CaseSensitive
        : CaseSensitivity::CaseInsensitive;
    m_pageView->find_in_page(utf16_string_from_qstring(query), sensitivity);
}

void RavelWebViewItem::findNext()
{
    if (m_findQuery.isEmpty() || !m_pageView)
        return;
    m_pageView->find_in_page_next_match();
}

void RavelWebViewItem::findPrevious()
{
    if (m_findQuery.isEmpty() || !m_pageView)
        return;
    m_pageView->find_in_page_previous_match();
}

void RavelWebViewItem::endFindInPage()
{
    if (m_pageView)
        m_pageView->find_in_page_end();
    resetFindState();
}

namespace {

double normalize_zoom_level(double zoom)
{
    if (!std::isfinite(zoom))
        return RavelWebViewItem::kDefaultZoomLevel;
    double const clamped = std::clamp(zoom, RavelWebViewItem::kMinZoomLevel, RavelWebViewItem::kMaxZoomLevel);
    return std::round(clamped * 100.0) / 100.0;
}

QString normalize_host_for_compare(QString host)
{
    host = host.trimmed().toLower();
    if (host.startsWith(QLatin1Char('[')) && host.endsWith(QLatin1Char(']')) && host.size() > 2)
        host = host.mid(1, host.size() - 2);
    return host;
}

} // namespace

double RavelWebViewItem::zoomLevel() const
{
    if (m_pageView)
        return normalize_zoom_level(m_pageView->zoom_level());
    return m_zoomLevel;
}

QString RavelWebViewItem::committedUrl() const
{
    if (m_pageView && m_pageView->has_traversable()) {
        QString const live = qstring_from_ak_string(m_pageView->url().serialize());
        if (!live.isEmpty())
            return live;
    }
    return m_url;
}

bool RavelWebViewItem::isCommittedHostMatching(QString const& targetUrl) const
{
    if (!m_pageView)
        return true;
    QString const committedHost = normalize_host_for_compare(
        qstring_from_ak_string(m_pageView->current_host_for_settings()));
    QString const targetHost = normalize_host_for_compare(
        QUrl(targetUrl.trimmed()).host());
    return committedHost == targetHost;
}

void RavelWebViewItem::syncEngineHostZoomSetting(double zoom)
{
    if (!m_pageView || !WebView::Application::is_initialized())
        return;
    auto const host = m_pageView->current_host_for_settings();
    if (host.is_empty())
        return;
    auto const isPriv = m_pageView->is_private();
    auto& settings = WebView::Application::the().settings();
    if (std::abs(settings.zoom_for_host(host, isPriv) - zoom) < 0.005)
        return;
    bool const prevSync = m_syncingEngineZoom;
    m_syncingEngineZoom = true;
    ScopeGuard restoreSync = [this, prevSync] { m_syncingEngineZoom = prevSync; };
    settings.set_zoom_for_host(host, zoom, isPriv);
}

void RavelWebViewItem::handleEngineZoomChanged()
{
    if (!m_pageView || m_syncingEngineZoom)
        return;
    double const raw = m_pageView->zoom_level();
    double const clamped = normalize_zoom_level(raw);
    if (std::abs(raw - clamped) >= 0.005) {
        m_syncingEngineZoom = true;
        m_pageView->set_zoom(clamped);
        m_syncingEngineZoom = false;
    }
    double const actual = normalize_zoom_level(m_pageView->zoom_level());
    bool const changed = std::abs(m_zoomLevel - actual) >= 0.001;
    if (changed) {
        m_zoomLevel = actual;
        emit zoomLevelChanged();
    }
    if (!m_inShellZoomCall && !m_applyingSavedZoom && changed) {
        // In Ladybird's zoom_in()/zoom_out(), update_zoom() runs before set_zoom_for_host(),
        // so this view's own Ctrl+wheel step sees the old value in WebView::Settings.
        // Engine broadcasts (content_settings_changed -> apply_zoom_for_current_host) already
        // wrote the new value into WebView::Settings before calling update_zoom().
        bool matchesEngineHostSetting = false;
        if (WebView::Application::is_initialized()) {
            auto const host = m_pageView->current_host_for_settings();
            if (!host.is_empty()) {
                auto const isPriv = m_pageView->is_private();
                double const stored = normalize_zoom_level(
                    WebView::Application::the().settings().zoom_for_host(host, isPriv));
                matchesEngineHostSetting = std::abs(stored - actual) < 0.005;
            }
        }
        bool const fromWheel = m_hasRecentCtrlWheel
            && m_lastCtrlWheelTimer.elapsed() < 1500
            && !matchesEngineHostSetting;
        if (fromWheel) {
            emit zoomChangedByUser(m_zoomLevel);
            emit zoomActionCompleted(m_zoomLevel, QStringLiteral("wheel"));
        }
    }
}

void RavelWebViewItem::setZoomLevelInternal(double zoom, bool notifyUser, QString const& source, QString const& targetUrl)
{
    bool const prevShell = m_inShellZoomCall;
    bool const prevSaved = m_applyingSavedZoom;
    if (notifyUser)
        m_inShellZoomCall = true;
    else
        m_applyingSavedZoom = true;
    ScopeGuard restoreFlags = [this, prevShell, prevSaved] {
        m_inShellZoomCall = prevShell;
        m_applyingSavedZoom = prevSaved;
    };

    double const rounded = normalize_zoom_level(zoom);
    if (m_pageView) {
        if (notifyUser && std::abs(rounded - kDefaultZoomLevel) < 0.005) {
            m_pageView->reset_zoom();
        } else {
            m_pageView->set_zoom(rounded);
            QString const effectiveUrl = !targetUrl.isEmpty() ? targetUrl : m_url;
            if (notifyUser || isCommittedHostMatching(effectiveUrl))
                syncEngineHostZoomSetting(rounded);
        }
    }
    double const applied = m_pageView
        ? normalize_zoom_level(m_pageView->zoom_level())
        : rounded;
    if (std::abs(m_zoomLevel - applied) >= 0.001) {
        m_zoomLevel = applied;
        emit zoomLevelChanged();
    }
    if (notifyUser) {
        emit zoomChangedByUser(m_zoomLevel);
        emit zoomActionCompleted(m_zoomLevel, source);
    }
}

double RavelWebViewItem::zoomIn(QString const& source)
{
    setZoomLevelInternal(zoomLevel() + 0.10, /*notifyUser=*/true, source);
    return zoomLevel();
}

double RavelWebViewItem::zoomOut(QString const& source)
{
    setZoomLevelInternal(zoomLevel() - 0.10, /*notifyUser=*/true, source);
    return zoomLevel();
}

double RavelWebViewItem::resetZoom(QString const& source)
{
    setZoomLevelInternal(kDefaultZoomLevel, /*notifyUser=*/true, source);
    return zoomLevel();
}

double RavelWebViewItem::setZoomLevel(double zoom, QString const& source)
{
    setZoomLevelInternal(zoom, /*notifyUser=*/true, source);
    return zoomLevel();
}

void RavelWebViewItem::applySavedZoomLevel(double zoom, QString const& targetUrl)
{
    setZoomLevelInternal(zoom, /*notifyUser=*/false, QStringLiteral("saved"), targetUrl);
}

QPointF RavelWebViewItem::mapDevicePointToLogicalItem(
    QPointF devicePoint,
    double devicePixelRatio,
    qreal itemWidth,
    qreal itemHeight)
{
    double const dpr = devicePixelRatio > 0.0 ? devicePixelRatio : 1.0;
    qreal const maxW = std::max<qreal>(1.0, itemWidth);
    qreal const maxH = std::max<qreal>(1.0, itemHeight);
    return QPointF(
        std::clamp<qreal>(devicePoint.x() / dpr, 0.0, maxW),
        std::clamp<qreal>(devicePoint.y() / dpr, 0.0, maxH));
}

QPoint RavelWebViewItem::mapLogicalItemPointToCss(qreal logicalX, qreal logicalY, double zoomLevel)
{
    if (logicalX < 0.0 || logicalY < 0.0)
        return QPoint(-1, -1);
    double const zoom = zoomLevel > 0.0 ? zoomLevel : 1.0;
    return QPoint(
        static_cast<int>(std::lround(logicalX / zoom)),
        static_cast<int>(std::lround(logicalY / zoom)));
}

QRectF RavelWebViewItem::mapCssRectToLogicalItem(
    QRectF cssRect,
    double zoomLevel,
    qreal itemWidth,
    qreal itemHeight)
{
    double const zoom = zoomLevel > 0.0 ? zoomLevel : 1.0;
    qreal const maxW = std::max<qreal>(1.0, itemWidth);
    qreal const maxH = std::max<qreal>(1.0, itemHeight);
    qreal const lx = std::clamp<qreal>(cssRect.x() * zoom, 0.0, maxW);
    qreal const ly = std::clamp<qreal>(cssRect.y() * zoom, 0.0, maxH);
    qreal const lw = std::clamp<qreal>(cssRect.width() * zoom, 0.0, maxW - lx);
    qreal const lh = std::clamp<qreal>(cssRect.height() * zoom, 0.0, maxH - ly);
    return QRectF(lx, ly, lw, lh);
}

void RavelWebViewItem::clearPendingLateAutofillProbe()
{
    m_pendingLateAutofillProbe = false;
}

void RavelWebViewItem::scheduleAutofillFocusProbe()
{
    clearPendingLateAutofillProbe();
    if (!m_pageView || m_url.isEmpty())
        return;
    auto* cfg = RavelConfig::instance();
    if (!cfg || !cfg->credentialsEnabled() || !cfg->credentialsInlinePopup())
        return;
    if (m_privateSession || !CredentialMatcher::isOriginEligible(m_url))
        return;
    m_autofillFocusProbeTimer.start();
}

void RavelWebViewItem::probeAutofillField(bool manualTrigger)
{
    QPointer<RavelWebViewItem> self(this);
    quint64 const inlineGen = m_inlineAutofillGeneration;
    probeAutofillField(
        manualTrigger,
        [self, manualTrigger, inlineGen](QVariantMap const& ctx) {
            if (!self)
                return;
            if (!manualTrigger && self->m_inlineAutofillGeneration != inlineGen)
                return;
            emit self->autofillFieldDetected(ctx);
        },
        600);
}

void RavelWebViewItem::probeAutofillField(
    bool manualTrigger,
    std::function<void(QVariantMap)> callback,
    int timeoutMs)
{
    if (!callback)
        return;

    ParsedAutofillOrigin const parsedOrigin = CredentialMatcher::parseEligibleOrigin(m_url);
    QVariantMap fallback;
    fallback.insert(QStringLiteral("tabId"), m_tabId);
    fallback.insert(QStringLiteral("url"), m_url);
    fallback.insert(QStringLiteral("origin"), parsedOrigin.eligible ? parsedOrigin.origin : QString());
    fallback.insert(QStringLiteral("eligible"), false);
    fallback.insert(QStringLiteral("fieldKind"), QString());
    fallback.insert(QStringLiteral("x"), 0.0);
    fallback.insert(QStringLiteral("y"), 0.0);
    fallback.insert(QStringLiteral("width"), 0.0);
    fallback.insert(QStringLiteral("height"), 0.0);
    fallback.insert(QStringLiteral("hasUsernameField"), false);
    fallback.insert(QStringLiteral("hasPasswordField"), false);
    fallback.insert(QStringLiteral("hasOtpField"), false);
    fallback.insert(QStringLiteral("manualTrigger"), manualTrigger);

    if (!m_pageView || m_privateSession || !parsedOrigin.eligible) {
        callback(fallback);
        return;
    }

    ++m_autofillProbeCountForTesting;

    auto completed = std::make_shared<bool>(false);
    auto cb = std::make_shared<std::function<void(QVariantMap)>>(std::move(callback));
    int const clampedTimeout = std::clamp(timeoutMs, 50, 2000);

    auto* timeoutTimer = new QTimer(this);
    timeoutTimer->setSingleShot(true);
    QPointer<QTimer> safeTimer(timeoutTimer);

    auto settle = [completed, cb, safeTimer](QVariantMap const& data) {
        if (*completed)
            return;
        *completed = true;
        if (safeTimer) {
            safeTimer->stop();
            safeTimer->deleteLater();
        }
        auto fn = std::move(*cb);
        *cb = nullptr;
        if (fn)
            fn(data);
    };

    connect(timeoutTimer, &QTimer::timeout, this, [settle, fallback]() {
        settle(fallback);
    });
    timeoutTimer->start(clampedTimeout);

    QString const script = QStringLiteral(
        "(() => {"
        "  try {"
        "    const manual = %1;"
        "    const SKIP_TYPES = new Set(['hidden','checkbox','radio','button','submit','reset','file','image','range','color','date','datetime-local','month','week','time','search']);"
        "    const isVisible = (el) => {"
        "      if (!el || el.disabled || el.readOnly) return false;"
        "      const r = el.getBoundingClientRect ? el.getBoundingClientRect() : null;"
        "      if (!r || r.width < 4 || r.height < 4) return false;"
        "      const cs = window.getComputedStyle ? window.getComputedStyle(el) : null;"
        "      if (cs && (cs.visibility === 'hidden' || cs.display === 'none')) return false;"
        "      return true;"
        "    };"
        "    const deepActiveElement = () => {"
        "      let el = document.activeElement;"
        "      let guard = 0;"
        "      while (el && el.shadowRoot && el.shadowRoot.activeElement && guard++ < 6) el = el.shadowRoot.activeElement;"
        "      return el;"
        "    };"
        "    const collectInputs = (root, extraRoot) => {"
        "      const out = [];"
        "      const seen = new Set();"
        "      const addFrom = (r) => {"
        "        if (!r || typeof r.querySelectorAll !== 'function') return;"
        "        for (const el of r.querySelectorAll('input')) {"
        "          if (!seen.has(el)) { seen.add(el); out.push(el); }"
        "        }"
        "      };"
        "      addFrom(root);"
        "      if (extraRoot && extraRoot !== root) addFrom(extraRoot);"
        "      if (out.length === 0 && root && typeof root.querySelectorAll === 'function') {"
        "        let visitedShadows = 0;"
        "        const walkShadows = (r, depth) => {"
        "          if (!r || depth > 4 || visitedShadows >= 64 || typeof r.querySelectorAll !== 'function') return;"
        "          for (const el of r.querySelectorAll('*')) {"
        "            if (el.shadowRoot && visitedShadows < 64) {"
        "              ++visitedShadows;"
        "              addFrom(el.shadowRoot);"
        "              walkShadows(el.shadowRoot, depth + 1);"
        "            }"
        "          }"
        "        };"
        "        walkShadows(root, 0);"
        "      }"
        "      return out;"
        "    };"
        "    const labelTextFor = (el) => {"
        "      let txt = '';"
        "      try {"
        "        if (el.labels && el.labels.length) {"
        "          for (const lb of el.labels) txt += ' ' + (lb.textContent || '');"
        "        } else {"
        "          const parentLabel = el.closest ? el.closest('label') : null;"
        "          if (parentLabel) txt += ' ' + (parentLabel.textContent || '');"
        "          if (el.id) {"
        "            const root = el.getRootNode ? el.getRootNode() : document;"
        "            const esc = (typeof CSS !== 'undefined' && CSS.escape) ? CSS.escape(el.id) : el.id.replace(/[\"\\\\]/g, '\\\\$&');"
        "            const byFor = root && root.querySelector ? root.querySelector('label[for=\"' + esc + '\"]') : null;"
        "            if (byFor) txt += ' ' + (byFor.textContent || '');"
        "          }"
        "        }"
        "        const lbBy = el.getAttribute('aria-labelledby');"
        "        if (lbBy) {"
        "          const root = el.getRootNode ? el.getRootNode() : document;"
        "          for (const id of lbBy.split(/\\s+/)) {"
        "            const ref = id && root && root.getElementById ? root.getElementById(id) : null;"
        "            if (ref) txt += ' ' + (ref.textContent || '');"
        "          }"
        "        }"
        "      } catch (_) {}"
        "      return txt;"
        "    };"
        "    const hasVisiblePassword = (root) => {"
        "      if (!root || typeof root.querySelectorAll !== 'function') return false;"
        "      const list = root.querySelectorAll('input[type=\"password\"], input[autocomplete*=\"password\"]');"
        "      for (const p of list) { if (isVisible(p)) return true; }"
        "      return false;"
        "    };"
        "    const classify = (el, scopeHasPw) => {"
        "      if (!el || (el.tagName || '').toUpperCase() !== 'INPUT') return { kind: '', strong: false };"
        "      if (!isVisible(el)) return { kind: '', strong: false };"
        "      const t = String(el.type || 'text').toLowerCase();"
        "      if (SKIP_TYPES.has(t)) return { kind: '', strong: false };"
        "      const ac = String(el.getAttribute('autocomplete') || '').toLowerCase();"
        "      const role = String(el.getAttribute('role') || '').toLowerCase();"
        "      const meta = (String(el.name || '') + ' ' + String(el.id || '') + ' ' + String(el.placeholder || '') + ' ' + String(el.getAttribute('aria-label') || '') + ' ' + labelTextFor(el)).toLowerCase();"
        "      const maxLen = typeof el.maxLength === 'number' ? el.maxLength : -1;"
        "      const im = String(el.inputMode || el.getAttribute('inputmode') || '').toLowerCase();"
        "      if (ac.includes('one-time-code') || ((t === 'text' || t === 'tel' || t === 'number') && (/(^|[\\s_-])(otp|totp|2fa|mfa|passcode|auth.?code|verif.*code|one.?time)/.test(meta) || ((maxLen === 6 || maxLen === 8) && im === 'numeric')))) return { kind: 'otp', strong: true };"
        "      if (t === 'password' || ac.includes('current-password') || ac.includes('new-password')) return { kind: 'password', strong: true };"
        "      if (t === 'email' || ac.includes('username') || ac.includes('email')) return { kind: 'username', strong: true };"
        "      const isSearchLike = role === 'searchbox' || /(^|[\\s_-])(search|query|filter|find)([\\s_-]|$)/.test(meta);"
        "      if (isSearchLike) return { kind: '', strong: false };"
        "      if (t === 'text' || t === 'tel' || t === '') {"
        "        if (/(user|login|log.?in|sign.?in|e-?mail|account|identifier|handle)/.test(meta)) return { kind: 'username', strong: true };"
        "        if (scopeHasPw) return { kind: 'username', strong: false };"
        "      }"
        "      return { kind: '', strong: false };"
        "    };"
        "    const active = deepActiveElement();"
        "    const docOrigin = (typeof location === 'object' && location && typeof location.origin === 'string') ? location.origin : '';"
        "    if (!manual && (!active || (active.tagName || '').toUpperCase() !== 'INPUT')) {"
        "      return JSON.stringify({ eligible: false, docOrigin, fieldKind: '', x: 0, y: 0, width: 0, height: 0, hasUsernameField: false, hasPasswordField: false, hasOtpField: false });"
        "    }"
        "    const activeRoot = (active && active.getRootNode) ? active.getRootNode() : document;"
        "    const scope = (active && active.form) ? active.form : (activeRoot || document);"
        "    const scopeHasPw = hasVisiblePassword(scope) || hasVisiblePassword(activeRoot) || hasVisiblePassword(document);"
        "    let target = null;"
        "    let fieldKind = '';"
        "    const activeClass = classify(active, scopeHasPw);"
        "    if (activeClass.kind) { target = active; fieldKind = activeClass.kind; }"
        "    if (!target && !manual) {"
        "      return JSON.stringify({ eligible: false, docOrigin, fieldKind: '', x: 0, y: 0, width: 0, height: 0, hasUsernameField: false, hasPasswordField: false, hasOtpField: false });"
        "    }"
        "    let hasU = false, hasP = false, hasO = false;"
        "    let firstStrongU = null, firstWeakU = null, firstP = null, firstO = null;"
        "    const scanRoot = (target && target.form) ? target.form : document;"
        "    const inputs = collectInputs(scanRoot, activeRoot !== document ? activeRoot : null);"
        "    for (const inp of inputs) {"
        "      const c = classify(inp, scopeHasPw);"
        "      if (c.kind === 'username') { hasU = true; if (c.strong && !firstStrongU) firstStrongU = inp; else if (!c.strong && !firstWeakU) firstWeakU = inp; }"
        "      else if (c.kind === 'password') { hasP = true; if (!firstP) firstP = inp; }"
        "      else if (c.kind === 'otp') { hasO = true; if (!firstO) firstO = inp; }"
        "    }"
        "    const firstU = firstStrongU || firstWeakU;"
        "    if (!target && manual) {"
        "      if (firstU) { target = firstU; fieldKind = 'username'; }"
        "      else if (firstP) { target = firstP; fieldKind = 'password'; }"
        "      else if (firstO) { target = firstO; fieldKind = 'otp'; }"
        "    }"
        "    if (!target) {"
        "      return JSON.stringify({ eligible: false, docOrigin, fieldKind: '', x: 0, y: 0, width: 0, height: 0, hasUsernameField: hasU, hasPasswordField: hasP, hasOtpField: hasO });"
        "    }"
        "    const r = target.getBoundingClientRect();"
        "    return JSON.stringify({ eligible: true, docOrigin, fieldKind, x: r.left, y: r.top, width: r.width, height: r.height, hasUsernameField: hasU, hasPasswordField: hasP, hasOtpField: hasO });"
        "  } catch (_) {"
        "    return JSON.stringify({ eligible: false, docOrigin: '', fieldKind: '', x: 0, y: 0, width: 0, height: 0, hasUsernameField: false, hasPasswordField: false, hasOtpField: false });"
        "  }"
        "})()")
                               .arg(manualTrigger ? QStringLiteral("true") : QStringLiteral("false"));

    QPointer<RavelWebViewItem> self(this);
    QString const capturedOrigin = parsedOrigin.origin;
    evaluateJavaScript(script, [self, completed, settle, fallback, capturedOrigin](QString const& rawResult) {
        if (*completed)
            return;
        if (!self || !CredentialMatcher::originsMatchExactly(self->m_url, capturedOrigin)) {
            settle(fallback);
            return;
        }
        QVariantMap out = fallback;
        QJsonParseError err {};
        QJsonDocument const doc = QJsonDocument::fromJson(rawResult.toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            QJsonObject const obj = doc.object();
            // SECURITY (M1): Verify live document location.origin rather than trusting pending m_url.
            QString const docOriginRaw = obj.value(QStringLiteral("docOrigin")).toString().trimmed();
            ParsedAutofillOrigin const verifiedDoc = CredentialMatcher::parseEligibleOrigin(docOriginRaw);
            if (docOriginRaw.isEmpty()
                || docOriginRaw == QStringLiteral("null")
                || !verifiedDoc.eligible
                || !CredentialMatcher::originsMatchExactly(verifiedDoc.origin, capturedOrigin)
                || !CredentialMatcher::originsMatchExactly(self->m_url, verifiedDoc.origin)) {
                settle(fallback);
                return;
            }
            bool const eligible = obj.value(QStringLiteral("eligible")).toBool(false);
            double const zoom = (self->m_pageView && self->m_pageView->zoom_level() > 0.0)
                ? self->m_pageView->zoom_level()
                : 1.0;
            QRectF const cssRect(
                obj.value(QStringLiteral("x")).toDouble(0.0),
                obj.value(QStringLiteral("y")).toDouble(0.0),
                obj.value(QStringLiteral("width")).toDouble(0.0),
                obj.value(QStringLiteral("height")).toDouble(0.0));
            QRectF const logicalRect = mapCssRectToLogicalItem(cssRect, zoom, self->width(), self->height());
            out.insert(QStringLiteral("origin"), verifiedDoc.origin);
            out.insert(QStringLiteral("eligible"), eligible);
            out.insert(QStringLiteral("fieldKind"), obj.value(QStringLiteral("fieldKind")).toString());
            out.insert(QStringLiteral("x"), logicalRect.x());
            out.insert(QStringLiteral("y"), logicalRect.y());
            out.insert(QStringLiteral("width"), logicalRect.width());
            out.insert(QStringLiteral("height"), logicalRect.height());
            out.insert(QStringLiteral("hasUsernameField"), obj.value(QStringLiteral("hasUsernameField")).toBool(false));
            out.insert(QStringLiteral("hasPasswordField"), obj.value(QStringLiteral("hasPasswordField")).toBool(false));
            out.insert(QStringLiteral("hasOtpField"), obj.value(QStringLiteral("hasOtpField")).toBool(false));
        }
        settle(out);
    });
}

QString RavelWebViewItem::buildSafeFillScript(
    QString const& expectedOrigin,
    QString const& username,
    QString const& password,
    QString const& totp,
    bool totpOnly,
    QString const& targetFieldKind)
{
    QJsonObject payload;
    payload.insert(QStringLiteral("origin"), expectedOrigin);
    payload.insert(QStringLiteral("username"), totpOnly ? QString() : username);
    payload.insert(QStringLiteral("password"), totpOnly ? QString() : password);
    // SECURITY (M3): Only transmit TOTP when totpOnly is explicitly true.
    payload.insert(QStringLiteral("totp"), totpOnly ? totp : QString());
    payload.insert(QStringLiteral("totpOnly"), totpOnly);
    payload.insert(QStringLiteral("fieldKind"), targetFieldKind);

    QByteArray jsonBytes = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    QString jsonStr = QString::fromUtf8(jsonBytes);
    secureWipeByteArray(jsonBytes);
    // Escape Unicode line separators for total safety inside JS source text.
    jsonStr.replace(QChar(0x2028), QStringLiteral("\\u2028"));
    jsonStr.replace(QChar(0x2029), QStringLiteral("\\u2029"));

    QString script = QStringLiteral(
        "(() => {"
        "  try {"
        "    const p = ")
        + jsonStr
        + QStringLiteral(
            ";"
            "    if (typeof location !== 'object' || !location || location.origin !== p.origin) {"
            "      return JSON.stringify({ filled: false, reason: 'origin_mismatch' });"
            "    }"
            "    const SKIP_TYPES = new Set(['hidden','checkbox','radio','button','submit','reset','file','image','range','color','date','datetime-local','month','week','time','search']);"
            "    const isVisible = (el) => {"
            "      if (!el || el.disabled || el.readOnly) return false;"
            "      const r = el.getBoundingClientRect ? el.getBoundingClientRect() : null;"
            "      if (!r || r.width < 4 || r.height < 4) return false;"
            "      const cs = window.getComputedStyle ? window.getComputedStyle(el) : null;"
            "      if (cs && (cs.visibility === 'hidden' || cs.display === 'none')) return false;"
            "      return true;"
            "    };"
            "    const deepActiveElement = () => {"
            "      let el = document.activeElement;"
            "      let guard = 0;"
            "      while (el && el.shadowRoot && el.shadowRoot.activeElement && guard++ < 6) el = el.shadowRoot.activeElement;"
            "      return el;"
            "    };"
            "    const collectInputs = (root, extraRoot) => {"
            "      const out = [];"
            "      const seen = new Set();"
            "      const addFrom = (r) => {"
            "        if (!r || typeof r.querySelectorAll !== 'function') return;"
            "        for (const el of r.querySelectorAll('input')) {"
            "          if (!seen.has(el)) { seen.add(el); out.push(el); }"
            "        }"
            "      };"
            "      addFrom(root);"
            "      if (extraRoot && extraRoot !== root) addFrom(extraRoot);"
            "      if (out.length === 0 && root && typeof root.querySelectorAll === 'function') {"
            "        let visitedShadows = 0;"
            "        const walkShadows = (r, depth) => {"
            "          if (!r || depth > 4 || visitedShadows >= 64 || typeof r.querySelectorAll !== 'function') return;"
            "          for (const el of r.querySelectorAll('*')) {"
            "            if (el.shadowRoot && visitedShadows < 64) {"
            "              ++visitedShadows;"
            "              addFrom(el.shadowRoot);"
            "              walkShadows(el.shadowRoot, depth + 1);"
            "            }"
            "          }"
            "        };"
            "        walkShadows(root, 0);"
            "      }"
            "      return out;"
            "    };"
            "    const labelTextFor = (el) => {"
            "      let txt = '';"
            "      try {"
            "        if (el.labels && el.labels.length) {"
            "          for (const lb of el.labels) txt += ' ' + (lb.textContent || '');"
            "        } else {"
            "          const parentLabel = el.closest ? el.closest('label') : null;"
            "          if (parentLabel) txt += ' ' + (parentLabel.textContent || '');"
            "          if (el.id) {"
            "            const root = el.getRootNode ? el.getRootNode() : document;"
            "            const esc = (typeof CSS !== 'undefined' && CSS.escape) ? CSS.escape(el.id) : el.id.replace(/[\"\\\\]/g, '\\\\$&');"
            "            const byFor = root && root.querySelector ? root.querySelector('label[for=\"' + esc + '\"]') : null;"
            "            if (byFor) txt += ' ' + (byFor.textContent || '');"
            "          }"
            "        }"
            "        const lbBy = el.getAttribute('aria-labelledby');"
            "        if (lbBy) {"
            "          const root = el.getRootNode ? el.getRootNode() : document;"
            "          for (const id of lbBy.split(/\\s+/)) {"
            "            const ref = id && root && root.getElementById ? root.getElementById(id) : null;"
            "            if (ref) txt += ' ' + (ref.textContent || '');"
            "          }"
            "        }"
            "      } catch (_) {}"
            "      return txt;"
            "    };"
            "    const setNative = (el, val) => {"
            "      if (!el || val === undefined || val === null || String(val).length === 0) return false;"
            "      const desc = Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, 'value');"
            "      if (desc && typeof desc.set === 'function') desc.set.call(el, String(val));"
            "      else el.value = String(val);"
            "      el.dispatchEvent(new Event('input', { bubbles: true, cancelable: true }));"
            "      el.dispatchEvent(new Event('change', { bubbles: true, cancelable: true }));"
            "      return true;"
            "    };"
            "    const classify = (el, scopeHasPw) => {"
            "      if (!el || (el.tagName || '').toUpperCase() !== 'INPUT' || !isVisible(el)) return { kind: '', strong: false };"
            "      const t = String(el.type || 'text').toLowerCase();"
            "      if (SKIP_TYPES.has(t)) return { kind: '', strong: false };"
            "      const ac = String(el.getAttribute('autocomplete') || '').toLowerCase();"
            "      const role = String(el.getAttribute('role') || '').toLowerCase();"
            "      const meta = (String(el.name || '') + ' ' + String(el.id || '') + ' ' + String(el.placeholder || '') + ' ' + String(el.getAttribute('aria-label') || '') + ' ' + labelTextFor(el)).toLowerCase();"
            "      const maxLen = typeof el.maxLength === 'number' ? el.maxLength : -1;"
            "      const im = String(el.inputMode || el.getAttribute('inputmode') || '').toLowerCase();"
            "      if (ac.includes('one-time-code') || ((t === 'text' || t === 'tel' || t === 'number') && (/(^|[\\s_-])(otp|totp|2fa|mfa|passcode|auth.?code|verif.*code|one.?time)/.test(meta) || ((maxLen === 6 || maxLen === 8) && im === 'numeric')))) return { kind: 'otp', strong: true };"
            "      if (t === 'password' || ac.includes('current-password') || ac.includes('new-password')) return { kind: 'password', strong: true };"
            "      if (t === 'email' || ac.includes('username') || ac.includes('email')) return { kind: 'username', strong: true };"
            "      const isSearchLike = role === 'searchbox' || /(^|[\\s_-])(search|query|filter|find)([\\s_-]|$)/.test(meta);"
            "      if (isSearchLike) return { kind: '', strong: false };"
            "      if (t === 'text' || t === 'tel' || t === '') {"
            "        if (/(user|login|log.?in|sign.?in|e-?mail|account|identifier|handle)/.test(meta)) return { kind: 'username', strong: true };"
            "        if (scopeHasPw) return { kind: 'username', strong: false };"
            "      }"
            "      return { kind: '', strong: false };"
            "    };"
            "    const active = deepActiveElement();"
            "    const activeRoot = (active && active.getRootNode) ? active.getRootNode() : document;"
            "    const scope = (active && active.form) ? active.form : (activeRoot || document);"
            "    const allInputs = collectInputs(scope, activeRoot !== document ? activeRoot : null);"
            "    const scopeHasPw = allInputs.some((i) => isVisible(i) && (String(i.type || '').toLowerCase() === 'password' || String(i.getAttribute('autocomplete') || '').toLowerCase().includes('password')));"
            "    let userEl = null, weakBeforePass = null, weakAny = null, passEl = null, otpEl = null;"
            "    const activeClass = classify(active, scopeHasPw);"
            "    if (activeClass.kind === 'username') userEl = active;"
            "    else if (activeClass.kind === 'password') passEl = active;"
            "    else if (activeClass.kind === 'otp') otpEl = active;"
            "    for (const inp of allInputs) {"
            "      const c = classify(inp, scopeHasPw);"
            "      if (c.kind === 'username') {"
            "        if (c.strong && !userEl) userEl = inp;"
            "        else if (!c.strong) { if (!weakAny) weakAny = inp; if (!passEl) weakBeforePass = inp; }"
            "      }"
            "      else if (c.kind === 'password' && !passEl) passEl = inp;"
            "      else if (c.kind === 'otp' && !otpEl) otpEl = inp;"
            "    }"
            "    if (!userEl) userEl = weakBeforePass || weakAny;"
            "    let didFill = false;"
            "    if (p.totpOnly === true) {"
            "      if (typeof p.totp === 'string' && p.totp.length >= 4) {"
            "        if (!otpEl) {"
            "          for (const inp of collectInputs(document, activeRoot !== document ? activeRoot : null)) {"
            "            if (classify(inp, scopeHasPw).kind === 'otp') { otpEl = inp; break; }"
            "          }"
            "        }"
            "        if (otpEl) didFill = setNative(otpEl, p.totp);"
            "      }"
            "    } else {"
            "      if (userEl && p.username) didFill = setNative(userEl, p.username) || didFill;"
            "      if (passEl && p.password) didFill = setNative(passEl, p.password) || didFill;"
            "    }"
            "    return JSON.stringify({ filled: didFill });"
            "  } catch (_) {"
            "    return JSON.stringify({ filled: false, reason: 'exception' });"
            "  }"
            "})();");

    secureWipeQString(jsonStr);
    return script;
}

void RavelWebViewItem::runSensitiveJavaScript(QString& script)
{
    if (!m_pageView || script.isEmpty()) {
        secureWipeQString(script);
        return;
    }
    QByteArray utf8Bytes = script.toUtf8();
    secureWipeQString(script);
    auto akScript = AK::String::from_utf8(StringView { utf8Bytes.constData(), static_cast<size_t>(utf8Bytes.size()) });
    secureWipeByteArray(utf8Bytes);
    if (!akScript.is_error())
        m_pageView->run_javascript(akScript.release_value());
}

bool RavelWebViewItem::fillCredentials(
    QString const& expectedOrigin,
    QString const& username,
    QString const& password,
    QString const& totp,
    bool totpOnly,
    QString const& targetFieldKind)
{
    if (!m_pageView || m_privateSession)
        return false;
    ParsedAutofillOrigin const canonicalExpected = CredentialMatcher::parseEligibleOrigin(expectedOrigin);
    if (!canonicalExpected.eligible || !CredentialMatcher::originsMatchExactly(m_url, canonicalExpected.origin))
        return false;

    QString script = buildSafeFillScript(
        canonicalExpected.origin,
        username,
        password,
        totp,
        totpOnly,
        targetFieldKind);
    runSensitiveJavaScript(script);
    return true;
}

void RavelWebViewItem::setPendingUrlForNavigationRaceTesting(QString const& pendingUrl)
{
    m_url = pendingUrl;
}

void RavelWebViewItem::emitContextMenuWithSelection(
    QVariantMap ctx,
    QString const& rawSelectedText,
    QString const& imageMimeType)
{
    // Match upstream Page context menu behavior by treating whitespace-only selections as empty.
    QString const selectedText = rawSelectedText.trimmed().isEmpty() ? QString() : rawSelectedText;
    bool const hasSelection = !selectedText.isEmpty();

    m_lastContextSelectedText = selectedText;
    m_lastContextImageMimeType = imageMimeType;

    QStringList scopes;
    if (!ctx.value(QStringLiteral("linkUrl")).toString().isEmpty())
        scopes.append(QStringLiteral("link"));
    if (!ctx.value(QStringLiteral("imageUrl")).toString().isEmpty())
        scopes.append(QStringLiteral("image"));
    bool const isVideo = ctx.value(QStringLiteral("isVideo")).toBool();
    QString const kind = ctx.value(QStringLiteral("kind")).toString();
    QString const mediaUrl = ctx.value(QStringLiteral("mediaUrl")).toString();
    if (isVideo || (kind == QStringLiteral("media") && !mediaUrl.isEmpty()))
        scopes.append(QStringLiteral("video"));
    if (hasSelection)
        scopes.append(QStringLiteral("selection"));
    scopes.append(QStringLiteral("page"));

    ctx.insert(QStringLiteral("scopes"), scopes);
    ctx.insert(QStringLiteral("hasSelection"), hasSelection);
    ctx.insert(QStringLiteral("selectedText"), selectedText);

    emit contextMenuRequested(ctx);
}

void RavelWebViewItem::handleContextMenuRequest(WebView::ContextMenuRequest const& request)
{
    quint64 const menuGen = ++m_contextMenuRequestGeneration;
    double const dpr = m_pageView ? m_pageView->device_pixel_ratio() : 1.0;
    QPointF const logical = mapDevicePointToLogicalItem(
        QPointF(static_cast<qreal>(request.widget_position.x()), static_cast<qreal>(request.widget_position.y())),
        dpr,
        width(),
        height());
    qreal const localX = logical.x();
    qreal const localY = logical.y();

    QString kind = QStringLiteral("page");
    QString linkUrl;
    QString imageUrl;
    QString mediaUrl;
    bool isVideo = false;
    bool mediaPlaying = false;
    bool mediaMuted = false;

    switch (request.kind) {
    case WebView::ContextMenuKind::Page:
        kind = QStringLiteral("page");
        break;
    case WebView::ContextMenuKind::Link:
        kind = QStringLiteral("link");
        if (request.navigation.has_value())
            linkUrl = qstring_from_ak_string(request.navigation->url.serialize());
        break;
    case WebView::ContextMenuKind::Image:
        kind = QStringLiteral("image");
        if (request.navigation.has_value())
            imageUrl = qstring_from_ak_string(request.navigation->url.serialize());
        if (request.link_navigation.has_value())
            linkUrl = qstring_from_ak_string(request.link_navigation->url.serialize());
        break;
    case WebView::ContextMenuKind::Media:
        kind = QStringLiteral("media");
        if (request.media.has_value()) {
            isVideo = request.media->is_video;
            mediaPlaying = request.media->is_playing;
            mediaMuted = request.media->is_muted;
            if (request.media->media_url.has_value())
                mediaUrl = qstring_from_ak_string(request.media->media_url->serialize());
        }
        if (request.link_navigation.has_value())
            linkUrl = qstring_from_ak_string(request.link_navigation->url.serialize());
        else if (request.navigation.has_value() && request.navigation->url.serialize() != ak_string_from_qstring(mediaUrl))
            linkUrl = qstring_from_ak_string(request.navigation->url.serialize());
        break;
    }

    if (linkUrl.isEmpty() && request.link_navigation.has_value())
        linkUrl = qstring_from_ak_string(request.link_navigation->url.serialize());

    QString const imageMimeType = request.image_mime_type.has_value()
        ? qstring_from_ak_string(*request.image_mime_type)
        : QString();

    QVariantMap ctx;
    ctx.insert(QStringLiteral("x"), localX);
    ctx.insert(QStringLiteral("y"), localY);
    ctx.insert(QStringLiteral("tabId"), m_tabId);
    ctx.insert(QStringLiteral("kind"), kind);
    ctx.insert(QStringLiteral("pageUrl"), m_url);
    ctx.insert(QStringLiteral("pageTitle"), m_title);
    ctx.insert(QStringLiteral("linkUrl"), linkUrl);
    ctx.insert(QStringLiteral("linkText"), QString());
    ctx.insert(QStringLiteral("imageUrl"), imageUrl);
    ctx.insert(QStringLiteral("imageCanBeCopied"), request.image_can_be_copied);
    ctx.insert(QStringLiteral("imageMimeType"), imageMimeType);
    ctx.insert(QStringLiteral("mediaUrl"), mediaUrl);
    ctx.insert(QStringLiteral("isVideo"), isVideo);
    ctx.insert(QStringLiteral("mediaPlaying"), mediaPlaying);
    ctx.insert(QStringLiteral("mediaMuted"), mediaMuted);
    ctx.insert(QStringLiteral("isEditable"), request.is_editable);
    ctx.insert(QStringLiteral("canGoBack"), m_canGoBack);
    ctx.insert(QStringLiteral("canGoForward"), m_canGoForward);

    if (request.selected_text.has_value()) {
        emitContextMenuWithSelection(std::move(ctx), qstring_from_ak_string(*request.selected_text), imageMimeType);
        return;
    }
    if (request.kind == WebView::ContextMenuKind::Page) {
        emitContextMenuWithSelection(std::move(ctx), QString(), imageMimeType);
        return;
    }

    // Upstream Ladybird only populates ContextMenuRequest::selected_text for Page requests;
    // fetch the active selection asynchronously for Link, Image, and Media menus.
    if (m_selectedTextOverrideForTesting.has_value()) {
        emitContextMenuWithSelection(std::move(ctx), *m_selectedTextOverrideForTesting, imageMimeType);
        return;
    }
    if (!m_pageView || !m_pageView->has_traversable() || m_crashed || m_deferredLoad) {
        emitContextMenuWithSelection(std::move(ctx), QString(), imageMimeType);
        return;
    }

    auto completed = std::make_shared<bool>(false);
    auto* timeoutTimer = new QTimer(this);
    timeoutTimer->setSingleShot(true);
    QPointer<RavelWebViewItem> self(this);
    QPointer<QTimer> safeTimer(timeoutTimer);
    quint64 const navGen = m_navigationGeneration;

    auto finish = [self, completed, safeTimer, menuGen, navGen, ctx = std::move(ctx), imageMimeType](QString const& text) mutable {
        if (*completed)
            return;
        *completed = true;
        if (safeTimer) {
            safeTimer->stop();
            safeTimer->deleteLater();
        }
        if (!self
            || self->m_contextMenuRequestGeneration != menuGen
            || self->m_navigationGeneration != navGen
            || self->m_crashed
            || self->m_deferredLoad) {
            return;
        }
        self->emitContextMenuWithSelection(std::move(ctx), text, imageMimeType);
    };

    connect(timeoutTimer, &QTimer::timeout, this, [finish]() mutable {
        finish(QString());
    });
    timeoutTimer->start(150);

    auto promise = m_pageView->selected_text();
    promise->when_resolved([finish](ByteString const& text) mutable {
        finish(QString::fromUtf8(text.characters(), static_cast<qsizetype>(text.length())));
    });
    promise->when_rejected([finish](AK::Error const&) mutable {
        finish(QString());
    });
}

void RavelWebViewItem::copySelection()
{
    if (!m_lastContextSelectedText.isEmpty()) {
        if (auto* clipboard = QGuiApplication::clipboard())
            clipboard->setText(m_lastContextSelectedText, QClipboard::Clipboard);
    }
    if (!m_pageView)
        return;
    auto promise = m_pageView->selected_text();
    promise->when_resolved([](ByteString const& text) {
        if (text.is_empty())
            return;
        if (auto* clipboard = QGuiApplication::clipboard())
            clipboard->setText(QString::fromUtf8(text.characters(), static_cast<qsizetype>(text.length())), QClipboard::Clipboard);
    });
}

void RavelWebViewItem::setSelectedTextOverrideForTesting(QString const& text)
{
    m_selectedTextOverrideForTesting = text;
}

void RavelWebViewItem::clearSelectedTextOverrideForTesting()
{
    m_selectedTextOverrideForTesting.reset();
}

void RavelWebViewItem::requestSelectedText(QJSValue callback)
{
    if (!callback.isCallable())
        return;
    auto jsCb = std::make_shared<QJSValue>(std::move(callback));
    QPointer<RavelWebViewItem> self(this);
    requestSelectedText(
        [self, jsCb](QString const& text) {
            QJSValue fn = std::move(*jsCb);
            *jsCb = QJSValue();
            if (!self || !fn.isCallable())
                return;
            if (auto* engine = qjsEngine(self)) {
                QJSValue arg = engine->toScriptValue(text);
                fn.call(QJSValueList { arg });
            }
        },
        200);
}

void RavelWebViewItem::requestSelectedText(std::function<void(QString)> callback, int timeoutMs)
{
    if (!callback)
        return;
    if (m_selectedTextOverrideForTesting.has_value()) {
        callback(*m_selectedTextOverrideForTesting);
        return;
    }
    if (!m_pageView || m_crashed || m_deferredLoad || !hasLivePage()) {
        callback(QString());
        return;
    }

    auto completed = std::make_shared<bool>(false);
    auto cb = std::make_shared<std::function<void(QString)>>(std::move(callback));
    int const clampedTimeout = std::clamp(timeoutMs, 50, 1000);

    auto* timeoutTimer = new QTimer(this);
    timeoutTimer->setSingleShot(true);
    QPointer<QTimer> safeTimer(timeoutTimer);

    auto settle = [completed, cb, safeTimer](QString const& text) {
        if (*completed)
            return;
        *completed = true;
        if (safeTimer) {
            safeTimer->stop();
            safeTimer->deleteLater();
        }
        auto fn = std::move(*cb);
        *cb = nullptr;
        if (fn)
            fn(text);
    };

    connect(timeoutTimer, &QTimer::timeout, this, [settle]() {
        settle(QString());
    });
    timeoutTimer->start(clampedTimeout);

    QPointer<RavelWebViewItem> self(this);
    quint64 const navGen = m_navigationGeneration;
    auto promise = m_pageView->selected_text();
    promise->when_resolved([self, navGen, settle](ByteString const& text) {
        if (!self || self->m_navigationGeneration != navGen) {
            settle(QString());
            return;
        }
        settle(QString::fromUtf8(text.characters(), static_cast<qsizetype>(text.length())));
    });
    promise->when_rejected([settle](AK::Error const&) {
        settle(QString());
    });
}

void RavelWebViewItem::cutSelection()
{
    if (!m_pageView)
        return;
    // The page runs the cut and writes the clipboard through Application::insert_clipboard_item(),
    // which RavelWebApplication sends to the Qt clipboard.
    m_pageView->cut_selection();
}

void RavelWebViewItem::pasteFromClipboard(bool plainTextOnly)
{
    if (!m_pageView)
        return;
    m_pageView->paste_from_clipboard(
        plainTextOnly
            ? Web::Clipboard::PasteMode::PlainTextOnly
            : Web::Clipboard::PasteMode::AllMimeTypes);
}

void RavelWebViewItem::selectAll()
{
    if (!m_pageView)
        return;
    m_pageView->select_all();
}

void RavelWebViewItem::answerPasteConfirmation(bool allow)
{
    auto callback = move(m_pendingPasteConfirmationCallback);
    m_pendingPasteConfirmationCallback = nullptr;
    if (m_pasteConfirmationPending) {
        m_pasteConfirmationPending = false;
        emit pasteConfirmationChanged();
    }
    if (callback)
        callback(allow);
}

void RavelWebViewItem::cancelPendingPasteConfirmation(bool answerDeny)
{
    auto callback = move(m_pendingPasteConfirmationCallback);
    m_pendingPasteConfirmationCallback = nullptr;
    if (m_pasteConfirmationPending) {
        m_pasteConfirmationPending = false;
        emit pasteConfirmationChanged();
    }
    if (answerDeny && callback)
        callback(false);
}

bool RavelWebViewItem::hasLivePage() const
{
    if (!m_pageView || !m_pageView->has_traversable() || m_crashed || m_deferredLoad)
        return false;
    QString const trimmed = m_url.trimmed();
    return !trimmed.isEmpty()
        && trimmed.compare(QStringLiteral("about:blank"), Qt::CaseInsensitive) != 0
        && trimmed.compare(QStringLiteral("about:srcdoc"), Qt::CaseInsensitive) != 0;
}

bool RavelWebViewItem::needsBeforeUnloadCheck() const
{
    return hasLivePage() && m_pageView->has_committed_document && m_pageView->needs_beforeunload_check();
}

void RavelWebViewItem::requestClose()
{
    if (!hasLivePage())
        return;
    bool const needsCheck = needsBeforeUnloadCheck();
    m_closeBeforeUnloadInFlight = needsCheck;
    if (needsCheck && !isVisible() && !m_pipHosted && !m_agentLive) {
        m_visibilityBoostedForCloseCheck = true;
        m_pageView->set_system_visibility_state(Web::HTML::VisibilityState::Visible);
    }
    m_pageView->request_close();
}

void RavelWebViewItem::requestCloseWithoutPrompting()
{
    if (!hasLivePage())
        return;
    m_closeBeforeUnloadInFlight = false;
    auto closeFn = m_pageView->prepare_for_close_without_prompting();
    if (closeFn)
        closeFn();
}

void RavelWebViewItem::requestClosePreflight(std::function<void(bool)> onComplete)
{
    if (!hasLivePage()) {
        if (onComplete)
            onComplete(true);
        return;
    }
    m_closeBeforeUnloadInFlight = true;
    if (!isVisible() && !m_pipHosted && !m_agentLive) {
        m_visibilityBoostedForCloseCheck = true;
        m_pageView->set_system_visibility_state(Web::HTML::VisibilityState::Visible);
    }
    QPointer<RavelWebViewItem> safeThis(this);
    m_pageView->request_close_preflight([safeThis, cb = std::move(onComplete)](bool approved) mutable {
        if (!safeThis)
            return;
        safeThis->m_closeBeforeUnloadInFlight = false;
        safeThis->restoreVisibilityAfterCloseCheck();
        if (cb)
            cb(approved);
    });
}

void RavelWebViewItem::restoreVisibilityAfterCloseCheck()
{
    if (!m_visibilityBoostedForCloseCheck)
        return;
    m_visibilityBoostedForCloseCheck = false;
    if (m_pageView && !isVisible() && !m_pipHosted && !m_agentLive)
        m_pageView->set_system_visibility_state(Web::HTML::VisibilityState::Hidden);
}

void RavelWebViewItem::answerBeforeUnload(bool leave)
{
    auto callback = move(m_pendingBeforeUnloadCallback);
    m_pendingBeforeUnloadCallback = nullptr;
    bool const wasPending = m_beforeUnloadPending || !m_beforeUnloadSource.isEmpty();
    m_beforeUnloadPending = false;
    m_beforeUnloadSource.clear();
    m_closeBeforeUnloadInFlight = false;
    if (wasPending)
        emit beforeUnloadChanged();
    if (!leave)
        restoreVisibilityAfterCloseCheck();
    emit beforeUnloadAnswered(leave);
    if (callback)
        callback(leave);
}

void RavelWebViewItem::cancelPendingBeforeUnload(bool sendAnswer, bool answerLeave, bool notifyDismissed)
{
    auto callback = move(m_pendingBeforeUnloadCallback);
    m_pendingBeforeUnloadCallback = nullptr;
    bool const wasPending = m_beforeUnloadPending || !m_beforeUnloadSource.isEmpty();
    m_beforeUnloadPending = false;
    m_beforeUnloadSource.clear();
    m_closeBeforeUnloadInFlight = false;
    if (wasPending)
        emit beforeUnloadChanged();
    restoreVisibilityAfterCloseCheck();
    if (wasPending && notifyDismissed)
        emit beforeUnloadDismissed();
    if (sendAnswer && callback)
        callback(answerLeave);
}

void RavelWebViewItem::showSelectDropdown(u64 requestId, QVariantMap request)
{
    // A new request id is a new box; the same id again is the open box with options script changed.
    bool const refresh = m_selectDropdownRequestId == requestId;
    m_selectDropdownRequestId = requestId;
    m_selectDropdownIsDataList = request.value(QStringLiteral("kind")).toString() == QStringLiteral("datalist");
    request.insert(QStringLiteral("requestId"), QString::number(requestId));
    request.insert(QStringLiteral("refresh"), refresh);
    request.insert(QStringLiteral("serial"), ++m_selectDropdownSerial);
    m_selectDropdown = move(request);
    emit selectDropdownChanged();
}

void RavelWebViewItem::clearSelectDropdown()
{
    if (!m_selectDropdownRequestId.has_value() && m_selectDropdown.isEmpty())
        return;
    m_selectDropdownRequestId.reset();
    m_selectDropdown.clear();
    emit selectDropdownChanged();
}

void RavelWebViewItem::chooseSelectDropdownItem(int itemId)
{
    if (!m_selectDropdownRequestId.has_value())
        return;
    u64 const requestId = *m_selectDropdownRequestId;
    m_selectDropdownLastAnchor = QRectF(
        m_selectDropdown.value(QStringLiteral("x")).toDouble(),
        m_selectDropdown.value(QStringLiteral("y")).toDouble(),
        m_selectDropdown.value(QStringLiteral("width")).toDouble(),
        m_selectDropdown.value(QStringLiteral("height")).toDouble());
    // Only the press being delivered right now can be the one that closed the box. An <input list>
    // keeps its clicks: one in the input while its suggestions show moves the caret.
    if (itemId < 0 && !m_selectDropdownIsDataList) {
        m_selectDropdownJustDismissed = true;
        QTimer::singleShot(0, this, [this]() { m_selectDropdownJustDismissed = false; });
    }
    clearSelectDropdown();
    if (!m_pageView)
        return;
    Optional<u32> choice;
    if (itemId >= 0)
        choice = static_cast<u32>(itemId);
    m_pageView->select_dropdown_closed(requestId, choice);
}

void RavelWebViewItem::copyContextMenuImage()
{
    if (!m_pageView)
        return;
    m_pageView->copy_context_menu_image();
}

bool RavelWebViewItem::downloadContextUrl(QString const& rawUrl)
{
    if (!m_pageView)
        return false;
    QString normalized;
    if (!FallbackLauncher::isLaunchableHttpUrl(rawUrl, normalized))
        return false;
    auto parsed = parse_user_url(normalized);
    if (!parsed.has_value())
        return false;
    Optional<AK::String> mime;
    if (!m_lastContextImageMimeType.isEmpty())
        mime = ak_string_from_qstring(m_lastContextImageMimeType);
    // RAV-57 M6: the user asked for this download; the multiple-downloads gate lets it through.
    DownloadGuard::ExplicitDownloadScope explicitDownload(this);
    m_pageView->download_url(*parsed, WebView::ViewImplementation::PromptForPath::No, mime);
    return true;
}

void RavelWebViewItem::toggleContextMediaPlay()
{
    if (!m_pageView)
        return;
    m_pageView->do_context_menu_media_action(WebView::ContextMenuMediaAction::TogglePlay);
}

void RavelWebViewItem::toggleContextMediaMute()
{
    if (!m_pageView)
        return;
    m_pageView->do_context_menu_media_action(WebView::ContextMenuMediaAction::ToggleMute);
}

void RavelWebViewItem::triggerContextMenuForTesting(QVariantMap const& context)
{
    ++m_contextMenuRequestGeneration;
    QVariantMap normalized = context;
    if (!normalized.contains(QStringLiteral("tabId")))
        normalized.insert(QStringLiteral("tabId"), m_tabId);
    if (!normalized.contains(QStringLiteral("pageUrl")))
        normalized.insert(QStringLiteral("pageUrl"), m_url);
    if (!normalized.contains(QStringLiteral("pageTitle")))
        normalized.insert(QStringLiteral("pageTitle"), m_title);
    if (!normalized.contains(QStringLiteral("canGoBack")))
        normalized.insert(QStringLiteral("canGoBack"), m_canGoBack);
    if (!normalized.contains(QStringLiteral("canGoForward")))
        normalized.insert(QStringLiteral("canGoForward"), m_canGoForward);
    if (!normalized.contains(QStringLiteral("scopes")))
        normalized.insert(QStringLiteral("scopes"), QStringList({ QStringLiteral("page") }));
    m_lastContextSelectedText = normalized.value(QStringLiteral("selectedText")).toString();
    m_lastContextImageMimeType = normalized.value(QStringLiteral("imageMimeType")).toString();
    emit contextMenuRequested(normalized);
}

QStringList RavelWebViewItem::buildFilePickerNameFilters(Web::HTML::FileFilter const& acceptedFileTypes)
{
    QStringList individualFilters;
    QStringList combinedGlobs;
    QMimeDatabase mimeDb;

    auto appendGlobs = [&](QStringList const& globs) {
        for (QString const& g : globs) {
            if (!g.isEmpty() && !combinedGlobs.contains(g))
                combinedGlobs.append(g);
        }
    };

    for (auto const& filter : acceptedFileTypes.filters) {
        filter.visit(
            [&](Web::HTML::FileFilter::FileType fileType) {
                switch (fileType) {
                case Web::HTML::FileFilter::FileType::Audio: {
                    QStringList const globs = {
                        QStringLiteral("*.mp3"), QStringLiteral("*.wav"), QStringLiteral("*.ogg"),
                        QStringLiteral("*.flac"), QStringLiteral("*.m4a"), QStringLiteral("*.aac"),
                        QStringLiteral("*.opus"), QStringLiteral("*.webm")
                    };
                    appendGlobs(globs);
                    individualFilters.append(QStringLiteral("Audio Files (%1)").arg(globs.join(QLatin1Char(' '))));
                    break;
                }
                case Web::HTML::FileFilter::FileType::Image: {
                    QStringList const globs = {
                        QStringLiteral("*.png"), QStringLiteral("*.jpg"), QStringLiteral("*.jpeg"),
                        QStringLiteral("*.gif"), QStringLiteral("*.webp"), QStringLiteral("*.svg"),
                        QStringLiteral("*.bmp"), QStringLiteral("*.avif"), QStringLiteral("*.ico")
                    };
                    appendGlobs(globs);
                    individualFilters.append(QStringLiteral("Image Files (%1)").arg(globs.join(QLatin1Char(' '))));
                    break;
                }
                case Web::HTML::FileFilter::FileType::Video: {
                    QStringList const globs = {
                        QStringLiteral("*.mp4"), QStringLiteral("*.webm"), QStringLiteral("*.mkv"),
                        QStringLiteral("*.mov"), QStringLiteral("*.avi"), QStringLiteral("*.ogv"),
                        QStringLiteral("*.m4v")
                    };
                    appendGlobs(globs);
                    individualFilters.append(QStringLiteral("Video Files (%1)").arg(globs.join(QLatin1Char(' '))));
                    break;
                }
                }
            },
            [&](Web::HTML::FileFilter::MimeType const& mime) {
                QString const mimeName = qstring_from_ak_string(mime.value.to_utf8()).trimmed();
                QMimeType const mt = mimeDb.mimeTypeForName(mimeName);
                if (mt.isValid()) {
                    appendGlobs(mt.globPatterns());
                    if (!mt.filterString().isEmpty())
                        individualFilters.append(mt.filterString());
                }
            },
            [&](Web::HTML::FileFilter::Extension const& ext) {
                QString cleaned = qstring_from_ak_string(ext.value.to_utf8()).trimmed();
                while (cleaned.startsWith(QLatin1Char('.')))
                    cleaned.remove(0, 1);
                if (!cleaned.isEmpty() && !cleaned.contains(QLatin1Char('*')) && !cleaned.contains(QLatin1Char(' '))) {
                    QString const glob = QStringLiteral("*.%1").arg(cleaned);
                    appendGlobs({ glob });
                    individualFilters.append(QStringLiteral("%1 Files (%2)").arg(cleaned.toUpper(), glob));
                }
            });
    }

    individualFilters.removeDuplicates();
    QStringList result;
    if (individualFilters.size() > 1 && !combinedGlobs.isEmpty())
        result.append(QStringLiteral("Supported files (%1)").arg(combinedGlobs.join(QLatin1Char(' '))));
    result.append(individualFilters);
    result.append(QStringLiteral("All files (*)"));
    result.removeDuplicates();
    return result;
}

void RavelWebViewItem::setFilePickerOverrideForTesting(QStringList const& paths)
{
    m_filePickerOverrideForTesting = paths;
}

void RavelWebViewItem::clearFilePickerOverrideForTesting()
{
    m_filePickerOverrideForTesting.reset();
}

quint64 RavelWebViewItem::armAgentFilePicker(
    QVector<ApprovedUploadFile> const& approvedFiles,
    quint64 expectedNavGen,
    QString const& expectedHost,
    int timeoutMs,
    std::function<void(ArmedFilePickerResult const&)> onConsumed,
    std::function<void(AgentFilePickerDisarmReason)> onDisarmed)
{
    disarmAgentFilePicker(0, AgentFilePickerDisarmReason::Cancelled);
    quint64 const token = m_nextAgentFilePickerToken++;
    if (m_nextAgentFilePickerToken == 0)
        m_nextAgentFilePickerToken = 1;
    ArmedAgentFilePicker armed;
    armed.token = token;
    armed.files = approvedFiles;
    armed.expectedNavGen = expectedNavGen;
    armed.expectedHost = expectedHost.trimmed().toLower();
    armed.onConsumed = std::move(onConsumed);
    armed.onDisarmed = std::move(onDisarmed);
    m_armedAgentFilePicker = std::move(armed);
    m_armedAgentFilePickerTimer.start(std::clamp(timeoutMs, 100, 15000));
    return token;
}

void RavelWebViewItem::disarmAgentFilePicker(quint64 token, AgentFilePickerDisarmReason reason)
{
    if (!m_armedAgentFilePicker.has_value())
        return;
    if (token != 0 && m_armedAgentFilePicker->token != token)
        return;
    auto onDisarmed = std::move(m_armedAgentFilePicker->onDisarmed);
    m_armedAgentFilePickerTimer.stop();
    m_armedAgentFilePicker.reset();
    if (reason != AgentFilePickerDisarmReason::Cancelled && onDisarmed)
        onDisarmed(reason);
}

void RavelWebViewItem::sendAgentPointerClickCss(qreal cssX, qreal cssY)
{
    if (!m_pageView)
        return;
    m_lastLinkGestureTimer.invalidate(); // what follows isn't the person's doing
    double const dpr = m_pageView->device_pixel_ratio() > 0.0 ? m_pageView->device_pixel_ratio() : 1.0;
    double const zoom = m_zoomLevel > 0.0 ? m_zoomLevel : 1.0;
    double const scale = dpr * zoom;
    Web::DevicePixelPoint const pos {
        static_cast<int>(std::lround(cssX * scale)),
        static_cast<int>(std::lround(cssY * scale)),
    };
    auto const webButton = to_web_mouse_button(Qt::LeftButton);
    auto const webModifiers = to_web_modifiers(Qt::NoModifier);
    // Omit a preceding MouseMove so a hostile page mousemove listener cannot slide a
    // cross-origin iframe under the target between move and press.
    m_pageView->enqueue_input_event(Web::MouseEvent {
        Web::MouseEvent::Type::MouseDown,
        pos,
        pos,
        webButton,
        webButton,
        webModifiers,
        0,
        0,
        0,
        0,
        Web::WheelDeltaPrecision::Discrete,
        Web::ScrollGesturePhase::None,
        1,
        nullptr,
    });
    m_pageView->enqueue_input_event(Web::MouseEvent {
        Web::MouseEvent::Type::MouseUp,
        pos,
        pos,
        webButton,
        Web::UIEvents::MouseButton::None,
        webModifiers,
        0,
        0,
        0,
        0,
        Web::WheelDeltaPrecision::Discrete,
        Web::ScrollGesturePhase::None,
        1,
        nullptr,
    });
}

void RavelWebViewItem::closeActiveFileDialog()
{
    if (!m_activeFileDialog)
        return;
    QFileDialog* dlg = m_activeFileDialog.data();
    m_activeFileDialog = nullptr;
    dlg->close();
    dlg->deleteLater();
}

void RavelWebViewItem::extractReadabilityPayload(
    QJSValue callback,
    qreal contextX,
    qreal contextY,
    bool includeEmbedded)
{
    if (!callback.isCallable())
        return;
    auto jsCb = std::make_shared<QJSValue>(std::move(callback));
    QPointer<RavelWebViewItem> self(this);
    extractReadabilityPayload(
        [self, jsCb](QVariantMap const& data) {
            QJSValue fn = std::move(*jsCb);
            *jsCb = QJSValue();
            if (!self || !fn.isCallable())
                return;
            if (auto* engine = qjsEngine(self)) {
                QJSValue arg = engine->toScriptValue(data);
                fn.call(QJSValueList { arg });
            }
        },
        contextX,
        contextY,
        250,
        includeEmbedded);
}

void RavelWebViewItem::extractReadabilityPayload(
    std::function<void(QVariantMap)> callback,
    qreal contextX,
    qreal contextY,
    int timeoutMs,
    bool includeEmbedded)
{
    if (!callback)
        return;

    QVariantMap fallback;
    fallback.insert(QStringLiteral("selection_text"), m_lastContextSelectedText);
    fallback.insert(QStringLiteral("selection_markdown"), m_lastContextSelectedText);
    fallback.insert(QStringLiteral("page_markdown"), QString());
    fallback.insert(QStringLiteral("link_text"), QString());

    if (!m_pageView || m_url.isEmpty()) {
        callback(fallback);
        return;
    }

    auto completed = std::make_shared<bool>(false);
    auto cb = std::make_shared<std::function<void(QVariantMap)>>(std::move(callback));
    int const clampedTimeout = std::clamp(timeoutMs, 50, 1000);

    auto* timeoutTimer = new QTimer(this);
    timeoutTimer->setSingleShot(true);
    QPointer<QTimer> safeTimer(timeoutTimer);

    auto settle = [completed, cb, safeTimer](QVariantMap const& data) {
        if (*completed)
            return;
        *completed = true;
        if (safeTimer) {
            safeTimer->stop();
            safeTimer->deleteLater();
        }
        auto fn = std::move(*cb);
        *cb = nullptr;
        if (fn)
            fn(data);
    };

    connect(timeoutTimer, &QTimer::timeout, this, [settle, fallback]() {
        settle(fallback);
    });
    timeoutTimer->start(clampedTimeout);

    double const zoom = (m_pageView && m_pageView->zoom_level() > 0.0) ? m_pageView->zoom_level() : 1.0;
    QPoint const cssPt = mapLogicalItemPointToCss(contextX, contextY, zoom);
    int const cssX = cssPt.x();
    int const cssY = cssPt.y();

    auto computeWebOrigin = [](QString const& rawUrl) -> QString {
        QUrl const u(rawUrl.trimmed(), QUrl::TolerantMode);
        if (!u.isValid() || u.isRelative())
            return {};
        QString const scheme = u.scheme().toLower();
        if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
            return {};
        QString host = u.host(QUrl::FullyEncoded).trimmed().toLower();
        if (host.isEmpty())
            return {};
        if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('[')))
            host = QLatin1Char('[') + host + QLatin1Char(']');
        int const port = u.port(-1);
        bool const isDefaultPort = (port == -1)
            || (scheme == QStringLiteral("http") && port == 80)
            || (scheme == QStringLiteral("https") && port == 443);
        if (isDefaultPort)
            return scheme + QStringLiteral("://") + host;
        return scheme + QStringLiteral("://") + host + QLatin1Char(':') + QString::number(port);
    };

    QString const pageUrlSnapshot = m_url;
    quint64 const navGenSnapshot = m_navigationGeneration;
    QString const expectedOrigin = computeWebOrigin(pageUrlSnapshot);
    bool const shouldExtractEmbedded = includeEmbedded
        && EmbeddedMetadata::isHttpPageUrl(pageUrlSnapshot)
        && !expectedOrigin.isEmpty();
    QString const embeddedExpr = shouldExtractEmbedded
        ? EmbeddedMetadata::buildExtractExpression(/*includeCaptionTracks=*/false)
        : QStringLiteral("null");
    QString const expectedOriginJson = QString::fromUtf8(
        QJsonDocument(QJsonArray { expectedOrigin }).toJson(QJsonDocument::Compact));

    QString const script = QStringLiteral(
        "(() => {"
        "  try {"
        "    const SKIP = new Set(['SCRIPT','STYLE','NOSCRIPT','SVG','TEMPLATE','IFRAME','OBJECT','EMBED','NAV','FOOTER','ASIDE']);"
        "    const MAX = 65536;"
        "    const toMd = (node, budget) => {"
        "      if (!node || budget.len >= MAX) return '';"
        "      if (node.nodeType === 3) {"
        "        const t = String(node.nodeValue || '').replace(/\\s+/g, ' ');"
        "        budget.len += t.length;"
        "        return t;"
        "      }"
        "      if (node.nodeType !== 1) return '';"
        "      const tag = (node.tagName || '').toUpperCase();"
        "      if (SKIP.has(tag)) return '';"
        "      if (tag === 'BR') return '\\n';"
        "      if (tag === 'HR') return '\\n---\\n';"
        "      let inner = '';"
        "      for (let c = node.firstChild; c && budget.len < MAX; c = c.nextSibling) {"
        "        inner += toMd(c, budget);"
        "      }"
        "      const trimmed = inner.trim();"
        "      if (!trimmed) return '';"
        "      if (tag === 'H1') return '\\n# ' + trimmed + '\\n\\n';"
        "      if (tag === 'H2') return '\\n## ' + trimmed + '\\n\\n';"
        "      if (tag === 'H3') return '\\n### ' + trimmed + '\\n\\n';"
        "      if (tag === 'H4') return '\\n#### ' + trimmed + '\\n\\n';"
        "      if (tag === 'H5') return '\\n##### ' + trimmed + '\\n\\n';"
        "      if (tag === 'H6') return '\\n###### ' + trimmed + '\\n\\n';"
        "      if (tag === 'P' || tag === 'DIV' || tag === 'SECTION' || tag === 'ARTICLE') return trimmed + '\\n\\n';"
        "      if (tag === 'LI') return '- ' + trimmed + '\\n';"
        "      if (tag === 'UL' || tag === 'OL') return '\\n' + inner.trim() + '\\n\\n';"
        "      if (tag === 'BLOCKQUOTE') return '\\n> ' + trimmed.replace(/\\n/g, '\\n> ') + '\\n\\n';"
        "      if (tag === 'PRE') return '\\n```\\n' + String(node.textContent || '').trim() + '\\n```\\n\\n';"
        "      if (tag === 'CODE') return '`' + trimmed + '`';"
        "      if (tag === 'STRONG' || tag === 'B') return '**' + trimmed + '**';"
        "      if (tag === 'EM' || tag === 'I') return '*' + trimmed + '*';"
        "      if (tag === 'A') {"
        "        const href = String(node.href || '');"
        "        if (href.startsWith('http://') || href.startsWith('https://')) return '[' + trimmed + '](' + href + ')';"
        "        return trimmed;"
        "      }"
        "      return inner;"
        "    };"
        "    const normMd = (s) => String(s || '').replace(/\\n{3,}/g, '\\n\\n').trim().slice(0, MAX);"
        "    let selText = '';"
        "    let selMd = '';"
        "    const sel = window.getSelection ? window.getSelection() : null;"
        "    if (sel && sel.rangeCount > 0) {"
        "      selText = String(sel.toString() || '').trim();"
        "      if (selText.length > 0) {"
        "        const box = document.createElement('div');"
        "        box.appendChild(sel.getRangeAt(0).cloneContents());"
        "        selMd = normMd(toMd(box, { len: 0 })) || selText;"
        "      }"
        "    }"
        "    const root = document.querySelector('article') || document.querySelector('main') || document.body;"
        "    const pageMd = root ? normMd(toMd(root, { len: 0 })) : '';"
        "    let linkText = '';"
        "    const cx = %1, cy = %2;"
        "    if (cx >= 0 && cy >= 0 && document.elementFromPoint) {"
        "      const hit = document.elementFromPoint(cx, cy);"
        "      const anchor = hit && hit.closest ? hit.closest('a[href]') : null;"
        "      if (anchor) linkText = String(anchor.textContent || '').replace(/\\s+/g, ' ').trim().slice(0, 240);"
        "    }"
        "    const EXPECTED_ORIGIN = (%4)[0];"
        "    let embedded = null;"
        "    try {"
        "      if (typeof location === 'object' && location && location.origin === EXPECTED_ORIGIN) {"
        "        embedded = %3;"
        "      }"
        "    } catch (_) { embedded = null; }"
        "    return JSON.stringify({ selection_text: selText, selection_markdown: selMd, page_markdown: pageMd, link_text: linkText, embedded });"
        "  } catch (_) {"
        "    return JSON.stringify({ selection_text: '', selection_markdown: '', page_markdown: '', link_text: '', embedded: null });"
        "  }"
        "})()")
                               .arg(QString::number(cssX), QString::number(cssY), embeddedExpr, expectedOriginJson);

    QPointer<RavelWebViewItem> safeSelf(this);
    evaluateJavaScript(script, [safeSelf, completed, settle, fallback, shouldExtractEmbedded, pageUrlSnapshot, navGenSnapshot, expectedOrigin, computeWebOrigin](QString const& rawResult) {
        if (*completed)
            return;

        QVariantMap out = fallback;
        QJsonParseError err {};
        QJsonDocument const doc = QJsonDocument::fromJson(rawResult.toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            QJsonObject const obj = doc.object();
            QString const selText = obj.value(QStringLiteral("selection_text")).toString();
            QString const selMd = obj.value(QStringLiteral("selection_markdown")).toString();
            QString const pageMd = obj.value(QStringLiteral("page_markdown")).toString();
            QString const linkText = obj.value(QStringLiteral("link_text")).toString();
            if (!selText.isEmpty())
                out.insert(QStringLiteral("selection_text"), selText);
            if (!selMd.isEmpty())
                out.insert(QStringLiteral("selection_markdown"), selMd);
            else if (!selText.isEmpty())
                out.insert(QStringLiteral("selection_markdown"), selText);
            out.insert(QStringLiteral("page_markdown"), pageMd);
            if (!linkText.isEmpty())
                out.insert(QStringLiteral("link_text"), linkText);
            if (shouldExtractEmbedded
                && safeSelf
                && safeSelf->m_navigationGeneration == navGenSnapshot
                && computeWebOrigin(safeSelf->m_url) == expectedOrigin
                && obj.value(QStringLiteral("embedded")).isObject()) {
                QJsonObject const cleanEmbedded = EmbeddedMetadata::sanitize(
                    obj.value(QStringLiteral("embedded")).toObject(),
                    pageUrlSnapshot,
                    EmbeddedMetadata::kMaxEmbeddedBytes,
                    /*allowCaptionTracks=*/false);
                if (!cleanEmbedded.isEmpty())
                    out.insert(QStringLiteral("embedded"), cleanEmbedded.toVariantMap());
            }
        }
        settle(out);
    });
}

void RavelWebViewItem::extractReaderArticle(
    std::function<void(QString rawJson, quint64 navGen, QString url)> callback)
{
    if (!callback)
        return;

    QString const pageUrlSnapshot = m_url;
    quint64 const navGenSnapshot = m_navigationGeneration;
    if (!m_pageView || !ReaderExtractor::isEligibleUrl(pageUrlSnapshot)) {
        callback(QString(), navGenSnapshot, pageUrlSnapshot);
        return;
    }

    auto computeWebOrigin = [](QString const& rawUrl) -> QString {
        QUrl const u(rawUrl.trimmed(), QUrl::TolerantMode);
        if (!u.isValid() || u.isRelative())
            return {};
        QString const scheme = u.scheme().toLower();
        if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
            return {};
        QString host = u.host(QUrl::FullyEncoded).trimmed().toLower();
        if (host.isEmpty())
            return {};
        if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('[')))
            host = QLatin1Char('[') + host + QLatin1Char(']');
        int const port = u.port(-1);
        bool const isDefaultPort = (port == -1)
            || (scheme == QStringLiteral("http") && port == 80)
            || (scheme == QStringLiteral("https") && port == 443);
        if (isDefaultPort)
            return scheme + QStringLiteral("://") + host;
        return scheme + QStringLiteral("://") + host + QLatin1Char(':') + QString::number(port);
    };

    QString const expectedOrigin = computeWebOrigin(pageUrlSnapshot);
    if (expectedOrigin.isEmpty()) {
        callback(QString(), navGenSnapshot, pageUrlSnapshot);
        return;
    }

    QString const script = ReaderExtractor::buildExtractScript(expectedOrigin);
    evaluateJavaScript(script, [callback = std::move(callback), navGenSnapshot, pageUrlSnapshot](QString const& raw) {
        callback(raw, navGenSnapshot, pageUrlSnapshot);
    });
}

void RavelWebViewItem::syncSystemFocus()
{
    if (!m_pageView)
        return;
    bool const winActive = !window() || window()->isActive();
    m_pageView->set_has_system_focus(hasActiveFocus() && winActive);
}

void RavelWebViewItem::applyColorScheme(bool dark)
{
    auto const scheme = dark
        ? Web::CSS::PreferredColorScheme::Dark
        : Web::CSS::PreferredColorScheme::Light;
    QColor const accentColor = RavelConfig::instance() ? RavelConfig::instance()->accent() : QColor();

    if (WebView::Application::is_initialized()) {
        RavelWebApplication::the().set_preferred_color_scheme(scheme);
        if (auto* cfg = RavelConfig::instance())
            RavelWebApplication::the().sync_preferred_motion(cfg->reducesMotion());
    }

    if (m_hasAppliedColorScheme && m_lastAppliedDarkMode == dark && m_lastAppliedAccent == accentColor)
        return;
    m_lastAppliedDarkMode = dark;
    m_lastAppliedAccent = accentColor;
    m_hasAppliedColorScheme = true;

    if (!m_pageView)
        return;

    if (auto theme_or_error = RavelWebApplication::load_system_theme(dark, accentColor); !theme_or_error.is_error())
        m_pageView->set_system_theme(theme_or_error.release_value());
    m_pageView->set_preferred_color_scheme(scheme);
    m_pageView->update_interface_color_scheme();
}

void RavelWebViewItem::runJavaScript(QString const& script)
{
    if (!m_pageView || script.isEmpty())
        return;
    auto const utf8 = ak_byte_string_from_qstring(script);
    auto akScript = AK::String::from_utf8(utf8.view());
    if (akScript.is_error())
        return;
    m_pageView->run_javascript(akScript.release_value());
}

void RavelWebViewItem::evaluateJavaScript(
    QString const& script,
    std::function<void(QString const&)> callback,
    int timeoutMs)
{
    if (!m_pageView || script.isEmpty()) {
        if (callback)
            callback(QString());
        return;
    }
    if (m_jsEvalQueue.size() >= 8) {
        if (callback)
            callback(QString());
        return;
    }
    m_jsEvalQueue.push_back(PendingJsEvaluation {
        .generation = m_jsEvalGeneration,
        .timeoutMs = std::clamp(timeoutMs, 200, 30000),
        .script = script,
        .callback = std::move(callback),
    });
    if (!m_jsEvalInFlight)
        dispatchNextJsEvaluation();
}

void RavelWebViewItem::dispatchNextJsEvaluation()
{
    if (m_jsEvalInFlight || m_jsEvalQueue.empty())
        return;
    if (!m_pageView) {
        cancelPendingJsEvaluations();
        return;
    }
    auto& next = m_jsEvalQueue.front();
    quint64 const reqId = m_nextJsEvalId++;
    next.requestId = reqId;
    QString trimmed = next.script.trimmed();
    while (trimmed.endsWith(QLatin1Char(';')))
        trimmed.chop(1);
    QString const reqIdStr = QString::number(reqId);
    QString const wrapped = QStringLiteral("(() => { try { const __rv = (")
        + trimmed
        + QStringLiteral("); return \"\\u001eRAVEL_EVAL:")
        + reqIdStr
        + QStringLiteral(":\" + (typeof __rv === \"string\" ? __rv : \"\"); } catch (_) { return \"\\u001eRAVEL_EVAL:")
        + reqIdStr
        + QStringLiteral(":\"; } })()");
    auto const utf8 = ak_byte_string_from_qstring(wrapped);
    auto akScript = AK::String::from_utf8(utf8.view());
    if (akScript.is_error()) {
        auto bad = std::move(m_jsEvalQueue.front());
        m_jsEvalQueue.pop_front();
        if (bad.callback)
            bad.callback(QString());
        dispatchNextJsEvaluation();
        return;
    }
    m_jsEvalInFlight = true;
    m_jsEvalInFlightId = reqId;
    m_jsEvalTimeoutTimer.start(std::clamp(next.timeoutMs, 200, 30000));
    m_pageView->js_console_input(akScript.release_value());
}

void RavelWebViewItem::cancelPendingJsEvaluations()
{
    ++m_jsEvalGeneration;
    m_jsEvalTimeoutTimer.stop();
    m_jsEvalInFlight = false;
    m_jsEvalInFlightId = 0;
    auto cancelled = std::move(m_jsEvalQueue);
    m_jsEvalQueue.clear();
    for (auto& pending : cancelled) {
        if (pending.callback)
            pending.callback(QString());
    }
}

QString RavelWebViewItem::normalizedOriginKey(QString const& rawUrl)
{
    QUrl const u(rawUrl.trimmed(), QUrl::StrictMode);
    if (!u.isValid() || u.scheme().isEmpty() || u.host().isEmpty())
        return {};
    QString const scheme = u.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https"))
        return {};
    int const port = u.port(scheme == QStringLiteral("https") ? 443 : 80);
    return QStringLiteral("%1://%2:%3").arg(scheme, u.host().toLower()).arg(port);
}

QString RavelWebViewItem::faviconSiteKey(QString const& rawUrl)
{
    QString const trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return {};
    QUrl const u(trimmed, QUrl::TolerantMode);
    if (!u.isValid() || u.scheme().isEmpty())
        return {};
    QString const scheme = u.scheme().toLower();
    if (scheme == QStringLiteral("http") || scheme == QStringLiteral("https")) {
        QString host = u.host(QUrl::FullyEncoded).trimmed().toLower();
        while (host.endsWith(QLatin1Char('.')))
            host.chop(1);
        if (host.startsWith(QStringLiteral("www.")) && host.indexOf(QLatin1Char('.'), 4) >= 0)
            host = host.mid(4);
        if (host.isEmpty())
            return {};
        if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('[')))
            host = QLatin1Char('[') + host + QLatin1Char(']');
        int const explicitPort = u.port(-1);
        int const defaultPort = (scheme == QStringLiteral("https")) ? 443 : 80;
        if (explicitPort < 0 || explicitPort == defaultPort)
            return QStringLiteral("web://") + host;
        return QStringLiteral("web://%1:%2").arg(host).arg(explicitPort);
    }
    if (scheme == QStringLiteral("file"))
        return QStringLiteral("file://") + u.path();
    if (scheme == QStringLiteral("ravel"))
        return QStringLiteral("ravel://") + u.host().toLower();
    return {};
}

bool RavelWebViewItem::isSameSiteForFavicon(QString const& urlA, QString const& urlB)
{
    QString const a = urlA.trimmed();
    QString const b = urlB.trimmed();
    if (a.isEmpty() || b.isEmpty())
        return false;
    QString const keyA = faviconSiteKey(a);
    QString const keyB = faviconSiteKey(b);
    if (!keyA.isEmpty() || !keyB.isEmpty())
        return !keyA.isEmpty() && keyA == keyB;
    auto stripFrag = [](QString const& s) -> QString {
        qsizetype const hash = s.indexOf(QLatin1Char('#'));
        return hash >= 0 ? s.left(hash) : s;
    };
    return stripFrag(a) == stripFrag(b);
}

void RavelWebViewItem::enableConsoleCapture()
{
    m_consoleCaptureAllowed = true;
    if (!m_pageView || m_consoleCaptureActive)
        return;
    m_pageView->start_sending_console_output(true, true);
    m_consoleCaptureActive = true;
}

void RavelWebViewItem::setConsoleCaptureAllowed(bool allowed)
{
    m_consoleCaptureAllowed = allowed;
    if (!allowed) {
        m_consoleEntries.clear();
        m_lastConsoleOrigin.clear();
        if (m_pageView && m_consoleCaptureActive) {
            m_pageView->start_sending_console_output(false, false);
            m_consoleCaptureActive = false;
        }
    } else if (m_pageView && !m_consoleCaptureActive) {
        m_pageView->start_sending_console_output(true, true);
        m_consoleCaptureActive = true;
    }
}

void RavelWebViewItem::setConsoleOriginValidator(std::function<bool(QString const& url)> validator)
{
    m_consoleOriginValidator = std::move(validator);
}

QJsonArray RavelWebViewItem::consoleMessages() const
{
    QJsonArray out;
    if (!m_consoleCaptureAllowed || m_url.isEmpty())
        return out;
    QString const curOrigin = normalizedOriginKey(m_url);
    if (curOrigin.isEmpty())
        return out;
    for (auto const& e : m_consoleEntries) {
        if (e.origin != curOrigin)
            continue;
        QJsonObject obj;
        obj.insert(QStringLiteral("level"), e.level);
        // RAV-42 §4.2: Strip control, zero-width, bidi, and Unicode tag characters; cap at 500 chars.
        QString cleanText;
        cleanText.reserve(std::min<qsizetype>(e.text.size(), 500));
        qsizetype const n = e.text.size();
        for (qsizetype i = 0; i < n && cleanText.size() < 500; ++i) {
            QChar const ch = e.text.at(i);
            ushort const u = ch.unicode();
            if (u == '\n' || u == '\r' || u == '\t') {
                cleanText.append(QLatin1Char(' '));
                continue;
            }
            if (u <= 0x1F || (u >= 0x7F && u <= 0x9F)
                || (u >= 0x200B && u <= 0x200F)
                || (u >= 0x202A && u <= 0x202E)
                || (u >= 0x2060 && u <= 0x2064)
                || (u >= 0x2066 && u <= 0x2069)
                || u == 0xFEFF) {
                continue;
            }
            if (u == 0xDB40 && i + 1 < n) {
                ushort const low = e.text.at(i + 1).unicode();
                if (low >= 0xDC00 && low <= 0xDC7F) {
                    ++i;
                    continue;
                }
            }
            cleanText.append(ch);
        }
        obj.insert(QStringLiteral("text"), cleanText.trimmed());
        obj.insert(QStringLiteral("timestamp_ms"), e.timestampMs);
        out.append(obj);
    }
    return out;
}

void RavelWebViewItem::clearConsoleMessages()
{
    m_consoleEntries.clear();
}

void RavelWebViewItem::updateWebContentPid()
{
    qint64 nextPid = 0;
    if (m_pageView) {
        pid_t const raw = m_pageView->web_content_pid();
        if (raw > 1)
            nextPid = static_cast<qint64>(raw);
    }
    if (m_webContentPid != nextPid) {
        m_webContentPid = nextPid;
        emit webContentPidChanged();
        syncHangProbeTimer();
    }
    refreshHostingPids();
}

bool RavelWebViewItem::refreshHostingPids()
{
    QList<qint64> next = collectHostingPids();
    if (next == m_hostingPids)
        return false;
    m_hostingPids = std::move(next);
    emit processSetChanged();
    return true;
}

QList<qint64> RavelWebViewItem::collectHostingPids() const
{
    QList<qint64> next;
    if (m_pageView && m_pageView->has_traversable()) {
        QSet<u64> renderers;
        m_pageView->traversable().for_each_hosting_page([&](WebView::WebContentPage& page) {
            pid_t const pid = page.client().pid();
            renderers.insert(page.client().child_id());
            if (pid > 1 && !next.contains(static_cast<qint64>(pid)))
                next.append(static_cast<qint64>(pid));
        });
        // RAV-48 soak: a renderer's media decoding process (80-100 MB) belongs to the renderer's
        // tabs too, so it sleeps and is counted with them (it shares the renderer's cgroup scope:
        // CgroupFreezer::adoptHelperProcess).
        if (WebView::Application::is_initialized()) {
            WebView::Application::process_manager().for_each_process([&](WebView::Process& process) {
                if ((process.type() != WebView::ProcessType::MediaServer && process.type() != WebView::ProcessType::VideoDecoderServer) || process.pid() <= 1)
                    return;
                auto const owner = process.owner_child_id();
                if (owner.has_value() && renderers.contains(*owner) && !next.contains(static_cast<qint64>(process.pid())))
                    next.append(static_cast<qint64>(process.pid()));
            });
        }
        std::sort(next.begin(), next.end());
    }
    if (next.isEmpty() && m_webContentPid > 1)
        next.append(m_webContentPid);
    return next;
}

bool RavelWebViewItem::showsPostResult() const
{
    if (!m_pageView || !m_pageView->has_traversable())
        return false;
    auto const& entry = m_pageView->traversable().active_session_history_entry();
    return entry && entry->document_state->resource.has<Web::HTML::POSTResource>();
}

quint32 RavelWebViewItem::discardBlockers(DiscardReason reason) const
{
    if (!m_pageView || !m_pageView->has_traversable())
        return DiscardBlocker::NotATab;
    return m_pageView->discard_bridge().blockers(reason)
        | DiscardBlocker::ravelSide(m_filesSelected, showsPostResult(), reason);
}

bool RavelWebViewItem::discardingEndsAProcess() const
{
    if (!m_pageView || !m_pageView->has_traversable())
        return false;
    return m_pageView->discard_bridge().discardingEndsAProcess();
}

void RavelWebViewItem::captureDiscardSnapshot(std::function<void(DiscardSnapshot)> callback, int timeoutMs)
{
    if (!callback)
        return;
    if (!m_pageView || m_url.isEmpty()) {
        DiscardSnapshot empty;
        empty.url = m_url;
        callback(std::move(empty));
        return;
    }

    auto completed = std::make_shared<bool>(false);
    auto cb = std::make_shared<std::function<void(DiscardSnapshot)>>(std::move(callback));
    QString const capturedUrl = m_url;
    int const clampedTimeout = std::clamp(timeoutMs, 20, 1000);

    QTimer::singleShot(clampedTimeout, this, [completed, cb, capturedUrl, clampedTimeout]() {
        if (*completed)
            return;
        *completed = true;
        std::cerr << "ravel-shell: smart resume: the page didn't answer within " << clampedTimeout << " ms\n";
        DiscardSnapshot fallback;
        fallback.url = capturedUrl;
        fallback.captureTimedOut = true;
        (*cb)(std::move(fallback));
    });

    evaluateJavaScript(DiscardSnapshot::buildCaptureScript(), [completed, cb, capturedUrl](QString const& result) {
        if (*completed)
            return;
        *completed = true;
        (*cb)(DiscardSnapshot::fromCapturedJson(result, capturedUrl));
    });
}

void RavelWebViewItem::applyDiscardMediaGuard(DiscardSnapshot const& snapshot, bool allowAutoResumePlaying)
{
    if (!m_pageView || !snapshot.valid)
        return;
    QString const script = DiscardSnapshot::buildEarlyMediaGuardScript(snapshot, allowAutoResumePlaying);
    if (!script.isEmpty())
        runJavaScript(script);
}

void RavelWebViewItem::applyDiscardSnapshot(DiscardSnapshot const& snapshot, bool allowAutoResumePlaying)
{
    if (!m_pageView || !snapshot.valid)
        return;
    runJavaScript(DiscardSnapshot::buildRestoreScript(snapshot, m_userInteractedSinceLoadStart, allowAutoResumePlaying));
}

void RavelWebViewItem::beginDiscard(
    DiscardReason reason,
    std::function<void(DiscardPreparation preparation, DiscardSnapshot snapshot)> callback,
    int timeoutMs)
{
    if (!callback)
        return;
    if (m_discardPhase != DiscardPhase::Idle) {
        // One request at a time; the earlier one ends as declined.
        declineDiscard();
    }
    m_discardCallback = std::move(callback);
    quint64 const generation = ++m_discardGeneration;
    QPointer<RavelWebViewItem> safeThis(this);

    bool const isBlankUrl = m_url.isEmpty()
        || m_url.compare(QStringLiteral("about:blank"), Qt::CaseInsensitive) == 0
        || m_url.compare(QStringLiteral("about:srcdoc"), Qt::CaseInsensitive) == 0;
    bool const hasPage = m_pageView && m_pageView->has_traversable() && !isBlankUrl;
    if (!hasPage) {
        // Nothing the user would miss: the tab unloads as it is, without asking upstream.
        m_discardPhase = DiscardPhase::Capturing;
        DiscardSnapshot nothing;
        nothing.url = m_url;
        finishDiscardRequest(DiscardPreparation::NothingToSave, std::move(nothing));
        return;
    }

    auto& bridge = m_pageView->discard_bridge();
    bridge.setOnReadyToDiscard([safeThis, generation]() {
        if (safeThis && safeThis->m_discardGeneration == generation)
            safeThis->handleUpstreamReadyToDiscard();
    });
    m_discardPhase = DiscardPhase::WaitingForUpstream;
    // Upstream may answer synchronously (no page to wait for), which moves the phase on.
    if (!bridge.requestDiscard(reason) && m_discardPhase == DiscardPhase::WaitingForUpstream) {
        m_discardPhase = DiscardPhase::Capturing;
        captureDiscardSnapshot([safeThis, generation](DiscardSnapshot snap) {
            if (safeThis && safeThis->m_discardGeneration == generation)
                safeThis->finishDiscardRequest(DiscardPreparation::NotReady, std::move(snap));
        });
        return;
    }

    // Upstream only asks while the tab stays hidden; a tab the user comes back to is never asked
    // about, so Ravel gives up after timeoutMs and keeps it.
    QTimer::singleShot(std::clamp(timeoutMs, 100, 10000), this, [safeThis, generation]() {
        if (!safeThis || safeThis->m_discardGeneration != generation
            || safeThis->m_discardPhase != DiscardPhase::WaitingForUpstream) {
            return;
        }
        if (safeThis->m_pageView)
            safeThis->m_pageView->discard_bridge().declineDiscard();
        safeThis->m_discardPhase = DiscardPhase::Capturing;
        safeThis->captureDiscardSnapshot([safeThis, generation](DiscardSnapshot snap) {
            if (safeThis && safeThis->m_discardGeneration == generation)
                safeThis->finishDiscardRequest(DiscardPreparation::NotReady, std::move(snap));
        }, kDiscardCaptureTimeoutMs);
    });
}

void RavelWebViewItem::handleUpstreamReadyToDiscard()
{
    if (m_discardPhase != DiscardPhase::WaitingForUpstream)
        return;
    m_discardPhase = DiscardPhase::Capturing;
    quint64 const generation = m_discardGeneration;
    QPointer<RavelWebViewItem> safeThis(this);
    // Called from inside upstream's did_request_discard(): the capture script (and the caller's
    // decision, which may drop this view) run on later event-loop turns.
    captureDiscardSnapshot([safeThis, generation](DiscardSnapshot snap) {
        if (safeThis && safeThis->m_discardGeneration == generation) {
            DiscardPreparation const preparation = snap.captureTimedOut ? DiscardPreparation::CaptureTimedOut : DiscardPreparation::Ready;
            safeThis->finishDiscardRequest(preparation, std::move(snap));
        }
    }, kDiscardCaptureTimeoutMs);
}

void RavelWebViewItem::finishDiscardRequest(DiscardPreparation preparation, DiscardSnapshot snapshot)
{
    if (m_discardPhase != DiscardPhase::Capturing)
        return;
    bool const upstreamSaidGo = preparation == DiscardPreparation::Ready || preparation == DiscardPreparation::CaptureTimedOut;
    bool const stillPending = upstreamSaidGo && m_pageView && m_pageView->discard_bridge().requestPending();
    // Upstream's go-ahead lapsed meanwhile (the tab was shown): it counts as never given.
    if (upstreamSaidGo && !stillPending)
        preparation = DiscardPreparation::NotReady;
    m_discardPhase = stillPending ? DiscardPhase::AwaitingDecision : DiscardPhase::Idle;
    auto callback = std::move(m_discardCallback);
    m_discardCallback = nullptr;
    if (!callback)
        return;
    // Never let the caller tear this view down from inside a LibWebView callback.
    QTimer::singleShot(0, QCoreApplication::instance(), [callback = std::move(callback), preparation, snapshot = std::move(snapshot)]() mutable {
        callback(preparation, std::move(snapshot));
    });
}

bool RavelWebViewItem::keepDiscardState(DiscardSnapshot& snapshot)
{
    if (m_discardPhase != DiscardPhase::AwaitingDecision || !m_pageView) {
        m_discardPhase = DiscardPhase::Idle;
        return false;
    }
    m_discardPhase = DiscardPhase::Idle;
    bool const refuse = std::exchange(m_refuseNextKeepStateForTesting, false);
    // A POST result is reloaded by URL, never from its history entry (which could send the form again).
    return m_pageView->discard_bridge().keepState(snapshot, /*keepHistory=*/!showsPostResult(), refuse);
}

void RavelWebViewItem::declineDiscard()
{
    ++m_discardGeneration;
    m_discardPhase = DiscardPhase::Idle;
    m_discardCallback = nullptr;
    if (m_pageView)
        m_pageView->discard_bridge().declineDiscard();
}

void RavelWebViewItem::setPendingDiscardRestore(std::shared_ptr<KeptDiscardState> kept, QString const& pageUrl, QString const& resumeUrl)
{
    m_pendingRestore = std::move(kept);
    m_pendingRestorePageUrl = m_pendingRestore ? pageUrl : QString();
    m_pendingRestoreResumeUrl = m_pendingRestore ? resumeUrl : QString();
}

void RavelWebViewItem::setMuted(bool muted)
{
    if (m_isMuted == muted)
        return;
    m_isMuted = muted;
    if (m_pageView)
        m_pageView->set_page_mute_state(muted ? Web::HTML::MuteState::Muted : Web::HTML::MuteState::Unmuted);
    emit isMutedChanged();
}

void RavelWebViewItem::handleEnterHtmlFullscreen()
{
    if (m_pageView && m_pageView->has_traversable())
        m_pageView->set_is_fullscreen(Web::ViewportIsFullscreen::Yes);
    if (m_htmlFullscreen)
        return;
    m_htmlFullscreen = true;
    emit htmlFullscreenChanged();
}

void RavelWebViewItem::handleExitHtmlFullscreenFromWeb()
{
    if (m_pageView && m_pageView->has_traversable())
        m_pageView->set_is_fullscreen(Web::ViewportIsFullscreen::No);
    if (!m_htmlFullscreen)
        return;
    m_htmlFullscreen = false;
    emit htmlFullscreenChanged();
}

void RavelWebViewItem::exitHtmlFullscreen()
{
    bool const wasFullscreen = m_htmlFullscreen;
    m_htmlFullscreen = false;
    if (m_pageView && m_pageView->has_traversable()) {
        if (wasFullscreen || m_pageView->is_fullscreen() == Web::ViewportIsFullscreen::Yes) {
            m_pageView->exit_fullscreen();
            m_pageView->set_is_fullscreen(Web::ViewportIsFullscreen::No);
        }
    }
    if (wasFullscreen)
        emit htmlFullscreenChanged();
}

void RavelWebViewItem::setHtmlFullscreenForTesting(bool fullscreen)
{
    if (fullscreen)
        handleEnterHtmlFullscreen();
    else
        handleExitHtmlFullscreenFromWeb();
}

bool RavelWebViewItem::isViewportFullscreenForTesting() const
{
    return m_pageView && m_pageView->is_fullscreen() == Web::ViewportIsFullscreen::Yes;
}

void RavelWebViewItem::sendSyntheticClickForTesting(
    qreal logicalX,
    qreal logicalY,
    Qt::MouseButton button,
    Qt::KeyboardModifiers modifiers)
{
    if (!m_pageView)
        return;
    m_lastMouseModifiers = modifiers;
    m_lastMouseButton = button;
    m_lastMouseEventTimer.start();
    if (button == Qt::LeftButton && !(modifiers & (Qt::ControlModifier | Qt::ShiftModifier)))
        m_lastLinkGestureTimer.start();
    else
        m_lastLinkGestureTimer.invalidate();
    auto const webButton = to_web_mouse_button(button);
    auto const webModifiers = to_web_modifiers(modifiers);
    m_pageView->set_has_system_focus(true);
    double const dpr = m_pageView->device_pixel_ratio();
    Web::DevicePixelPoint const pos {
        static_cast<int>(std::lround(logicalX * dpr)),
        static_cast<int>(std::lround(logicalY * dpr)),
    };
    m_pageView->enqueue_input_event(Web::MouseEvent {
        Web::MouseEvent::Type::MouseMove,
        pos,
        pos,
        Web::UIEvents::MouseButton::None,
        Web::UIEvents::MouseButton::None,
        webModifiers,
        0,
        0,
        0,
        0,
        Web::WheelDeltaPrecision::Discrete,
        Web::ScrollGesturePhase::None,
        0,
        nullptr,
    });
    m_pageView->enqueue_input_event(Web::MouseEvent {
        Web::MouseEvent::Type::MouseDown,
        pos,
        pos,
        webButton,
        webButton,
        webModifiers,
        0,
        0,
        0,
        0,
        Web::WheelDeltaPrecision::Discrete,
        Web::ScrollGesturePhase::None,
        1,
        nullptr,
    });
    m_pageView->enqueue_input_event(Web::MouseEvent {
        Web::MouseEvent::Type::MouseUp,
        pos,
        pos,
        webButton,
        Web::UIEvents::MouseButton::None,
        webModifiers,
        0,
        0,
        0,
        0,
        Web::WheelDeltaPrecision::Discrete,
        Web::ScrollGesturePhase::None,
        1,
        nullptr,
    });
}

void RavelWebViewItem::setCanGoBack(bool value)
{
    if (m_canGoBack == value)
        return;
    m_canGoBack = value;
    emit canGoBackChanged();
}

void RavelWebViewItem::setCanGoForward(bool value)
{
    if (m_canGoForward == value)
        return;
    m_canGoForward = value;
    emit canGoForwardChanged();
}

void RavelWebViewItem::dispatchViewportResize(ViewportResizeCoalescer::DispatchRequest const& request)
{
    if (!m_pageView)
        return;
    if (debug_graphics_enabled()) {
        std::cerr << "ravel-shell: dispatchViewportResize tab=" << m_tabId
                  << " size=" << request.pixelSize.width() << "x" << request.pixelSize.height()
                  << " dpr=" << request.dpr << " visible=" << (isVisible() ? 1 : 0)
                  << " heldLeases=" << (m_qtDmaBufLeaseTracker ? m_qtDmaBufLeaseTracker->all_held_stores().size() : 0)
                  << " waitingReleases=" << m_backingStoresWaitingForRelease.size() << '\n';
    }
    m_pageView->update_viewport({ request.pixelSize.width(), request.pixelSize.height() }, request.dpr);
    m_resizeWatchdogTimer.start();
}

void RavelWebViewItem::flushPendingViewportResizeAfterFrame(QSize presentedPixelSize)
{
    auto const next = m_resizeCoalescer.onFrameReady(presentedPixelSize);
    if (next.has_value()) {
        dispatchViewportResize(*next);
    } else if (!m_resizeCoalescer.isInFlight()) {
        m_resizeWatchdogTimer.stop();
    }
}

void RavelWebViewItem::syncViewportGeometry()
{
    if (!m_pageView)
        return;
    if (width() < 2.0 || height() < 2.0)
        return;

    double const dpr = effectiveDisplayDpr();
    int const pixel_w = std::max(1, static_cast<int>(std::lround(width() * dpr)));
    int const pixel_h = std::max(1, static_cast<int>(std::lround(height() * dpr)));

    if (m_viewportLocked) {
        m_viewportSyncDeferred = true;
        (void)m_resizeCoalescer.requestResize({ pixel_w, pixel_h }, dpr, false);
        return;
    }

    if (m_resizeThrottleActive && m_dragResizeThrottleTimer.isActive()) {
        if (m_resizeCoalescer.isInFlight())
            (void)m_resizeCoalescer.requestResize({ pixel_w, pixel_h }, dpr, false);
        return;
    }

    if (auto req = m_resizeCoalescer.requestResize({ pixel_w, pixel_h }, dpr, false)) {
        dispatchViewportResize(*req);
        if (m_resizeThrottleActive)
            m_dragResizeThrottleTimer.start();
    }
}

double RavelWebViewItem::effectiveDisplayDpr() const
{
    if (auto sim = DisplayMetadataRegistry::instance().simulated_screen_for_window(window()); sim.has_value())
        return sim->device_pixel_ratio;
    return window()
        ? DisplayMetadataRegistry::sanitize_device_pixel_ratio(window()->effectiveDevicePixelRatio())
        : 1.0;
}

bool RavelWebViewItem::isActiveForDisplaySync() const
{
    return isVisible() || m_pipHosted || m_agentLive;
}

void RavelWebViewItem::syncScreenConnections(QScreen* screen)
{
    if (m_observedScreen == screen && (!screen || m_screenRefreshRateConnection))
        return;

    if (m_screenRefreshRateConnection) {
        QObject::disconnect(m_screenRefreshRateConnection);
        m_screenRefreshRateConnection = {};
    }
    if (m_screenDpiConnection) {
        QObject::disconnect(m_screenDpiConnection);
        m_screenDpiConnection = {};
    }
    if (m_screenGeometryConnection) {
        QObject::disconnect(m_screenGeometryConnection);
        m_screenGeometryConnection = {};
    }
    if (m_screenDestroyedConnection) {
        QObject::disconnect(m_screenDestroyedConnection);
        m_screenDestroyedConnection = {};
    }

    m_observedScreen = screen;
    if (!screen)
        return;

    m_screenRefreshRateConnection = QObject::connect(screen, &QScreen::refreshRateChanged, this, [this](qreal) {
        syncDisplayMetadata();
    });
    m_screenDpiConnection = QObject::connect(screen, &QScreen::logicalDotsPerInchChanged, this, [this](qreal) {
        handleScreenScaleChanged();
    });
    m_screenGeometryConnection = QObject::connect(screen, &QScreen::geometryChanged, this, [this](QRect const&) {
        handleScreenGeometryChanged();
    });
    m_screenDestroyedConnection = QObject::connect(screen, &QObject::destroyed, this, [this]() {
        m_observedScreen = nullptr;
    });
}

void RavelWebViewItem::syncDisplayMetadata(bool force)
{
    // Sleeping/frozen/hidden tabs (and unloaded deferred views) must not receive display-metadata
    // IPC or wake up on monitor/mode changes. Their metadata is brought up to date as soon as they
    // become visible, PiP-hosted, or agent-live.
    if (!m_pageView || !isActiveForDisplaySync())
        return;

    auto const snapshot = DisplayMetadataRegistry::instance().snapshot_for_window(
        window(),
        window() ? static_cast<double>(window()->effectiveDevicePixelRatio()) : 0.0);
    if (!force
        && m_hasAppliedDisplayMetadata
        && m_appliedDisplayId == snapshot.display_id
        && m_appliedRefreshRate == snapshot.refresh_rate
        && m_appliedHdrHeadroom == snapshot.high_dynamic_range_headroom) {
        return;
    }

    m_hasAppliedDisplayMetadata = true;
    m_appliedDisplayId = snapshot.display_id;
    m_appliedRefreshRate = snapshot.refresh_rate;
    m_appliedHdrHeadroom = snapshot.high_dynamic_range_headroom;
    ++m_displayMetadataSyncCount;
    m_pageView->set_display_metadata(
        snapshot.display_id,
        snapshot.refresh_rate,
        snapshot.high_dynamic_range_headroom);
}

void RavelWebViewItem::flushDirtyScreenRects()
{
    if (!m_screenRectsDirty || !m_pageView || !isActiveForDisplaySync())
        return;
    m_screenRectsDirty = false;
    m_pageView->update_screen_rects();
}

void RavelWebViewItem::handleScreenChange(QScreen* screen)
{
    syncScreenConnections(screen);
    if (!isActiveForDisplaySync()) {
        m_screenRectsDirty = true;
        return;
    }
    syncDisplayMetadata();
    syncViewportGeometry();
    if (m_pageView) {
        m_screenRectsDirty = false;
        m_pageView->update_screen_rects();
    }
    syncHoverOverlay();
}

void RavelWebViewItem::handleScreenScaleChanged()
{
    if (!isActiveForDisplaySync()) {
        m_screenRectsDirty = true;
        return;
    }
    syncViewportGeometry();
    if (m_pageView) {
        m_screenRectsDirty = false;
        m_pageView->update_screen_rects();
    }
    syncHoverOverlay();
}

void RavelWebViewItem::handleScreenGeometryChanged()
{
    if (!isActiveForDisplaySync()) {
        m_screenRectsDirty = true;
        return;
    }
    if (m_pageView) {
        m_screenRectsDirty = false;
        m_pageView->update_screen_rects();
    }
}

void RavelWebViewItem::notifyScreenChangedForTesting()
{
    handleScreenChange(window() ? window()->screen() : nullptr);
}

void RavelWebViewItem::notifyRefreshRateChangedForTesting()
{
    syncDisplayMetadata();
}

void RavelWebViewItem::notifyScreenScaleChangedForTesting()
{
    handleScreenScaleChanged();
}

namespace {

// RAV-103: one event filter per QQuickWindow (shared by all RavelWebViewItems in that window)
// so Expose state changes stop/start hang probing without attaching N filters to the window.
class WindowExposeWatcher final : public QObject {
public:
    explicit WindowExposeWatcher(QQuickWindow* win)
        : QObject(win)
        , m_window(win)
    {
        if (win)
            win->installEventFilter(this);
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (watched == m_window && event && event->type() == QEvent::Expose) {
            QList<QPointer<RavelWebViewItem>> targets;
            for (auto* view : RavelWebViewRegistry::instance()->views()) {
                if (view && view->window() == m_window
                    && (view->isVisible() || view->pipHosted() || view->hangProbeTimerActiveForTesting())) {
                    targets.append(view);
                }
            }
            for (auto const& view : targets) {
                if (view)
                    view->syncHangProbeFromWindowExpose();
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    QQuickWindow* m_window { nullptr };
};

void ensureWindowExposeWatcherInstalled(QQuickWindow* win)
{
    if (!win)
        return;
    static char const* kPropName = "_ravelWindowExposeWatcherInstalled";
    if (win->property(kPropName).toBool())
        return;
    win->setProperty(kPropName, true);
    new WindowExposeWatcher(win);
}

}

void RavelWebViewItem::syncWindowConnections(QQuickWindow* win)
{
    if (m_screenChangedConnection) {
        QObject::disconnect(m_screenChangedConnection);
        m_screenChangedConnection = {};
    }
    if (m_windowVisibleConnection) {
        QObject::disconnect(m_windowVisibleConnection);
        m_windowVisibleConnection = {};
    }
    if (m_windowVisibilityConnection) {
        QObject::disconnect(m_windowVisibilityConnection);
        m_windowVisibilityConnection = {};
    }
    if (m_windowActiveConnection) {
        QObject::disconnect(m_windowActiveConnection);
        m_windowActiveConnection = {};
    }
    if (m_beforeSynchronizingConnection) {
        QObject::disconnect(m_beforeSynchronizingConnection);
        m_beforeSynchronizingConnection = {};
    }
    if (m_afterRenderingConnection) {
        QObject::disconnect(m_afterRenderingConnection);
        m_afterRenderingConnection = {};
    }
    if (m_renderFrameSwappedConnection) {
        QObject::disconnect(m_renderFrameSwappedConnection);
        m_renderFrameSwappedConnection = {};
    }
    if (m_frameSwappedConnection) {
        QObject::disconnect(m_frameSwappedConnection);
        m_frameSwappedConnection = {};
    }

    if (m_renderState)
        m_renderState->window = win;

    syncScreenConnections(win ? win->screen() : nullptr);

    if (win) {
        if (m_pipHosted || win->objectName() == QStringLiteral("pipWindow"))
            win->setPersistentSceneGraph(false);
        m_screenChangedConnection = QObject::connect(win, &QWindow::screenChanged, this, [this](QScreen* screen) {
            handleScreenChange(screen);
        });
        // Single window-level Expose event filter shared across all views in this window.
        ensureWindowExposeWatcherInstalled(win);
        m_windowVisibilityConnection = QObject::connect(win, &QWindow::visibilityChanged, this, [this](QWindow::Visibility) {
            syncHangProbeTimer();
        });
        m_windowVisibleConnection = QObject::connect(win, &QWindow::visibleChanged, this, [this, win](bool visible) {
            if (!visible || !isVisible()) {
                m_pointerHovered = false;
                m_hasLastHoverPosition = false;
                resetHiddenCursor();
                hideWaylandPageSurface();
            } else if (m_pageView) {
                syncScreenConnections(win->screen());
                syncDisplayMetadata();
                flushDirtyScreenRects();
                syncViewportGeometry();
                presentCurrentFrame(false);
            }
            syncHangProbeTimer();
        });
        m_windowActiveConnection = QObject::connect(win, &QWindow::activeChanged, this, [this, win]() {
            if (!win->isActive()) {
                cancelPendingVimProbe(/*replayKeys=*/false);
                if (VimHintController::instance()->isActiveForView(this))
                    VimHintController::instance()->dismiss();
                m_pointerHovered = false;
                m_hasLastHoverPosition = false;
                resetHiddenCursor();
            }
            syncSystemFocus();
        });
        // Check ancestor scene-origin moves (e.g. animated sidebars or split panes) during
        // scene-graph sync even when RavelWebViewItem itself is not dirtied, keeping both
        // the page and hover-overlay Wayland subsurfaces aligned cleanly.
        m_beforeSynchronizingConnection = QObject::connect(
            win,
            &QQuickWindow::beforeSynchronizing,
            this,
            [this]() {
                if (!m_waylandDmaBufActive.load(std::memory_order_acquire))
                    return;
                QPointF const sceneOrigin = mapToScene(QPointF(0.0, 0.0));
                QPoint const roundedSceneOrigin(
                    static_cast<int>(std::lround(sceneOrigin.x())),
                    static_cast<int>(std::lround(sceneOrigin.y())));
                if (roundedSceneOrigin == m_lastSyncedSceneOrigin)
                    return;
                if (m_sceneOriginResyncPending.exchange(true, std::memory_order_acq_rel))
                    return;
                QMetaObject::invokeMethod(
                    this,
                    [this]() {
                        m_sceneOriginResyncPending.store(false, std::memory_order_release);
                        if (m_pageSurface && m_pageSurface->is_showing()) {
                            presentCurrentFrame(false);
                            syncHoverOverlay();
                        }
                    },
                    Qt::QueuedConnection);
            },
            Qt::DirectConnection);
        auto pollQtDmaBufFences = [state = m_renderState](bool isFrameSwapped) {
            if (!state || !state->alive.load(std::memory_order_acquire))
                return;
            std::shared_ptr<DmaBufTextureImporter> importer;
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                importer = state->importer.lock();
            }
            if (!importer || !QOpenGLContext::currentContext())
                return;

            if (importer->has_in_flight_releases()) {
                // Always poll non-blockingly (0 ns timeout); flush on frameSwapped and retry on
                // the next frame via window->update() if any fence is still in flight.
                auto completed = importer->poll_completed_releases(/*flush_commands=*/isFrameSwapped);
                bool const stillPending = isFrameSwapped && importer->has_in_flight_releases();
#ifdef RAVEL_SCROLL_BENCH
                std::cerr << "SCROLL_TRACE poll_fence " << std::fixed << std::setprecision(3) << scroll_bench_trace_ms()
                          << " swapped=" << (isFrameSwapped ? 1 : 0)
                          << " done=" << completed.size()
                          << " pending=" << (stillPending ? 1 : 0) << '\n';
#endif
                RavelWebViewItem::postQtDmaBufReleasesToGui(state, move(completed), stillPending);
            }

            // Record the draw fence on frameSwapped (after QRhiGles2::endFrame() has executed
            // the recorded GL command buffer for this frame, never on afterRendering).
            if (isFrameSwapped)
                importer->record_active_draw_fence();
        };

        m_afterRenderingConnection = QObject::connect(
            win,
            &QQuickWindow::afterRendering,
            this,
            [pollQtDmaBufFences]() { pollQtDmaBufFences(false); },
            Qt::DirectConnection);

        m_renderFrameSwappedConnection = QObject::connect(
            win,
            &QQuickWindow::frameSwapped,
            this,
            [pollQtDmaBufFences]() { pollQtDmaBufFences(true); },
            Qt::DirectConnection);

        // Desynchronize only after QQuickWindow::frameSwapped so the parent Wayland buffer
        // has actually committed the matching subsurface position/visibility state.
        m_frameSwappedConnection = QObject::connect(
            win,
            &QQuickWindow::frameSwapped,
            this,
            [this]() { handleParentWindowCommitted(); },
            Qt::QueuedConnection);
        if (isActiveForDisplaySync()) {
            syncDisplayMetadata();
            flushDirtyScreenRects();
        }
        syncViewportGeometry();
        if (m_pageView && isVisible())
            presentCurrentFrame(false);
        else
            hideWaylandPageSurface();
    } else {
        hideWaylandPageSurface();
    }
    syncHangProbeTimer();
}

void RavelWebViewItem::handleFrameReady()
{
#ifdef RAVEL_SCROLL_BENCH
    std::cerr << "SCROLL_TRACE frame_ready " << std::fixed << std::setprecision(3) << scroll_bench_trace_ms() << '\n';
#endif
    if (m_pageView)
        m_pageView->clear_readback_cache();
    QSize const presentedSize = presentCurrentFrame(true);
    if (debug_graphics_enabled()) {
        std::cerr << "ravel-shell: handleFrameReady tab=" << m_tabId
                  << " presented=" << presentedSize.width() << "x" << presentedSize.height()
                  << " itemSize=" << width() << "x" << height()
                  << " visible=" << (isVisible() ? 1 : 0)
                  << " inFlight=" << (m_resizeCoalescer.isInFlight() ? 1 : 0)
                  << " hasPending=" << (m_resizeCoalescer.hasPending() ? 1 : 0) << '\n';
    }
    if (presentedSize.isValid())
        flushPendingViewportResizeAfterFrame(presentedSize);
}

QSize RavelWebViewItem::presentCurrentFrame(bool hasNewContent)
{
    if (!m_pageView)
        return {};

    // Inactive background tabs must never keep a Wayland subsurface mapped or present
    // frames over the active tab.
    if (!isVisible()) {
        hideWaylandPageSurface();
        if (m_agentLive) {
            m_agentFrameDirty = true;
            releaseRetiredBackingStoresNoLongerPainted();
            emit agentFrameReady();
        }
        return {};
    }

    // Opportunistically flush any waiting backing-store releases that are no longer held by any live importer.
    for (size_t i = m_backingStoresWaitingForRelease.size(); i-- > 0;) {
        auto const& entry = m_backingStoresWaitingForRelease[i];
        bool const stillHeld = (m_qtDmaBufLeaseTracker && m_qtDmaBufLeaseTracker->holds(entry.page_id, entry.bitmap_id))
            || (m_pageSurface && m_pageSurface->holds_backing_store(entry.page_id, entry.bitmap_id));
        if (stillHeld)
            continue;
        auto taken = m_backingStoresWaitingForRelease.take(i);
        if (m_pageView && m_pageView->current_page_id() == taken.page_id) {
            m_pageView->release_backing_store_now(taken.bitmap_id);
        } else if (WebView::Application::is_initialized() && taken.compositor_context_id != 0) {
            WebView::Application::the().notify_compositor_presented_bitmap_ready_to_paint(
                Web::CompositorContextId { taken.compositor_context_id }, taken.bitmap_id);
        }
    }

    auto const displayed = m_pageView->backing_stores().displayed_frame();
    if (!displayed.has_value() || !displayed->shared_image_buffer)
        return {};

    auto const* dmabuf = displayed->shared_image_buffer->linux_dmabuf_handle();

    // Tier 1 (Primary on Wayland OpenGL/EGL): Zero-copy EGL dma-buf import into Qt Quick's
    // scene graph + SDF rounded-rectangle shader. QML overlays composite natively above.
    if (dmabuf && m_qtDmaBufEnabled && !m_qtDmaBufFailed) {
        auto* win = window();
        if (!win || !win->isVisible() || width() < 2.0 || height() < 2.0)
            return {};

        if (dmabuf->objects.is_empty() || dmabuf->planes.is_empty() || dmabuf->planes.size() > 4) {
            fallbackFromQtDmaBuf(QStringLiteral("invalid dma-buf object or plane layout"));
            return {};
        }
        bool planesValid = true;
        for (auto const& plane : dmabuf->planes) {
            if (plane.object_index >= dmabuf->objects.size()) {
                planesValid = false;
                break;
            }
        }
        if (!planesValid) {
            fallbackFromQtDmaBuf(QStringLiteral("dma-buf plane object_index out of range"));
            return {};
        }

        struct stat object_stat {};
        if (fstat(dmabuf->objects[0].fd(), &object_stat) < 0) {
            fallbackFromQtDmaBuf(QStringLiteral("fstat failed on dma-buf fd"));
            return {};
        }

        double const dpr = displayed->device_pixel_ratio > 0.0
            ? displayed->device_pixel_ratio
            : (win->effectiveDevicePixelRatio() > 0.0 ? win->effectiveDevicePixelRatio() : 1.0);
        int const bufW = dmabuf->size.width();
        int const bufH = dmabuf->size.height();
        int const frameW = std::clamp(
            displayed->size.width() > 0 ? displayed->size.width() : bufW,
            1,
            std::max(1, bufW));
        int const frameH = std::clamp(
            displayed->size.height() > 0 ? displayed->size.height() : bufH,
            1,
            std::max(1, bufH));

        hideWaylandPageSurface();

        u64 const pageId = m_pageView->current_page_id();
        i32 const bitmapId = displayed->bitmap_id.value_or(-1);
        m_pendingQtDmaBufFrame = PendingQtDmaBufFrame {
            .shared_image_buffer = displayed->shared_image_buffer,
            .page_id = pageId,
            .compositor_context_id = m_pageView->current_compositor_context_id(),
            .bitmap_id = bitmapId,
            .device = static_cast<u64>(object_stat.st_dev),
            .inode = static_cast<u64>(object_stat.st_ino),
            .buf_w = bufW,
            .buf_h = bufH,
            .frame_w = frameW,
            .frame_h = frameH,
            .drm_format = dmabuf->drm_format,
            .modifier = dmabuf->modifier,
            .dpr = dpr,
            .valid = true,
        };
        if (m_qtDmaBufLeaseTracker)
            m_qtDmaBufLeaseTracker->set_pending_store({ pageId, bitmapId });

        if (!m_frameImage.isNull()) {
            m_frameImage = {};
            m_frameDirty = false;
        }

        bool const switchedMode = m_presentationMode != QStringLiteral("qt-dmabuf");
        setPresentationMode(QStringLiteral("qt-dmabuf"));

        if (!m_hasFrame) {
            m_hasFrame = true;
            emit hasFrameChanged();
        }
        if (hasNewContent || switchedMode)
            emit framePainted(frameW, frameH);

        update();
        releaseRetiredBackingStoresNoLongerPainted();
        return QSize(frameW, frameH);
    }

    // Tier 2 (Fallback when EGL dma-buf import is unavailable or subsurface is forced):
    // Wayland zwp_linux_dmabuf_v1 wl_subsurface + wl_shm hover overlay.
    if (dmabuf && m_pageSurface && !m_waylandSurfaceFailed && !m_overlayCovered) {
        auto* win = window();
        if (!isVisible() || !win || !win->isVisible() || width() < 2.0 || height() < 2.0) {
            hideWaylandPageSurface();
            return {};
        }

        auto const importableModifiers = presentation_drm_format_modifiers();
        auto const modifier = wayland_modifier_for_layout(dmabuf->modifier, importableModifiers.span());
        if (!modifier.has_value()) {
            fallbackFromWaylandSurface("incompatible DRM format modifier");
            return {};
        }

        double const dpr = displayed->device_pixel_ratio > 0.0
            ? displayed->device_pixel_ratio
            : win->effectiveDevicePixelRatio();
        int const frameW = displayed->size.width() > 0 ? displayed->size.width() : dmabuf->size.width();
        int const frameH = displayed->size.height() > 0 ? displayed->size.height() : dmabuf->size.height();
        int const viewPxW = std::max(1, static_cast<int>(std::lround(width() * dpr)));
        int const viewPxH = std::max(1, static_cast<int>(std::lround(height() * dpr)));
        int const srcW = m_pipHosted
            ? std::min(frameW, dmabuf->size.width())
            : std::min({ frameW, dmabuf->size.width(), viewPxW });
        int const srcH = m_pipHosted
            ? std::min(frameH, dmabuf->size.height())
            : std::min({ frameH, dmabuf->size.height(), viewPxH });
        if (srcW <= 0 || srcH <= 0) {
            hideWaylandPageSurface();
            return {};
        }

        QPointF const sceneOrigin = mapToScene(QPointF(0.0, 0.0));
        QPoint const roundedSceneOrigin(
            static_cast<int>(std::lround(sceneOrigin.x())),
            static_cast<int>(std::lround(sceneOrigin.y())));
        m_lastSyncedSceneOrigin = roundedSceneOrigin;
        QMargins const frameMargins = win->frameMargins();
        QPoint const surfacePos(
            roundedSceneOrigin.x() + frameMargins.left(),
            roundedSceneOrigin.y() + frameMargins.top());
        QSize const dstSize = m_pipHosted
            ? QSize(
                std::max(1, static_cast<int>(std::lround(width()))),
                std::max(1, static_cast<int>(std::lround(height()))))
            : QSize(
                std::max(1, static_cast<int>(std::lround(srcW / dpr))),
                std::max(1, static_cast<int>(std::lround(srcH / dpr))));

        WaylandPageSurface::Frame frame {
            .shared_image_buffer = *displayed->shared_image_buffer,
            .dmabuf = *dmabuf,
            .modifier = *modifier,
            .page_id = m_pageView->current_page_id(),
            .bitmap_id = displayed->bitmap_id.value_or(-1),
            .source = QRect(0, 0, srcW, srcH),
            .position = surfacePos,
            .destination = dstSize,
            .has_new_content = hasNewContent,
        };

        if (!m_pageSurface->is_showing() || m_pageSurface->would_change_placement(frame))
            m_pageSurface->set_synchronized(true);

        m_pageSurface->forget_buffers_except(m_pageView->backing_stores().shared_image_buffers().span());

        auto const result = m_pageSurface->present(*win, frame);
        if (result == WaylandPageSurface::PresentResult::Failed) {
            fallbackFromWaylandSurface("zwp_linux_dmabuf_v1 import failed");
            return {};
        }
        if (result == WaylandPageSurface::PresentResult::Pending) {
            m_waylandPendingNewContent = m_waylandPendingNewContent || hasNewContent;
            return {};
        }

        bool const switchedMode = m_presentationMode != QStringLiteral("wayland-dmabuf");
        if (!m_frameImage.isNull()) {
            m_frameImage = {};
            m_frameDirty = false;
        }
        setPresentationMode(QStringLiteral("wayland-dmabuf"));
        syncHoverOverlay();

        if (!m_hasFrame) {
            m_hasFrame = true;
            emit hasFrameChanged();
        }
        if (hasNewContent || switchedMode)
            emit framePainted(srcW, srcH);

        if (m_pageSurface->needs_parent_commit() || switchedMode) {
            m_synchronizedCommitCount = m_pageSurface->commit_count();
            update();
            win->update();
        }
        releaseRetiredBackingStoresNoLongerPainted();
        return QSize(frameW, frameH);
    }

    // Seamless fallback to Qt Quick QSGSimpleTextureNode path (offscreen, X11, CPU frames,
    // QML overlays covering the page, or Wayland fallback).
    hideWaylandPageSurface();

    auto snapshot = m_overlayCovered
        ? m_pageView->capture_frame_for_cpu_paint()
        : m_pageView->capture_cpu_frame();
    if (!snapshot.has_value() || snapshot->image.isNull())
        return {};

    m_frameImage = snapshot->image;
    m_frameDevicePixelRatio = snapshot->device_pixel_ratio;
    m_frameDirty = true;

    setPresentationMode(QStringLiteral("qsg-texture"));

    if (!m_hasFrame) {
        m_hasFrame = true;
        emit hasFrameChanged();
    }

    emit framePainted(m_frameImage.width(), m_frameImage.height());
    update();
    releaseRetiredBackingStoresNoLongerPainted();
    return m_frameImage.size();
}

QSGNode* RavelWebViewItem::updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData*)
{
    auto* rootNode = static_cast<RavelWebViewRootNode*>(oldNode);
    if (!rootNode)
        rootNode = new RavelWebViewRootNode(m_qtDmaBufLeaseTracker, m_renderState);

    auto* win = window();
    auto const graphicsApi = (win && win->rendererInterface())
        ? win->rendererInterface()->graphicsApi()
        : QSGRendererInterface::Software;
    bool const isSoftware = (graphicsApi == QSGRendererInterface::Software || graphicsApi == QSGRendererInterface::Unknown);
    bool const isOpenGL = (graphicsApi == QSGRendererInterface::OpenGL);

    // Whenever presentation leaves qt-dmabuf (fallback or CPU mode), retire the active
    // EGL dma-buf binding and forward all released backing stores back to the GUI thread.
    if (m_presentationMode != QStringLiteral("qt-dmabuf") && rootNode->importer)
        rootNode->retireQtDmaBufImporter();

    if (m_presentationMode == QStringLiteral("wayland-dmabuf")) {
        rootNode->clearRoundedNode();
        if (m_cornerRadius > 0.0) {
            rootNode->clearSoftwareNodes();
        } else {
            if (rootNode->softwareTexNode) {
                if (rootNode->softwareBgNode)
                    rootNode->softwareBgNode->removeChildNode(rootNode->softwareTexNode);
                delete rootNode->softwareTexNode;
                rootNode->softwareTexNode = nullptr;
            }
            if (!rootNode->softwareBgNode) {
                rootNode->softwareBgNode = new QSGSimpleRectNode();
                rootNode->appendChildNode(rootNode->softwareBgNode);
            }
            rootNode->softwareBgNode->setRect(boundingRect());
            rootNode->softwareBgNode->setColor(effectiveBackgroundColor());
        }
        return rootNode;
    }

    // Tier 1: Zero-copy EGL dma-buf texture rendered via SDF rounded-rect QSGMaterial.
    if (m_presentationMode == QStringLiteral("qt-dmabuf") && m_pendingQtDmaBufFrame.valid && win) {
        auto postFallback = [state = m_renderState](QString reason) {
            if (auto* app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(
                    app,
                    [state = std::move(state), reason = std::move(reason)]() {
                        if (state && state->owner)
                            state->owner->fallbackFromQtDmaBuf(reason);
                    },
                    Qt::QueuedConnection);
            }
        };

        if (!isOpenGL) {
            rootNode->retireQtDmaBufImporter();
            postFallback(QStringLiteral("Qt Quick graphics API is not OpenGL"));
            return rootNode;
        }

        auto const displayed = m_pageView ? m_pageView->backing_stores().displayed_frame() : Optional<WebView::PageBackingStores::Frame> {};
        auto const* dmabuf = (displayed.has_value()
                                 && displayed->shared_image_buffer == m_pendingQtDmaBufFrame.shared_image_buffer)
            ? displayed->shared_image_buffer->linux_dmabuf_handle()
            : nullptr;

        if (dmabuf && !dmabuf->objects.is_empty() && !dmabuf->planes.is_empty() && dmabuf->planes.size() <= 4) {
            Vector<DmaBufPlaneSpec, 4> planes;
            bool planesOk = true;
            for (auto const& p : dmabuf->planes) {
                if (p.object_index >= dmabuf->objects.size()) {
                    planesOk = false;
                    break;
                }
                planes.append({
                    .fd = dmabuf->objects[p.object_index].fd(),
                    .offset = p.offset,
                    .pitch = p.pitch,
                });
            }

            if (planesOk) {
                auto importer = rootNode->ensureImporter();
                if (m_renderState) {
                    std::lock_guard<std::mutex> lock(m_renderState->mutex);
                    m_renderState->importer = importer;
                }

                DmaBufCacheKey const key {
                    .shared_image_buffer = m_pendingQtDmaBufFrame.shared_image_buffer,
                    .device = m_pendingQtDmaBufFrame.device,
                    .inode = m_pendingQtDmaBufFrame.inode,
                    .width = m_pendingQtDmaBufFrame.buf_w,
                    .height = m_pendingQtDmaBufFrame.buf_h,
                    .drm_format = m_pendingQtDmaBufFrame.drm_format,
                    .modifier = m_pendingQtDmaBufFrame.modifier,
                };

                auto const importResult = importer->import_or_get(*win, key, planes.span());
                if (!importResult.texture) {
                    QString const err = importResult.error;
                    rootNode->retireQtDmaBufImporter();
                    postFallback(err);
                    return rootNode;
                }

                auto immediateReleases = importer->set_active_binding(
                    importResult.texture,
                    { m_pendingQtDmaBufFrame.page_id, m_pendingQtDmaBufFrame.bitmap_id });
                if (!immediateReleases.is_empty())
                    RavelWebViewItem::postQtDmaBufReleasesToGui(m_renderState, move(immediateReleases), false);
#ifdef RAVEL_SCROLL_BENCH
                std::cerr << "SCROLL_TRACE paint_node " << std::fixed << std::setprecision(3) << scroll_bench_trace_ms()
                          << " mode=qt-dmabuf bmp=" << m_pendingQtDmaBufFrame.bitmap_id
                          << " hit=" << (importResult.cache_hit ? 1 : 0) << '\n';
#endif

                auto const liveBuffers = m_pageView->backing_stores().shared_image_buffers();
                Vector<void const*> livePtrs;
                livePtrs.ensure_capacity(liveBuffers.size());
                for (auto const* ptr : liveBuffers)
                    livePtrs.append(ptr);
                importer->prune_except(livePtrs.span());

                auto completed = importer->poll_completed_releases(false);
                if (!completed.is_empty())
                    RavelWebViewItem::postQtDmaBufReleasesToGui(m_renderState, move(completed), false);

                rootNode->clearSoftwareNodes();
                if (!rootNode->roundedNode) {
                    rootNode->roundedNode = new RoundedWebViewNode();
                    rootNode->appendChildNode(rootNode->roundedNode);
                }

                double const dpr = m_pendingQtDmaBufFrame.dpr > 0.0 ? m_pendingQtDmaBufFrame.dpr : 1.0;
                QSizeF const naturalContentSize(
                    static_cast<qreal>(m_pendingQtDmaBufFrame.frame_w) / dpr,
                    static_cast<qreal>(m_pendingQtDmaBufFrame.frame_h) / dpr);
                QSizeF const contentSize = m_pipHosted ? boundingRect().size() : naturalContentSize;
                QRectF const uvRect = m_pipHosted
                    ? compute_pip_overscan_uv_rect(
                        m_pendingQtDmaBufFrame.frame_w,
                        m_pendingQtDmaBufFrame.frame_h,
                        m_pendingQtDmaBufFrame.buf_w,
                        m_pendingQtDmaBufFrame.buf_h)
                    : QRectF(
                        0.0,
                        0.0,
                        static_cast<qreal>(m_pendingQtDmaBufFrame.frame_w) / static_cast<qreal>(std::max(1, m_pendingQtDmaBufFrame.buf_w)),
                        static_cast<qreal>(m_pendingQtDmaBufFrame.frame_h) / static_cast<qreal>(std::max(1, m_pendingQtDmaBufFrame.buf_h)));

                rootNode->roundedNode->setTexture(importResult.texture, /*ownsTexture=*/false);
                rootNode->roundedNode->setPresentation(
                    boundingRect(),
                    contentSize,
                    uvRect,
                    effectiveBackgroundColor(),
                    static_cast<float>(m_cornerRadius),
                    /*forceOpaque=*/true);
                return rootNode;
            }
        }
        return rootNode;
    }

    // Tier 3: CPU QImage texture upload (offscreen, X11, or fallback).
    if (!m_frameImage.isNull() && win) {
        double const dpr = m_frameDevicePixelRatio > 0.0 ? m_frameDevicePixelRatio : 1.0;
        QSizeF const contentSize(
            static_cast<qreal>(m_frameImage.width()) / dpr,
            static_cast<qreal>(m_frameImage.height()) / dpr);

        if (isSoftware) {
            // Qt's software backend only renders QSGSimpleTextureNode, not custom QSGMaterial shaders.
            rootNode->clearRoundedNode();
            if (!rootNode->softwareBgNode) {
                rootNode->softwareBgNode = new QSGSimpleRectNode();
                rootNode->appendChildNode(rootNode->softwareBgNode);
            }
            rootNode->softwareBgNode->setRect(boundingRect());
            rootNode->softwareBgNode->setColor(effectiveBackgroundColor());

            QRectF const targetRect = m_pipHosted
                ? boundingRect()
                : QRectF(0.0, 0.0, contentSize.width(), contentSize.height());
            if (!rootNode->softwareTexNode) {
                if (auto* texture = win->createTextureFromImage(m_frameImage, QQuickWindow::TextureIsOpaque)) {
                    rootNode->softwareTexNode = new QSGSimpleTextureNode();
                    rootNode->softwareTexNode->setOwnsTexture(true);
                    rootNode->softwareTexNode->setFiltering(QSGTexture::Linear);
                    rootNode->softwareTexNode->setTexture(texture);
                    rootNode->softwareTexNode->setRect(targetRect);
                    rootNode->softwareBgNode->appendChildNode(rootNode->softwareTexNode);
                    m_frameDirty = false;
                }
            } else {
                if (m_frameDirty || !rootNode->softwareTexNode->texture()) {
                    if (auto* texture = win->createTextureFromImage(m_frameImage, QQuickWindow::TextureIsOpaque)) {
                        rootNode->softwareTexNode->setTexture(texture);
                        m_frameDirty = false;
                    }
                }
                if (rootNode->softwareTexNode->texture())
                    rootNode->softwareTexNode->setRect(targetRect);
            }
            return rootNode;
        }

        // GPU RHI backend: render CPU QImage using the same SDF rounded-rect QSGMaterial!
        rootNode->clearSoftwareNodes();
        if (!rootNode->roundedNode) {
            rootNode->roundedNode = new RoundedWebViewNode();
            rootNode->appendChildNode(rootNode->roundedNode);
        }
        if (m_frameDirty || !rootNode->roundedNode->texture() || !rootNode->roundedNode->ownsTexture()) {
            if (auto* texture = win->createTextureFromImage(m_frameImage, QQuickWindow::TextureIsOpaque)) {
                texture->setFiltering(QSGTexture::Linear);
                rootNode->roundedNode->setTexture(texture, /*ownsTexture=*/true);
                m_frameDirty = false;
            }
        }
        if (rootNode->roundedNode->texture()) {
            QRectF const uvRect = m_pipHosted
                ? compute_pip_overscan_uv_rect(
                    m_frameImage.width(),
                    m_frameImage.height(),
                    m_frameImage.width(),
                    m_frameImage.height())
                : QRectF(0.0, 0.0, 1.0, 1.0);
            QSizeF const effectiveContentSize = m_pipHosted ? boundingRect().size() : contentSize;
            rootNode->roundedNode->setPresentation(
                boundingRect(),
                effectiveContentSize,
                uvRect,
                effectiveBackgroundColor(),
                static_cast<float>(m_cornerRadius),
                /*forceOpaque=*/true);
        }
        return rootNode;
    }

    // No frame yet: on software or sharp-corner mode paint background; with rounded corners on GPU
    // let WebCanvasFrame's rounded Rectangle backdrop show cleanly through with zero sharp edges.
    rootNode->clearRoundedNode();
    if (isSoftware || m_cornerRadius <= 0.0) {
        if (rootNode->softwareTexNode) {
            if (rootNode->softwareBgNode)
                rootNode->softwareBgNode->removeChildNode(rootNode->softwareTexNode);
            delete rootNode->softwareTexNode;
            rootNode->softwareTexNode = nullptr;
        }
        if (!rootNode->softwareBgNode) {
            rootNode->softwareBgNode = new QSGSimpleRectNode();
            rootNode->appendChildNode(rootNode->softwareBgNode);
        }
        rootNode->softwareBgNode->setRect(boundingRect());
        rootNode->softwareBgNode->setColor(effectiveBackgroundColor());
    } else {
        rootNode->clearSoftwareNodes();
    }
    return rootNode;
}

void RavelWebViewItem::geometryChange(QRectF const& newGeometry, QRectF const& oldGeometry)
{
    QQuickItem::geometryChange(newGeometry, oldGeometry);
    // The list of an open <select> hangs from where the select was; once the view moves or
    // resizes, it would hang in the wrong place, so it closes (as other browsers do).
    if (newGeometry != oldGeometry && selectDropdownOpen())
        dismissSelectDropdown();
    if (newGeometry.size() != oldGeometry.size()) {
        syncViewportGeometry();
        if (m_pageSurface && m_pageSurface->is_showing())
            presentCurrentFrame(false);
        syncHoverOverlay();
        update();
    } else if (newGeometry.topLeft() != oldGeometry.topLeft()) {
        if (m_pageSurface && m_pageSurface->is_showing())
            presentCurrentFrame(false);
        syncHoverOverlay();
    }
}

void RavelWebViewItem::itemChange(ItemChange change, ItemChangeData const& value)
{
    QQuickItem::itemChange(change, value);
    if (change == ItemSceneChange) {
        QPointer<QQuickWindow> prevWin = m_lastWindow;
        m_lastWindow = value.window;
        if (prevWin && prevWin != value.window) {
            // Ensure the departing window immediately destroys our detached QSGNode and
            // retires its EGL/GL dma-buf textures & backing-store leases on its own render
            // thread even when the departing window (e.g. PipWindow) has just hidden.
            QMetaObject::invokeMethod(
                prevWin,
                [prevWin]() {
                    if (!prevWin)
                        return;
                    if (prevWin->isVisible())
                        prevWin->update();
                    else
                        prevWin->releaseResources();
                },
                Qt::QueuedConnection);
        }
        if (!m_frameImage.isNull())
            m_frameDirty = true;
        syncWindowConnections(value.window);
        syncSystemFocus();
        update();
    } else if (change == ItemDevicePixelRatioHasChanged) {
        if (isActiveForDisplaySync()) {
            syncViewportGeometry();
            syncHoverOverlay();
        }
    } else if (change == ItemVisibleHasChanged) {
        syncHangProbeTimer();
        if (!value.boolValue)
            ++m_contextMenuRequestGeneration;
        // A hidden tab can't show its select's box; answering keeps the page's other selects working.
        if (!value.boolValue && !m_pipHosted && selectDropdownOpen())
            dismissSelectDropdown();
    }
}

void RavelWebViewItem::mousePressEvent(QMouseEvent* event)
{
    // A click on the select whose box this same press just closed (SelectPopup closes on a press
    // outside it, then the press comes here) closes it, as in other browsers, instead of opening
    // it again.
    if (m_selectDropdownJustDismissed && event->button() == Qt::LeftButton
        && m_selectDropdownLastAnchor.contains(event->position())) {
        m_selectDropdownJustDismissed = false;
        m_swallowSelectAnchorRelease = true;
        forceActiveFocus(Qt::MouseFocusReason);
        event->accept();
        return;
    }
    cancelPendingVimProbe(/*replayKeys=*/false);
    clearPendingLateAutofillProbe();
    if (VimHintController::instance()->isActiveForView(this))
        VimHintController::instance()->dismiss();
    forceActiveFocus(Qt::MouseFocusReason);
    if (event->button() != Qt::NoButton) {
        disarmAgentFilePicker(0, AgentFilePickerDisarmReason::UserInput);
        m_userInteractedSinceLoadStart = true;
        emit pointerPressed();
        emit userInteracted();
        emit activateRequested();
        // RAV-57: only a left click lets the page start a download; a right or middle click could be
        // used to unlock one (a page sees those buttons too).
        if (event->button() == Qt::LeftButton)
            emit userGesture();
    }
    m_lastHoverMoveTimer.restart();
    resetHiddenCursor();
    if (!m_pageView) {
        event->ignore();
        return;
    }

    auto const button = to_web_mouse_button(event->button());
    if (button == Web::UIEvents::MouseButton::None) {
        event->ignore();
        return;
    }

    auto const* hints = QGuiApplication::styleHints();
    auto const dbl_ms = hints ? static_cast<quint64>(hints->mouseDoubleClickInterval()) : 400ull;
    auto const drag_dist = hints ? hints->startDragDistance() : 10;

    bool const sameButton = (event->button() == m_lastClickButton);
    bool const monotonic = (event->timestamp() >= m_lastClickTimestamp);
    auto const elapsed = monotonic ? (event->timestamp() - m_lastClickTimestamp) : dbl_ms;
    auto const distance = (event->position() - m_lastClickPosition).manhattanLength();
    if (m_clickCount > 0 && sameButton && elapsed < dbl_ms && distance < drag_dist) {
        ++m_clickCount;
        if (m_clickCount < 1)
            m_clickCount = 1;
    } else {
        m_clickCount = 1;
    }
    m_lastClickTimestamp = event->timestamp();
    m_lastClickPosition = event->position();
    m_lastClickButton = event->button();
    m_lastMouseModifiers = event->modifiers();
    m_lastMouseButton = event->button();
    m_lastMouseEventTimer.start();
    if (event->button() == Qt::LeftButton && !(event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier)))
        m_lastLinkGestureTimer.start();
    else if (event->button() != Qt::NoButton)
        m_lastLinkGestureTimer.invalidate();
    m_mouseButtonsPressed = event->buttons() | event->button();
    setKeepMouseGrab(true);

    double const dpr = m_pageView->device_pixel_ratio();
    Web::DevicePixelPoint const pos {
        static_cast<int>(std::lround(event->position().x() * dpr)),
        static_cast<int>(std::lround(event->position().y() * dpr)),
    };
    Web::DevicePixelPoint const screen_pos {
        static_cast<int>(std::lround(event->globalPosition().x() * dpr)),
        static_cast<int>(std::lround(event->globalPosition().y() * dpr)),
    };

    m_pageView->enqueue_input_event(Web::MouseEvent {
        Web::MouseEvent::Type::MouseDown,
        pos,
        screen_pos,
        button,
        to_web_mouse_buttons(event->buttons()),
        to_web_modifiers(event->modifiers()),
        0,
        0,
        0,
        0,
        Web::WheelDeltaPrecision::Discrete,
        Web::ScrollGesturePhase::None,
        m_clickCount,
        nullptr,
    });
    event->accept();
}

void RavelWebViewItem::mouseReleaseEvent(QMouseEvent* event)
{
    if (m_swallowSelectAnchorRelease && event->button() == Qt::LeftButton) {
        m_swallowSelectAnchorRelease = false;
        event->accept();
        return;
    }
    m_mouseButtonsPressed = event->buttons();
    m_lastMouseModifiers = event->modifiers();
    m_lastMouseButton = event->button();
    m_lastMouseEventTimer.start();
    if (event->button() == Qt::LeftButton && !(event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier)))
        m_lastLinkGestureTimer.start();
    else if (event->button() != Qt::NoButton)
        m_lastLinkGestureTimer.invalidate();
    if (m_mouseButtonsPressed == Qt::NoButton)
        setKeepMouseGrab(false);
    if (!m_pageView) {
        event->ignore();
        return;
    }

    auto const button = to_web_mouse_button(event->button());
    if (button == Web::UIEvents::MouseButton::None) {
        event->ignore();
        return;
    }

    double const dpr = m_pageView->device_pixel_ratio();
    Web::DevicePixelPoint const pos {
        static_cast<int>(std::lround(event->position().x() * dpr)),
        static_cast<int>(std::lround(event->position().y() * dpr)),
    };
    Web::DevicePixelPoint const screen_pos {
        static_cast<int>(std::lround(event->globalPosition().x() * dpr)),
        static_cast<int>(std::lround(event->globalPosition().y() * dpr)),
    };

    m_pageView->enqueue_input_event(Web::MouseEvent {
        Web::MouseEvent::Type::MouseUp,
        pos,
        screen_pos,
        button,
        to_web_mouse_buttons(event->buttons()),
        to_web_modifiers(event->modifiers()),
        0,
        0,
        0,
        0,
        Web::WheelDeltaPrecision::Discrete,
        Web::ScrollGesturePhase::None,
        m_clickCount,
        nullptr,
    });
    if (event->button() == Qt::LeftButton)
        scheduleAutofillFocusProbe();
    event->accept();
}

void RavelWebViewItem::mouseDoubleClickEvent(QMouseEvent* event)
{
    // Qt Quick already delivers mousePressEvent before mouseDoubleClickEvent,
    // so forwarding here would send a duplicate MouseDown (turning double-click into triple-click).
    event->accept();
}

void RavelWebViewItem::mouseMoveEvent(QMouseEvent* event)
{
    m_mouseButtonsPressed = event->buttons();
    if (m_mouseButtonsPressed == Qt::NoButton && keepMouseGrab())
        setKeepMouseGrab(false);
    if (!m_pageView) {
        event->ignore();
        return;
    }

    double const dpr = m_pageView->device_pixel_ratio();
    Web::DevicePixelPoint const pos {
        static_cast<int>(std::lround(event->position().x() * dpr)),
        static_cast<int>(std::lround(event->position().y() * dpr)),
    };
    Web::DevicePixelPoint const screen_pos {
        static_cast<int>(std::lround(event->globalPosition().x() * dpr)),
        static_cast<int>(std::lround(event->globalPosition().y() * dpr)),
    };

    m_pageView->enqueue_input_event(Web::MouseEvent {
        Web::MouseEvent::Type::MouseMove,
        pos,
        screen_pos,
        Web::UIEvents::MouseButton::None,
        to_web_mouse_buttons(event->buttons()),
        to_web_modifiers(event->modifiers()),
        0,
        0,
        0,
        0,
        Web::WheelDeltaPrecision::Discrete,
        Web::ScrollGesturePhase::None,
        event->buttons() != Qt::NoButton ? m_clickCount : 0,
        nullptr,
    });
    event->accept();
}

void RavelWebViewItem::mouseUngrabEvent()
{
    bool const hadButtons = (m_mouseButtonsPressed != Qt::NoButton);
    m_mouseButtonsPressed = Qt::NoButton;
    setKeepMouseGrab(false);
    if (hadButtons && m_pageView) {
        m_pageView->enqueue_input_event(Web::MouseEvent {
            Web::MouseEvent::Type::MouseCancel,
            { 0, 0 },
            { 0, 0 },
            Web::UIEvents::MouseButton::None,
            Web::UIEvents::MouseButton::None,
            Web::UIEvents::KeyModifier::Mod_None,
            0,
            0,
            0,
            0,
            Web::WheelDeltaPrecision::Discrete,
            Web::ScrollGesturePhase::None,
            0,
            nullptr,
        });
    }
    QQuickItem::mouseUngrabEvent();
}

void RavelWebViewItem::hoverEnterEvent(QHoverEvent* event)
{
    m_pointerHovered = true;
    ++m_hoverEnterCountForTesting;
    m_lastHoverPosition = event->position();
    m_hasLastHoverPosition = true;
    m_lastHoverMoveTimer.restart();
    resetHiddenCursor();

    if (!m_pageView || m_mouseButtonsPressed != Qt::NoButton) {
        event->accept();
        return;
    }

    double const dpr = m_pageView->device_pixel_ratio();
    Web::DevicePixelPoint const pos {
        static_cast<int>(std::lround(event->position().x() * dpr)),
        static_cast<int>(std::lround(event->position().y() * dpr)),
    };
    Web::DevicePixelPoint const screen_pos {
        static_cast<int>(std::lround(event->globalPosition().x() * dpr)),
        static_cast<int>(std::lround(event->globalPosition().y() * dpr)),
    };

    m_pageView->enqueue_input_event(Web::MouseEvent {
        Web::MouseEvent::Type::MouseMove,
        pos,
        screen_pos,
        Web::UIEvents::MouseButton::None,
        to_web_mouse_buttons(QGuiApplication::mouseButtons()),
        to_web_modifiers(event->modifiers()),
        0,
        0,
        0,
        0,
        Web::WheelDeltaPrecision::Discrete,
        Web::ScrollGesturePhase::None,
        0,
        nullptr,
    });
    event->accept();
}

void RavelWebViewItem::hoverMoveEvent(QHoverEvent* event)
{
    m_pointerHovered = true;
    ++m_hoverMoveCountForTesting;
    QPointF const nextPos = event->position();
    bool const moved = !m_hasLastHoverPosition || (nextPos - m_lastHoverPosition).manhattanLength() >= 1.0;
    m_lastHoverPosition = nextPos;
    m_hasLastHoverPosition = true;
    if (moved) {
        m_lastHoverMoveTimer.restart();
        resetHiddenCursor();
    }

    if (!m_pageView || m_mouseButtonsPressed != Qt::NoButton) {
        event->accept();
        return;
    }

    double const dpr = m_pageView->device_pixel_ratio();
    Web::DevicePixelPoint const pos {
        static_cast<int>(std::lround(event->position().x() * dpr)),
        static_cast<int>(std::lround(event->position().y() * dpr)),
    };
    Web::DevicePixelPoint const screen_pos {
        static_cast<int>(std::lround(event->globalPosition().x() * dpr)),
        static_cast<int>(std::lround(event->globalPosition().y() * dpr)),
    };

    m_pageView->enqueue_input_event(Web::MouseEvent {
        Web::MouseEvent::Type::MouseMove,
        pos,
        screen_pos,
        Web::UIEvents::MouseButton::None,
        to_web_mouse_buttons(QGuiApplication::mouseButtons()),
        to_web_modifiers(event->modifiers()),
        0,
        0,
        0,
        0,
        Web::WheelDeltaPrecision::Discrete,
        Web::ScrollGesturePhase::None,
        0,
        nullptr,
    });
    event->accept();
}

void RavelWebViewItem::hoverLeaveEvent(QHoverEvent* event)
{
    m_pointerHovered = false;
    m_hasLastHoverPosition = false;
    ++m_hoverLeaveCountForTesting;
    resetHiddenCursor();

    if (!m_pageView) {
        event->accept();
        return;
    }

    m_pageView->enqueue_input_event(Web::MouseEvent {
        Web::MouseEvent::Type::MouseLeave,
        { 0, 0 },
        { 0, 0 },
        Web::UIEvents::MouseButton::None,
        Web::UIEvents::MouseButton::None,
        to_web_modifiers(event->modifiers()),
        0,
        0,
        0,
        0,
        Web::WheelDeltaPrecision::Discrete,
        Web::ScrollGesturePhase::None,
        0,
        nullptr,
    });
    event->accept();
}

void RavelWebViewItem::wheelEvent(QWheelEvent* event)
{
    // Scrolling the page moves the select away from its open list, so the list closes first.
    if (selectDropdownOpen())
        dismissSelectDropdown();
    if (VimHintController::instance()->isActiveForView(this))
        VimHintController::instance()->dismiss();
    if (!m_pageView) {
        event->ignore();
        return;
    }

    double const dpr = m_pageView->device_pixel_ratio();
    Web::DevicePixelPoint const pos {
        static_cast<int>(std::lround(event->position().x() * dpr)),
        static_cast<int>(std::lround(event->position().y() * dpr)),
    };
    Web::DevicePixelPoint const screen_pos {
        static_cast<int>(std::lround(event->globalPosition().x() * dpr)),
        static_cast<int>(std::lround(event->globalPosition().y() * dpr)),
    };

    auto* const cfg = RavelConfig::instance();
    bool const smoothScrolling = cfg ? cfg->effectiveSmoothScrolling() : true;
    bool const engineWheelStepsJump = cfg ? cfg->reducesMotion() : false;
    auto const input = compute_wheel_input(*event, smoothScrolling, engineWheelStepsJump);
    if (!input.dispatch) {
        event->accept();
        return;
    }
#ifdef RAVEL_SCROLL_BENCH
    std::cerr << "SCROLL_TRACE wheel_in " << std::fixed << std::setprecision(3) << scroll_bench_trace_ms()
              << " dx=" << input.delta.x() << " dy=" << input.delta.y()
              << " ty=" << input.tick_120ths.y()
              << " prec=" << (input.precision == Web::WheelDeltaPrecision::Discrete ? "D" : "P")
              << " phase=" << static_cast<int>(input.phase) << '\n';
#endif
    auto const webModifiers = to_web_modifiers(event->modifiers());
    if (Web::wheel_step_zooms_the_browser(webModifiers, input.precision) && input.delta.y() != 0.0) {
        m_hasRecentCtrlWheel = true;
        m_lastCtrlWheelTimer.restart();
    }
    m_pageView->enqueue_input_event(Web::MouseEvent {
        Web::MouseEvent::Type::MouseWheel,
        pos,
        screen_pos,
        Web::UIEvents::MouseButton::None,
        to_web_mouse_buttons(event->buttons()),
        webModifiers,
        input.delta.x(),
        input.delta.y(),
        input.tick_120ths.x(),
        input.tick_120ths.y(),
        input.precision,
        input.phase,
        0,
        nullptr,
    });
    event->accept();
}

namespace {

Web::KeyEvent build_web_key_event(QKeyEvent const& event, Web::KeyEvent::Type type)
{
    bool const isKeyDown = (type == Web::KeyEvent::Type::KeyDown);
    auto const modifiers = to_web_modifiers(event.modifiers());

    if (event.key() == Qt::Key_Backtab) {
        Web::KeyEvent keyEvent {};
        keyEvent.type = type;
        keyEvent.key = Web::UIEvents::KeyCode::Key_Tab;
        keyEvent.modifiers = modifiers | Web::UIEvents::Mod_Shift;
        keyEvent.code_point = '\t';
        keyEvent.repeat = event.isAutoRepeat();
        keyEvent.should_insert_text = false;
        keyEvent.physical_key = Web::UIEvents::KeyCode::Key_Tab;
        return keyEvent;
    }

    if (event.key() == Qt::Key_Return || event.key() == Qt::Key_Enter) {
        bool const hasShortcutMod = (modifiers & (Web::UIEvents::Mod_Ctrl | Web::UIEvents::Mod_Alt | Web::UIEvents::Mod_Super)) != 0;
        Web::KeyEvent keyEvent {};
        keyEvent.type = type;
        keyEvent.key = Web::UIEvents::KeyCode::Key_Return;
        keyEvent.modifiers = modifiers;
        keyEvent.code_point = '\n';
        keyEvent.repeat = event.isAutoRepeat();
        keyEvent.should_insert_text = isKeyDown && !hasShortcutMod;
        keyEvent.physical_key = Web::UIEvents::KeyCode::Key_Return;
        return keyEvent;
    }

    auto const keycode = to_web_keycode(event);
    auto const ucs4 = event.text().toUcs4();
    u32 code_point = ucs4.isEmpty() ? 0u : static_cast<u32>(ucs4.at(0));

    bool const isControlChar = (code_point < 0x20u || code_point == 0x7Fu);
    bool const hasCtrl = (modifiers & Web::UIEvents::Mod_Ctrl) != 0;
    bool const hasAlt = (modifiers & Web::UIEvents::Mod_Alt) != 0;
    bool const hasSuper = (modifiers & Web::UIEvents::Mod_Super) != 0;
    bool const hasShift = (modifiers & Web::UIEvents::Mod_Shift) != 0;
    // Allow AltGr (Ctrl+Alt producing a printable non-control character) while blocking Ctrl/Alt/Super shortcuts
    // and ASCII control characters (e.g. Qt's "\x03" for Ctrl+C, "\x16" for Ctrl+V) from inserting text.
    bool const hasShortcutMod = (hasCtrl != hasAlt) || hasSuper;
    bool const should_insert_text = isKeyDown && !isControlChar && !hasShortcutMod && code_point != 0u;

    if (isControlChar) {
        if (event.key() >= Qt::Key_A && event.key() <= Qt::Key_Z) {
            code_point = static_cast<u32>((hasShift ? 'A' : 'a') + (event.key() - Qt::Key_A));
        } else if (event.key() >= Qt::Key_0 && event.key() <= Qt::Key_9) {
            code_point = static_cast<u32>('0' + (event.key() - Qt::Key_0));
        } else if (event.key() == Qt::Key_Backspace) {
            code_point = '\b';
        } else if (event.key() == Qt::Key_Tab) {
            code_point = '\t';
        } else if (event.key() == Qt::Key_Escape) {
            code_point = 0x1Bu;
        } else {
            code_point = 0u;
        }
    }

    Web::KeyEvent keyEvent {};
    keyEvent.type = type;
    keyEvent.key = keycode;
    keyEvent.modifiers = modifiers;
    keyEvent.code_point = code_point;
    keyEvent.repeat = event.isAutoRepeat();
    keyEvent.should_insert_text = should_insert_text;
    keyEvent.physical_key = keycode;
    return keyEvent;
}

}

void RavelWebViewItem::setVimInputBlocked(bool blocked)
{
    if (m_vimInputBlocked == blocked)
        return;
    m_vimInputBlocked = blocked;
    if (blocked) {
        cancelPendingVimProbe(/*replayKeys=*/false);
        if (VimHintController::instance()->isActiveForView(this))
            VimHintController::instance()->dismiss();
    }
    emit vimInputBlockedChanged();
}

void RavelWebViewItem::replayBufferedVimKeys()
{
    if (!m_pageView) {
        m_vimBufferedKeys.clear();
        return;
    }
    auto pending = std::move(m_vimBufferedKeys);
    m_vimBufferedKeys.clear();
    bool replayedTyping = false;
    for (BufferedVimKey const& k : pending) {
        QKeyEvent synthetic(
            k.isPress ? QEvent::KeyPress : QEvent::KeyRelease,
            k.key,
            k.modifiers,
            k.text,
            k.autoRepeat);
        auto webEvent = build_web_key_event(
            synthetic,
            k.isPress ? Web::KeyEvent::Type::KeyDown : Web::KeyEvent::Type::KeyUp);
        if (k.isPress && webEvent.should_insert_text)
            replayedTyping = true;
        m_pageView->enqueue_input_event(std::move(webEvent));
    }
    if (replayedTyping) {
        m_autofillFocusProbeTimer.stop();
        clearPendingLateAutofillProbe();
        ++m_inlineAutofillGeneration;
        emit inlineAutofillDismissRequested();
    }
}

void RavelWebViewItem::cancelPendingVimProbe(bool replayKeys)
{
    m_vimProbeTimeoutTimer.stop();
    if (!m_vimProbeInFlight) {
        m_vimBufferedKeys.clear();
        return;
    }
    m_vimProbeInFlight = false;
    ++m_vimProbeGeneration;
    if (replayKeys)
        replayBufferedVimKeys();
    else
        m_vimBufferedKeys.clear();
}

void RavelWebViewItem::keyPressEvent(QKeyEvent* event)
{
    if (!event->isAutoRepeat())
        disarmAgentFilePicker(0, AgentFilePickerDisarmReason::UserInput);
    // RAV-57 M6: only the keys that activate a focused link or button count as a user gesture for
    // downloads, and not while a text field has focus (each word typed would be a "click").
    switch (event->key()) {
    case Qt::Key_Return:
    case Qt::Key_Enter:
    case Qt::Key_Space:
        if (!event->isAutoRepeat() && !(m_pageView && m_pageView->input_method_state().is_enabled)) {
            emit userGesture();
            if (!(event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier))
                && !recentAutomationInput()) {
                m_lastLinkGestureTimer.start();
            }
        }
        break;
    default:
        break;
    }
    // Never swallow Ravel's browser Settings (Ctrl+,) or Autofill (Ctrl+Shift+\ / Ctrl+Shift+| / Ctrl+|)
    // shortcuts into WebContent (RAV-33, RAV-9).
    auto const cleanMods = event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier);
    if (!event->isAutoRepeat()
        && event->key() != Qt::Key_Escape
        && (cleanMods == Qt::NoModifier || cleanMods == Qt::ShiftModifier)
        && (!event->text().isEmpty()
            || event->key() == Qt::Key_Return
            || event->key() == Qt::Key_Enter
            || event->key() == Qt::Key_Space
            || event->key() == Qt::Key_Backspace
            || event->key() == Qt::Key_Delete
            || event->key() == Qt::Key_Tab
            || (event->key() >= Qt::Key_Left && event->key() <= Qt::Key_Down))) {
        m_userInteractedSinceLoadStart = true;
        emit userInteracted();
    }
    if (event->key() == Qt::Key_Comma && cleanMods == Qt::ControlModifier) {
        event->ignore();
        return;
    }
    // Never swallow browser zoom shortcuts (Ctrl+= / Ctrl++ / Ctrl+- / Ctrl+0) into WebContent (RAV-116).
    bool const isZoomShortcut = (cleanMods == Qt::ControlModifier
                                    && (event->key() == Qt::Key_0
                                        || event->key() == Qt::Key_Equal
                                        || event->key() == Qt::Key_Plus
                                        || event->key() == Qt::Key_Minus))
        || (cleanMods == (Qt::ControlModifier | Qt::ShiftModifier)
            && (event->key() == Qt::Key_Plus || event->key() == Qt::Key_Equal));
    if (isZoomShortcut) {
        event->ignore();
        return;
    }
    if (RavelConfig::instance() && RavelConfig::instance()->credentialsEnabled()) {
        bool const isAutofillShortcut = ((event->key() == Qt::Key_Backslash || event->key() == Qt::Key_Bar)
                                            && cleanMods == (Qt::ControlModifier | Qt::ShiftModifier))
            || (event->key() == Qt::Key_Bar && cleanMods == Qt::ControlModifier);
        if (isAutofillShortcut) {
            event->ignore();
            return;
        }
    }

    if (!m_pageView) {
        event->ignore();
        return;
    }

    auto* vimCtrl = VimHintController::instance();
    if (vimCtrl && vimCtrl->isActiveForView(this)) {
        if (vimCtrl->handleKeyWhileActive(event->key(), event->modifiers(), event->text())) {
            m_swallowNextVimKeyUps.insert(event->key());
            event->accept();
            return;
        }
    }

    if (m_vimProbeInFlight) {
        m_vimBufferedKeys.push_back(BufferedVimKey {
            .isPress = true,
            .key = event->key(),
            .modifiers = event->modifiers(),
            .text = event->text(),
            .autoRepeat = event->isAutoRepeat(),
        });
        event->accept();
        return;
    }

    if (event->key() == Qt::Key_Escape && event->modifiers() == Qt::NoModifier) {
        if (m_htmlFullscreen) {
            m_swallowNextEscapeKeyUp = true;
            exitHtmlFullscreen();
            event->accept();
            return;
        }
        if (m_isLoading) {
            stopLoading();
            event->accept();
            return;
        }
    }

    bool const isVimLowerF = (event->key() == Qt::Key_F && event->modifiers() == Qt::NoModifier);
    bool const isVimUpperF = (event->key() == Qt::Key_F && event->modifiers() == Qt::ShiftModifier);
    if ((isVimLowerF || isVimUpperF)
        && !event->isAutoRepeat()
        && !m_vimInputBlocked
        && !m_editableFieldFocused
        && RavelConfig::instance()->vimEnabled()
        && !m_url.isEmpty()
        && !TabManager::isInternalUrl(m_url)) {
        m_vimBufferedKeys.push_back(BufferedVimKey {
            .isPress = true,
            .key = event->key(),
            .modifiers = event->modifiers(),
            .text = event->text(),
            .autoRepeat = false,
        });
        m_vimProbeInFlight = true;
        ++m_vimProbeCountForTesting;
        quint64 const probeGen = ++m_vimProbeGeneration;
        bool const bgMode = isVimUpperF;
        m_vimProbeTimeoutTimer.start();

        QPointer<RavelWebViewItem> self(this);
        evaluateJavaScript(
            VimHintController::buildCollectHintsScript(probeGen, bgMode),
            [self, probeGen, bgMode](QString const& rawJson) {
                if (!self || !self->m_vimProbeInFlight || self->m_vimProbeGeneration != probeGen)
                    return;
                self->m_vimProbeTimeoutTimer.stop();
                self->m_vimProbeInFlight = false;

                constexpr qsizetype kMaxVimProbePayloadBytes = 512 * 1024;
                if (rawJson.size() <= kMaxVimProbePayloadBytes) {
                    QJsonParseError parseErr {};
                    QJsonDocument const doc = QJsonDocument::fromJson(rawJson.toUtf8(), &parseErr);
                    if (parseErr.error == QJsonParseError::NoError && doc.isObject()) {
                        QJsonObject const obj = doc.object();
                        bool const editable = obj.value(QStringLiteral("editable")).toBool(true);
                        QJsonArray const targets = obj.value(QStringLiteral("targets")).toArray();
                        if (!editable && !targets.isEmpty() && !self->m_vimInputBlocked && RavelConfig::instance()->vimEnabled()) {
                            QJsonArray capped;
                            int const limit = std::min(static_cast<int>(targets.size()), VimHintController::kMaxRawTargetScan);
                            for (int i = 0; i < limit; ++i)
                                capped.append(targets.at(i));
                            VimHintController::instance()->startHintsForView(self.data(), bgMode, capped, probeGen);
                            if (VimHintController::instance()->isActiveForView(self.data())) {
                                self->m_vimBufferedKeys.clear();
                                self->m_swallowNextVimKeyUps.insert(Qt::Key_F);
                                return;
                            }
                        }
                    }
                }
                self->replayBufferedVimKeys();
            });
        event->accept();
        return;
    }

    auto webKeyEvent = build_web_key_event(*event, Web::KeyEvent::Type::KeyDown);
    bool const insertsText = webKeyEvent.should_insert_text;
    m_pageView->enqueue_input_event(std::move(webKeyEvent));

    bool const isTabKey = (event->key() == Qt::Key_Tab || event->key() == Qt::Key_Backtab);
    bool const isPasteShortcut = (event->key() == Qt::Key_V
        && (cleanMods == Qt::ControlModifier || cleanMods == (Qt::ControlModifier | Qt::ShiftModifier)));
    bool const isAutofillTypingDismissKey = insertsText
        || event->key() == Qt::Key_Backspace
        || event->key() == Qt::Key_Delete
        || isTabKey
        || isPasteShortcut;
    if (isAutofillTypingDismissKey) {
        if (!isTabKey) {
            m_autofillFocusProbeTimer.stop();
            clearPendingLateAutofillProbe();
            ++m_inlineAutofillGeneration;
        }
        emit inlineAutofillDismissRequested();
    }

    if (isTabKey)
        scheduleAutofillFocusProbe();

    event->accept();
}

void RavelWebViewItem::keyReleaseEvent(QKeyEvent* event)
{
    auto const cleanMods = event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier);
    if (!event->isAutoRepeat()
        && event->key() != Qt::Key_Escape
        && (cleanMods == Qt::NoModifier || cleanMods == Qt::ShiftModifier)
        && (!event->text().isEmpty()
            || event->key() == Qt::Key_Return
            || event->key() == Qt::Key_Enter
            || event->key() == Qt::Key_Space
            || event->key() == Qt::Key_Backspace
            || event->key() == Qt::Key_Delete
            || event->key() == Qt::Key_Tab
            || (event->key() >= Qt::Key_Left && event->key() <= Qt::Key_Down))) {
        m_userInteractedSinceLoadStart = true;
        emit userInteracted();
    }
    if (event->key() == Qt::Key_Comma && cleanMods == Qt::ControlModifier) {
        event->ignore();
        return;
    }
    // Never swallow browser zoom shortcuts (Ctrl+= / Ctrl++ / Ctrl+- / Ctrl+0) into WebContent (RAV-116).
    bool const isZoomShortcut = (cleanMods == Qt::ControlModifier
                                    && (event->key() == Qt::Key_0
                                        || event->key() == Qt::Key_Equal
                                        || event->key() == Qt::Key_Plus
                                        || event->key() == Qt::Key_Minus))
        || (cleanMods == (Qt::ControlModifier | Qt::ShiftModifier)
            && (event->key() == Qt::Key_Plus || event->key() == Qt::Key_Equal));
    if (isZoomShortcut) {
        event->ignore();
        return;
    }
    if (RavelConfig::instance() && RavelConfig::instance()->credentialsEnabled()) {
        bool const isAutofillShortcut = ((event->key() == Qt::Key_Backslash || event->key() == Qt::Key_Bar)
                                            && cleanMods == (Qt::ControlModifier | Qt::ShiftModifier))
            || (event->key() == Qt::Key_Bar && cleanMods == Qt::ControlModifier);
        if (isAutofillShortcut) {
            event->ignore();
            return;
        }
    }

    if (event->key() == Qt::Key_Escape && m_swallowNextEscapeKeyUp) {
        m_swallowNextEscapeKeyUp = false;
        event->accept();
        return;
    }

    if (m_swallowNextVimKeyUps.remove(event->key())) {
        event->accept();
        return;
    }

    if (m_vimProbeInFlight) {
        m_vimBufferedKeys.push_back(BufferedVimKey {
            .isPress = false,
            .key = event->key(),
            .modifiers = event->modifiers(),
            .text = event->text(),
            .autoRepeat = event->isAutoRepeat(),
        });
        event->accept();
        return;
    }

    if (!m_pageView) {
        event->ignore();
        return;
    }

    m_pageView->enqueue_input_event(build_web_key_event(*event, Web::KeyEvent::Type::KeyUp));

    event->accept();
}

bool RavelWebViewItem::dispatchAutomationKey(QString const& keyName)
{
    if (!m_pageView)
        return false;

    Qt::Key qtKey = Qt::Key_unknown;
    QString text;
    if (keyName == QStringLiteral("Enter")) {
        qtKey = Qt::Key_Return;
        text = QStringLiteral("\r");
    } else if (keyName == QStringLiteral("Tab")) {
        qtKey = Qt::Key_Tab;
        text = QStringLiteral("\t");
    } else if (keyName == QStringLiteral("Escape")) {
        qtKey = Qt::Key_Escape;
    } else if (keyName == QStringLiteral("Backspace")) {
        qtKey = Qt::Key_Backspace;
    } else if (keyName == QStringLiteral("ArrowUp")) {
        qtKey = Qt::Key_Up;
    } else if (keyName == QStringLiteral("ArrowDown")) {
        qtKey = Qt::Key_Down;
    } else if (keyName == QStringLiteral("ArrowLeft")) {
        qtKey = Qt::Key_Left;
    } else if (keyName == QStringLiteral("ArrowRight")) {
        qtKey = Qt::Key_Right;
    } else if (keyName == QStringLiteral("Space")) {
        qtKey = Qt::Key_Space;
        text = QStringLiteral(" ");
    } else {
        return false;
    }

    m_lastAutomationKeyTimer.start();
    QKeyEvent pressEvt(QEvent::KeyPress, qtKey, Qt::NoModifier, text);
    QKeyEvent releaseEvt(QEvent::KeyRelease, qtKey, Qt::NoModifier, text);
    m_pageView->enqueue_input_event(build_web_key_event(pressEvt, Web::KeyEvent::Type::KeyDown));
    m_pageView->enqueue_input_event(build_web_key_event(releaseEvt, Web::KeyEvent::Type::KeyUp));
    return true;
}

void RavelWebViewItem::inputMethodEvent(QInputMethodEvent* event)
{
    if (!m_pageView) {
        event->ignore();
        return;
    }

    bool const hasTextInput = !event->commitString().isEmpty()
        || !event->preeditString().isEmpty()
        || event->replacementLength() != 0;
    if (!event->commitString().isEmpty() || event->replacementLength() != 0) {
        m_pageView->commit_text_from_input_method(
            utf16_string_from_qstring(event->commitString()),
            event->replacementStart(),
            event->replacementLength());
    }
    m_pageView->set_marked_text_from_input_method(utf16_string_from_qstring(event->preeditString()));
    if (hasTextInput) {
        m_autofillFocusProbeTimer.stop();
        clearPendingLateAutofillProbe();
        ++m_inlineAutofillGeneration;
        emit inlineAutofillDismissRequested();
    }
    event->accept();
}

void RavelWebViewItem::applyWebCursor(Qt::CursorShape shape)
{
    if (shape == Qt::BlankCursor) {
        bool const recentlyMoved = m_lastHoverMoveTimer.isValid() && m_lastHoverMoveTimer.elapsed() < 250;
        if (!m_pointerHovered || recentlyMoved)
            shape = Qt::ArrowCursor;
    }

    if (cursor().shape() != shape)
        setCursor(shape);

    // On Wayland, QQuickItem::setCursor falls back to QCursor::pos() (unavailable on Wayland)
    // whenever windowPrivate->cursorItem != this. Only RavelWebViewItem ever requests BlankCursor,
    // so when clearing BlankCursor, ensure the window cursor itself is never left stuck blank.
    if (shape != Qt::BlankCursor) {
        if (auto* win = window(); win && win->cursor().shape() == Qt::BlankCursor)
            win->setCursor(shape);
    }
}

void RavelWebViewItem::resetHiddenCursor()
{
    if (cursor().shape() == Qt::BlankCursor)
        applyWebCursor(Qt::ArrowCursor);
    else if (auto* win = window(); win && win->cursor().shape() == Qt::BlankCursor)
        win->setCursor(Qt::ArrowCursor);
}

void RavelWebViewItem::updateCursorFromLadybirdForTesting(int standardCursor)
{
    updateCursorFromLadybird(standardCursor);
}

void RavelWebViewItem::simulatePointerIdleForTesting()
{
    m_lastHoverMoveTimer.invalidate();
}

void RavelWebViewItem::updateCursorFromLadybird(int standardCursor)
{
    Qt::CursorShape shape = Qt::ArrowCursor;
    switch (static_cast<Gfx::StandardCursor>(standardCursor)) {
    case Gfx::StandardCursor::Hand:
        shape = Qt::PointingHandCursor;
        break;
    case Gfx::StandardCursor::IBeam:
        shape = Qt::IBeamCursor;
        break;
    case Gfx::StandardCursor::Crosshair:
        shape = Qt::CrossCursor;
        break;
    case Gfx::StandardCursor::Wait:
        shape = Qt::WaitCursor;
        break;
    case Gfx::StandardCursor::Progress:
        shape = Qt::BusyCursor;
        break;
    case Gfx::StandardCursor::Help:
        shape = Qt::WhatsThisCursor;
        break;
    case Gfx::StandardCursor::OpenHand:
        shape = Qt::OpenHandCursor;
        break;
    case Gfx::StandardCursor::Drag:
        shape = Qt::ClosedHandCursor;
        break;
    case Gfx::StandardCursor::DragCopy:
        shape = Qt::DragCopyCursor;
        break;
    case Gfx::StandardCursor::DragLink:
        shape = Qt::DragLinkCursor;
        break;
    case Gfx::StandardCursor::ResizeHorizontal:
        shape = Qt::SizeHorCursor;
        break;
    case Gfx::StandardCursor::ResizeVertical:
        shape = Qt::SizeVerCursor;
        break;
    case Gfx::StandardCursor::ResizeDiagonalTLBR:
        shape = Qt::SizeFDiagCursor;
        break;
    case Gfx::StandardCursor::ResizeDiagonalBLTR:
        shape = Qt::SizeBDiagCursor;
        break;
    case Gfx::StandardCursor::ResizeColumn:
        shape = Qt::SplitHCursor;
        break;
    case Gfx::StandardCursor::ResizeRow:
        shape = Qt::SplitVCursor;
        break;
    case Gfx::StandardCursor::Move:
        shape = Qt::SizeAllCursor;
        break;
    case Gfx::StandardCursor::Disallowed:
        shape = Qt::ForbiddenCursor;
        break;
    case Gfx::StandardCursor::Hidden:
        shape = Qt::BlankCursor;
        break;
    default:
        shape = Qt::ArrowCursor;
        break;
    }
    applyWebCursor(shape);
}

}

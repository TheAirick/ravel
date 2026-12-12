#include "WaylandGpu.h"

#include <AK/AnyOf.h>
#include <AK/NeverDestroyed.h>
#include <LibGfx/VulkanContext.h>

#include <QGuiApplication>
#include <QLibraryInfo>
#include <QVersionNumber>
#include <QWindow>

#include <cstdlib>
#include <cstring>
#include <sys/stat.h>

#if defined(RAVEL_HAS_WAYLAND_DMABUF)
#    include <libdrm/drm_fourcc.h>
#    include <sys/mman.h>
#    include <sys/sysmacros.h>
#    include <unistd.h>
#    include <vulkan/vulkan.h>
#    include <wayland-client.h>

// Generated wayland-scanner protocol headers cast away const on listener structs.
#    pragma GCC diagnostic push
#    pragma GCC diagnostic ignored "-Wcast-qual"
#    include <linux-dmabuf-v1-client-protocol.h>
#    pragma GCC diagnostic pop
#else
// Fallback constants matching <libdrm/drm_fourcc.h> when built without libdrm/Wayland headers.
#    ifndef DRM_FORMAT_MOD_LINEAR
#        define DRM_FORMAT_MOD_LINEAR 0ULL
#    endif
#    ifndef DRM_FORMAT_MOD_INVALID
#        define DRM_FORMAT_MOD_INVALID ((1ULL << 56) - 1ULL)
#    endif
#    ifndef DRM_FORMAT_ARGB8888
#        define DRM_FORMAT_ARGB8888 0x34325241U
#    endif
#    ifndef DRM_FORMAT_XRGB8888
#        define DRM_FORMAT_XRGB8888 0x34325258U
#    endif
#    ifndef DRM_FORMAT_ABGR8888
#        define DRM_FORMAT_ABGR8888 0x34324241U
#    endif
#    ifndef DRM_FORMAT_XBGR8888
#        define DRM_FORMAT_XBGR8888 0x34324258U
#    endif
#endif

namespace Ravel {

bool debug_graphics_enabled()
{
    static bool const enabled = [] {
        auto const* env = std::getenv("RAVEL_DEBUG_GRAPHICS");
        return env && *env && std::strcmp(env, "0") != 0;
    }();
    return enabled;
}

Optional<u64> wayland_modifier_for_layout(u64 modifier, ReadonlySpan<u64> importable_modifiers)
{
    // A compositor that does not advertise modifiers may import anything.
    if (importable_modifiers.is_empty() || importable_modifiers.contains_slow(modifier))
        return modifier;

    // A compositor that only takes implicit-modifier dma-bufs (e.g. virgl in a VM) reads them as linear.
    if (modifier == DRM_FORMAT_MOD_LINEAR && importable_modifiers.contains_slow(DRM_FORMAT_MOD_INVALID))
        return DRM_FORMAT_MOD_INVALID;

    return {};
}

u32 opaque_drm_format(u32 drm_format)
{
    if (drm_format == DRM_FORMAT_ARGB8888)
        return DRM_FORMAT_XRGB8888;
    if (drm_format == DRM_FORMAT_ABGR8888)
        return DRM_FORMAT_XBGR8888;
    return drm_format;
}

#if defined(RAVEL_HAS_WAYLAND_DMABUF)

namespace {

#    if QT_VERSION < QT_VERSION_CHECK(6, 11, 0)
struct WaylandApplicationRevision2 : QNativeInterface::Private::TypeInfo<QNativeInterface::QWaylandApplication> {
    static constexpr int revision() { return 2; }
};
#    endif

struct DmaBufFeedback {
    Optional<dev_t> main_device;
    ReadonlyBytes format_table;
    Optional<dev_t> tranche_device;
    Vector<u64> tranche_modifiers;
    Vector<u64> xrgb8888_modifiers;
};

Optional<dev_t> device_from_array(wl_array const& array)
{
    dev_t device {};
    if (array.size != sizeof(device))
        return {};
    std::memcpy(&device, array.data, sizeof(device));
    return device;
}

bool device_has_extension(VkPhysicalDevice physical_device, char const* extension_name)
{
    u32 extension_count = 0;
    if (vkEnumerateDeviceExtensionProperties(physical_device, nullptr, &extension_count, nullptr) != VK_SUCCESS)
        return false;
    Vector<VkExtensionProperties> extensions;
    extensions.resize(extension_count);
    if (vkEnumerateDeviceExtensionProperties(physical_device, nullptr, &extension_count, extensions.data()) != VK_SUCCESS)
        return false;
    return any_of(extensions, [&](auto const& extension) {
        return std::strcmp(extension.extensionName, extension_name) == 0;
    });
}

struct PresentationDrmDevice {
    dev_t device { 0 };
    Vector<u64> drm_format_modifiers;
};

Optional<PresentationDrmDevice> presentation_drm_device()
{
    if (auto device = wayland_compositor_main_device(); device.has_value())
        return PresentationDrmDevice { .device = device->device, .drm_format_modifiers = move(device->xrgb8888_modifiers) };

    if (auto const* path = std::getenv("LADYBIRD_RENDER_DEVICE"); path && *path) {
        struct stat device_stat {};
        if (stat(path, &device_stat) == 0 && S_ISCHR(device_stat.st_mode))
            return PresentationDrmDevice { .device = device_stat.st_rdev, .drm_format_modifiers = {} };
    }
    return {};
}

}

QNativeInterface::QWaylandApplication* wayland_application()
{
    if (!qGuiApp)
        return nullptr;
#    if QT_VERSION < QT_VERSION_CHECK(6, 11, 0)
    static bool const use_revision_2 = QLibraryInfo::version() >= QVersionNumber(6, 11);
    if (use_revision_2)
        return qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication, WaylandApplicationRevision2>();
#    endif
    return qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
}

wl_surface* wayland_surface_for_window(QWindow const& window)
{
    if (!window.handle() || !wayland_application())
        return nullptr;

#    if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    // Since Qt 6.10, Qt's Wayland QPA backend returns its wl_surface* as winId().
    return reinterpret_cast<wl_surface*>(window.winId());
#    else
    return nullptr;
#    endif
}

OwnPtr<WaylandRegistry> WaylandRegistry::create()
{
    auto* application = wayland_application();
    auto* display = application ? application->display() : nullptr;
    if (!display)
        return nullptr;
    return adopt_own(*new WaylandRegistry(display));
}

WaylandRegistry::WaylandRegistry(wl_display* display)
    : m_display(display)
    , m_queue(wl_display_create_queue(display))
    , m_display_on_queue(static_cast<wl_display*>(wl_proxy_create_wrapper(display)))
{
    wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(m_display_on_queue), m_queue);
    m_registry = wl_display_get_registry(m_display_on_queue);

    static wl_registry_listener const listener {
        .global = [](void* data, wl_registry*, uint32_t name, char const* interface, uint32_t version) {
            static_cast<Vector<Global>*>(data)->append({ name, interface, version });
        },
        .global_remove = [](void*, wl_registry*, uint32_t) {},
    };
    wl_registry_add_listener(m_registry, &listener, &m_globals);
    roundtrip();
}

WaylandRegistry::~WaylandRegistry()
{
    wl_registry_destroy(m_registry);
    wl_proxy_wrapper_destroy(m_display_on_queue);
    wl_event_queue_destroy(m_queue);
}

void* WaylandRegistry::bind_proxy(wl_interface const& interface, u32 version)
{
    for (auto const& global : m_globals) {
        if (global.interface == interface.name && global.version >= version)
            return wl_registry_bind(m_registry, global.name, &interface, version);
    }
    return nullptr;
}

void WaylandRegistry::roundtrip()
{
    wl_display_roundtrip_queue(m_display, m_queue);
}

void WaylandRegistry::move_to_qt_queue(void* proxy)
{
    wl_proxy_set_queue(static_cast<wl_proxy*>(proxy), nullptr);
}

Optional<WaylandCompositorDevice> wayland_compositor_main_device()
{
    auto registry = WaylandRegistry::create();
    if (!registry)
        return {};

    // Default feedback was introduced in zwp_linux_dmabuf_v1 version 4.
    auto* dmabuf = registry->bind<zwp_linux_dmabuf_v1>(zwp_linux_dmabuf_v1_interface, 4);
    if (!dmabuf)
        return {};

    DmaBufFeedback feedback;
    static zwp_linux_dmabuf_feedback_v1_listener const feedback_listener {
        .done = [](void*, zwp_linux_dmabuf_feedback_v1*) {},
        .format_table = [](void* data, zwp_linux_dmabuf_feedback_v1*, int32_t fd, uint32_t size) {
            auto& fb = *static_cast<DmaBufFeedback*>(data);
            if (!fb.format_table.is_empty()) {
                munmap(const_cast<u8*>(fb.format_table.data()), fb.format_table.size());
                fb.format_table = {};
            }
            auto* table = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
            ::close(fd);
            if (table != MAP_FAILED)
                fb.format_table = { static_cast<u8 const*>(table), size };
        },
        .main_device = [](void* data, zwp_linux_dmabuf_feedback_v1*, wl_array* device) {
            static_cast<DmaBufFeedback*>(data)->main_device = device_from_array(*device);
        },
        .tranche_done = [](void* data, zwp_linux_dmabuf_feedback_v1*) {
            auto& fb = *static_cast<DmaBufFeedback*>(data);
            if (fb.tranche_device.has_value() && fb.tranche_device == fb.main_device) {
                for (auto modifier : fb.tranche_modifiers) {
                    if (!fb.xrgb8888_modifiers.contains_slow(modifier))
                        fb.xrgb8888_modifiers.append(modifier);
                }
            }
            fb.tranche_device.clear();
            fb.tranche_modifiers.clear();
        },
        .tranche_target_device = [](void* data, zwp_linux_dmabuf_feedback_v1*, wl_array* device) {
            static_cast<DmaBufFeedback*>(data)->tranche_device = device_from_array(*device);
        },
        .tranche_formats = [](void* data, zwp_linux_dmabuf_feedback_v1*, wl_array* indices) {
            // Each entry of the format table is a 32-bit format, 32 bits of padding, and a 64-bit modifier.
            static constexpr size_t entry_size = 16;
            auto& fb = *static_cast<DmaBufFeedback*>(data);
            ReadonlySpan<u16> entry_indices { static_cast<u16 const*>(indices->data), indices->size / sizeof(u16) };
            for (auto index : entry_indices) {
                if ((static_cast<size_t>(index) + 1) * entry_size > fb.format_table.size())
                    continue;
                u32 format = 0;
                u64 modifier = 0;
                std::memcpy(&format, fb.format_table.data() + static_cast<size_t>(index) * entry_size, sizeof(format));
                std::memcpy(&modifier, fb.format_table.data() + static_cast<size_t>(index) * entry_size + 8, sizeof(modifier));
                if (format == DRM_FORMAT_XRGB8888)
                    fb.tranche_modifiers.append(modifier);
            }
        },
        .tranche_flags = [](void*, zwp_linux_dmabuf_feedback_v1*, uint32_t) {},
    };

    auto* default_feedback = zwp_linux_dmabuf_v1_get_default_feedback(dmabuf);
    zwp_linux_dmabuf_feedback_v1_add_listener(default_feedback, &feedback_listener, &feedback);
    registry->roundtrip();
    zwp_linux_dmabuf_feedback_v1_destroy(default_feedback);
    zwp_linux_dmabuf_v1_destroy(dmabuf);
    if (!feedback.format_table.is_empty())
        munmap(const_cast<u8*>(feedback.format_table.data()), feedback.format_table.size());

    if (!feedback.main_device.has_value())
        return {};

    return WaylandCompositorDevice {
        .device = *feedback.main_device,
        .xrgb8888_modifiers = move(feedback.xrgb8888_modifiers),
    };
}

Optional<PresentationGpuInfo> const& presentation_gpu_info()
{
    static NeverDestroyed<Optional<PresentationGpuInfo>> cached = []() -> Optional<PresentationGpuInfo> {
        auto main_device = presentation_drm_device();
        if (!main_device.has_value())
            return {};

        uint32_t api_version = VK_API_VERSION_1_0;
        if (vkEnumerateInstanceVersion(&api_version) != VK_SUCCESS || api_version < VK_API_VERSION_1_1)
            return {};

        VkApplicationInfo app_info {};
        app_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        app_info.pApplicationName = "Ravel";
        app_info.apiVersion = VK_API_VERSION_1_1;

        VkInstanceCreateInfo instance_info {};
        instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        instance_info.pApplicationInfo = &app_info;

        VkInstance instance { VK_NULL_HANDLE };
        if (vkCreateInstance(&instance_info, nullptr, &instance) != VK_SUCCESS || instance == VK_NULL_HANDLE)
            return {};

        u32 physical_device_count = 0;
        Optional<PresentationGpuInfo> matched;
        if (vkEnumeratePhysicalDevices(instance, &physical_device_count, nullptr) == VK_SUCCESS && physical_device_count > 0) {
            Vector<VkPhysicalDevice> physical_devices;
            physical_devices.resize(physical_device_count);
            if (vkEnumeratePhysicalDevices(instance, &physical_device_count, physical_devices.data()) == VK_SUCCESS) {
                for (auto* physical_device : physical_devices) {
                    if (!device_has_extension(physical_device, VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME))
                        continue;

                    VkPhysicalDeviceDrmPropertiesEXT drm_properties {};
                    drm_properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT;
                    VkPhysicalDeviceProperties2 properties {};
                    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
                    properties.pNext = &drm_properties;
                    vkGetPhysicalDeviceProperties2(physical_device, &properties);

                    bool const is_primary = drm_properties.hasPrimary
                        && makedev(drm_properties.primaryMajor, drm_properties.primaryMinor) == main_device->device;
                    bool const is_render = drm_properties.hasRender
                        && makedev(drm_properties.renderMajor, drm_properties.renderMinor) == main_device->device;
                    if (is_primary || is_render) {
                        matched = PresentationGpuInfo {
                            .drm_device = main_device->device,
                            .identity = Gfx::gpu_device_identity_of(physical_device),
                            .drm_format_modifiers = move(main_device->drm_format_modifiers),
                            .device_name = ByteString(properties.properties.deviceName),
                            .vendor_id = properties.properties.vendorID,
                            .device_id = properties.properties.deviceID,
                        };
                        break;
                    }
                }
            }
        }

        vkDestroyInstance(instance, nullptr);
        return matched;
    }();
    return cached.get();
}

#else

QNativeInterface::QWaylandApplication* wayland_application()
{
    return nullptr;
}

wl_surface* wayland_surface_for_window(QWindow const&)
{
    return nullptr;
}

OwnPtr<WaylandRegistry> WaylandRegistry::create()
{
    return nullptr;
}

WaylandRegistry::WaylandRegistry(wl_display*)
{
}

WaylandRegistry::~WaylandRegistry() = default;

void* WaylandRegistry::bind_proxy(wl_interface const&, u32)
{
    return nullptr;
}

void WaylandRegistry::roundtrip()
{
}

void WaylandRegistry::move_to_qt_queue(void*)
{
}

Optional<WaylandCompositorDevice> wayland_compositor_main_device()
{
    return {};
}

Optional<PresentationGpuInfo> const& presentation_gpu_info()
{
    static NeverDestroyed<Optional<PresentationGpuInfo>> empty;
    return empty.get();
}

#endif

Optional<Gfx::GpuDeviceIdentity> presentation_gpu_device()
{
    if (auto const& gpu = presentation_gpu_info(); gpu.has_value())
        return gpu->identity;
    return {};
}

Vector<u64> presentation_drm_format_modifiers()
{
    if (auto const& gpu = presentation_gpu_info(); gpu.has_value())
        return gpu->drm_format_modifiers;
    return {};
}

}

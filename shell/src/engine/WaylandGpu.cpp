#include "WaylandGpu.h"
#include "config/PrivateFolders.h"

#include <AK/AnyOf.h>
#include <AK/NeverDestroyed.h>
#include <LibGfx/VulkanContext.h>

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibraryInfo>
#include "model/SafeStateFile.h"
#include <QStandardPaths>
#include <QVersionNumber>
#include <QWindow>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <future>
#include <iostream>
#include <mutex>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#if defined(RAVEL_HAS_WAYLAND_DMABUF)
#    include <libdrm/drm_fourcc.h>
#    include <sys/mman.h>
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

bool valid_dma_buf_plane(int width, int height, u32 format, u32 pitch, u32 offset, u64 size)
{
    if (width < 1 || height < 1 || width > 16384 || height > 16384
        || pitch == 0 || pitch > 16384 * 8 || offset > INT_MAX)
        return false;
    return (format == DRM_FORMAT_ARGB8888 || format == DRM_FORMAT_XRGB8888
               || format == DRM_FORMAT_ABGR8888 || format == DRM_FORMAT_XBGR8888)
        && static_cast<u64>(offset) + static_cast<u64>(pitch) * static_cast<u64>(height) <= size;
}

u32 opaque_drm_format(u32 drm_format)
{
    if (drm_format == DRM_FORMAT_ARGB8888)
        return DRM_FORMAT_XRGB8888;
    if (drm_format == DRM_FORMAT_ABGR8888)
        return DRM_FORMAT_XBGR8888;
    return drm_format;
}

// ---- Presentation GPU cache (RAV-55) ----
//
// Matching the compositor's DRM device to a Vulkan device needs vkCreateInstance, which loads every
// installed Vulkan driver (14 on a typical NixOS desktop, lavapipe and LLVM included) and took
// ~130 ms on the GUI thread at every start. The answer only changes when the GPU, its kernel driver
// or a Vulkan driver changes, so it is cached under a key built from exactly those inputs.

namespace {

constexpr int presentation_gpu_cache_format = 1;
constexpr qint64 presentation_gpu_cache_max_bytes = 64 * 1024;
// A hang guard, not a speed limit: a warm probe takes 0.1-0.3 s, a cold one (cold disk, NVIDIA GSP
// init, a dGPU waking from runtime suspend) can take seconds, and giving up early puts a hybrid
// laptop's helpers on the default GPU for the whole session. A driver that hangs in
// vkCreateInstance still cannot hang startup for good.
constexpr auto presentation_gpu_join_timeout = std::chrono::seconds(30);

// Reads a regular file of at most max_bytes. Anything else (a FIFO, a socket, a device node) is
// refused without blocking: opening a FIFO for reading waits for a writer forever, and the GUI
// thread waits for the thread that reads these files. Also empty if the file is larger.
Optional<QByteArray> read_regular_file(QString const& path, qint64 max_bytes)
{
    QByteArray const encoded = QFile::encodeName(path);
    int const fd = ::open(encoded.constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
    if (fd < 0)
        return {};
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > max_bytes) {
        ::close(fd);
        return {};
    }
    // Read to the end: /proc and some sysfs files report a size of 0.
    QByteArray data;
    char buffer[4096];
    while (data.size() <= max_bytes) {
        auto const count = ::read(fd, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            break;
        data.append(buffer, static_cast<qsizetype>(count));
    }
    ::close(fd);
    if (data.size() > max_bytes)
        return {};
    return data;
}

QByteArray read_small_file(QString const& path)
{
    return read_regular_file(path, 64 * 1024).value_or(QByteArray()).trimmed();
}

QStringList split_paths(QByteArray const& value)
{
    return QString::fromLocal8Bit(value).split(QLatin1Char(':'), Qt::SkipEmptyParts);
}

// The ICD manifest files and directories the Vulkan loader reads, in its search order.
QStringList vulkan_icd_locations()
{
    QStringList locations;
    auto const explicit_files = qgetenv("VK_DRIVER_FILES");
    auto const legacy_files = qgetenv("VK_ICD_FILENAMES");
    if (!explicit_files.isEmpty() || !legacy_files.isEmpty()) {
        locations += split_paths(explicit_files.isEmpty() ? legacy_files : explicit_files);
    } else {
        auto const home = QString::fromLocal8Bit(qgetenv("HOME"));
        auto config_home = QString::fromLocal8Bit(qgetenv("XDG_CONFIG_HOME"));
        if (config_home.isEmpty() && !home.isEmpty())
            config_home = home + QStringLiteral("/.config");
        auto config_dirs = split_paths(qgetenv("XDG_CONFIG_DIRS"));
        if (config_dirs.isEmpty())
            config_dirs = { QStringLiteral("/etc/xdg") };
        auto data_home = QString::fromLocal8Bit(qgetenv("XDG_DATA_HOME"));
        if (data_home.isEmpty() && !home.isEmpty())
            data_home = home + QStringLiteral("/.local/share");
        auto data_dirs = split_paths(qgetenv("XDG_DATA_DIRS"));
        if (data_dirs.isEmpty())
            data_dirs = { QStringLiteral("/usr/local/share"), QStringLiteral("/usr/share") };

        QStringList bases;
        if (!config_home.isEmpty())
            bases << config_home;
        // The loader's built-in SYSCONFDIR: /run/opengl-driver/share in nixpkgs' vulkan-loader (the
        // NixOS driver directory). Listed here, not only through main()'s XDG_DATA_DIRS fallback, so
        // a driver change there always changes the key. Elsewhere it is absent: one constant line.
        bases << config_dirs << QStringLiteral("/run/opengl-driver/share") << QStringLiteral("/etc");
        if (!data_home.isEmpty())
            bases << data_home;
        bases << data_dirs;
        for (auto const& base : bases)
            locations << base + QStringLiteral("/vulkan/icd.d");
    }
    locations += split_paths(qgetenv("VK_ADD_DRIVER_FILES"));
    return locations;
}

void add_file_fingerprint(QCryptographicHash& hash, QString const& path)
{
    struct stat st {};
    QByteArray const encoded = QFile::encodeName(path);
    hash.addData(encoded);
    if (::stat(encoded.constData(), &st) != 0) {
        hash.addData(QByteArrayView("|missing\n"));
        return;
    }
    QByteArray line;
    line += '|';
    line += QFile::encodeName(QFileInfo(path).canonicalFilePath());
    line += '|' + QByteArray::number(static_cast<qint64>(st.st_size));
    line += '|' + QByteArray::number(static_cast<qint64>(st.st_mtim.tv_sec));
    line += '.' + QByteArray::number(static_cast<qint64>(st.st_mtim.tv_nsec));
    line += '|' + QByteArray::number(static_cast<quint64>(st.st_ino));
    line += '\n';
    hash.addData(line);
}

void add_manifest_fingerprint(QCryptographicHash& hash, QString const& manifest_path)
{
    add_file_fingerprint(hash, manifest_path);
    auto const read = read_regular_file(manifest_path, 256 * 1024);
    if (!read.has_value())
        return;
    auto const& contents = *read;
    hash.addData(contents);
    hash.addData(QByteArrayView("\n"));
    // A driver upgrade on a non-Nix distro may keep the manifest and replace only the library.
    auto const library = QJsonDocument::fromJson(contents).object().value(QStringLiteral("ICD")).toObject().value(QStringLiteral("library_path")).toString();
    if (library.startsWith(QLatin1Char('/')))
        add_file_fingerprint(hash, library);
}

}

QByteArray presentation_gpu_cache_key(dev_t drm_device)
{
    return presentation_gpu_cache_key(drm_device, QStringLiteral("/sys"));
}

QByteArray presentation_gpu_cache_key(dev_t drm_device, QString const& sysfs_root)
{
    QCryptographicHash hash(QCryptographicHash::Sha256);
    auto add = [&](QByteArrayView label, QByteArrayView value) {
        hash.addData(label);
        hash.addData(QByteArrayView("="));
        hash.addData(value);
        hash.addData(QByteArrayView("\n"));
    };

    add("format", QByteArray::number(presentation_gpu_cache_format));
    auto const device_id = QByteArray::number(major(drm_device)) + ':' + QByteArray::number(minor(drm_device));
    add("device", device_id);

    // Which GPU sits behind the node, where it is plugged in, and which kernel driver runs it. The
    // device's own sysfs path holds its PCI address: two identical cards whose render nodes swap
    // between boots have the same attributes, but radv and anv derive the Vulkan device UUID (the
    // cached identity) from that address.
    auto const sysfs = QStringLiteral("%1/dev/char/%2/device").arg(sysfs_root, QString::fromLatin1(device_id));
    add("sysfs_device", QFile::encodeName(QFileInfo(sysfs).canonicalFilePath()));
    for (auto const* attribute : { "vendor", "device", "subsystem_vendor", "subsystem_device", "revision" })
        add(attribute, read_small_file(sysfs + QLatin1Char('/') + QLatin1String(attribute)));
    auto const driver = QFileInfo(sysfs + QStringLiteral("/driver")).canonicalFilePath();
    add("driver", QFile::encodeName(driver));
    if (!driver.isEmpty())
        add("driver_version", read_small_file(QStringLiteral("%1/module/%2/version").arg(sysfs_root, QFileInfo(driver).fileName())));
    add("kernel", read_small_file(QStringLiteral("/proc/sys/kernel/osrelease")));
    // Not the boot ID: on a miss the GUI thread waits for nearly the whole probe, so a per-boot key
    // would lose the speed-up on the first (and often only) start of every day. A stale identity
    // after a same-slot card swap degrades safely: the helper finds no such device and picks another.

    for (auto const* variable : { "VK_DRIVER_FILES", "VK_ICD_FILENAMES", "VK_ADD_DRIVER_FILES", "VK_LOADER_DRIVERS_SELECT", "VK_LOADER_DRIVERS_DISABLE", "XDG_CONFIG_HOME", "XDG_CONFIG_DIRS", "XDG_DATA_HOME", "XDG_DATA_DIRS", "HOME" })
        add(variable, qgetenv(variable));

    for (auto const& location : vulkan_icd_locations()) {
        QFileInfo const info(location);
        if (info.isDir()) {
            add("dir", QFile::encodeName(location));
            // QDir::Files without QDir::System: a FIFO or socket named *.json is not a manifest.
            auto const entries = QDir(location).entryList({ QStringLiteral("*.json") }, QDir::Files, QDir::Name);
            for (auto const& entry : entries)
                add_manifest_fingerprint(hash, QDir(location).filePath(entry));
        } else if (info.exists()) {
            add_manifest_fingerprint(hash, location);
        } else {
            add("absent", QFile::encodeName(location));
        }
    }

    return hash.result().toHex();
}

Optional<PresentationGpuInfo> read_presentation_gpu_cache(QString const& path, QByteArray const& key, dev_t drm_device)
{
    // Only a small regular file: a FIFO at this path would otherwise block startup for good.
    auto const file = SafeStateFile::read(path, presentation_gpu_cache_max_bytes);
    if (file.status != ReadFileStatus::Ok)
        return {};
    auto const object = QJsonDocument::fromJson(file.rawBytes).object();
    if (object.value(QStringLiteral("format")).toInt() != presentation_gpu_cache_format
        || object.value(QStringLiteral("key")).toString().toLatin1() != key)
        return {};
    auto const identity_hex = object.value(QStringLiteral("identity")).toString().toLatin1();
    auto identity = Gfx::GpuDeviceIdentity::from_string(StringView { identity_hex.constData(), static_cast<size_t>(identity_hex.size()) });
    if (!identity.has_value())
        return {};
    // The name is printed (--print-graphics-info, debug output): no control characters from a file.
    auto device_name = object.value(QStringLiteral("device_name")).toString().toUtf8();
    for (auto& c : device_name) {
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f)
            c = '?';
    }
    return PresentationGpuInfo {
        .drm_device = drm_device,
        .identity = identity.release_value(),
        .drm_format_modifiers = {},
        .device_name = ByteString(device_name.constData(), static_cast<size_t>(device_name.size())),
        .vendor_id = static_cast<u32>(object.value(QStringLiteral("vendor_id")).toInteger()),
        .device_id = static_cast<u32>(object.value(QStringLiteral("device_id")).toInteger()),
    };
}

bool write_presentation_gpu_cache(QString const& path, QByteArray const& key, PresentationGpuInfo const& info)
{
    if (path.isEmpty() || !makePrivateFolder(QFileInfo(path).absolutePath()))
        return false;
    QJsonObject object;
    object.insert(QStringLiteral("format"), presentation_gpu_cache_format);
    object.insert(QStringLiteral("key"), QString::fromLatin1(key));
    object.insert(QStringLiteral("drm_device"), QStringLiteral("%1:%2").arg(major(info.drm_device)).arg(minor(info.drm_device)));
    auto const identity = info.identity.to_byte_string();
    object.insert(QStringLiteral("identity"), QString::fromLatin1(identity.characters(), static_cast<qsizetype>(identity.length())));
    object.insert(QStringLiteral("device_name"), QString::fromUtf8(info.device_name.characters(), static_cast<qsizetype>(info.device_name.length())));
    object.insert(QStringLiteral("vendor_id"), static_cast<qint64>(info.vendor_id));
    object.insert(QStringLiteral("device_id"), static_cast<qint64>(info.device_id));
    return SafeStateFile::write(path, QJsonDocument(object).toJson(QJsonDocument::Compact));
}

Optional<PresentationGpuInfo> wait_for_presentation_gpu(std::future<Optional<PresentationGpuInfo>>& pending, std::chrono::milliseconds timeout, bool& timed_out)
{
    timed_out = false;
    if (!pending.valid())
        return {};
    if (pending.wait_for(timeout) != std::future_status::ready) {
        timed_out = true;
        return {};
    }
    return pending.get();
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

namespace {

// Matches the DRM device to a Vulkan physical device. Loads every Vulkan driver, so it runs on the
// probe thread, never on the GUI thread.
Optional<PresentationGpuInfo> probe_vulkan_presentation_gpu(PresentationDrmDevice main_device)
{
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
                    && makedev(drm_properties.primaryMajor, drm_properties.primaryMinor) == main_device.device;
                bool const is_render = drm_properties.hasRender
                    && makedev(drm_properties.renderMajor, drm_properties.renderMinor) == main_device.device;
                if (is_primary || is_render) {
                    matched = PresentationGpuInfo {
                        .drm_device = main_device.device,
                        .identity = Gfx::gpu_device_identity_of(physical_device),
                        .drm_format_modifiers = move(main_device.drm_format_modifiers),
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
}

enum class GpuSource : u8 {
    None,
    Cache,
    Probe,
    TimedOut,
};

struct PresentationGpuProbe {
    std::once_flag started;
    std::once_flag joined;
    std::future<Optional<PresentationGpuInfo>> pending;
    Optional<PresentationGpuInfo> result;
    // The compositor's importable modifiers, read on the GUI thread before the worker starts.
    Vector<u64> live_modifiers;
    std::atomic<GpuSource> source { GpuSource::None };
};

PresentationGpuProbe& presentation_gpu_probe_state()
{
    static NeverDestroyed<PresentationGpuProbe> state;
    return state.get();
}

QString presentation_gpu_cache_path()
{
    auto const base = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation);
    if (base.isEmpty())
        return {};
    return QDir(base).filePath(QStringLiteral("ravel/gpu.json"));
}

}

void start_presentation_gpu_probe()
{
    auto& state = presentation_gpu_probe_state();
    std::call_once(state.started, [&state] {
        // Wayland's dma-buf feedback uses Qt's display connection: one round trip, done here.
        auto main_device = presentation_drm_device();
        if (!main_device.has_value())
            return;

        // Everything else (the cache key's file and sysfs reads, the cache, Vulkan) runs on a worker
        // thread. The worker and the Vulkan loader read the environment; main() finishes changing it
        // before this point and nothing in the shell changes it afterwards.
        state.live_modifiers = main_device->drm_format_modifiers;
        auto cache_path = presentation_gpu_cache_path();
        state.pending = std::async(std::launch::async, [&state, device = main_device.release_value(), cache_path = move(cache_path)]() mutable -> Optional<PresentationGpuInfo> {
            QElapsedTimer timer;
            timer.start();
            auto const key = presentation_gpu_cache_key(device.device);
            if (auto cached = read_presentation_gpu_cache(cache_path, key, device.device); cached.has_value()) {
                cached->drm_format_modifiers = move(device.drm_format_modifiers);
                auto expected = GpuSource::None;
                state.source.compare_exchange_strong(expected, GpuSource::Cache);
                if (debug_graphics_enabled())
                    std::cerr << "ravel-shell: presentation GPU from cache in " << timer.nsecsElapsed() / 1000 << " us\n";
                return cached;
            }

            auto probed = probe_vulkan_presentation_gpu(move(device));
            if (probed.has_value()) {
                // Not if the GUI thread already gave up waiting (TimedOut stays).
                auto expected = GpuSource::None;
                state.source.compare_exchange_strong(expected, GpuSource::Probe);
                write_presentation_gpu_cache(cache_path, key, *probed);
            }
            if (debug_graphics_enabled())
                std::cerr << "ravel-shell: presentation GPU probed (Vulkan, off the GUI thread) in " << timer.elapsed() << " ms\n";
            return probed;
        });
    });
}

char const* presentation_gpu_source()
{
    switch (presentation_gpu_probe_state().source.load()) {
    case GpuSource::Cache:
        return "cache";
    case GpuSource::Probe:
        return "probe";
    case GpuSource::TimedOut:
        return "timeout";
    case GpuSource::None:
        break;
    }
    return "none";
}

Optional<PresentationGpuInfo> const& presentation_gpu_info()
{
    start_presentation_gpu_probe();
    auto& state = presentation_gpu_probe_state();
    std::call_once(state.joined, [&state] {
        bool timed_out = false;
        state.result = wait_for_presentation_gpu(state.pending, presentation_gpu_join_timeout, timed_out);
        if (timed_out) {
            // The helpers pick their default GPU. The worker finishes on its own (and still writes
            // the cache); its future lives in never-destroyed state, so nothing waits for it at exit.
            state.source = GpuSource::TimedOut;
            std::cerr << "ravel-shell: the presentation GPU probe did not finish within "
                      << std::chrono::duration_cast<std::chrono::seconds>(presentation_gpu_join_timeout).count()
                      << " s; using the default GPU\n";
        }
    });
    return state.result;
}

Vector<u64> presentation_drm_format_modifiers()
{
    if (auto const& gpu = presentation_gpu_info(); gpu.has_value())
        return gpu->drm_format_modifiers;
    // After a timeout the Vulkan device is unknown, but what the compositor can import is not.
    auto& state = presentation_gpu_probe_state();
    if (state.source.load() == GpuSource::TimedOut)
        return state.live_modifiers;
    return {};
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

void start_presentation_gpu_probe()
{
}

char const* presentation_gpu_source()
{
    return "none";
}

Optional<PresentationGpuInfo> const& presentation_gpu_info()
{
    static NeverDestroyed<Optional<PresentationGpuInfo>> empty;
    return empty.get();
}

Vector<u64> presentation_drm_format_modifiers()
{
    return {};
}

#endif

Optional<Gfx::GpuDeviceIdentity> presentation_gpu_device()
{
    if (auto const& gpu = presentation_gpu_info(); gpu.has_value())
        return gpu->identity;
    return {};
}


}

// RAV-58 bug 5, minimal repro: does the compositor ever show a client's frames?
//
// Maps one 640x480 xdg_toplevel backed by a wl_shm buffer (no EGL, no Qt, no Ravel), then redraws
// it on every frame callback for SECONDS (default 5) and prints how many callbacks arrived.
// A compositor that composites sends one per output refresh (about 60 a second); one that never
// paints sends none, so the client's first frame is also its last.
//
// Build: see run.sh next to this file (wayland-scanner generates xdg-shell from wayland-protocols).
#define _GNU_SOURCE
#include "xdg-shell-client-protocol.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <poll.h>
#include <unistd.h>
#include <wayland-client.h>

static struct wl_compositor* compositor;
static struct wl_shm* shm;
static struct xdg_wm_base* wm_base;
static struct wl_surface* surface;
static struct wl_buffer* buffer;
static int configured, frames;

static void registry_global(void* data, struct wl_registry* reg, uint32_t name, char const* iface, uint32_t version)
{
    (void)data;
    (void)version;
    if (!strcmp(iface, wl_compositor_interface.name))
        compositor = wl_registry_bind(reg, name, &wl_compositor_interface, 4);
    else if (!strcmp(iface, wl_shm_interface.name))
        shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, xdg_wm_base_interface.name))
        wm_base = wl_registry_bind(reg, name, &xdg_wm_base_interface, 1);
}
static void registry_remove(void* d, struct wl_registry* r, uint32_t n) { (void)d; (void)r; (void)n; }
static struct wl_registry_listener const registry_listener = { registry_global, registry_remove };

static void wm_ping(void* d, struct xdg_wm_base* b, uint32_t serial) { (void)d; xdg_wm_base_pong(b, serial); }
static struct xdg_wm_base_listener const wm_listener = { wm_ping };

static void surface_configure(void* d, struct xdg_surface* s, uint32_t serial)
{
    (void)d;
    xdg_surface_ack_configure(s, serial);
    configured = 1;
}
static struct xdg_surface_listener const xdg_surface_listener = { surface_configure };

static void frame_done(void* d, struct wl_callback* cb, uint32_t t);
static struct wl_callback_listener const frame_listener = { frame_done };
static void draw(void)
{
    struct wl_callback* cb = wl_surface_frame(surface);
    wl_callback_add_listener(cb, &frame_listener, NULL);
    wl_surface_attach(surface, buffer, 0, 0);
    wl_surface_damage(surface, 0, 0, 640, 480);
    wl_surface_commit(surface);
}
static void frame_done(void* d, struct wl_callback* cb, uint32_t t)
{
    (void)d;
    (void)t;
    wl_callback_destroy(cb);
    frames++;
    draw();
}

int main(int argc, char** argv)
{
    int const seconds = argc > 1 ? atoi(argv[1]) : 5;
    struct wl_display* dpy = wl_display_connect(NULL);
    if (!dpy) {
        fprintf(stderr, "frame-count: cannot connect to the Wayland display\n");
        return 2;
    }
    struct wl_registry* reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &registry_listener, NULL);
    wl_display_roundtrip(dpy);
    if (!compositor || !shm || !wm_base) {
        fprintf(stderr, "frame-count: missing wl_compositor, wl_shm or xdg_wm_base\n");
        return 2;
    }
    xdg_wm_base_add_listener(wm_base, &wm_listener, NULL);

    int const stride = 640 * 4, size = stride * 480;
    int fd = memfd_create("frame-count", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, size) < 0)
        return 2;
    uint32_t* px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    for (int i = 0; i < 640 * 480; i++)
        px[i] = 0xff22aa66;
    struct wl_shm_pool* pool = wl_shm_create_pool(shm, fd, size);
    buffer = wl_shm_pool_create_buffer(pool, 0, 640, 480, stride, WL_SHM_FORMAT_XRGB8888);

    surface = wl_compositor_create_surface(compositor);
    struct xdg_surface* xs = xdg_wm_base_get_xdg_surface(wm_base, surface);
    xdg_surface_add_listener(xs, &xdg_surface_listener, NULL);
    struct xdg_toplevel* top = xdg_surface_get_toplevel(xs);
    xdg_toplevel_set_title(top, "frame-count");
    wl_surface_commit(surface);
    while (!configured && wl_display_dispatch(dpy) != -1) { }
    draw();

    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (;;) {
        clock_gettime(CLOCK_MONOTONIC, &now);
        long left_ms = seconds * 1000L - ((now.tv_sec - start.tv_sec) * 1000L + (now.tv_nsec - start.tv_nsec) / 1000000L);
        if (left_ms <= 0)
            break;
        wl_display_flush(dpy);
        struct pollfd p = { wl_display_get_fd(dpy), POLLIN, 0 };
        if (poll(&p, 1, (int)left_ms) > 0 && wl_display_dispatch(dpy) == -1)
            break;
    }
    printf("frame-count: %d frame callbacks in %d s (the compositor %s)\n", frames, seconds,
        frames > 0 ? "is showing this window" : "never showed this window");
    return frames > 0 ? 0 : 1;
}

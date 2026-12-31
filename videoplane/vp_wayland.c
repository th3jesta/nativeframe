#define _POSIX_C_SOURCE 200809L
#include "vp_wayland.h"

#include <SDL2/SDL.h>
#ifndef SDL_VIDEO_DRIVER_WAYLAND
#define SDL_VIDEO_DRIVER_WAYLAND 1
#endif
#include <SDL2/SDL_syswm.h>
#include <GLES2/gl2.h>
#include <wayland-client.h>
#include <wayland-webos-foreign-client-protocol.h>

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct vp_wayland {
    SDL_Window *sdl_win;
    SDL_GLContext sdl_gl;
    struct wl_display *dpy;
    struct wl_surface *surf;
    struct wl_event_queue *evq;
    struct wl_registry *reg;
    struct wl_compositor *comp;
    struct wl_webos_foreign *foreign;
    struct wl_webos_exported *exported;
    struct wl_region *src_reg;
    struct wl_region *dst_reg;
    char win_id[256];
    bool sdl_ready;
    bool dismissed;
    bool broken;
};

static double mono_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void on_registry_global(void *ctx, struct wl_registry *reg, uint32_t name,
                               const char *iface, uint32_t ver) {
    vp_wayland_t *w = (vp_wayland_t *)ctx;
    if (strcmp(iface, "wl_webos_foreign") == 0 && !w->foreign) {
        uint32_t bind_ver = ver < 2 ? ver : 2;
        w->foreign = wl_registry_bind(reg, name, &wl_webos_foreign_interface, bind_ver);
        if (w->foreign) wl_proxy_set_queue((struct wl_proxy *)w->foreign, w->evq);
    } else if (strcmp(iface, "wl_compositor") == 0 && !w->comp) {
        w->comp = wl_registry_bind(reg, name, &wl_compositor_interface, 1);
        if (w->comp) wl_proxy_set_queue((struct wl_proxy *)w->comp, w->evq);
    }
}

static void on_registry_remove(void *ctx, struct wl_registry *reg, uint32_t name) {
    (void)ctx; (void)reg; (void)name;
}

static const struct wl_registry_listener k_reg_listener = {
    on_registry_global,
    on_registry_remove
};

static void on_window_id_assigned(void *ctx, struct wl_webos_exported *exp,
                                  const char *id, uint32_t type) {
    (void)exp;
    vp_wayland_t *w = (vp_wayland_t *)ctx;
    if (type != WL_WEBOS_FOREIGN_WEBOS_EXPORTED_TYPE_VIDEO_OBJECT ||
        !id || !*id || strlen(id) >= sizeof(w->win_id)) {
        w->broken = true;
        return;
    }
    snprintf(w->win_id, sizeof(w->win_id), "%s", id);
}

static const struct wl_webos_exported_listener k_exp_listener = {
    on_window_id_assigned
};

static bool pump_queue(vp_wayland_t *w, int timeout_ms) {
    if (wl_display_dispatch_queue_pending(w->dpy, w->evq) < 0) return false;
    while (wl_display_prepare_read_queue(w->dpy, w->evq) != 0) {
        if (wl_display_dispatch_queue_pending(w->dpy, w->evq) < 0) return false;
    }
    if (wl_display_flush(w->dpy) < 0 && errno != EAGAIN) {
        wl_display_cancel_read(w->dpy);
        return false;
    }
    struct pollfd pfd = { .fd = wl_display_get_fd(w->dpy), .events = POLLIN, .revents = 0 };
    int rc;
    do { rc = poll(&pfd, 1, timeout_ms); } while (rc < 0 && errno == EINTR);
    if (rc > 0 && (pfd.revents & POLLIN)) {
        if (wl_display_read_events(w->dpy) < 0) return false;
    } else {
        wl_display_cancel_read(w->dpy);
        if (rc < 0 || (rc > 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)))) return false;
    }
    return wl_display_dispatch_queue_pending(w->dpy, w->evq) >= 0;
}

vp_wayland_t *vp_wayland_create(const char *app_id) {
    if (!app_id || !*app_id) return NULL;
    vp_wayland_t *w = (vp_wayland_t *)calloc(1, sizeof(*w));
    if (!w) return NULL;

    SDL_setenv("APPID", app_id, 1);
    SDL_setenv("SDL_APP_ID", app_id, 1);
    SDL_setenv("SDL_VIDEO_WAYLAND_WMCLASS", app_id, 1);
    SDL_setenv("SDL_VIDEODRIVER", "wayland", 0);

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "vp_wayland: SDL_Init failed: %s\n", SDL_GetError());
        goto fail;
    }
    w->sdl_ready = true;

    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);

    w->sdl_win = SDL_CreateWindow("NativeFrame", 0, 0, 1920, 1080,
                                  SDL_WINDOW_OPENGL | SDL_WINDOW_FULLSCREEN);
    if (!w->sdl_win) {
        fprintf(stderr, "vp_wayland: SDL_CreateWindow failed: %s\n", SDL_GetError());
        goto fail;
    }
    w->sdl_gl = SDL_GL_CreateContext(w->sdl_win);
    if (!w->sdl_gl) {
        fprintf(stderr, "vp_wayland: SDL_GL_CreateContext failed: %s\n", SDL_GetError());
        goto fail;
    }
    SDL_GL_SetSwapInterval(0);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    SDL_GL_SwapWindow(w->sdl_win);
    SDL_ShowCursor(SDL_DISABLE);

    SDL_SysWMinfo wm;
    memset(&wm, 0, sizeof(wm));
    SDL_GetVersion(&wm.version);
    if (!SDL_GetWindowWMInfo(w->sdl_win, &wm) || wm.subsystem != SDL_SYSWM_WAYLAND) {
        fprintf(stderr, "vp_wayland: Wayland WMInfo unavailable\n");
        goto fail;
    }
    w->dpy = wm.info.wl.display;
    w->surf = wm.info.wl.surface;
    if (!w->dpy || !w->surf) goto fail;

    wl_surface_set_opaque_region(w->surf, NULL);
    wl_surface_commit(w->surf);

    w->evq = wl_display_create_queue(w->dpy);
    if (!w->evq) goto fail;
    w->reg = wl_display_get_registry(w->dpy);
    wl_proxy_set_queue((struct wl_proxy *)w->reg, w->evq);
    wl_registry_add_listener(w->reg, &k_reg_listener, w);

    double deadline = mono_sec() + 3.0;
    while ((!w->foreign || !w->comp) && mono_sec() < deadline) {
        SDL_PumpEvents();
        if (!pump_queue(w, 30)) goto fail;
    }
    if (!w->foreign || !w->comp) {
        fprintf(stderr, "vp_wayland: wl_webos_foreign/compositor missing\n");
        goto fail;
    }

    w->exported = wl_webos_foreign_export_element(
        w->foreign, w->surf, WL_WEBOS_FOREIGN_WEBOS_EXPORTED_TYPE_VIDEO_OBJECT);
    if (!w->exported) goto fail;
    wl_proxy_set_queue((struct wl_proxy *)w->exported, w->evq);
    wl_webos_exported_add_listener(w->exported, &k_exp_listener, w);

    w->src_reg = wl_compositor_create_region(w->comp);
    w->dst_reg = wl_compositor_create_region(w->comp);
    if (!w->src_reg || !w->dst_reg) goto fail;
    wl_region_add(w->src_reg, 0, 0, 1920, 1080);
    wl_region_add(w->dst_reg, 0, 0, 1920, 1080);
    wl_webos_exported_set_exported_window(w->exported, w->src_reg, w->dst_reg);
    wl_surface_commit(w->surf);

    deadline = mono_sec() + 3.0;
    while (!w->win_id[0] && !w->broken && mono_sec() < deadline) {
        SDL_PumpEvents();
        if (!pump_queue(w, 30)) goto fail;
    }
    if (!w->win_id[0] || w->broken) {
        fprintf(stderr, "vp_wayland: export window ID timed out\n");
        goto fail;
    }
    return w;

fail:
    vp_wayland_destroy(w);
    return NULL;
}

const char *vp_wayland_window_id(const vp_wayland_t *wl) {
    return (wl && wl->win_id[0]) ? wl->win_id : NULL;
}

bool vp_wayland_poll(vp_wayland_t *w) {
    if (!w || w->broken || w->dismissed) return false;
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_QUIT ||
            ev.type == SDL_KEYDOWN ||
            ev.type == SDL_MOUSEBUTTONDOWN ||
            (ev.type == SDL_WINDOWEVENT &&
             (ev.window.event == SDL_WINDOWEVENT_HIDDEN ||
              ev.window.event == SDL_WINDOWEVENT_MINIMIZED ||
              ev.window.event == SDL_WINDOWEVENT_CLOSE))) {
            w->dismissed = true;
            break;
        }
    }
    if (!pump_queue(w, 0) || wl_display_get_error(w->dpy)) {
        w->broken = true;
    }
    return !w->dismissed && !w->broken;
}

void vp_wayland_destroy(vp_wayland_t *w) {
    if (!w) return;
    if (w->exported) wl_webos_exported_destroy(w->exported);
    if (w->src_reg) wl_region_destroy(w->src_reg);
    if (w->dst_reg) wl_region_destroy(w->dst_reg);
    if (w->foreign) wl_webos_foreign_destroy(w->foreign);
    if (w->comp) wl_compositor_destroy(w->comp);
    if (w->reg) wl_registry_destroy(w->reg);
    if (w->dpy) wl_display_flush(w->dpy);
    if (w->evq) wl_event_queue_destroy(w->evq);
    if (w->sdl_gl) SDL_GL_DeleteContext(w->sdl_gl);
    if (w->sdl_win) SDL_DestroyWindow(w->sdl_win);
    if (w->sdl_ready) SDL_Quit();
    free(w);
}

#define _POSIX_C_SOURCE 200809L
#include "vp_vo.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define IOCTL_VO_READ_INFO UINT32_C(0x8018761d)

struct vp_vo {
    void *kad_so;
    void *lxv_so;
    void *handle;
    int   fd;
    bool  port_connected;
    bool  de_opened;
    int  (*fn_de_close)(void);
    int  (*fn_set_output_port)(void *, unsigned, unsigned);
    void (*fn_close)(void *);
    int  (*fn_write_picture)(void *, uint32_t, uint32_t, int64_t, uint32_t, uint32_t);
    int  (*fn_get_displaying)(void *);
    int  (*fn_get_displayed)(void *);
};

static void *sym_req(void *so, const char *name) {
    void *p = dlsym(so, name);
    if (!p) fprintf(stderr, "vp_vo: missing symbol %s\n", name);
    return p;
}

vp_vo_t *vp_vo_open(unsigned source_port, unsigned fps, unsigned width, unsigned height) {
    if (source_port > 1 || fps < 1 || fps > 60) return NULL;
    vp_vo_t *v = (vp_vo_t *)calloc(1, sizeof(*v));
    if (!v) return NULL;
    v->fd = -1;

    v->kad_so = dlopen("libkadaptor.so.2", RTLD_NOW | RTLD_GLOBAL);
    v->lxv_so = dlopen("liblxv.so.2", RTLD_LAZY | RTLD_LOCAL);
    if (!v->kad_so || !v->lxv_so) {
        fprintf(stderr, "vp_vo: dlopen failed: %s\n", dlerror());
        goto fail;
    }

    void (*fn_init_sys)(void) = (void (*)(void))sym_req(v->kad_so, "KADP_InitSystem");
    int  (*fn_de_open)(void)  = (int  (*)(void))sym_req(v->kad_so, "KADP_DE_Open");
    v->fn_de_close            = (int  (*)(void))sym_req(v->kad_so, "KADP_DE_Close");

    void *(*fn_open)(void)                                  = (void *(*)(void))sym_req(v->lxv_so, "lxvo_open");
    v->fn_close                                             = (void (*)(void *))sym_req(v->lxv_so, "lxvo_close");
    int (*fn_set_deid)(void *, unsigned)                    = (int (*)(void *, unsigned))sym_req(v->lxv_so, "lxvo_set_deid");
    v->fn_set_output_port                                   = (int (*)(void *, unsigned, unsigned))sym_req(v->lxv_so, "lxvo_set_output_port");
    int (*fn_set_freerun)(void *, unsigned)                 = (int (*)(void *, unsigned))sym_req(v->lxv_so, "lxvo_set_freerun");
    int (*fn_set_subsample)(void *, unsigned, unsigned)     = (int (*)(void *, unsigned, unsigned))sym_req(v->lxv_so, "lxvo_set_color_subsample");
    int (*fn_set_fb_info)(void *, unsigned, unsigned, unsigned) = (int (*)(void *, unsigned, unsigned, unsigned))sym_req(v->lxv_so, "lxvo_set_framebuffer_info");
    int (*fn_set_fps)(void *, unsigned, unsigned)           = (int (*)(void *, unsigned, unsigned))sym_req(v->lxv_so, "lxvo_set_framerate");
    int (*fn_get_fd)(void *)                                = (int (*)(void *))sym_req(v->lxv_so, "lxvo_get_device_filedescriptor");
    v->fn_write_picture                                     = (int (*)(void *, uint32_t, uint32_t, int64_t, uint32_t, uint32_t))sym_req(v->lxv_so, "lxvo_write_picture");
    v->fn_get_displaying = (int (*)(void *))dlsym(v->lxv_so, "lxvo_get_displaying_queue_size");
    v->fn_get_displayed = (int (*)(void *))dlsym(v->lxv_so, "lxvo_get_displayed_queue_size");

    if (!fn_init_sys || !fn_de_open || !v->fn_de_close || !fn_open || !v->fn_close ||
        !fn_set_deid || !v->fn_set_output_port || !fn_set_freerun || !fn_set_subsample ||
        !fn_set_fb_info || !fn_set_fps || !fn_get_fd || !v->fn_write_picture) {
        goto fail;
    }

    fn_init_sys();
    v->handle = fn_open();
    if (!v->handle) goto fail;
    v->fd = fn_get_fd(v->handle);
    if (v->fd < 0) goto fail;

    if (fn_set_fps(v->handle, fps, 1) < 0) goto fail;
    if (fn_set_deid(v->handle, source_port + 4) < 0) goto fail;
    if (v->fn_set_output_port(v->handle, 4, 1) < 0) goto fail;
    v->port_connected = true;
    if (fn_set_freerun(v->handle, 1) < 0) goto fail;
    if (fn_de_open() != 0) goto fail;
    v->de_opened = true;
    if (fn_set_subsample(v->handle, 2, 2) < 0) goto fail; /* 4:2:0 */
    if (fn_set_fb_info(v->handle, width, height, width) < 0) goto fail;

    int fl = fcntl(v->fd, F_GETFL);
    if (fl < 0 || fcntl(v->fd, F_SETFL, fl | O_NONBLOCK) < 0) goto fail;
    return v;

fail:
    vp_vo_close(v);
    return NULL;
}

bool vp_vo_submit(vp_vo_t *v, uint32_t y_phys, uint32_t uv_phys, uint32_t tag) {
    if (!v || !v->handle) return false;
    return v->fn_write_picture(v->handle, y_phys, uv_phys, INT64_C(-1), 0, tag) == 0;
}

int vp_vo_poll_event(vp_vo_t *v, uint32_t rec[6], int timeout_ms) {
    if (!v || v->fd < 0) return -1;
    struct pollfd pfd = { .fd = v->fd, .events = POLLIN, .revents = 0 };
    int rc;
    do { rc = poll(&pfd, 1, timeout_ms); } while (rc < 0 && errno == EINTR);
    if (rc <= 0) return rc;
    if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) return -1;
    if (!(pfd.revents & POLLIN)) return 0;
    memset(rec, 0, 24);
    if (ioctl(v->fd, IOCTL_VO_READ_INFO, rec) < 0) {
        return (errno == EAGAIN) ? 0 : -1;
    }
    return 1;
}

void vp_vo_close(vp_vo_t *v) {
    if (!v) return;
    if (v->handle) {
        if (v->port_connected && v->fn_set_output_port) {
            v->fn_set_output_port(v->handle, 4, 0);
        }
        if (v->fn_close) v->fn_close(v->handle);
    }
    if (v->de_opened && v->fn_de_close) {
        v->fn_de_close();
    }
    if (v->lxv_so) dlclose(v->lxv_so);
    if (v->kad_so) dlclose(v->kad_so);
    free(v);
}

int vp_vo_queue_sizes(vp_vo_t *v, int *displaying, int *displayed) {
    if (!v || !v->handle) return -1;
    if (displaying) *displaying = v->fn_get_displaying ? v->fn_get_displaying(v->handle) : -99;
    if (displayed) *displayed = v->fn_get_displayed ? v->fn_get_displayed(v->handle) : -99;
    return 0;
}

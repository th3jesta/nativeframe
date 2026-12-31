#ifndef NATIVEFRAME_VP_WAYLAND_H
#define NATIVEFRAME_VP_WAYLAND_H

#include <stdbool.h>

typedef struct vp_wayland vp_wayland_t;

vp_wayland_t *vp_wayland_create(const char *app_id);
const char   *vp_wayland_window_id(const vp_wayland_t *wl);
/* Returns true while active, false if user dismissed (any key/mouse/quit/hidden) or compositor failed. */
bool          vp_wayland_poll(vp_wayland_t *wl);
void          vp_wayland_destroy(vp_wayland_t *wl);

#endif

#ifndef NATIVEFRAME_VP_MEDIA_H
#define NATIVEFRAME_VP_MEDIA_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    char  manifest_url[512];
    int   interval_sec;
    bool  shuffle;
    int   panel_off_after_min;
    bool  auto_exif_rotation;
    bool  landscape_fill;   /* scaleMode == "fill" */
    bool  portrait_fill;    /* portraitScaleMode == "fill" (default false = fit with bars) */
    bool  kb_enabled;
    int   kb_fps;           /* 15, 30, or 60 */
    float kb_zoom_min;      /* default 1.00 */
    float kb_zoom_max;      /* default 1.12 */
    float kb_portrait_max;  /* default 1.05 */
    int   crossfade_ms;     /* default 1200 */
} vp_config_t;

typedef struct {
    char *url;
    int   orientation; /* manifest hint, 1..8 */
} vp_photo_item_t;

typedef struct {
    vp_photo_item_t *items;
    size_t           count;
} vp_manifest_t;

typedef struct {
    uint8_t *rgba;
    int      w;
    int      h;
    int      exif_orient; /* 1..8 */
    double   fetch_ms;
    double   decode_ms;
} vp_decoded_t;

typedef struct vp_prefetcher vp_prefetcher_t;

void vp_media_global_init(void);
void vp_media_global_cleanup(void);

bool vp_config_load(const char *path, vp_config_t *cfg);
bool vp_appinfo_read_id(const char *path, char *out_id, size_t out_sz);

bool vp_manifest_fetch(const char *url, vp_manifest_t *out);
void vp_manifest_free(vp_manifest_t *m);

bool vp_photo_fetch_and_decode(const char *url, int manifest_orient, bool auto_exif, vp_decoded_t *out);
void vp_decoded_free(vp_decoded_t *d);

/* Single-slot background prefetcher thread so HTTP + decode never stall rendering. */
vp_prefetcher_t *vp_prefetcher_start(bool auto_exif);
void             vp_prefetcher_request(vp_prefetcher_t *pf, const char *url, int manifest_orient);
/* Returns 1 if ready (moves ownership to *out), 0 if still busy, -1 if failed. */
int              vp_prefetcher_poll(vp_prefetcher_t *pf, vp_decoded_t *out);
void             vp_prefetcher_stop(vp_prefetcher_t *pf);

#endif

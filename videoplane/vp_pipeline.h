#ifndef NATIVEFRAME_VP_PIPELINE_H
#define NATIVEFRAME_VP_PIPELINE_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct vp_pipeline vp_pipeline_t;

vp_pipeline_t *vp_pipeline_open(const char *app_id, const char *window_id,
                                unsigned width, unsigned height);
int            vp_pipeline_source_port(const vp_pipeline_t *p);
bool           vp_pipeline_prepare(vp_pipeline_t *p, unsigned fps);
bool           vp_pipeline_wait_connected(vp_pipeline_t *p, unsigned timeout_ms);
bool           vp_pipeline_set_ready(vp_pipeline_t *p, bool ready);
bool           vp_pipeline_is_revoked(const vp_pipeline_t *p);
void           vp_pipeline_begin_shutdown(vp_pipeline_t *p);
void           vp_pipeline_close(vp_pipeline_t *p);

#ifdef __cplusplus
}
#endif
#endif

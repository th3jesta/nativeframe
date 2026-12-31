#ifndef NATIVEFRAME_VP_VO_H
#define NATIVEFRAME_VP_VO_H

#include <stdint.h>
#include <stdbool.h>

typedef struct vp_vo vp_vo_t;

vp_vo_t *vp_vo_open(unsigned source_port, unsigned fps, unsigned width, unsigned height);
bool     vp_vo_submit(vp_vo_t *vo, uint32_t y_phys, uint32_t uv_phys, uint32_t tag);
int      vp_vo_poll_event(vp_vo_t *vo, uint32_t rec[6], int timeout_ms);
void     vp_vo_close(vp_vo_t *vo);
int      vp_vo_queue_sizes(vp_vo_t *vo, int *displaying, int *displayed);

#endif

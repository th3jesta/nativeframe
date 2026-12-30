#ifndef NATIVEFRAME_VP_GPU_H
#define NATIVEFRAME_VP_GPU_H

#include <stdint.h>
#include <stdbool.h>
#include <GLES2/gl2.h>

#define VP_OUT_W 3840
#define VP_OUT_H 2160
#define VP_MAX_SLOTS 5

typedef struct vp_gpu vp_gpu_t;

typedef struct {
    float orig[2];
    float axis_x[2];
    float axis_y[2];
} vp_uv_xform_t;

vp_gpu_t *vp_gpu_create(int desired_slots);
int       vp_gpu_slot_count(const vp_gpu_t *g);
uint32_t  vp_gpu_slot_y_phys(const vp_gpu_t *g, int slot);
uint32_t  vp_gpu_slot_uv_phys(const vp_gpu_t *g, int slot);

/* Allocate empty GL texture for sliced upload, or upload a horizontal row slice. */
GLuint    vp_gpu_tex_alloc(int w, int h);
void      vp_gpu_tex_upload_rows(GLuint tex, int w, int y, int rows, const uint8_t *rgba_at_y);
void      vp_gpu_tex_destroy(GLuint tex);

/* Compute affine UV transform combining Ken Burns rect (x0,y0,w,h) + EXIF orientation (1..8). */
void      vp_gpu_make_xform(const float rect[4], int exif_orient, vp_uv_xform_t *out);

/* Render single photo or dual-photo crossfade directly into HMA slot Y+UV FBOs and glFinish(). */
void      vp_gpu_render_single(vp_gpu_t *g, int slot, GLuint texA, const vp_uv_xform_t *xfA);
void      vp_gpu_render_crossfade(vp_gpu_t *g, int slot, GLuint texA, const vp_uv_xform_t *xfA,
                                  GLuint texB, const vp_uv_xform_t *xfB, float mix_alpha);
void      vp_gpu_finish(void);
void      vp_gpu_destroy(vp_gpu_t *g);

#endif

#define _POSIX_C_SOURCE 200809L
#include "vp_gpu.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2ext.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#define DRM_ABGR8888          UINT32_C(0x34324241)
#define IOCTL_HMA_ALLOC       UINT32_C(0xc01c6805)
#define IOCTL_HMA_EXPORT_DMA  UINT32_C(0x80046809)

struct hma_alloc_req {
    char     pool[16];
    uint32_t size;
    uint32_t alignment;
    uint32_t phys_addr;
};

typedef struct {
    int         hma_fd;
    int         dma_fd;
    uint32_t    phys;
    size_t      size;
    void       *mapped;
    EGLImageKHR img;
    GLuint      tex;
    GLuint      fbo;
} hma_plane_t;

typedef struct {
    hma_plane_t y;
    hma_plane_t uv;
} hma_slot_t;

struct vp_gpu {
    EGLDisplay dpy;
    EGLContext ctx;
    EGLSurface surf;
    PFNEGLCREATEIMAGEKHRPROC create_img;
    PFNEGLDESTROYIMAGEKHRPROC destroy_img;
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC img_target_tex;

    hma_slot_t slots[VP_MAX_SLOTS];
    int        nslots;

    GLuint vbo;
    /* Single-photo fast shaders (no branch, 1 texture) */
    GLuint prog_y1, prog_uv1;
    GLint  uY1_tex, uY1_orig, uY1_axX, uY1_axY, uY1_invOut;
    GLint  uUV1_tex, uUV1_orig, uUV1_axX, uUV1_axY, uUV1_invOut;
    /* Dual-photo crossfade shaders */
    GLuint prog_y2, prog_uv2;
    GLint  uY2_texA, uY2_texB, uY2_origA, uY2_axXA, uY2_axYA, uY2_origB, uY2_axXB, uY2_axYB, uY2_mix, uY2_invOut;
    GLint  uUV2_texA, uUV2_texB, uUV2_origA, uUV2_axXA, uUV2_axYA, uUV2_origB, uUV2_axXB, uUV2_axYB, uUV2_mix, uUV2_invOut;
};

static const char *k_vs =
    "attribute vec2 a_pos;\n"
    "void main() { gl_Position = vec4(a_pos, 0.0, 1.0); }\n";

static const char *k_fs_y1 =
    "precision highp float;\n"
    "uniform sampler2D u_tex;\n"
    "uniform vec2 u_orig, u_axX, u_axY, u_invOut;\n"
    "mediump float lumaAt(float px, float py) {\n"
    "    vec2 s = vec2(px + 0.5, py + 0.5) * u_invOut;\n"
    "    vec2 uv = u_orig + s.x * u_axX + s.y * u_axY;\n"
    "    mediump vec3 c = (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) ? vec3(0.0) : texture2D(u_tex, uv).rgb;\n"
    "    return 0.0627451 + dot(c, vec3(0.1825859, 0.6142306, 0.0620071));\n"
    "}\n"
    "void main() {\n"
    "    float x0 = floor(gl_FragCoord.x) * 4.0;\n"
    "    float y  = floor(gl_FragCoord.y);\n"
    "    gl_FragColor = vec4(lumaAt(x0, y), lumaAt(x0 + 1.0, y), lumaAt(x0 + 2.0, y), lumaAt(x0 + 3.0, y));\n"
    "}\n";

static const char *k_fs_uv1 =
    "precision highp float;\n"
    "uniform sampler2D u_tex;\n"
    "uniform vec2 u_orig, u_axX, u_axY, u_invOut;\n"
    "mediump vec2 chromaAt(float px, float py) {\n"
    "    vec2 s = vec2(px + 1.0, py + 1.0) * u_invOut;\n"
    "    vec2 uv = u_orig + s.x * u_axX + s.y * u_axY;\n"
    "    mediump vec3 c = (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) ? vec3(0.0) : texture2D(u_tex, uv).rgb;\n"
    "    return vec2(\n"
    "        0.5019608 + dot(c, vec3(-0.1006437, -0.3385720,  0.4392157)),\n"
    "        0.5019608 + dot(c, vec3( 0.4392157, -0.3989422, -0.0402735))\n"
    "    );\n"
    "}\n"
    "void main() {\n"
    "    float x0 = floor(gl_FragCoord.x) * 4.0;\n"
    "    float y  = floor(gl_FragCoord.y) * 2.0;\n"
    "    gl_FragColor = vec4(chromaAt(x0, y), chromaAt(x0 + 2.0, y));\n"
    "}\n";

static const char *k_fs_y2 =
    "precision highp float;\n"
    "uniform sampler2D u_texA, u_texB;\n"
    "uniform vec2 u_origA, u_axXA, u_axYA;\n"
    "uniform vec2 u_origB, u_axXB, u_axYB;\n"
    "uniform float u_mix;\n"
    "uniform vec2 u_invOut;\n"
    "mediump float lumaAt(float px, float py) {\n"
    "    vec2 s = vec2(px + 0.5, py + 0.5) * u_invOut;\n"
    "    vec2 uvA = u_origA + s.x * u_axXA + s.y * u_axYA;\n"
    "    vec2 uvB = u_origB + s.x * u_axXB + s.y * u_axYB;\n"
    "    mediump vec3 cA = (uvA.x < 0.0 || uvA.x > 1.0 || uvA.y < 0.0 || uvA.y > 1.0) ? vec3(0.0) : texture2D(u_texA, uvA).rgb;\n"
    "    mediump vec3 cB = (uvB.x < 0.0 || uvB.x > 1.0 || uvB.y < 0.0 || uvB.y > 1.0) ? vec3(0.0) : texture2D(u_texB, uvB).rgb;\n"
    "    mediump vec3 c = mix(cA, cB, u_mix);\n"
    "    return 0.0627451 + dot(c, vec3(0.1825859, 0.6142306, 0.0620071));\n"
    "}\n"
    "void main() {\n"
    "    float x0 = floor(gl_FragCoord.x) * 4.0;\n"
    "    float y  = floor(gl_FragCoord.y);\n"
    "    gl_FragColor = vec4(lumaAt(x0, y), lumaAt(x0 + 1.0, y), lumaAt(x0 + 2.0, y), lumaAt(x0 + 3.0, y));\n"
    "}\n";

static const char *k_fs_uv2 =
    "precision highp float;\n"
    "uniform sampler2D u_texA, u_texB;\n"
    "uniform vec2 u_origA, u_axXA, u_axYA;\n"
    "uniform vec2 u_origB, u_axXB, u_axYB;\n"
    "uniform float u_mix;\n"
    "uniform vec2 u_invOut;\n"
    "mediump vec2 chromaAt(float px, float py) {\n"
    "    vec2 s = vec2(px + 1.0, py + 1.0) * u_invOut;\n"
    "    vec2 uvA = u_origA + s.x * u_axXA + s.y * u_axYA;\n"
    "    vec2 uvB = u_origB + s.x * u_axXB + s.y * u_axYB;\n"
    "    mediump vec3 cA = (uvA.x < 0.0 || uvA.x > 1.0 || uvA.y < 0.0 || uvA.y > 1.0) ? vec3(0.0) : texture2D(u_texA, uvA).rgb;\n"
    "    mediump vec3 cB = (uvB.x < 0.0 || uvB.x > 1.0 || uvB.y < 0.0 || uvB.y > 1.0) ? vec3(0.0) : texture2D(u_texB, uvB).rgb;\n"
    "    mediump vec3 c = mix(cA, cB, u_mix);\n"
    "    return vec2(\n"
    "        0.5019608 + dot(c, vec3(-0.1006437, -0.3385720,  0.4392157)),\n"
    "        0.5019608 + dot(c, vec3( 0.4392157, -0.3989422, -0.0402735))\n"
    "    );\n"
    "}\n"
    "void main() {\n"
    "    float x0 = floor(gl_FragCoord.x) * 4.0;\n"
    "    float y  = floor(gl_FragCoord.y) * 2.0;\n"
    "    gl_FragColor = vec4(chromaAt(x0, y), chromaAt(x0 + 2.0, y));\n"
    "}\n";

static GLuint make_shader(GLenum type, const char *src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetShaderInfoLog(s, sizeof(log), NULL, log);
        fprintf(stderr, "vp_gpu: shader compile failed: %s\n", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static GLuint make_program(const char *vs, const char *fs) {
    GLuint v = make_shader(GL_VERTEX_SHADER, vs);
    GLuint f = make_shader(GL_FRAGMENT_SHADER, fs);
    if (!v || !f) { if (v) glDeleteShader(v); if (f) glDeleteShader(f); return 0; }
    GLuint p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "a_pos");
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetProgramInfoLog(p, sizeof(log), NULL, log);
        fprintf(stderr, "vp_gpu: program link failed: %s\n", log);
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

static void destroy_plane(vp_gpu_t *g, hma_plane_t *p) {
    if (p->fbo) { glDeleteFramebuffers(1, &p->fbo); p->fbo = 0; }
    if (p->tex) { glDeleteTextures(1, &p->tex); p->tex = 0; }
    if (p->img && p->img != EGL_NO_IMAGE_KHR && g->destroy_img) {
        g->destroy_img(g->dpy, p->img);
        p->img = EGL_NO_IMAGE_KHR;
    }
    if (p->mapped && p->mapped != MAP_FAILED) { munmap(p->mapped, p->size); p->mapped = NULL; }
    if (p->dma_fd >= 0) { close(p->dma_fd); p->dma_fd = -1; }
    if (p->hma_fd >= 0) { close(p->hma_fd); p->hma_fd = -1; }
}

static bool alloc_plane(vp_gpu_t *g, hma_plane_t *p, int rgba_w, int h, int pitch) {
    memset(p, 0, sizeof(*p));
    p->hma_fd = -1;
    p->dma_fd = -1;
    p->img = EGL_NO_IMAGE_KHR;

    size_t raw = (size_t)pitch * (size_t)h;
    p->size = (raw + 0x7fffu) & ~(size_t)0x7fffu;

    p->hma_fd = open("/dev/hma", O_RDWR | O_CLOEXEC);
    if (p->hma_fd < 0) return false;

    struct hma_alloc_req req;
    memset(&req, 0, sizeof(req));
    snprintf(req.pool, sizeof(req.pool), "photofb");
    req.size = (uint32_t)p->size;
    req.alignment = 0x8000u;
    if (ioctl(p->hma_fd, IOCTL_HMA_ALLOC, &req) < 0 || (req.phys_addr & 0x7fffu)) {
        destroy_plane(g, p);
        return false;
    }
    p->phys = req.phys_addr;

    p->mapped = mmap(NULL, p->size, PROT_READ | PROT_WRITE, MAP_SHARED, p->hma_fd, 0);
    if (p->mapped == MAP_FAILED) {
        p->mapped = NULL;
        destroy_plane(g, p);
        return false;
    }

    if (ioctl(p->hma_fd, IOCTL_HMA_EXPORT_DMA, &p->dma_fd) < 0 || p->dma_fd < 0) {
        destroy_plane(g, p);
        return false;
    }

    EGLint attrs[] = {
        EGL_WIDTH, rgba_w,
        EGL_HEIGHT, h,
        EGL_LINUX_DRM_FOURCC_EXT, (EGLint)DRM_ABGR8888,
        EGL_DMA_BUF_PLANE0_FD_EXT, p->dma_fd,
        EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0,
        EGL_DMA_BUF_PLANE0_PITCH_EXT, pitch,
        EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, 0,
        EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, 0,
        EGL_NONE
    };
    p->img = g->create_img(g->dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, attrs);
    if (p->img == EGL_NO_IMAGE_KHR) {
        destroy_plane(g, p);
        return false;
    }

    glGenTextures(1, &p->tex);
    glBindTexture(GL_TEXTURE_2D, p->tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    g->img_target_tex(GL_TEXTURE_2D, (GLeglImageOES)p->img);

    glGenFramebuffers(1, &p->fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, p->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, p->tex, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        destroy_plane(g, p);
        return false;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return true;
}

vp_gpu_t *vp_gpu_create(int desired_slots) {
    if (desired_slots < 3) desired_slots = 3;
    if (desired_slots > VP_MAX_SLOTS) desired_slots = VP_MAX_SLOTS;

    vp_gpu_t *g = (vp_gpu_t *)calloc(1, sizeof(*g));
    if (!g) return NULL;
    g->dpy = EGL_NO_DISPLAY;
    g->ctx = EGL_NO_CONTEXT;
    g->surf = EGL_NO_SURFACE;
    for (int i = 0; i < VP_MAX_SLOTS; i++) {
        g->slots[i].y.hma_fd = g->slots[i].y.dma_fd = -1;
        g->slots[i].uv.hma_fd = g->slots[i].uv.dma_fd = -1;
    }

    g->dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (g->dpy == EGL_NO_DISPLAY || !eglInitialize(g->dpy, NULL, NULL)) goto fail;

    EGLint cfg_attrs[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_NONE
    };
    EGLConfig cfg;
    EGLint ncfg = 0;
    if (!eglChooseConfig(g->dpy, cfg_attrs, &cfg, 1, &ncfg) || ncfg < 1) goto fail;
    if (!eglBindAPI(EGL_OPENGL_ES_API)) goto fail;

    EGLint pbuf_attrs[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
    EGLint ctx_attrs[]  = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    g->surf = eglCreatePbufferSurface(g->dpy, cfg, pbuf_attrs);
    g->ctx  = eglCreateContext(g->dpy, cfg, EGL_NO_CONTEXT, ctx_attrs);
    if (g->surf == EGL_NO_SURFACE || g->ctx == EGL_NO_CONTEXT) goto fail;
    if (!eglMakeCurrent(g->dpy, g->surf, g->surf, g->ctx)) goto fail;

    g->create_img     = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    g->destroy_img    = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
    g->img_target_tex = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    if (!g->create_img || !g->destroy_img || !g->img_target_tex) goto fail;

    for (int i = 0; i < desired_slots; i++) {
        if (!alloc_plane(g, &g->slots[i].y, VP_OUT_W / 4, VP_OUT_H, VP_OUT_W)) break;
        if (!alloc_plane(g, &g->slots[i].uv, VP_OUT_W / 4, VP_OUT_H / 2, VP_OUT_W)) {
            destroy_plane(g, &g->slots[i].y);
            break;
        }
        g->nslots++;
    }
    if (g->nslots < 3) goto fail;

    g->prog_y1  = make_program(k_vs, k_fs_y1);
    g->prog_uv1 = make_program(k_vs, k_fs_uv1);
    g->prog_y2  = make_program(k_vs, k_fs_y2);
    g->prog_uv2 = make_program(k_vs, k_fs_uv2);
    if (!g->prog_y1 || !g->prog_uv1 || !g->prog_y2 || !g->prog_uv2) goto fail;

    g->uY1_tex    = glGetUniformLocation(g->prog_y1, "u_tex");
    g->uY1_orig   = glGetUniformLocation(g->prog_y1, "u_orig");
    g->uY1_axX    = glGetUniformLocation(g->prog_y1, "u_axX");
    g->uY1_axY    = glGetUniformLocation(g->prog_y1, "u_axY");
    g->uY1_invOut = glGetUniformLocation(g->prog_y1, "u_invOut");

    g->uUV1_tex    = glGetUniformLocation(g->prog_uv1, "u_tex");
    g->uUV1_orig   = glGetUniformLocation(g->prog_uv1, "u_orig");
    g->uUV1_axX    = glGetUniformLocation(g->prog_uv1, "u_axX");
    g->uUV1_axY    = glGetUniformLocation(g->prog_uv1, "u_axY");
    g->uUV1_invOut = glGetUniformLocation(g->prog_uv1, "u_invOut");

    g->uY2_texA   = glGetUniformLocation(g->prog_y2, "u_texA");
    g->uY2_texB   = glGetUniformLocation(g->prog_y2, "u_texB");
    g->uY2_origA  = glGetUniformLocation(g->prog_y2, "u_origA");
    g->uY2_axXA   = glGetUniformLocation(g->prog_y2, "u_axXA");
    g->uY2_axYA   = glGetUniformLocation(g->prog_y2, "u_axYA");
    g->uY2_origB  = glGetUniformLocation(g->prog_y2, "u_origB");
    g->uY2_axXB   = glGetUniformLocation(g->prog_y2, "u_axXB");
    g->uY2_axYB   = glGetUniformLocation(g->prog_y2, "u_axYB");
    g->uY2_mix    = glGetUniformLocation(g->prog_y2, "u_mix");
    g->uY2_invOut = glGetUniformLocation(g->prog_y2, "u_invOut");

    g->uUV2_texA   = glGetUniformLocation(g->prog_uv2, "u_texA");
    g->uUV2_texB   = glGetUniformLocation(g->prog_uv2, "u_texB");
    g->uUV2_origA  = glGetUniformLocation(g->prog_uv2, "u_origA");
    g->uUV2_axXA   = glGetUniformLocation(g->prog_uv2, "u_axXA");
    g->uUV2_axYA   = glGetUniformLocation(g->prog_uv2, "u_axYA");
    g->uUV2_origB  = glGetUniformLocation(g->prog_uv2, "u_origB");
    g->uUV2_axXB   = glGetUniformLocation(g->prog_uv2, "u_axXB");
    g->uUV2_axYB   = glGetUniformLocation(g->prog_uv2, "u_axYB");
    g->uUV2_mix    = glGetUniformLocation(g->prog_uv2, "u_mix");
    g->uUV2_invOut = glGetUniformLocation(g->prog_uv2, "u_invOut");

    static const float quad[8] = { -1.f, -1.f,  1.f, -1.f,  -1.f, 1.f,  1.f, 1.f };
    glGenBuffers(1, &g->vbo);
    glBindBuffer(GL_ARRAY_BUFFER, g->vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
    return g;

fail:
    vp_gpu_destroy(g);
    return NULL;
}

int vp_gpu_slot_count(const vp_gpu_t *g) { return g ? g->nslots : 0; }
uint32_t vp_gpu_slot_y_phys(const vp_gpu_t *g, int s) { return g->slots[s].y.phys; }
uint32_t vp_gpu_slot_uv_phys(const vp_gpu_t *g, int s) { return g->slots[s].uv.phys; }

GLuint vp_gpu_tex_alloc(int w, int h) {
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    return tex;
}

void vp_gpu_tex_upload_rows(GLuint tex, int w, int y, int rows, const uint8_t *rgba_at_y) {
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, y, w, rows, GL_RGBA, GL_UNSIGNED_BYTE, rgba_at_y);
}

void vp_gpu_tex_destroy(GLuint tex) {
    if (tex) glDeleteTextures(1, &tex);
}

static void map_exif(float dx, float dy, int orient, float out[2]) {
    switch (orient) {
        case 2: out[0] = 1.0f - dx; out[1] = dy;        break;
        case 3: out[0] = 1.0f - dx; out[1] = 1.0f - dy; break;
        case 4: out[0] = dx;        out[1] = 1.0f - dy; break;
        case 5: out[0] = dy;        out[1] = dx;        break;
        case 6: out[0] = dy;        out[1] = 1.0f - dx; break;
        case 7: out[0] = 1.0f - dy; out[1] = 1.0f - dx; break;
        case 8: out[0] = 1.0f - dy; out[1] = dx;        break;
        default: out[0] = dx;       out[1] = dy;        break;
    }
}

void vp_gpu_make_xform(const float rect[4], int exif_orient, vp_uv_xform_t *out) {
    float p00[2], p10[2], p01[2];
    map_exif(rect[0],           rect[1],           exif_orient, p00);
    map_exif(rect[0] + rect[2], rect[1],           exif_orient, p10);
    map_exif(rect[0],           rect[1] + rect[3], exif_orient, p01);
    out->orig[0]   = p00[0];
    out->orig[1]   = p00[1];
    out->axis_x[0] = p10[0] - p00[0];
    out->axis_x[1] = p10[1] - p00[1];
    out->axis_y[0] = p01[0] - p00[0];
    out->axis_y[1] = p01[1] - p00[1];
}

void vp_gpu_render_single(vp_gpu_t *g, int slot, GLuint texA, const vp_uv_xform_t *xfA) {
    glBindBuffer(GL_ARRAY_BUFFER, g->vbo);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, (void *)0);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texA);

    glBindFramebuffer(GL_FRAMEBUFFER, g->slots[slot].y.fbo);
    glViewport(0, 0, VP_OUT_W / 4, VP_OUT_H);
    glUseProgram(g->prog_y1);
    glUniform1i(g->uY1_tex, 0);
    glUniform2fv(g->uY1_orig, 1, xfA->orig);
    glUniform2fv(g->uY1_axX, 1, xfA->axis_x);
    glUniform2fv(g->uY1_axY, 1, xfA->axis_y);
    glUniform2f(g->uY1_invOut, 1.0f / VP_OUT_W, 1.0f / VP_OUT_H);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    glBindFramebuffer(GL_FRAMEBUFFER, g->slots[slot].uv.fbo);
    glViewport(0, 0, VP_OUT_W / 4, VP_OUT_H / 2);
    glUseProgram(g->prog_uv1);
    glUniform1i(g->uUV1_tex, 0);
    glUniform2fv(g->uUV1_orig, 1, xfA->orig);
    glUniform2fv(g->uUV1_axX, 1, xfA->axis_x);
    glUniform2fv(g->uUV1_axY, 1, xfA->axis_y);
    glUniform2f(g->uUV1_invOut, 1.0f / VP_OUT_W, 1.0f / VP_OUT_H);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    glFinish();
}

void vp_gpu_render_crossfade(vp_gpu_t *g, int slot, GLuint texA, const vp_uv_xform_t *xfA,
                             GLuint texB, const vp_uv_xform_t *xfB, float mix_alpha) {
    glBindBuffer(GL_ARRAY_BUFFER, g->vbo);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, (void *)0);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texA);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, texB);

    glBindFramebuffer(GL_FRAMEBUFFER, g->slots[slot].y.fbo);
    glViewport(0, 0, VP_OUT_W / 4, VP_OUT_H);
    glUseProgram(g->prog_y2);
    glUniform1i(g->uY2_texA, 0);
    glUniform1i(g->uY2_texB, 1);
    glUniform2fv(g->uY2_origA, 1, xfA->orig);
    glUniform2fv(g->uY2_axXA, 1, xfA->axis_x);
    glUniform2fv(g->uY2_axYA, 1, xfA->axis_y);
    glUniform2fv(g->uY2_origB, 1, xfB->orig);
    glUniform2fv(g->uY2_axXB, 1, xfB->axis_x);
    glUniform2fv(g->uY2_axYB, 1, xfB->axis_y);
    glUniform1f(g->uY2_mix, mix_alpha);
    glUniform2f(g->uY2_invOut, 1.0f / VP_OUT_W, 1.0f / VP_OUT_H);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    glBindFramebuffer(GL_FRAMEBUFFER, g->slots[slot].uv.fbo);
    glViewport(0, 0, VP_OUT_W / 4, VP_OUT_H / 2);
    glUseProgram(g->prog_uv1);
    glUniform1i(g->uUV1_tex, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texA);
    glUniform2fv(g->uUV1_orig, 1, xfA->orig);
    glUniform2fv(g->uUV1_axX, 1, xfA->axis_x);
    glUniform2fv(g->uUV1_axY, 1, xfA->axis_y);
    glUniform2f(g->uUV1_invOut, 1.0f / VP_OUT_W, 1.0f / VP_OUT_H);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    glEnable(GL_BLEND);
    glBlendColor(0.f, 0.f, 0.f, mix_alpha);
    glBlendFunc(GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA);
    glBindTexture(GL_TEXTURE_2D, texB);
    glUniform2fv(g->uUV1_orig, 1, xfB->orig);
    glUniform2fv(g->uUV1_axX, 1, xfB->axis_x);
    glUniform2fv(g->uUV1_axY, 1, xfB->axis_y);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glDisable(GL_BLEND);

    glFinish();
}

void vp_gpu_finish(void) { glFinish(); }

void vp_gpu_destroy(vp_gpu_t *g) {
    if (!g) return;
    if (g->ctx != EGL_NO_CONTEXT) {
        if (g->prog_y1)  glDeleteProgram(g->prog_y1);
        if (g->prog_uv1) glDeleteProgram(g->prog_uv1);
        if (g->prog_y2)  glDeleteProgram(g->prog_y2);
        if (g->prog_uv2) glDeleteProgram(g->prog_uv2);
        if (g->vbo)      glDeleteBuffers(1, &g->vbo);
        for (int i = 0; i < VP_MAX_SLOTS; i++) {
            destroy_plane(g, &g->slots[i].y);
            destroy_plane(g, &g->slots[i].uv);
        }
        eglMakeCurrent(g->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroyContext(g->dpy, g->ctx);
    }
    if (g->surf != EGL_NO_SURFACE) eglDestroySurface(g->dpy, g->surf);
    if (g->dpy != EGL_NO_DISPLAY)  eglTerminate(g->dpy);
    free(g);
}

#define _POSIX_C_SOURCE 200809L
#include <libgen.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#include "vp_wayland.h"
#include "vp_pipeline.h"
#include "vp_gpu.h"
#include "vp_vo.h"
#include "vp_media.h"
#include <GLES2/gl2.h>

#define SLICE_ROWS 256

static volatile sig_atomic_t g_quit = 0;
static void on_signal(int sig) { (void)sig; g_quit = 1; }

static double mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}

static float frand01(void) {
    return (float)(rand() & 0x7fff) / 32767.0f;
}

typedef struct {
    GLuint tex;
    int    w, h;        /* raw texture dimensions */
    int    eff_w, eff_h;/* post-EXIF dimensions */
    int    orient;      /* 1..8 */
    bool   is_portrait;
    /* Ken Burns trajectory */
    float  zoom0, zoom1;
    float  fx0, fy0, fx1, fy1;
    double start_ms;
    double dur_ms;
} active_photo_t;

static void plan_ken_burns(active_photo_t *p, const vp_config_t *cfg, double now) {
    p->start_ms = now;
    p->dur_ms   = (double)cfg->interval_sec * 1000.0 + (double)cfg->crossfade_ms;
    if (!cfg->kb_enabled) {
        p->zoom0 = p->zoom1 = 1.0f;
        p->fx0 = p->fx1 = 0.5f;
        p->fy0 = p->fy1 = 0.5f;
        return;
    }
    float zmin = cfg->kb_zoom_min;
    float zmax = p->is_portrait ? cfg->kb_portrait_max : cfg->kb_zoom_max;
    bool zoom_in = (rand() & 1) != 0;
    p->zoom0 = zoom_in ? zmin : zmax;
    p->zoom1 = zoom_in ? zmax : zmin;

    /* Pick gentle organic focus drift */
    p->fx0 = 0.15f + 0.70f * frand01();
    p->fy0 = 0.15f + 0.70f * frand01();
    p->fx1 = 0.15f + 0.70f * frand01();
    p->fy1 = 0.15f + 0.70f * frand01();
}

static void eval_photo_xform(const active_photo_t *p, const vp_config_t *cfg, double now, vp_uv_xform_t *out) {
    double u = (p->dur_ms > 0.0) ? ((now - p->start_ms) / p->dur_ms) : 0.0;
    if (u < 0.0) u = 0.0;
    if (u > 1.0) u = 1.0;
    float e = 0.5f - 0.5f * cosf((float)(u * 3.141592653589793));

    float zoom = p->zoom0 + (p->zoom1 - p->zoom0) * e;
    float fx   = p->fx0   + (p->fx1   - p->fx0)   * e;
    float fy   = p->fy0   + (p->fy1   - p->fy0)   * e;

    float scr_ar = (float)VP_OUT_W / (float)VP_OUT_H;
    float img_ar = (float)p->eff_w / (float)p->eff_h;
    bool fill = p->is_portrait ? cfg->portrait_fill : cfg->landscape_fill;

    float base_w, base_h;
    if (fill) {
        if (img_ar >= scr_ar) {
            base_h = 1.0f;
            base_w = scr_ar / img_ar;
        } else {
            base_w = 1.0f;
            base_h = img_ar / scr_ar;
        }
    } else {
        /* Fit with pure black bars (default for portraits) */
        if (img_ar >= scr_ar) {
            base_w = 1.0f;
            base_h = img_ar / scr_ar;
        } else {
            base_h = 1.0f;
            base_w = scr_ar / img_ar; /* > 1.0 -> centered pillarbox bars */
        }
    }

    float w = base_w / zoom;
    float h = base_h / zoom;
    float x0 = (w <= 1.0f) ? (fx * (1.0f - w)) : (0.5f - 0.5f * w);
    float y0 = (h <= 1.0f) ? (fy * (1.0f - h)) : (0.5f - 0.5f * h);
    float rect[4] = { x0, y0, w, h };
    vp_gpu_make_xform(rect, p->orient, out);
}

static void shuffle_order(size_t *ord, size_t n, bool do_shuffle) {
    for (size_t i = 0; i < n; i++) ord[i] = i;
    if (!do_shuffle || n < 2) return;
    for (size_t i = n - 1; i > 0; i--) {
        size_t j = (size_t)rand() % (i + 1);
        size_t t = ord[i]; ord[i] = ord[j]; ord[j] = t;
    }
}


/* Bake EXIF orientation into pixels once so crossfade sampling stays axis-aligned. */
static void rotate_decoded_upright(vp_decoded_t *img) {
    int o = img->exif_orient;
    if (o <= 1 || o > 8 || !img->rgba) return;
    int w = img->w, h = img->h;
    int dw = (o >= 5) ? h : w;
    int dh = (o >= 5) ? w : h;
    uint8_t *dst = (uint8_t *)malloc((size_t)dw * (size_t)dh * 4);
    if (!dst) return;
    for (int y = 0; y < h; y++) {
        const uint8_t *src = img->rgba + (size_t)y * (size_t)w * 4;
        for (int x = 0; x < w; x++) {
            int dx = x, dy = y;
            switch (o) {
                case 2: dx = w - 1 - x; dy = y; break;
                case 3: dx = w - 1 - x; dy = h - 1 - y; break;
                case 4: dx = x; dy = h - 1 - y; break;
                case 5: dx = y; dy = x; break;
                case 6: dx = h - 1 - y; dy = x; break;
                case 7: dx = h - 1 - y; dy = w - 1 - x; break;
                case 8: dx = y; dy = w - 1 - x; break;
            }
            memcpy(dst + ((size_t)dy * (size_t)dw + (size_t)dx) * 4, src + (size_t)x * 4, 4);
        }
    }
    free(img->rgba);
    img->rgba = dst;
    img->w = dw;
    img->h = dh;
    img->exif_orient = 1;
}

static void set_photo_meta(active_photo_t *p, GLuint tex, int w, int h, int orient) {
    p->tex = tex;
    p->w = w;
    p->h = h;
    p->orient = orient;
    if (orient >= 5 && orient <= 8) {
        p->eff_w = h; p->eff_h = w;
    } else {
        p->eff_w = w; p->eff_h = h;
    }
    p->is_portrait = (p->eff_h > p->eff_w);
}

int main(void) {
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    srand((unsigned)(time(NULL) ^ getpid()));

    /* Resolve executable directory for appinfo.json and config.json */
    char exe_path[512] = {0};
    char base_dir[512] = ".";
    ssize_t elen = readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1);
    if (elen > 0) {
        exe_path[elen] = 0;
        snprintf(base_dir, sizeof(base_dir), "%s", dirname(exe_path));
    }

    FILE *logf = fopen("/tmp/nativeframe-vp.log", "w");
    if (!logf) logf = stderr;
    setvbuf(logf, NULL, _IOLBF, 0); if (logf != stderr) dup2(fileno(logf), 2);

    char cfg_path[600], appinfo_path[600];
    snprintf(cfg_path, sizeof(cfg_path), "%s/config.json", base_dir);
    snprintf(appinfo_path, sizeof(appinfo_path), "%s/appinfo.json", base_dir);

    char app_id[128] = "com.webos.app.screensaver";
    vp_appinfo_read_id(appinfo_path, app_id, sizeof(app_id));

    vp_config_t cfg;
    vp_config_load(cfg_path, &cfg);
    fprintf(logf, "nativeframe-vp 0.4.0-dev start: app_id=%s fps=%d interval=%ds kb=%d zoom=%.2f..%.2f xfade=%dms panelOff=%dmin\n",
            app_id, cfg.kb_fps, cfg.interval_sec, cfg.kb_enabled ? 1 : 0,
            cfg.kb_zoom_min, cfg.kb_zoom_max, cfg.crossfade_ms, cfg.panel_off_after_min);

    vp_media_global_init();

    vp_manifest_t mf;
    if (!vp_manifest_fetch(cfg.manifest_url, &mf)) {
        fprintf(logf, "FATAL: manifest fetch failed\n");
        vp_media_global_cleanup();
        if (logf != stderr) fclose(logf);
        return 1;
    }
    fprintf(logf, "manifest loaded: %zu photos\n", mf.count);

    size_t *order = (size_t *)malloc(mf.count * sizeof(size_t));
    shuffle_order(order, mf.count, cfg.shuffle);
    size_t cursor = 0;

    /* Decode first photo before bringing up video plane so first frame appears immediately */
    vp_decoded_t first_img;
    bool got_first = false;
    for (size_t tries = 0; tries < mf.count && tries < 10; tries++) {
        size_t idx = order[cursor];
        cursor = (cursor + 1) % mf.count;
        if (vp_photo_fetch_and_decode(mf.items[idx].url, mf.items[idx].orientation, cfg.auto_exif_rotation, &first_img)) {
            fprintf(logf, "first photo decoded: %dx%d orient=%d fetch=%.1fms decode=%.1fms\n",
                    first_img.w, first_img.h, first_img.exif_orient, first_img.fetch_ms, first_img.decode_ms);
            got_first = true;
            break;
        }
    }
    if (!got_first) {
        fprintf(logf, "FATAL: unable to decode initial photo\n");
        free(order); vp_manifest_free(&mf); vp_media_global_cleanup();
        if (logf != stderr) fclose(logf);
        return 2;
    }

    vp_wayland_t *wl = vp_wayland_create(app_id);
    if (!wl) {
        fprintf(logf, "FATAL: vp_wayland_create failed\n");
        vp_decoded_free(&first_img); free(order); vp_manifest_free(&mf); vp_media_global_cleanup();
        if (logf != stderr) fclose(logf);
        return 3;
    }

    vp_pipeline_t *pipe = vp_pipeline_open(app_id, vp_wayland_window_id(wl), VP_OUT_W, VP_OUT_H);
    if (!pipe) {
        fprintf(logf, "FATAL: vp_pipeline_open failed\n");
        vp_wayland_destroy(wl); vp_decoded_free(&first_img); free(order); vp_manifest_free(&mf); vp_media_global_cleanup();
        if (logf != stderr) fclose(logf);
        return 4;
    }

    vp_gpu_t *gpu = vp_gpu_create(5);
    if (!gpu) {
        fprintf(logf, "FATAL: vp_gpu_create failed\n");
        vp_pipeline_close(pipe); vp_wayland_destroy(wl); vp_decoded_free(&first_img); free(order); vp_manifest_free(&mf); vp_media_global_cleanup();
        if (logf != stderr) fclose(logf);
        return 5;
    }
    int nslots = vp_gpu_slot_count(gpu);
    fprintf(logf, "GPU ready: %d HMA 4K YUV420 slots\n", nslots);

    /* Upload first texture */
    active_photo_t cur = {0}, nxt = {0};
    GLuint t0 = vp_gpu_tex_alloc(first_img.w, first_img.h);
    rotate_decoded_upright(&first_img);
    vp_gpu_tex_upload_rows(t0, first_img.w, 0, first_img.h, first_img.rgba);
    glBindTexture(GL_TEXTURE_2D, t0);
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    vp_gpu_finish();
    set_photo_meta(&cur, t0, first_img.w, first_img.h, first_img.exif_orient);
    vp_decoded_free(&first_img);

    if (!vp_pipeline_prepare(pipe, (unsigned)cfg.kb_fps)) {
        fprintf(logf, "FATAL: vp_pipeline_prepare failed\n");
        vp_gpu_tex_destroy(cur.tex); vp_gpu_destroy(gpu); vp_pipeline_close(pipe); vp_wayland_destroy(wl);
        free(order); vp_manifest_free(&mf); vp_media_global_cleanup();
        if (logf != stderr) fclose(logf);
        return 6;
    }

    vp_vo_t *vo = vp_vo_open((unsigned)vp_pipeline_source_port(pipe), (unsigned)cfg.kb_fps, VP_OUT_W, VP_OUT_H);
    if (!vo || !vp_pipeline_wait_connected(pipe, 5000)) {
        fprintf(logf, "FATAL: vp_vo_open or connect failed\n");
        if (vo) vp_vo_close(vo);
        vp_gpu_tex_destroy(cur.tex); vp_gpu_destroy(gpu); vp_pipeline_close(pipe); vp_wayland_destroy(wl);
        free(order); vp_manifest_free(&mf); vp_media_global_cleanup();
        if (logf != stderr) fclose(logf);
        return 7;
    }

    vp_prefetcher_t *pf = vp_prefetcher_start(cfg.auto_exif_rotation);

    double t_start = mono_ms();
    double panel_off_deadline = (cfg.panel_off_after_min > 0)
        ? (t_start + (double)cfg.panel_off_after_min * 60000.0) : 0.0;
    bool trigger_panel_off = false;

    plan_ken_burns(&cur, &cfg, t_start);
    double next_switch_ms = t_start + (double)cfg.interval_sec * 1000.0;

    /* Prefetch & sliced-upload state */
    bool prefetch_in_flight = false;
    bool uploading = false;
    bool next_ready = false;
    vp_decoded_t up_buf = {0};
    int up_y = 0;

    bool in_xfade = false;
    double xfade_start_ms = 0.0;

    /* Kick off first background prefetch right away */
    if (mf.count > 1) {
        size_t idx = order[cursor];
        cursor = (cursor + 1) % mf.count;
        vp_prefetcher_request(pf, mf.items[idx].url, mf.items[idx].orientation);
        prefetch_in_flight = true;
    }

    double frame_period = 1000.0 / (double)cfg.kb_fps;
    uint32_t frame_num = 0;
    double t_loop0 = mono_ms();
    struct rusage ru0, ru1;
    getrusage(RUSAGE_SELF, &ru0);

    fprintf(logf, "render loop started at %d fps\n", cfg.kb_fps);

    while (!g_quit) {
        double now = mono_ms();
        if (!vp_wayland_poll(wl) || vp_pipeline_is_revoked(pipe)) {
            fprintf(logf, "dismissed or revoked after %u frames\n", frame_num);
            break;
        }
        if (panel_off_deadline > 0.0 && now >= panel_off_deadline) {
            fprintf(logf, "panelOffAfterMin (%d min) reached\n", cfg.panel_off_after_min);
            trigger_panel_off = true;
            break;
        }

        /* Drain VO events non-blockingly */
        uint32_t rec[6];
        while (vp_vo_poll_event(vo, rec, 0) > 0) {}

        /* Poll background prefetcher */
        if (prefetch_in_flight) {
            int st = vp_prefetcher_poll(pf, &up_buf);
            if (st == 1) {
                prefetch_in_flight = false;
                rotate_decoded_upright(&up_buf);
                GLuint nt = vp_gpu_tex_alloc(up_buf.w, up_buf.h);
                set_photo_meta(&nxt, nt, up_buf.w, up_buf.h, up_buf.exif_orient);
                up_y = 0;
                uploading = true;
            } else if (st == -1) {
                prefetch_in_flight = false;
                if (mf.count > 1) {
                    size_t idx = order[cursor];
                    cursor = (cursor + 1) % mf.count;
                    if (cursor == 0) shuffle_order(order, mf.count, cfg.shuffle);
                    vp_prefetcher_request(pf, mf.items[idx].url, mf.items[idx].orientation);
                    prefetch_in_flight = true;
                }
            }
        }

        /* Zero-hitch sliced texture upload (SLICE_ROWS per frame) */
        if (uploading) {
            int rows = up_buf.h - up_y;
            if (rows > SLICE_ROWS) rows = SLICE_ROWS;
            vp_gpu_tex_upload_rows(nxt.tex, up_buf.w, up_y, rows,
                                   up_buf.rgba + (size_t)up_y * (size_t)up_buf.w * 4);
            up_y += rows;
            if (up_y >= up_buf.h) {
                vp_decoded_free(&up_buf);
                uploading = false;
                next_ready = true;
                /* Mipmaps make the dual-texture crossfade sample a level near 1:1,
                 * which brought fade frames from ~28 ms down to one 60 Hz frame. */
                glBindTexture(GL_TEXTURE_2D, nxt.tex);
                glGenerateMipmap(GL_TEXTURE_2D);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            }
        }

        /* Trigger crossfade when interval elapses and next texture is uploaded */
        if (!in_xfade && next_ready && now >= next_switch_ms) {
            plan_ken_burns(&nxt, &cfg, now);
            if (cfg.crossfade_ms > 0) {
                in_xfade = true;
                xfade_start_ms = now;
            } else {
                vp_gpu_tex_destroy(cur.tex);
                cur = nxt;
                memset(&nxt, 0, sizeof(nxt));
                next_ready = false;
                next_switch_ms = now + (double)cfg.interval_sec * 1000.0;
                if (mf.count > 1 && !prefetch_in_flight) {
                    size_t idx = order[cursor];
                    cursor = (cursor + 1) % mf.count;
                    if (cursor == 0) shuffle_order(order, mf.count, cfg.shuffle);
                    vp_prefetcher_request(pf, mf.items[idx].url, mf.items[idx].orientation);
                    prefetch_in_flight = true;
                }
            }
        }

        /* VO can queue more frames than the 5-slot ring. Reusing a slot VO still
         * holds lets a later frame overwrite a buffer not yet scanned out, which
         * shows up as the previous photo flashing back during a crossfade.
         * Wait until the displaying queue is shallow enough that this slot is free. */
        {
            int waits = 0;
            for (;;) {
                int qing = 0, qed = 0;
                if (vp_vo_queue_sizes(vo, &qing, &qed) != 0) break;
                if (qing < 0) break;
                if (qing <= nslots - 2) break;
                if (++waits > 40) break;
                struct timespec ts = { 0, 1000000L };
                nanosleep(&ts, NULL);
            }
        }

        int slot = (int)(frame_num % (uint32_t)nslots);
        vp_uv_xform_t xfA;
        eval_photo_xform(&cur, &cfg, now, &xfA);

        if (in_xfade) {
            double u = (now - xfade_start_ms) / (double)cfg.crossfade_ms;
            if (u >= 1.0) {
                in_xfade = false;
                vp_gpu_tex_destroy(cur.tex);
                cur = nxt;
                memset(&nxt, 0, sizeof(nxt));
                next_ready = false;
                next_switch_ms = now + (double)cfg.interval_sec * 1000.0;
                eval_photo_xform(&cur, &cfg, now, &xfA);
                vp_gpu_render_single(gpu, slot, cur.tex, &xfA);
                if (mf.count > 1 && !prefetch_in_flight) {
                    size_t idx = order[cursor];
                    cursor = (cursor + 1) % mf.count;
                    if (cursor == 0) shuffle_order(order, mf.count, cfg.shuffle);
                    vp_prefetcher_request(pf, mf.items[idx].url, mf.items[idx].orientation);
                    prefetch_in_flight = true;
                }
            } else {
                float alpha = 0.5f - 0.5f * cosf((float)(u * 3.141592653589793));
                vp_uv_xform_t xfB;
                eval_photo_xform(&nxt, &cfg, now, &xfB);
                vp_gpu_render_crossfade(gpu, slot, cur.tex, &xfA, nxt.tex, &xfB, alpha);
            }
        } else {
            vp_gpu_render_single(gpu, slot, cur.tex, &xfA);
        }

        vp_vo_submit(vo, vp_gpu_slot_y_phys(gpu, slot), vp_gpu_slot_uv_phys(gpu, slot), frame_num + 1);
        frame_num++;

        double next_t = t_loop0 + (double)frame_num * frame_period;
        double rem = next_t - mono_ms();
        if (rem > 1.5) {
            { struct timespec ts = { 0, (long)((rem - 0.5) * 1e6) }; nanosleep(&ts, NULL); }
        }
    }

    double elapsed_s = (mono_ms() - t_loop0) * 1e-3;
    getrusage(RUSAGE_SELF, &ru1);
    double u_s = (ru1.ru_utime.tv_sec - ru0.ru_utime.tv_sec) + (ru1.ru_utime.tv_usec - ru0.ru_utime.tv_usec) * 1e-6;
    double s_s = (ru1.ru_stime.tv_sec - ru0.ru_stime.tv_sec) + (ru1.ru_stime.tv_usec - ru0.ru_stime.tv_usec) * 1e-6;
    fprintf(logf, "summary: frames=%u elapsed=%.2fs fps=%.2f cpu_1core=%.1f%%\n",
            frame_num, elapsed_s, elapsed_s > 0 ? frame_num / elapsed_s : 0.0,
            elapsed_s > 0 ? 100.0 * (u_s + s_s) / elapsed_s : 0.0);

    /* Strict shutdown order per spec.md Section 6 */
    vp_prefetcher_stop(pf);
    vp_decoded_free(&up_buf);
    vp_gpu_finish();
    vp_pipeline_begin_shutdown(pipe);
    vp_vo_close(vo);
    vp_pipeline_set_ready(pipe, false);
    vp_gpu_tex_destroy(cur.tex);
    vp_gpu_tex_destroy(nxt.tex);
    vp_gpu_destroy(gpu);
    vp_pipeline_close(pipe);
    vp_wayland_destroy(wl);
    free(order);
    vp_manifest_free(&mf);
    vp_media_global_cleanup();

    if (trigger_panel_off) {
        int rc = system("luna-send -n 1 luna://com.webos.service.tvpower/power/turnOffScreen '{\"standbyMode\":\"active\"}' </dev/null >/dev/null 2>&1");
        (void)rc;
    }

    fprintf(logf, "nativeframe-vp clean exit\n");
    if (logf != stderr) fclose(logf);
    return 0;
}

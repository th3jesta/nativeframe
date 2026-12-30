#define _POSIX_C_SOURCE 200809L
#include "vp_media.h"

#include <curl/curl.h>
#include <json-c/json.h>
#include <png.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <turbojpeg.h>

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}

typedef struct {
    uint8_t *data;
    size_t   len;
    size_t   cap;
} byte_buf_t;

static size_t curl_write_cb(void *ptr, size_t size, size_t nmemb, void *user) {
    size_t n = size * nmemb;
    byte_buf_t *b = (byte_buf_t *)user;
    if (b->len + n + 1 > 64 * 1024 * 1024) return 0; /* 64 MB safety cap */
    if (b->len + n + 1 > b->cap) {
        size_t ncap = b->cap ? b->cap * 2 : 65536;
        while (ncap < b->len + n + 1) ncap *= 2;
        uint8_t *p = (uint8_t *)realloc(b->data, ncap);
        if (!p) return 0;
        b->data = p;
        b->cap = ncap;
    }
    memcpy(b->data + b->len, ptr, n);
    b->len += n;
    b->data[b->len] = 0;
    return n;
}

static bool http_get(const char *url, byte_buf_t *out, long timeout_s) {
    memset(out, 0, sizeof(*out));
    CURL *c = curl_easy_init();
    if (!c) return false;
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, out);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, timeout_s);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    CURLcode res = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);
    if (res != CURLE_OK || (code != 200 && code != 0)) {
        free(out->data);
        memset(out, 0, sizeof(*out));
        return false;
    }
    return out->len > 0;
}

void vp_media_global_init(void) { curl_global_init(CURL_GLOBAL_DEFAULT); }
void vp_media_global_cleanup(void) { curl_global_cleanup(); }

bool vp_appinfo_read_id(const char *path, char *out_id, size_t out_sz) {
    json_object *root = json_object_from_file(path);
    if (!root) return false;
    json_object *id = NULL;
    bool ok = false;
    if (json_object_object_get_ex(root, "id", &id) && json_object_is_type(id, json_type_string)) {
        snprintf(out_id, out_sz, "%s", json_object_get_string(id));
        ok = true;
    }
    json_object_put(root);
    return ok;
}

bool vp_config_load(const char *path, vp_config_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    snprintf(cfg->manifest_url, sizeof(cfg->manifest_url), "http://192.168.1.10:8080/manifests/all.json");
    cfg->interval_sec        = 20;
    cfg->shuffle             = true;
    cfg->panel_off_after_min = 120;
    cfg->auto_exif_rotation  = true;
    cfg->landscape_fill      = true;
    cfg->portrait_fill       = false;
    cfg->kb_enabled          = true;
    cfg->kb_fps              = 60;
    cfg->kb_zoom_min         = 1.00f;
    cfg->kb_zoom_max         = 1.12f;
    cfg->kb_portrait_max     = 1.05f;
    cfg->crossfade_ms        = 1200;

    json_object *root = json_object_from_file(path);
    if (!root) return false;

    json_object *v = NULL;
    if (json_object_object_get_ex(root, "manifestUrl", &v) && json_object_is_type(v, json_type_string))
        snprintf(cfg->manifest_url, sizeof(cfg->manifest_url), "%s", json_object_get_string(v));
    if (json_object_object_get_ex(root, "intervalSec", &v))
        cfg->interval_sec = json_object_get_int(v);
    if (json_object_object_get_ex(root, "shuffle", &v))
        cfg->shuffle = json_object_get_boolean(v);
    if (json_object_object_get_ex(root, "panelOffAfterMin", &v))
        cfg->panel_off_after_min = json_object_get_int(v);
    if (json_object_object_get_ex(root, "autoExifRotation", &v))
        cfg->auto_exif_rotation = json_object_get_boolean(v);
    if (json_object_object_get_ex(root, "scaleMode", &v) && json_object_is_type(v, json_type_string))
        cfg->landscape_fill = (strcmp(json_object_get_string(v), "fit") != 0);
    if (json_object_object_get_ex(root, "portraitScaleMode", &v) && json_object_is_type(v, json_type_string))
        cfg->portrait_fill = (strcmp(json_object_get_string(v), "fill") == 0);

    json_object *kb = NULL;
    if (json_object_object_get_ex(root, "kenBurns", &kb) && json_object_is_type(kb, json_type_object)) {
        if (json_object_object_get_ex(kb, "enabled", &v))        cfg->kb_enabled = json_object_get_boolean(v);
        if (json_object_object_get_ex(kb, "fps", &v))            cfg->kb_fps = json_object_get_int(v);
        if (json_object_object_get_ex(kb, "zoomMin", &v))        cfg->kb_zoom_min = (float)json_object_get_double(v);
        if (json_object_object_get_ex(kb, "zoomMax", &v))        cfg->kb_zoom_max = (float)json_object_get_double(v);
        if (json_object_object_get_ex(kb, "portraitZoomMax", &v)) cfg->kb_portrait_max = (float)json_object_get_double(v);
        if (json_object_object_get_ex(kb, "crossfadeMs", &v))    cfg->crossfade_ms = json_object_get_int(v);
    }

    json_object_put(root);

    if (cfg->interval_sec < 4) cfg->interval_sec = 4;
    if (cfg->kb_fps != 15 && cfg->kb_fps != 30 && cfg->kb_fps != 60) cfg->kb_fps = 60;
    if (cfg->kb_zoom_min < 1.0f) cfg->kb_zoom_min = 1.0f;
    if (cfg->kb_zoom_max < cfg->kb_zoom_min) cfg->kb_zoom_max = cfg->kb_zoom_min;
    if (cfg->kb_zoom_max > 1.35f) cfg->kb_zoom_max = 1.35f;
    if (cfg->kb_portrait_max < 1.0f) cfg->kb_portrait_max = 1.0f;
    if (cfg->kb_portrait_max > 1.15f) cfg->kb_portrait_max = 1.15f;
    if (cfg->crossfade_ms < 0) cfg->crossfade_ms = 0;
    if (cfg->crossfade_ms > 3000) cfg->crossfade_ms = 3000;
    return true;
}

bool vp_manifest_fetch(const char *url, vp_manifest_t *out) {
    memset(out, 0, sizeof(*out));
    byte_buf_t b;
    if (!http_get(url, &b, 15)) return false;

    json_object *root = json_tokener_parse((const char *)b.data);
    free(b.data);
    if (!root) return false;

    json_object *arr = NULL;
    if (json_object_is_type(root, json_type_array)) {
        arr = root;
    } else if (json_object_object_get_ex(root, "photos", &arr) && json_object_is_type(arr, json_type_array)) {
        /* ok */
    } else {
        json_object_put(root);
        return false;
    }

    size_t n = json_object_array_length(arr);
    out->items = (vp_photo_item_t *)calloc(n ? n : 1, sizeof(vp_photo_item_t));
    if (!out->items) { json_object_put(root); return false; }

    for (size_t i = 0; i < n; i++) {
        json_object *it = json_object_array_get_idx(arr, i);
        json_object *u = NULL, *fmt = NULL, *ori = NULL;
        if (!json_object_object_get_ex(it, "url", &u) || !json_object_is_type(u, json_type_string)) continue;
        if (json_object_object_get_ex(it, "format", &fmt) && json_object_is_type(fmt, json_type_string)) {
            const char *f = json_object_get_string(fmt);
            if (strcasecmp(f, "jpg") && strcasecmp(f, "jpeg") && strcasecmp(f, "png")) continue;
        }
        int orient = 1;
        if (json_object_object_get_ex(it, "orientation", &ori)) {
            int o = json_object_get_int(ori);
            if (o >= 1 && o <= 8) orient = o;
        }
        out->items[out->count].url = strdup(json_object_get_string(u));
        out->items[out->count].orientation = orient;
        out->count++;
    }
    json_object_put(root);
    return out->count > 0;
}

void vp_manifest_free(vp_manifest_t *m) {
    if (!m) return;
    for (size_t i = 0; i < m->count; i++) free(m->items[i].url);
    free(m->items);
    memset(m, 0, sizeof(*m));
}

/* Parse EXIF Orientation tag (0x0112) from JPEG APP1 segment. Returns 1..8 (0 if absent). */
static uint16_t rd16(const uint8_t *p, bool le) {
    return le ? (uint16_t)(p[0] | (p[1] << 8)) : (uint16_t)((p[0] << 8) | p[1]);
}
static uint32_t rd32(const uint8_t *p, bool le) {
    return le ? ((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24))
              : (((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3]);
}

static int parse_jpeg_exif_orientation(const uint8_t *buf, size_t len) {
    if (len < 4 || buf[0] != 0xFF || buf[1] != 0xD8) return 0;
    size_t pos = 2;
    while (pos + 4 <= len) {
        if (buf[pos] != 0xFF) break;
        while (pos < len && buf[pos] == 0xFF) pos++;
        if (pos >= len) break;
        uint8_t marker = buf[pos++];
        if (marker == 0xDA || marker == 0xD9) break; /* SOS or EOI */
        if (pos + 2 > len) break;
        uint16_t seg_len = (uint16_t)((buf[pos] << 8) | buf[pos + 1]);
        if (seg_len < 2 || pos + seg_len > len) break;
        if (marker == 0xE1 && seg_len >= 16 && memcmp(buf + pos + 2, "Exif\0\0", 6) == 0) {
            const uint8_t *tiff = buf + pos + 8;
            size_t tlen = (size_t)seg_len - 8;
            if (tlen < 8) return 0;
            bool le = (tiff[0] == 'I' && tiff[1] == 'I');
            bool be = (tiff[0] == 'M' && tiff[1] == 'M');
            if (!le && !be) return 0;
            if (rd16(tiff + 2, le) != 42) return 0;
            uint32_t ifd0 = rd32(tiff + 4, le);
            if (ifd0 + 2 > tlen) return 0;
            uint16_t entries = rd16(tiff + ifd0, le);
            for (uint16_t i = 0; i < entries; i++) {
                size_t off = ifd0 + 2 + (size_t)i * 12;
                if (off + 12 > tlen) break;
                uint16_t tag = rd16(tiff + off, le);
                if (tag == 0x0112) {
                    uint16_t val = rd16(tiff + off + 8, le);
                    return (val >= 1 && val <= 8) ? (int)val : 1;
                }
            }
            return 0;
        }
        pos += seg_len;
    }
    return 0;
}

static bool decode_jpeg_mem(const uint8_t *buf, size_t len, vp_decoded_t *out) {
    tjhandle tj = tjInitDecompress();
    if (!tj) return false;
    int w = 0, h = 0, subsamp = 0, cs = 0;
    if (tjDecompressHeader3(tj, buf, (unsigned long)len, &w, &h, &subsamp, &cs) != 0) {
        tjDestroy(tj);
        return false;
    }
    /* Target slightly above 4K * 1.12 zoom (4301x2420), capped at 4096 max dim for fast upload. */
    int min_w = (w >= h) ? 3840 : 1620;
    int min_h = (w >= h) ? 2160 : 2280;
    int nsf = 0;
    tjscalingfactor *sfs = tjGetScalingFactors(&nsf);
    int best_w = w, best_h = h;
    if (sfs && nsf > 0 && (w > min_w || h > min_h)) {
        for (int i = 0; i < nsf; i++) {
            int sw = TJSCALED(w, sfs[i]);
            int sh = TJSCALED(h, sfs[i]);
            if (sw >= min_w && sh >= min_h && (long long)sw * sh < (long long)best_w * best_h) {
                best_w = sw; best_h = sh;
            }
        }
    }
    if (best_w > 4096 || best_h > 4096) {
        long long best_area = 0;
        for (int i = 0; i < nsf; i++) {
            int sw = TJSCALED(w, sfs[i]);
            int sh = TJSCALED(h, sfs[i]);
            if (sw <= 4096 && sh <= 4096 && (long long)sw * sh > best_area) {
                best_w = sw; best_h = sh; best_area = (long long)sw * sh;
            }
        }
    }
    uint8_t *rgba = (uint8_t *)malloc((size_t)best_w * (size_t)best_h * 4);
    if (!rgba) { tjDestroy(tj); return false; }
    if (tjDecompress2(tj, buf, (unsigned long)len, rgba, best_w, 0, best_h, TJPF_RGBA, TJFLAG_FASTDCT) != 0) {
        free(rgba);
        tjDestroy(tj);
        return false;
    }
    tjDestroy(tj);
    out->rgba = rgba;
    out->w = best_w;
    out->h = best_h;
    return true;
}

static bool decode_png_mem(const uint8_t *buf, size_t len, vp_decoded_t *out) {
    png_image img;
    memset(&img, 0, sizeof(img));
    img.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&img, buf, len)) return false;
    if (img.width > 8192 || img.height > 8192) { png_image_free(&img); return false; }
    img.format = PNG_FORMAT_RGBA;
    uint8_t *rgba = (uint8_t *)malloc(PNG_IMAGE_SIZE(img));
    if (!rgba) { png_image_free(&img); return false; }
    if (!png_image_finish_read(&img, NULL, rgba, 0, NULL)) {
        free(rgba);
        return false;
    }
    out->rgba = rgba;
    out->w = (int)img.width;
    out->h = (int)img.height;
    return true;
}

bool vp_photo_fetch_and_decode(const char *url, int manifest_orient, bool auto_exif, vp_decoded_t *out) {
    memset(out, 0, sizeof(*out));
    double t0 = now_ms();
    byte_buf_t b;
    if (!http_get(url, &b, 20)) return false;
    double t1 = now_ms();
    out->fetch_ms = t1 - t0;

    bool ok = false;
    int exif = 0;
    if (b.len >= 8 && memcmp(b.data, "\x89PNG\r\n\x1a\n", 8) == 0) {
        ok = decode_png_mem(b.data, b.len, out);
    } else {
        exif = parse_jpeg_exif_orientation(b.data, b.len);
        ok = decode_jpeg_mem(b.data, b.len, out);
    }
    free(b.data);
    out->decode_ms = now_ms() - t1;

    if (!ok) return false;
    if (auto_exif) {
        out->exif_orient = (exif >= 1 && exif <= 8) ? exif : ((manifest_orient >= 1 && manifest_orient <= 8) ? manifest_orient : 1);
    } else {
        out->exif_orient = 1;
    }
    return true;
}

void vp_decoded_free(vp_decoded_t *d) {
    if (!d) return;
    free(d->rgba);
    memset(d, 0, sizeof(*d));
}

struct vp_prefetcher {
    pthread_t       th;
    pthread_mutex_t mu;
    pthread_cond_t  cv;
    bool            stop;
    bool            auto_exif;
    bool            has_req;
    char           *req_url;
    int             req_orient;
    int             state; /* 0=idle/busy, 1=ready, -1=failed */
    vp_decoded_t    result;
};

static void *prefetch_worker(void *arg) {
    vp_prefetcher_t *pf = (vp_prefetcher_t *)arg;
    for (;;) {
        pthread_mutex_lock(&pf->mu);
        while (!pf->stop && !pf->has_req) {
            pthread_cond_wait(&pf->cv, &pf->mu);
        }
        if (pf->stop) { pthread_mutex_unlock(&pf->mu); break; }
        char *url = pf->req_url;
        int ori = pf->req_orient;
        pf->req_url = NULL;
        pf->has_req = false;
        pthread_mutex_unlock(&pf->mu);

        vp_decoded_t dec;
        bool ok = vp_photo_fetch_and_decode(url, ori, pf->auto_exif, &dec);
        free(url);

        pthread_mutex_lock(&pf->mu);
        vp_decoded_free(&pf->result);
        if (ok) {
            pf->result = dec;
            pf->state = 1;
        } else {
            pf->state = -1;
        }
        pthread_mutex_unlock(&pf->mu);
    }
    return NULL;
}

vp_prefetcher_t *vp_prefetcher_start(bool auto_exif) {
    vp_prefetcher_t *pf = (vp_prefetcher_t *)calloc(1, sizeof(*pf));
    if (!pf) return NULL;
    pf->auto_exif = auto_exif;
    pthread_mutex_init(&pf->mu, NULL);
    pthread_cond_init(&pf->cv, NULL);
    pthread_create(&pf->th, NULL, prefetch_worker, pf);
    return pf;
}

void vp_prefetcher_request(vp_prefetcher_t *pf, const char *url, int manifest_orient) {
    if (!pf || !url) return;
    pthread_mutex_lock(&pf->mu);
    free(pf->req_url);
    vp_decoded_free(&pf->result);
    pf->req_url = strdup(url);
    pf->req_orient = manifest_orient;
    pf->has_req = true;
    pf->state = 0;
    pthread_cond_signal(&pf->cv);
    pthread_mutex_unlock(&pf->mu);
}

int vp_prefetcher_poll(vp_prefetcher_t *pf, vp_decoded_t *out) {
    if (!pf) return -1;
    pthread_mutex_lock(&pf->mu);
    int st = pf->state;
    if (st == 1 && out) {
        *out = pf->result;
        memset(&pf->result, 0, sizeof(pf->result));
        pf->state = 0;
    } else if (st == -1) {
        pf->state = 0;
    }
    pthread_mutex_unlock(&pf->mu);
    return st;
}

void vp_prefetcher_stop(vp_prefetcher_t *pf) {
    if (!pf) return;
    pthread_mutex_lock(&pf->mu);
    pf->stop = true;
    pthread_cond_signal(&pf->cv);
    pthread_mutex_unlock(&pf->mu);
    pthread_join(pf->th, NULL);
    free(pf->req_url);
    vp_decoded_free(&pf->result);
    pthread_mutex_destroy(&pf->mu);
    pthread_cond_destroy(&pf->cv);
    free(pf);
}

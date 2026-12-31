#include "vp_pipeline.h"

#include <atomic>

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <functional>
#include <json-c/json.h>
#include <map>
#include <stdexcept>
#include <string>
#include <time.h>

namespace {

using Str = std::string;
using FnCtor = void (*)(void *);
using FnDtor = void (*)(void *);
using FnRmcReg = bool (*)(void *, Str, const Str &, bool);
using FnRmcAcq = bool (*)(void *, const Str &, Str &);
using FnRmcRel = bool (*)(void *, Str);
using FnRmcBool = bool (*)(void *);
using FnAvCtor = void (*)(void *, void *);
using FnAvInit = int (*)(void *);
using FnAvReady = int (*)(void *, bool, const Str &);
using FnAvDecode = int (*)(void *, const Str &, const Str &);
using CbConnected = std::function<void(void *, int, void *, void *)>;
using CbDisconnected = std::function<void(void *, int, int)>;
using CbError = std::function<void(void *, int)>;

struct AvBuilderAbi {
    Str app_id;
    Str media_id;
    Str window_id;
    Str pipeline_type;
    int code200 = 200;
    bool flag = false;
    int code400 = 400;
    Str service = "umimedia";
    Str empty;
    std::map<Str, Str> empty_tree;
    unsigned short one = 1;
    int four = 4;
};

static_assert(sizeof(void *) == 4 && sizeof(Str) == 24, "ARM32 C++11 ABI");
static_assert(sizeof(AvBuilderAbi) == 188, "AVProxy::Builder ABI size");

template <typename T>
T load_sym(void *so, const char *name) {
    dlerror();
    void *p = dlsym(so, name);
    const char *e = dlerror();
    if (e || !p) throw std::runtime_error(e ? e : name);
    return reinterpret_cast<T>(p);
}

Str json_quote(const Str &in) {
    json_object *obj = json_object_new_string(in.c_str());
    Str out = json_object_to_json_string_ext(obj, JSON_C_TO_STRING_PLAIN);
    json_object_put(obj);
    return out;
}

} // namespace

struct vp_pipeline {
    alignas(16) unsigned char rmc_mem[4096]{};
    alignas(16) unsigned char av_mem[4096]{};
    void *rmc_so = nullptr;
    void *av_so = nullptr;
    FnDtor rmc_dtor = nullptr;
    FnDtor av_dtor = nullptr;
    FnRmcRel rmc_release = nullptr;
    FnRmcBool rmc_unreg = nullptr;
    FnRmcBool rmc_bg = nullptr;
    FnAvReady av_set_ready = nullptr;
    FnAvDecode av_set_decode = nullptr;

    bool rmc_live = false;
    bool rmc_reg = false;
    bool rmc_acq = false;
    bool av_live = false;
    bool render_ready = false;

    std::atomic<bool> connected{false};
    std::atomic<bool> revoked{false};
    std::atomic<bool> closing{false};

    unsigned width = 3840;
    unsigned height = 2160;
    int source_port = -1;
    Str pipeline_id;
    Str acquired_resources;
    Str video_info_json;
};

extern "C" {

vp_pipeline_t *vp_pipeline_open(const char *app_id, const char *window_id,
                                unsigned width, unsigned height) {
    if (!app_id || !*app_id || !window_id || !*window_id) return nullptr;
    auto *p = new vp_pipeline();
    p->width = width;
    p->height = height;

    try {
        p->rmc_so = dlopen("libresource_mgr_client.so.1", RTLD_NOW | RTLD_GLOBAL);
        if (!p->rmc_so) throw std::runtime_error(dlerror());

        auto rmc_ctor = load_sym<FnCtor>(p->rmc_so, "_ZN12uMediaServer21ResourceManagerClientC1Ev");
        p->rmc_dtor   = load_sym<FnDtor>(p->rmc_so, "_ZN12uMediaServer21ResourceManagerClientD1Ev");
        auto rmc_reg  = load_sym<FnRmcReg>(p->rmc_so, "_ZN12uMediaServer21ResourceManagerClient16registerPipelineENSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEERKS6_b");
        auto rmc_acq  = load_sym<FnRmcAcq>(p->rmc_so, "_ZN12uMediaServer21ResourceManagerClient10tryAcquireERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEERS6_");
        p->rmc_release = load_sym<FnRmcRel>(p->rmc_so, "_ZN12uMediaServer21ResourceManagerClient7releaseENSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE");
        p->rmc_unreg   = load_sym<FnRmcBool>(p->rmc_so, "_ZN12uMediaServer21ResourceManagerClient18unregisterPipelineEv");
        auto rmc_fg    = load_sym<FnRmcBool>(p->rmc_so, "_ZN12uMediaServer21ResourceManagerClient16notifyForegroundEv");
        p->rmc_bg      = load_sym<FnRmcBool>(p->rmc_so, "_ZN12uMediaServer21ResourceManagerClient16notifyBackgroundEv");

        rmc_ctor(p->rmc_mem);
        p->rmc_live = true;

        if (!rmc_reg(p->rmc_mem, Str("photo"), Str(app_id), false))
            throw std::runtime_error("registerPipeline failed");
        p->rmc_reg = true;

        p->pipeline_id = *reinterpret_cast<const Str *>(p->rmc_mem + 0x1c);
        if (p->pipeline_id.empty()) throw std::runtime_error("empty pipeline_id");
        if (!rmc_fg(p->rmc_mem)) throw std::runtime_error("notifyForeground failed");

        const Str req =
            "[{\"resource\":\"VDEC\",\"qty\":2},"
            "{\"resource\":\"HEVCP1_HEVC\",\"qty\":2},"
            "{\"resource\":\"IMG_DEC\",\"qty\":1},"
            "{\"resource\":\"VDEC_BUS\",\"qty\":4}]";
        Str resp;
        if (!rmc_acq(p->rmc_mem, req, resp))
            throw std::runtime_error("tryAcquire failed");

        json_object *root = json_tokener_parse(resp.c_str());
        json_object *arr = nullptr;
        if (!root || !json_object_object_get_ex(root, "resources", &arr) ||
            !json_object_is_type(arr, json_type_array)) {
            if (root) json_object_put(root);
            throw std::runtime_error("invalid acquire response");
        }
        p->acquired_resources = json_object_to_json_string_ext(arr, JSON_C_TO_STRING_PLAIN);
        p->rmc_acq = true;

        size_t n = json_object_array_length(arr);
        for (size_t i = 0; i < n; ++i) {
            json_object *it = json_object_array_get_idx(arr, i);
            json_object *rname = nullptr, *ridx = nullptr;
            if (json_object_object_get_ex(it, "resource", &rname) &&
                json_object_object_get_ex(it, "index", &ridx) &&
                std::strcmp(json_object_get_string(rname), "IMG_DEC") == 0 &&
                json_object_is_type(ridx, json_type_int)) {
                int idx = json_object_get_int(ridx);
                if (idx >= 0 && (p->source_port < 0 || idx < p->source_port))
                    p->source_port = idx;
            }
        }
        json_object_put(root);

        if (p->source_port < 0 || p->source_port > 1)
            throw std::runtime_error("no IMG_DEC source_port");

        p->video_info_json = "{\"videoInfo\":{\"context\":" + json_quote(p->pipeline_id) +
                             ",\"source\":\"JPEG\",\"sourcePort\":" + std::to_string(p->source_port) +
                             ",\"sink\":\"MAIN\"}}";

        p->av_so = dlopen("libav-proxy.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!p->av_so) throw std::runtime_error(dlerror());

        auto av_ctor      = load_sym<FnAvCtor>(p->av_so, "_ZN7AVProxyC1ERNS_7BuilderE");
        p->av_dtor        = load_sym<FnDtor>(p->av_so, "_ZN7AVProxyD1Ev");
        auto av_init      = load_sym<FnAvInit>(p->av_so, "_ZN7AVProxy10initializeEv");
        p->av_set_ready   = load_sym<FnAvReady>(p->av_so, "_ZN7AVProxy14setRenderReadyEbRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE");
        p->av_set_decode  = load_sym<FnAvDecode>(p->av_so, "_ZN7AVProxy13setDecodeInfoERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEES7_");
        auto set_conn     = load_sym<int (*)(void *, CbConnected)>(p->av_so, "_ZN7AVProxy20setConnectedCallbackESt8functionIFvPv8SinkTypeS1_S1_EE");
        auto set_disc     = load_sym<int (*)(void *, CbDisconnected)>(p->av_so, "_ZN7AVProxy23setDisconnectedCallbackESt8functionIFvPv16DisconnectedCode8SinkTypeEE");
        auto set_err      = load_sym<int (*)(void *, CbError)>(p->av_so, "_ZN7AVProxy16setErrorCallbackESt8functionIFvPv9ErrorCodeEE");

        AvBuilderAbi b;
        b.app_id = app_id;
        b.media_id = p->pipeline_id;
        b.window_id = window_id;
        b.pipeline_type = "photo";
        av_ctor(p->av_mem, &b);
        p->av_live = true;

        if (av_init(p->av_mem) != 1) throw std::runtime_error("AVProxy::initialize failed");

        if (set_conn(p->av_mem, [p](void *, int, void *, void *) { p->connected.store(true); }) != 1 ||
            set_disc(p->av_mem, [p](void *, int, int) {
                p->connected.store(false);
                if (!p->closing.load()) p->revoked.store(true);
            }) != 1 ||
            set_err(p->av_mem, [p](void *, int) { p->revoked.store(true); }) != 1) {
            throw std::runtime_error("AVProxy callback registration failed");
        }
        return p;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "vp_pipeline_open failed: %s\n", e.what());
        vp_pipeline_close(p);
        return nullptr;
    }
}

int vp_pipeline_source_port(const vp_pipeline_t *p) {
    return p ? p->source_port : -1;
}

bool vp_pipeline_set_ready(vp_pipeline_t *p, bool ready) {
    if (!p || !p->av_live || !p->av_set_ready) return false;
    int rc = p->av_set_ready(p->av_mem, ready, ready ? p->video_info_json : Str());
    if (rc < 0 || rc >= 1000) return false;
    p->render_ready = ready;
    return true;
}

bool vp_pipeline_prepare(vp_pipeline_t *p, unsigned fps) {
    if (!p || p->revoked.load() || (fps != 15 && fps != 30 && fps != 60)) return false;
    if (!vp_pipeline_set_ready(p, true)) return false;
    Str dec = "{\"context\":" + json_quote(p->pipeline_id) +
              ",\"contentType\":\"photo\",\"frameRate\":" + std::to_string(fps) +
              ",\"width\":" + std::to_string(p->width) +
              ",\"height\":" + std::to_string(p->height) +
              ",\"scanType\":\"progressive\",\"videoInfo\":{\"subScalerOccupied\":false}}";
    int rc = p->av_set_decode(p->av_mem, Str("video"), dec);
    return (rc >= 0 && rc < 1000);
}

bool vp_pipeline_wait_connected(vp_pipeline_t *p, unsigned timeout_ms) {
    if (!p) return false;
    struct timespec ts0, ts1, slp = { 0, 10000000L };
    clock_gettime(CLOCK_MONOTONIC, &ts0);
    double end_ms = ts0.tv_sec * 1000.0 + ts0.tv_nsec * 1e-6 + (double)timeout_ms;
    for (;;) {
        if (p->revoked.load()) return false;
        if (p->connected.load()) return true;
        clock_gettime(CLOCK_MONOTONIC, &ts1);
        if (ts1.tv_sec * 1000.0 + ts1.tv_nsec * 1e-6 >= end_ms) break;
        nanosleep(&slp, NULL);
    }
    return p->connected.load();
}

bool vp_pipeline_is_revoked(const vp_pipeline_t *p) {
    return !p || p->revoked.load();
}

void vp_pipeline_begin_shutdown(vp_pipeline_t *p) {
    if (p) p->closing.store(true);
}

void vp_pipeline_close(vp_pipeline_t *p) {
    if (!p) return;
    p->closing.store(true);
    if (p->av_live) {
        if (p->render_ready && p->av_set_ready) {
            p->av_set_ready(p->av_mem, false, Str());
            p->render_ready = false;
        }
        if (p->av_dtor) p->av_dtor(p->av_mem);
        p->av_live = false;
    }
    if (p->rmc_live) {
        if (p->rmc_acq && p->rmc_release && !p->acquired_resources.empty()) {
            p->rmc_release(p->rmc_mem, p->acquired_resources);
        }
        if (p->rmc_reg && p->rmc_bg) p->rmc_bg(p->rmc_mem);
        if (p->rmc_reg && p->rmc_unreg) p->rmc_unreg(p->rmc_mem);
        if (p->rmc_dtor) p->rmc_dtor(p->rmc_mem);
        p->rmc_live = false;
    }
    if (p->av_so) dlclose(p->av_so);
    if (p->rmc_so) dlclose(p->rmc_so);
    delete p;
}

} // extern "C"

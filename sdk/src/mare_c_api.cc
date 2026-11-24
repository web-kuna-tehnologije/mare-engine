// The native C API's implementation (0.23.4, scope item 17).
//
// Thin on purpose: every entry point is a handle cast plus a call into the engine's C++. The
// value is not the code here, it is the promise the header makes - an ABI a host language can
// bind to, with ownership stated and a version to check - and the fact that the engine behind
// it is reached through EngineContext rather than through globals, which is what made a C API
// possible at all (the four subsystems used to be function-local statics; 0.23.1 gave them an
// owner).
//
// One engine at a time, as EngineContext enforces. Two independent engines in one process is
// the next step and lands here, not in the C++: the handle is already the seam.

#include "mare/mare.h"

#include <cstring>
#include <memory>
#include <new>

#include "core/diag.h"
#include "assets/asset.h"
#include "platform/sys.hh"
#include "platform/platform.hh"
#include "runtime/engine_context.hh"

struct mare_engine {
    std::unique_ptr<mare::runtime::EngineContext> ctx;
};

namespace {

void fill(mare_asset_info *out, asset_t *a) {
    out->name = a->desc.name;
    out->type = asset_type_name(a->desc.type);
    out->lods = a->nlods;
    out->tris_lod0 = a->nlods > 0 ? a->lod[0].nidx / 3 : 0;
    out->size[0] = a->bmax[0] - a->bmin[0];
    out->size[1] = a->bmax[1] - a->bmin[1];
    out->size[2] = a->bmax[2] - a->bmin[2];
    out->scale = a->scale;
    out->textured = a->desc.uv_tex != 0;
}

}  // namespace

extern "C" {

int         mare_api_version(void)   { return MARE_API_VERSION; }
const char *mare_platform_name(void) { return mare::platform::sys::platform_name(); }
const char *mare_backend_name(void)  { return mare::platform::backend_name(); }
double      mare_time_seconds(void)  { return mare::platform::sys::monotonic_seconds(); }

mare_engine *mare_engine_create(const mare_engine_desc *desc) {
    if (mare::runtime::EngineContext::current()) return nullptr;   // one at a time, by design
    mare::runtime::EngineConfig cfg;
    if (desc) {
        if (desc->name && *desc->name) cfg.name = desc->name;
        if (desc->log_dir && *desc->log_dir) cfg.diag.logdir = desc->log_dir;
        if (desc->console_level > 0) cfg.diag.console_level = desc->console_level;
        cfg.asset_root = desc->asset_root;
        cfg.extra_manifest = desc->extra_manifest;
        cfg.workers = desc->workers;
    }
    auto *e = new (std::nothrow) mare_engine();
    if (!e) return nullptr;
    e->ctx = std::make_unique<mare::runtime::EngineContext>(cfg);
    return e;
}

void mare_engine_destroy(mare_engine *e) { delete e; }

int mare_engine_worker_count(const mare_engine *e) { return e && e->ctx ? e->ctx->worker_count() : 0; }

int mare_engine_open_assets(mare_engine *e, int *store, int *extra) {
    if (!e || !e->ctx) return 0;
    return e->ctx->open_asset_stores(store, extra);
}

int mare_asset_count(const mare_engine *e) { return e && e->ctx ? asset_count() : 0; }

int mare_asset_at(mare_engine *e, int index, mare_asset_info *out) {
    if (!e || !e->ctx || !out) return 0;
    asset_t *a = asset_at(index);
    if (!a || !asset_load(a)) return 0;
    fill(out, a);
    return 1;
}

int mare_asset_find(mare_engine *e, const char *name, mare_asset_info *out) {
    if (!e || !e->ctx || !name || !out) return 0;
    asset_t *a = asset_find(name);
    if (!a || !asset_load(a)) return 0;
    fill(out, a);
    return 1;
}

void mare_asset_release(mare_engine *e, const char *name) {
    if (!e || !e->ctx || !name) return;
    if (asset_t *a = asset_find(name)) asset_unload(a);
}

void mare_log(mare_engine *e, int level, const char *module, const char *text) {
    (void)e;
    if (!text) return;
    diag_log(level, module ? module : "sdk", "c_api", "%s", text);
}

}  // extern "C"

// The RHI's C ABI (rhi.h) and backend selection (docs/archive/REWRITE_PLAN.md T4): every rhi_* call
// is a one-line shim onto the active mare::engine::rhi::Device. Select the backend before
// initialization, checked shutdown, or diagnostics that can initialize it; handles belong to that backend.

#include "rhi_device.hh"

#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <climits>

extern "C" {
#include "core/diag.h"
}

namespace mare::engine::rhi {

Device &null_device();   // rhi_null.cc: always there, never draws

// The device registry (0.23.5). It used to be a switch over three names the engine had to
// know; now a backend registers itself and the engine names none of them. That is what let the
// RHI move into the engine while the GL backend stayed with the game (it loads its entry
// points through the framework) - and what will let a backend live in a plugin later.
class DeviceRegistry {
public:
    static DeviceRegistry &instance() { static DeviceRegistry r; return r; }

    Device *add(const char *name, Device *d) {
        if (!name || !*name || !d) return nullptr;
        for (int i = 0; i < n_; ++i)
            if (!strcmp(entries_[i].name, name)) {
                if (locked_ && entries_[i].dev != d) {
                    LOG_ERROR("rhi", "cannot replace backend '%s' after initialization", name);
                    if (selection_errors_ < INT_MAX) ++selection_errors_;
                    return nullptr;
                }
                entries_[i].dev = d; return d;
            }
        if (n_ >= MAX) { LOG_WARN("rhi", "device registry full (%d): '%s' not registered", MAX, name); return nullptr; }
        snprintf(entries_[n_].name, sizeof entries_[n_].name, "%s", name);
        entries_[n_].dev = d;
        ++n_;
        LOG_DEBUG("rhi", "render backend '%s' registered (%d available)", name, n_);
        return d;
    }

    void select(const char *name) {
        if (!name || !*name) return;
        const char *want = !strcmp(name, "opengl") ? "gl" : !strcmp(name, "vk") ? "vulkan"
                         : !strcmp(name, "d3d12") ? "dx12" : name;
        for (int i = 0; i < n_; ++i) {
            if (strcmp(entries_[i].name, want)) continue;
            if (locked_ && entries_[i].dev != active_) {
                LOG_ERROR("rhi", "cannot switch backend from '%s' to '%s' after initialization", name_, want);
                if (selection_errors_ < INT_MAX) ++selection_errors_;
                return;
            }
            active_ = entries_[i].dev;
            snprintf(name_, sizeof name_, "%s", entries_[i].name);
            LOG_INFO("rhi", "render backend: %s", name_);
            return;
        }
        char have[128] = ""; int p = 0;
        for (int i = 0; i < n_ && p < (int)sizeof have - 12; ++i)
            p += snprintf(have + p, sizeof have - p, "%s%s", p ? ", " : "", entries_[i].name);
        LOG_WARN("rhi", "unknown render backend '%s' (have: %s): staying on %s", name, n_ ? have : "none", name_);
    }

    Device &active() {
        if (!active_) {
            if (const char *e = getenv("MARE_RHI")) select(e);
            if (!active_ && n_ > 0) { active_ = entries_[0].dev; snprintf(name_, sizeof name_, "%s", entries_[0].name); }
            if (!active_) {
                active_ = &null_device();
                snprintf(name_, sizeof name_, "null");
                static int said = 0;
                if (!said) { said = 1; LOG_INFO("rhi", "no render backend registered: the null device stands (nothing will draw)"); }
            }
        }
        return *active_;
    }

    const char *name() const { return name_; }
    Device &lock() { Device &device = active(); locked_ = true; return device; }
    bool allow_initialization() {
        if (!shutdown_unverified_) return true;
        LOG_ERROR("rhi", "%s: initialization rejected until checked shutdown succeeds", active().backend_name());
        if (selection_errors_ < INT_MAX) ++selection_errors_;
        return false;
    }
    void set_shutdown_verified(bool verified) { shutdown_unverified_ = !verified; }
    int take_selection_errors() { int errors = selection_errors_; selection_errors_ = 0; return errors; }
    int count() const { return n_; }
    const char *name_at(int i) const { return i >= 0 && i < n_ ? entries_[i].name : ""; }

private:
    enum { MAX = 8 };
    struct entry_t { char name[16]; Device *dev; };
    entry_t entries_[MAX] = {};
    int     n_ = 0;
    Device *active_ = nullptr;
    bool locked_ = false;
    bool shutdown_unverified_ = false;
    int selection_errors_ = 0;
    char    name_[16] = "none";
};

Device *register_device(const char *name, Device *d) { return DeviceRegistry::instance().add(name, d); }
void        select_device(const char *name) { DeviceRegistry::instance().select(name); }
Device     &active() { return DeviceRegistry::instance().active(); }
const char *backend_name() { return DeviceRegistry::instance().name(); }
int         device_count() { return DeviceRegistry::instance().count(); }
const char *device_name_at(int i) { return DeviceRegistry::instance().name_at(i); }

} // namespace mare::engine::rhi

// ---------------------------------------------------------------------------
// C ABI (rhi.h): the passes call the device through these

using mare::engine::rhi::active;

extern "C" {
void        rhi_select(const char *backend) { mare::engine::rhi::select_device(backend); }
const char *rhi_backend(void) { return mare::engine::rhi::backend_name(); }
float rhi_anisotropy(void) { return active().anisotropy(); }
float rhi_anisotropy_max(void) { return active().anisotropy_max(); }
void rhi_set_anisotropy(float level) { active().set_anisotropy(level); }
void rhi_init(void) {
    auto &registry = mare::engine::rhi::DeviceRegistry::instance();
    if (registry.allow_initialization()) registry.lock().init();
}
int rhi_init_checked(void) {
    auto &registry = mare::engine::rhi::DeviceRegistry::instance();
    if (!registry.allow_initialization()) return 0;
    auto &device = registry.lock();
    if (device.init_checked()) return 1;
    registry.set_shutdown_verified(false);
    LOG_ERROR("rhi", "%s: checked initialization failed; checked shutdown required", device.backend_name());
    return 0;
}
int rhi_device_lost(void) { return active().device_lost() ? 1 : 0; }
int rhi_recovery_supported(void) { return active().recovery_supported() ? 1 : 0; }
static int rhi_swap_interval_requested = 1;
void rhi_set_swap_interval(int interval) { rhi_swap_interval_requested = interval > 0 ? 1 : 0; }
int rhi_swap_interval(void) { return rhi_swap_interval_requested; }
void rhi_shutdown(void) { active().shutdown(); }
int rhi_shutdown_checked(void) {
    auto &registry = mare::engine::rhi::DeviceRegistry::instance();
    const bool verified = registry.lock().shutdown_checked();
    registry.set_shutdown_verified(verified);
    if (verified) return 1;
    LOG_ERROR("rhi", "%s: shutdown incomplete or not verifiable; restart is unsafe", active().backend_name());
    return 0;
}
void rhi_set_native_window(void *window, void *instance) { active().set_native_window(window, instance); }
const char *rhi_info(void) {
    auto &registry = mare::engine::rhi::DeviceRegistry::instance();
    return registry.allow_initialization() ? registry.lock().info() : "RHI shutdown not verified";
}
int rhi_check_errors(const char *where) {
    const int backend_errors = active().check_errors(where);
    const int selection_errors = mare::engine::rhi::DeviceRegistry::instance().take_selection_errors();
    return backend_errors > INT_MAX - selection_errors ? INT_MAX : backend_errors + selection_errors;
}
int rhi_gameplay_supported(void) { return active().gameplay_supported(); }
rhi_frame_result_t rhi_frame_begin(int w, int h, float r, float g, float b) { return active().frame_begin(w, h, r, g, b); }
rhi_frame_result_t rhi_frame_end(void) { return active().frame_end(); }
rhi_mem_t rhi_memory(void) { return active().memory(); }
rhi_target_t rhi_target_make(int w, int h, rhi_format_t color_fmt, int with_depth) { return active().target_make(w, h, color_fmt, with_depth); }
rhi_target_t rhi_target_depth_make(int w, int h) { return active().target_depth_make(w, h); }
void rhi_target_clear_depth(const rhi_target_t *t) { active().target_clear_depth(t); }
void rhi_viewport(int x, int y, int w, int h) { active().viewport(x, y, w, h); }
void rhi_scissor(int x, int y, int w, int h) { active().scissor(x, y, w, h); }
void rhi_scissor_off(void) { active().scissor_off(); }
void rhi_target_snapshot(const rhi_target_t *t, rhi_texture_t *dst) { active().target_snapshot(t, dst); }
int rhi_target_snapshot_depth(const rhi_target_t *t, rhi_texture_t *dst) { return active().target_snapshot_depth(t, dst); }
void rhi_target_free(rhi_target_t *t) { active().target_free(t); }
void rhi_target_begin(const rhi_target_t *t, float r, float g, float b) { active().target_begin(t, r, g, b); }
void rhi_target_resume(const rhi_target_t *t) { active().target_resume(t); }
void rhi_backbuffer(int w, int h) { active().backbuffer(w, h); }
int rhi_read_pixels(int x, int y, int w, int h, unsigned char *rgba) { return active().read_pixels(x, y, w, h, rgba); }
int rhi_read_pixels_supported(void) { return active().read_pixels_supported(); }
int rhi_target_read_rgba8(const rhi_target_t *t, unsigned char *rgba, size_t bytes) { return active().target_read_rgba8(t, rgba, bytes); }
void rhi_read_depth(const rhi_target_t *t, float *depth) { active().read_depth(t, depth); }
int rhi_tessellation_supported(void) { return active().tessellation_supported(); }
int rhi_geometry_shader_supported(void) { return active().geometry_shader_supported(); }
int rhi_vk_sky_offscreen(const float *ubo40, int w, int h, unsigned char *rgba) {
    auto &registry = mare::engine::rhi::DeviceRegistry::instance();
    return registry.allow_initialization() ? registry.lock().sky_offscreen(ubo40, w, h, rgba) : 0;
}
rhi_pipeline_t rhi_pipeline_make(const rhi_pipeline_desc_t *d) { return active().pipeline_make(d); }
void rhi_pipeline_destroy(rhi_pipeline_t *p) { active().pipeline_destroy(p); }
void rhi_frame_stats_reset(void) { active().frame_stats_reset(); }
rhi_stats_t rhi_frame_stats(void) { return active().frame_stats(); }
int rhi_gpu_timers_supported(void) { return active().gpu_timers_supported(); }
int rhi_gpu_scope(const char *name) { return active().gpu_scope(name); }
const char *rhi_gpu_scope_name(int s) { return active().gpu_scope_name(s); }
int rhi_gpu_scope_count(void) { return active().gpu_scope_count(); }
float rhi_gpu_ms(int s) { return active().gpu_ms(s); }
void rhi_gpu_begin(int s) { active().gpu_begin(s); }
void rhi_gpu_end(void) { active().gpu_end(); }
void rhi_gpu_collect(void) { active().gpu_collect(); }
void rhi_pipeline_bind(const rhi_pipeline_t *p) { active().pipeline_bind(p); }
int rhi_uniform(const rhi_pipeline_t *p, const char *name) { return active().uniform(p, name); }
void rhi_set_f1(int loc, float x)                            { active().set_f1(loc, x); }
void rhi_set_f2(int loc, float x, float y)                   { active().set_f2(loc, x, y); }
void rhi_set_f3(int loc, float x, float y, float z)          { active().set_f3(loc, x, y, z); }
void rhi_set_f4(int loc, float x, float y, float z, float w) { active().set_f4(loc, x, y, z, w); }
void rhi_set_i1(int loc, int x)                              { active().set_i1(loc, x); }
void rhi_set_mat4(int loc, const float *m16)                 { active().set_mat4(loc, m16); }
void rhi_set_f3v(int loc, const float *v, int n)             { active().set_f3v(loc, v, n); }
void rhi_set_f4v(int loc, const float *v, int n)             { active().set_f4v(loc, v, n); }
void rhi_set_f1v(int loc, const float *v, int n)             { active().set_f1v(loc, v, n); }
rhi_texture_t rhi_texture_make(int w, int h, rhi_format_t fmt, rhi_filter_t filter, rhi_wrap_t wrap, const void *data) { return active().texture_make(w, h, fmt, filter, wrap, data); }
void rhi_texture_destroy(rhi_texture_t *t) { active().texture_destroy(t); }
void rhi_texture_update(rhi_texture_t *t, const void *data) { active().texture_update(t, data); }
void rhi_texture_update_rect(rhi_texture_t *t, int x, int y, int w, int h, const void *data) { active().texture_update_rect(t, x, y, w, h, data); }
int rhi_texture_update_rect_checked(rhi_texture_t *t, int x, int y, int w, int h, const void *data) { return active().texture_update_rect_checked(t, x, y, w, h, data); }
void rhi_texture_bind(int slot, const rhi_texture_t *t) { active().texture_bind(slot, t); }
rhi_geometry_t rhi_geometry_make(const rhi_layout_t *layout, const void *verts, int nverts, const unsigned *indices, int nindices) { return active().geometry_make(layout, verts, nverts, indices, nindices); }
void rhi_geometry_free(rhi_geometry_t *g) { active().geometry_free(g); }
void rhi_geometry_update(rhi_geometry_t *g, const void *verts, int nverts) { active().geometry_update(g, verts, nverts); }
void rhi_geometry_instances(rhi_geometry_t *g, const void *data, int n) { active().geometry_instances(g, data, n); }
int rhi_geometry_instances_checked(rhi_geometry_t *g, const void *data, int n) { return active().geometry_instances_checked(g, data, n); }
int rhi_occlusion_supported(void) { return active().occlusion_supported(); }
unsigned rhi_query_make(void) { return active().query_make(); }
void rhi_query_begin(unsigned q) { active().query_begin(q); }
void rhi_query_end(void) { active().query_end(); }
int rhi_query_result(unsigned q, int *passed) { return active().query_result(q, passed); }
void rhi_query_destroy(unsigned q) { active().query_destroy(q); }
void rhi_color_write(int on) { active().color_write(on); }
void rhi_draw(rhi_geometry_t *g, int ninstances) { active().draw(g, ninstances); }
}

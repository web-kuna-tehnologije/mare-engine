#include "engine_context.hh"

#include <cassert>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>

#include <memory>

#include "../core/diag.hh"
#include "../core/services.hh"
#include "../core/worker_pool.hh"
#include "../core/jobs.h"
#include "../assets/asset.h"
#include "../platform/sys.hh"
#include "entity_manager.hh"
#include "module_registry.hh"
#include "scene.hh"

namespace mare::runtime {

static EngineContext *g_current = nullptr;
static std::vector<EngineContext *> g_alive;   // 0.23.12: every live context, in creation order

EngineContext *EngineContext::current() { return g_current; }

// 0.23.12 (todo 431): every face the engine exposes without a handle resolves through these
// pointers, so making a context current is exactly this - and nothing else has to know.
void EngineContext::bind_current() {
    g_current = this;
    core::Diagnostics::set_current(diag_.get());
    core::WorkerPool::set_current(jobs_.get());
    assets::registry_set_current(assets_);
    EntityManager::set_current(entities_.get());
    scene_set_current(scene_.get());
}

void EngineContext::make_current() {
    if (g_current == this) return;
    bind_current();
    LOG_DEBUG("engine", "%s: made current", cfg_.name ? cfg_.name : "mare");
}

EngineContext::EngineContext(const EngineConfig &cfg) : cfg_(cfg) {
    // 0.23.12: a second context no longer asserts - it becomes the current one while it is
    // built (its diagnostics must be current for its own start-up lines), and the previous one
    // can be made current again with make_current().
    g_alive.push_back(this);
    g_current = this;
    // 0.23.3: through the platform layer - the engine does not know which CRT it is on
    if (cfg_.asset_root && cfg_.asset_root[0]) platform::sys::set_env("MARE_ASSETS", cfg_.asset_root);
    // Order matters and is the whole point of owning it: diagnostics first so everything after
    // can log; the pool before anything that could submit to it; the registry before any asset
    // call. Each is constructed here and made current, so instance()/registry() resolve to the
    // objects this context owns (0.23.1, stage B).
    diag_ = std::make_unique<core::Diagnostics>();
    core::Diagnostics::set_current(diag_.get());
    diag_->init(&cfg_.diag);

    jobs_ = std::make_unique<core::WorkerPool>();
    core::WorkerPool::set_current(jobs_.get());
    workers_ = jobs_->start(cfg_.workers);

    assets_ = assets::registry_create();
    assets::registry_set_current(assets_);

    entities_ = std::make_unique<EntityManager>();
    EntityManager::set_current(entities_.get());
    modules_ = std::make_unique<ModuleRegistry>();
    scene_ = std::make_unique<Scene>();            // 0.23.8 (item 10): this context's scene graph
    scene_set_current(scene_.get());

    // 0.23.4 (scope item 4): from here until this context dies, the subsystems have an owner.
    // Anything that reaches one without going through a context is a caller bug and says so
    // (core/services.hh) instead of quietly getting an ownerless default.
    core::services_set_strict(true);
    LOG_INFO("jobs", "%s: %d worker threads, %d slots", workers_ ? "job system" : "job system (synchronous)",
             workers_, jobs_slot_count());
    LOG_INFO("engine", "%s: engine context up", cfg_.name ? cfg_.name : "mare");
}

EngineContext::~EngineContext() {
    // Stop the pool while scene, entities and assets still exist; callers must stop external
    // producers and keep any graphics context used by jobs alive until the pool is stopped.
    // Then destroy the entities and assets, and finally close the run file
    // with its summary. Each subsystem is un-currented before it is destroyed, so nothing can
    // reach a half-torn-down engine through instance(). 0.23.12: a context tears itself down
    // AS the current one (asset_unload_all and the logging below resolve through the faces),
    // and hands the faces back to whichever context was current before, if another one was.
    // "Whichever was current before": the previous current context if this one was not current,
    // otherwise the most recently created of the contexts still alive.
    EngineContext *prev = g_current == this ? nullptr : g_current;
    for (size_t i = 0; i < g_alive.size(); ++i) if (g_alive[i] == this) { g_alive.erase(g_alive.begin() + (long)i); break; }
    if (!prev && !g_alive.empty()) prev = g_alive.back();
    if (g_current != this) bind_current();
    core::services_set_strict(false);
    jobs_->stop();
    scene_set_current(nullptr);           // 0.23.8: the scene goes with its context
    scene_.reset();
    modules_.reset();                     // before the entities: a module may hold one
    EntityManager::set_current(nullptr);
    entities_.reset();

    if (stores_opened_) asset_unload_all();
    assets::registry_set_current(nullptr);
    assets::registry_destroy(assets_);
    assets_ = nullptr;

    core::WorkerPool::set_current(nullptr);
    jobs_.reset();

    LOG_INFO("engine", "%s: engine context down", cfg_.name ? cfg_.name : "mare");
    diag_->shutdown();
    core::Diagnostics::set_current(nullptr);
    diag_.reset();
    g_current = nullptr;
    if (prev) { prev->bind_current(); core::services_set_strict(true); }
}

core::Diagnostics     &EngineContext::diag()     { return *diag_; }
core::WorkerPool      &EngineContext::jobs()     { return *jobs_; }
EntityManager         &EngineContext::entities() { return *entities_; }
ModuleRegistry        &EngineContext::modules()  { return *modules_; }
Scene                 &EngineContext::scene()    { return *scene_; }
assets::AssetRegistry &EngineContext::assets()   { return *assets_; }

int EngineContext::open_asset_stores(int *store_count, int *extra_count) {
    // 0.22.43: say WHICH store, every run. A session spent on "the ships are gone" ended at an
    // asset tree nobody could name from the log, and the extra manifest - where the whole
    // authored fleet lives - was simply absent. The root, the extra and the counts are one
    // line each, and both executables get them from here instead of each keeping a copy.
    int n_extra = 0, n_store = 0;
    const char *ex = cfg_.extra_manifest ? cfg_.extra_manifest : getenv("MARE_ASSET_EXTRA");
    char em[512]; snprintf(em, sizeof em, "%s", ex ? ex : "../assets_v2/manifest.json");
    FILE *probe = fopen(em, "rb");
    if (probe) { fclose(probe); n_extra = asset_registry_load(em); }
    LOG_INFO("asset", "extra manifest %s: %s%s", em, probe ? "" : "ABSENT - ", probe ? "registered" :
             "the authored fleet lives there (tools/v2_import.py -> build/assets_v2); classes bound to it will not be drawn");
    if (n_extra) LOG_INFO("asset", "%d assets from the extra manifest, registered on top of the store", n_extra);
    LOG_INFO("asset", "asset store %s%s", asset_root(), getenv("MARE_ASSETS") ? " (MARE_ASSETS)" : "");
    char manifest[512]; snprintf(manifest, sizeof manifest, "%s/manifest.json", asset_root());
    n_store = asset_registry_load(manifest);
    namespace fs = std::filesystem;
    // Load fitted fleet descriptors first: a same-name build/ship_refit entry
    // below is an intentional override, not a second registry entry.
    if (!getenv("MARE_SHIP_ASSETS")) {
      for (const char *generation : {"gen1_runtime", "gen2_runtime", "gen3_runtime", "gen4_runtime",
                                     "gen5_runtime", "gen6_runtime"}) {
        const fs::path fitted_dirs[] = {
            fs::path("game/assets/ships") / generation, fs::path("../../game/assets/ships") / generation,
            fs::path(asset_root()) / "ships" / generation
        };
        for (const auto &dir : fitted_dirs) {
            const fs::path manifest_path = dir / "manifest.json";
            if (FILE *file = fopen(manifest_path.string().c_str(), "rb")) {
                fclose(file);
                const int count = asset_registry_load(manifest_path.string().c_str());
                if (count <= 0) LOG_ERROR("asset", "cannot load fitted %s manifest %s", generation, manifest_path.string().c_str());
                else LOG_INFO("asset", "fitted %s fleet: %d parts from %s", generation, count, manifest_path.string().c_str());
                break;
            }
        }
      }
    }
    for (int domain = 0; domain < 2; ++domain) {
        const char *label = domain ? "ship" : "city";
        const char *override_env = getenv(domain ? "MARE_SHIP_ASSETS" : "MARE_CITY_ASSETS");
        const char *dirs[] = { override_env, domain ? "build/ship_refit" : "build/city_lods",
                              domain ? "../ship_refit" : "../city_lods", domain ? "ship_refit" : "city_lods" };
        for (const char *dir : dirs) {
            if (!dir || !*dir) continue;
            std::error_code ec;
            if (!fs::is_directory(dir, ec)) {
                if (override_env && dir == override_env) LOG_WARN("asset", "%s asset directory not found: %s", label, dir);
                if (override_env) break;
                continue;
            }
            int added = 0, replaced = 0;
            fs::directory_iterator it(dir, ec), end;
            for (; !ec && it != end; it.increment(ec)) {
                if (!it->is_directory(ec)) continue;
                std::string name = it->path().filename().string();
                const bool existing = asset_find(name.c_str()) != nullptr;
                fs::path desc = it->path() / (name + ".asset.json");
                if (fs::is_regular_file(desc, ec) &&
                    (domain ? asset_register_ship_override(desc.string().c_str()) : asset_register_city_override(desc.string().c_str())) >= 0) {
                    if (existing) ++replaced; else ++added;
                }
                if (ec == std::errc::no_such_file_or_directory) ec.clear();
            }
            if (ec) LOG_ERROR("asset", "cannot enumerate %s asset directory %s: %s", label, dir, ec.message().c_str());
            LOG_INFO("asset", "%s assets: %d additional, %d replaced descriptors from %s", label, added, replaced, dir);
            break;
        }
    }
    // 0.23.34: the Meshy city catalogue (tools/prepare_city_assets.py); every role is "cty_<id>",
    // demand-loaded by the city layout that names it
    if (!getenv("MARE_CITY_ASSETS")) {
        const fs::path city_dirs[] = { fs::path("game/assets/city"), fs::path("../../game/assets/city"),
                                       fs::path(asset_root()) / "city" };
        for (const auto &dir : city_dirs) {
            const fs::path manifest_path = dir / "manifest.json";
            if (FILE *file = fopen(manifest_path.string().c_str(), "rb")) {
                fclose(file);
                const int count = asset_registry_load(manifest_path.string().c_str());
                LOG_INFO("asset", "city catalogue: %d assets from %s", count, manifest_path.string().c_str());
                break;
            }
        }
    }
    stores_opened_ = true;
    if (store_count) *store_count = n_store;
    if (extra_count) *extra_count = n_extra;
    return asset_count();
}

}  // namespace mare::runtime

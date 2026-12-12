// EngineContext - explicit ownership and lifecycle for the engine (scope item 4, 0.23.0).
//
// Before this, the engine started itself piecemeal: main.cc called diag_init, then jobs_init,
// registered two atexit handlers in the right order by hand, and opened the asset stores in a
// block the editor had to copy. The editor did the same dance in a different order. Nothing
// said "this is the engine, it is up, it owns these" - and nothing could ever own two of them.
//
// The context DRIVES the lifecycle - construct it and the engine is up (diagnostics, the job
// system, the entity manager, the asset registry), destroy it and the engine is down, in reverse
// order, no atexit - and it is the one object callers hold.
//
// 0.23.1 (stage B): it also OWNS those subsystems. Each used to be a function-local static
// behind its own instance(); now the context constructs them and makes them current, and
// instance() / assets::registry() return whichever the current context owns. The C faces
// (diag_*, jobs_*, asset_*) are unchanged, so nothing above the engine had to move at the same
// time as the ownership did. What is left of the old behaviour is a deliberate fallback: a
// program that builds no context at all - a headless test, a Python-driven tool, the handful of
// lines in main() before the context exists - still gets an implicit default. That is the one
// hidden global left in the engine, it is named in exactly four places, and it exists so the
// seven test suites keep running while the rest of the rework lands.
//
// Several contexts may be alive at once (0.23.12, todo 431); ONE is current. Each subsystem is
// reached through a set_current pointer, so "current" is the context whose subsystems those
// pointers name: constructing a context makes it current, make_current() switches, and a
// context destroys itself as the current one and hands the pointers back to whichever was
// current before it. The C faces (instance()/registry()/jobs_*) therefore serve the current
// context; two engines on two THREADS would need those faces to carry a handle (scope item 17,
// the native API) - that is still where that goes.

#ifndef MARE_RUNTIME_ENGINE_CONTEXT_HH
#define MARE_RUNTIME_ENGINE_CONTEXT_HH

#include <memory>

#include "../core/diag.h"

namespace mare::core { class Diagnostics; class WorkerPool; }
namespace mare::assets { class AssetRegistry; }

namespace mare::runtime {

class EntityManager;
class ModuleRegistry;
class Scene;

struct EngineConfig {
    diag_config_t diag = { "logs", LOG_WARN, LOG_DEBUG, LOG_TRACE, 0 };
    int         workers = -1;             // WorkerPool::start: <0 = MARE_JOBS or cores-1, 0 = synchronous
    const char *asset_root = nullptr;     // overrides the store the registry resolves (sets MARE_ASSETS)
    const char *extra_manifest = nullptr; // a second manifest registered on top; default ../assets_v2/manifest.json (MARE_ASSET_EXTRA)
    const char *name = "mare";            // for the start-up line
};

class EngineContext {
public:
    explicit EngineContext(const EngineConfig &cfg);
    // Destroy on the creating thread, after external producers stop and before a graphics
    // context needed by pending jobs is destroyed (or stop jobs explicitly before then).
    ~EngineContext();
    EngineContext(const EngineContext &) = delete;
    EngineContext &operator=(const EngineContext &) = delete;

    static EngineContext *current();      // the CURRENT context, or nullptr when none is
    void make_current();                  // 0.23.12: point every subsystem face at this context's objects
    bool is_current() const { return current() == this; }

    core::Diagnostics    &diag();      // owned by this context (0.23.1)
    core::WorkerPool     &jobs();
    EntityManager        &entities();
    assets::AssetRegistry &assets();
    ModuleRegistry        &modules();   // 0.23.4 (item 19): the systems this build has, and their saves
    Scene                 &scene();     // 0.23.8 (item 10): the generic scene graph this context owns
    const EngineConfig &config() const { return cfg_; }
    int worker_count() const { return workers_; }

    // Register the asset stores the way the game always has - the extra manifest first (it
    // registers on top), then the store manifest - and say WHICH store, every run. Returns the
    // number of assets registered; `store_count` / `extra_count` split it when wanted.
    // Local city/ship overrides are resolved here too, before either client requests data.
    int open_asset_stores(int *store_count = nullptr, int *extra_count = nullptr);

private:
    void bind_current();                  // the set_current calls, in one place
    EngineConfig cfg_;
    int          workers_ = 0;
    bool         stores_opened_ = false;
    // Constructed here, in this order, and destroyed in reverse. unique_ptr rather than by
    // value so this header does not need the full definition of each subsystem (asset.cc keeps
    // AssetRegistry to itself, which is the point of the registry_* factory).
    std::unique_ptr<core::Diagnostics> diag_;
    std::unique_ptr<core::WorkerPool>  jobs_;
    std::unique_ptr<EntityManager>     entities_;
    std::unique_ptr<ModuleRegistry>    modules_;
    std::unique_ptr<Scene>             scene_;
    assets::AssetRegistry             *assets_ = nullptr;
};

}  // namespace mare::runtime

#endif

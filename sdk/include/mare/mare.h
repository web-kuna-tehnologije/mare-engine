/* Mare engine - the native C API (0.23.4, scope item 17).
 *
 * A versioned C surface over the engine with opaque handles and one rule about memory: the
 * caller owns nothing it did not allocate. Every pointer this API returns is owned by the
 * engine and stays valid until the call named in its comment invalidates it.
 *
 * Why C: it is the one ABI every language can call. The .NET wrapper, a Python binding and a
 * plugin host all speak this, and none of them has to know that behind it is C++ with an
 * EngineContext inside.
 *
 *   mare_engine_desc d = {0};
 *   d.name = "my tool"; d.asset_root = "assets/generated"; d.workers = -1;
 *   mare_engine *e = mare_engine_create(&d);
 *   mare_engine_open_assets(e, 0, 0);
 *   mare_asset_info info;
 *   if (mare_asset_find(e, "carrack_hull", &info)) printf("%d LODs\n", info.lods);
 *   mare_engine_destroy(e);
 *
 * Versioning: MARE_API_VERSION rises when this header changes in a way a caller must notice.
 * mare_api_version() reports what the library was built with, so a host can refuse a mismatch
 * instead of crashing on a struct that grew.
 */
#ifndef MARE_C_API_H
#define MARE_C_API_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MARE_API_VERSION 1

typedef struct mare_engine mare_engine;      /* opaque: an engine and everything it owns */

/* Zero-initialise and set what you care about; 0 or NULL means "the engine's default". */
typedef struct mare_engine_desc {
    const char *name;             /* for the log's start-up line; NULL = "mare" */
    const char *log_dir;          /* NULL = "logs" */
    const char *asset_root;       /* NULL = MARE_ASSETS, else the store found up the tree */
    const char *extra_manifest;   /* a second manifest registered on top; NULL = the default probe */
    int         workers;          /* <0 = cores-1, 0 = synchronous, >0 = exactly this many */
    int         console_level;    /* 1 trace .. 6 fatal; 0 = the engine's default (warn) */
} mare_engine_desc;

typedef struct mare_asset_info {
    const char *name;             /* owned by the engine; valid until the engine is destroyed */
    const char *type;             /* "prop" | "building" | "ship" | "ship_part" | "terrain" */
    int   lods;
    int   tris_lod0;
    float size[3];                /* fitted bounding box, model units */
    float scale;                  /* the factor the loader fitted the model with */
    int   textured;               /* 1 when the asset carries its own albedo + normal map */
} mare_asset_info;

/* --- library ------------------------------------------------------------- */
int         mare_api_version(void);          /* MARE_API_VERSION this library was built with */
const char *mare_platform_name(void);        /* "windows" | "linux" | "macos" | "posix" */
const char *mare_backend_name(void);         /* the linked window backend: "glfw" | "null" | "none" */

/* --- engine lifetime ------------------------------------------------------ */
mare_engine *mare_engine_create(const mare_engine_desc *desc);   /* NULL on failure (one engine at a time) */
void         mare_engine_destroy(mare_engine *e);                /* NULL-safe */
int          mare_engine_worker_count(const mare_engine *e);

/* --- assets --------------------------------------------------------------- */
/* Registers the stores (the extra manifest first, then the root) and returns how many assets
 * are known. `store` and `extra` may be NULL; they receive the per-manifest counts. */
int          mare_engine_open_assets(mare_engine *e, int *store, int *extra);
int          mare_asset_count(const mare_engine *e);
/* Fills `out` for index [0, mare_asset_count). Loads the asset if it is not resident, so the
 * first call can be slow; returns 0 when the index is out of range or the load failed. */
int          mare_asset_at(mare_engine *e, int index, mare_asset_info *out);
int          mare_asset_find(mare_engine *e, const char *name, mare_asset_info *out);
void         mare_asset_release(mare_engine *e, const char *name);   /* drop the CPU copy again */

/* --- diagnostics ---------------------------------------------------------- */
void         mare_log(mare_engine *e, int level, const char *module, const char *text);
double       mare_time_seconds(void);        /* the engine's monotonic clock */

#ifdef __cplusplus
}
#endif

#endif /* MARE_C_API_H */

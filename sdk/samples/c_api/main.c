/* mare_c_sample - the engine from C, through the native API (0.23.4).
 *
 * Compiled as C, not C++: if this builds and runs, the ABI in sdk/include/mare/mare.h is
 * callable from anything that can call C - which is the whole point of scope item 17, and the
 * foundation the .NET wrapper sits on.
 *
 *   mare_c_sample [--assets DIR] [--asset NAME]
 */
#include <stdio.h>
#include <string.h>

#include "mare/mare.h"

int main(int argc, char **argv) {
    const char *assets = NULL, *want = NULL;
    int i;
    for (i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--assets") && i + 1 < argc) assets = argv[++i];
        else if (!strcmp(argv[i], "--asset") && i + 1 < argc) want = argv[++i];
        else { printf("usage: mare_c_sample [--assets DIR] [--asset NAME]\n"); return 2; }
    }

    printf("api        : version %d, platform %s, backend %s\n",
           mare_api_version(), mare_platform_name(), mare_backend_name());

    mare_engine_desc desc;
    memset(&desc, 0, sizeof desc);
    desc.name = "mare_c_sample";
    desc.asset_root = assets;
    desc.workers = -1;
    desc.console_level = 3;                    /* info */

    double t0 = mare_time_seconds();
    mare_engine *e = mare_engine_create(&desc);
    if (!e) { fprintf(stderr, "engine     : create failed\n"); return 1; }
    printf("engine     : up in %.1f ms, %d workers\n", (mare_time_seconds() - t0) * 1000.0,
           mare_engine_worker_count(e));

    int store = 0, extra = 0;
    int n = mare_engine_open_assets(e, &store, &extra);
    printf("assets     : %d registered (%d store + %d extra)\n", n, store, extra);

    mare_asset_info info;
    if (want) {
        if (mare_asset_find(e, want, &info))
            printf("asset      : %s (%s) %d LODs, %d tris, %.2f x %.2f x %.2f, scale %.4f, textured %d\n",
                   info.name, info.type, info.lods, info.tris_lod0,
                   info.size[0], info.size[1], info.size[2], info.scale, info.textured);
        else
            printf("asset      : '%s' not found or not loadable\n", want);
        mare_asset_release(e, want);
    } else {
        int shown = 0;
        for (i = 0; i < mare_asset_count(e) && shown < 3; ++i) {
            if (!mare_asset_at(e, i, &info)) continue;
            printf("asset      : %s (%s) %d LODs, %d tris, scale %.4f, textured %d\n",
                   info.name, info.type, info.lods, info.tris_lod0, info.scale, info.textured);
            mare_asset_release(e, info.name);
            ++shown;
        }
        if (!shown) printf("asset      : no store reachable from here - the API is up all the same\n");
    }

    mare_log(e, 3 /* info */, "sdk", "the C sample ran to the end");
    mare_engine_destroy(e);
    printf("done       : engine destroyed, handle released\n");
    return 0;
}

// Generated LOD ladder for assets that ship a single heavy LOD (PROPOSALS.md, point 4).
//
// The gen1/gen4 ship scans carry one ~300k-triangle mesh and nothing else, so every hull drew
// - and cast shadows with - the full scan at any distance. This builds coarser levels at import
// time by vertex clustering: positions snap to a uniform grid, every grid cell gets one shared
// position (the mean of the vertices in it), triangles whose corners land in fewer than three
// cells are dropped, and duplicates are removed. Inside a cell the vertices are still split by
// facing (dominant normal axis), material slot and - for UV-mapped assets - a coarse UV bin, so
// UV seams, opposite plank faces and material borders keep their own attributes. The split
// shares the cell's position, so it never opens a crack.
//
// Clustering is cheap (linear in the triangle count) and robust on scans with no shared
// topology; it is not an edge-collapse simplifier, which is why it is used for the coarse levels
// only and authored ladders always win (MARE_ASSET_AUTO_LOD=0 disables it).
#ifndef MARE_ASSET_AUTOLOD_HH
#define MARE_ASSET_AUTOLOD_HH

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <utility>
#include <vector>

namespace mare::assets::autolod {

constexpr int vert_floats = 12;                  // ASSET_VERT_FLOATS (pos, normal, colour/UV, slot, rough, metal)
constexpr int min_source_tris_default = 20000;   // below this a single LOD is cheap enough
constexpr int max_levels = 4;                    // LOD 1..4 after the authored LOD 0
// ratios of LOD 0 triangles and the switch points in reference 1080p pixels, after the authored
// ship ladders (gen2: 420 / 140 / 45 / 14 px; tools/blender_export_glb.py budgets 80k/24k/7k/2k)
constexpr float level_ratio[max_levels] = { 0.30f, 0.09f, 0.025f, 0.0075f };
constexpr float level_px[max_levels]    = { 420.f, 140.f, 45.f, 14.f };
constexpr int   min_level_tris = 200;            // stop the ladder below this

// MARE_ASSET_AUTO_LOD: unset = on with the default threshold, 0 = off, N = minimum LOD 0
// triangles for a generated ladder (clamped to 1000..10M).
inline int min_source_tris_from(const char *env) {
    if (!env || !*env) return min_source_tris_default;
    char *end = nullptr;
    long v = strtol(env, &end, 10);
    if (end == env || *end) return min_source_tris_default;
    if (v <= 0) return 0;
    return (int)std::clamp(v, 1000L, 10000000L);
}

struct Mesh {
    std::vector<float> verts;      // vert_floats per vertex
    std::vector<unsigned> idx;
    int tris() const { return (int)(idx.size() / 3); }
};

// One clustering pass with `cells` grid cells along the largest extent.
inline bool cluster(const float *verts, int nverts, const unsigned *idx, int nidx, int cells,
                    bool uv_channel, Mesh &out) {
    out.verts.clear(); out.idx.clear();
    if (!verts || !idx || nverts <= 0 || nidx < 3 || cells < 1) return false;
    float bmin[3] = { 1e30f, 1e30f, 1e30f }, bmax[3] = { -1e30f, -1e30f, -1e30f };
    for (int i = 0; i < nverts; ++i)
        for (int c = 0; c < 3; ++c) {
            float p = verts[(size_t)i * vert_floats + c];
            bmin[c] = std::min(bmin[c], p); bmax[c] = std::max(bmax[c], p);
        }
    float extent = std::max({ bmax[0] - bmin[0], bmax[1] - bmin[1], bmax[2] - bmin[2] });
    if (!(extent > 0.f)) return false;
    const float cell = extent / (float)cells;
    int dim[3];
    for (int c = 0; c < 3; ++c) dim[c] = std::max(1, (int)ceilf((bmax[c] - bmin[c]) / cell) + 1);
    auto cell_of = [&](const float *p) -> uint64_t {
        uint64_t k = 0;
        for (int c = 0; c < 3; ++c) {
            int q = (int)((p[c] - bmin[c]) / cell);
            q = std::clamp(q, 0, dim[c] - 1);
            k = k * (uint64_t)dim[c] + (uint64_t)q;
        }
        return k;
    };
    auto facing = [](const float *n) -> int {   // dominant axis and sign: 0..5
        float ax = fabsf(n[0]), ay = fabsf(n[1]), az = fabsf(n[2]);
        if (ax >= ay && ax >= az) return n[0] >= 0.f ? 0 : 1;
        if (ay >= az) return n[1] >= 0.f ? 2 : 3;
        return n[2] >= 0.f ? 4 : 5;
    };
    auto uv_bin = [](float v) -> int {          // 1/8 of the texture: islands rarely share a bin
        float b = floorf(v * 8.f);
        return (int)std::clamp(b, -1024.f, 1023.f) & 0x7ff;
    };

    // cell -> position accumulator; (cell, facing, slot, uv bin) -> attribute cluster.
    // Both are found by sorting packed keys (no per-element allocation, unlike hash maps).
    std::vector<uint64_t> keys((size_t)nverts);   // cell key << 26 | vertex: up to 2^26 vertices
    if (nverts >= (1 << 26)) return false;
    for (int i = 0; i < nverts; ++i) keys[(size_t)i] = (cell_of(verts + (size_t)i * vert_floats) << 26) | (uint64_t)i;
    std::sort(keys.begin(), keys.end());
    std::vector<int> vert_cell((size_t)nverts), vert_cluster((size_t)nverts);
    std::vector<double> cell_sum;                // x, y, z, count
    int ncells = 0;
    for (size_t r = 0; r < keys.size(); ++r) {
        if (!r || (keys[r] >> 26) != (keys[r - 1] >> 26)) { ++ncells; cell_sum.insert(cell_sum.end(), { 0.0, 0.0, 0.0, 0.0 }); }
        const int i = (int)(keys[r] & ((1u << 26) - 1));
        const float *v = verts + (size_t)i * vert_floats;
        double *cs = &cell_sum[(size_t)(ncells - 1) * 4];
        cs[0] += v[0]; cs[1] += v[1]; cs[2] += v[2]; cs[3] += 1.0;
        vert_cell[(size_t)i] = ncells - 1;
    }
    // the attribute key fits in 29 bits; the cell id in the high 32
    for (int i = 0; i < nverts; ++i) {
        const float *v = verts + (size_t)i * vert_floats;
        uint64_t attr = (uint64_t)facing(v + 3) | ((uint64_t)std::clamp((int)v[9], 0, 15) << 3);
        if (uv_channel) attr |= ((uint64_t)uv_bin(v[6]) << 7) | ((uint64_t)uv_bin(v[7]) << 18);
        keys[(size_t)i] = ((uint64_t)vert_cell[(size_t)i] << 32) | attr;
    }
    std::vector<int> by_key((size_t)nverts);
    for (int i = 0; i < nverts; ++i) by_key[(size_t)i] = i;
    std::sort(by_key.begin(), by_key.end(), [&](int x, int y) { return keys[(size_t)x] < keys[(size_t)y]; });
    std::vector<double> cluster_sum;             // vert_floats sums + count
    std::vector<int> cluster_cell;
    constexpr int stride = vert_floats + 1;
    for (size_t r = 0; r < by_key.size(); ++r) {
        const int i = by_key[r];
        if (!r || keys[(size_t)i] != keys[(size_t)by_key[r - 1]]) {
            cluster_sum.insert(cluster_sum.end(), stride, 0.0);
            cluster_cell.push_back(vert_cell[(size_t)i]);
        }
        const int k = (int)cluster_cell.size() - 1;
        const float *v = verts + (size_t)i * vert_floats;
        double *s = &cluster_sum[(size_t)k * stride];
        for (int f = 0; f < vert_floats; ++f) s[f] += v[f];
        s[vert_floats] += 1.0;
        vert_cluster[(size_t)i] = k;
    }

    // triangles: keep those spanning three cells, once per (corner clusters, winding)
    struct Tri { int a, b, c; };
    std::vector<Tri> tris;
    tris.reserve((size_t)nidx / 6 + 16);
    for (int t = 0; t + 2 < nidx; t += 3) {
        unsigned a = idx[t], b = idx[t + 1], c = idx[t + 2];
        if (a >= (unsigned)nverts || b >= (unsigned)nverts || c >= (unsigned)nverts) continue;
        int ca = vert_cell[a], cb = vert_cell[b], cc = vert_cell[c];
        if (ca == cb || cb == cc || ca == cc) continue;
        int k[3] = { vert_cluster[a], vert_cluster[b], vert_cluster[c] };
        // canonical rotation keeps the winding: start at the smallest cluster id
        int r = (k[0] < k[1] && k[0] < k[2]) ? 0 : (k[1] < k[2] ? 1 : 2);
        tris.push_back(Tri{ k[r], k[(r + 1) % 3], k[(r + 2) % 3] });
    }
    auto less = [](const Tri &x, const Tri &y) { return x.a != y.a ? x.a < y.a : x.b != y.b ? x.b < y.b : x.c < y.c; };
    std::sort(tris.begin(), tris.end(), less);
    std::vector<int> used(cluster_cell.size(), -1);
    std::vector<int> order;                      // cluster per output vertex
    for (size_t t = 0; t < tris.size(); ++t) {
        if (t && !less(tris[t - 1], tris[t])) continue;   // duplicate
        const int k[3] = { tris[t].a, tris[t].b, tris[t].c };
        for (int q = 0; q < 3; ++q) {
            int cl = k[q];
            if (used[(size_t)cl] < 0) { used[(size_t)cl] = (int)order.size(); order.push_back(cl); }
            out.idx.push_back((unsigned)used[(size_t)cl]);
        }
    }
    if (out.idx.empty()) return false;
    out.verts.resize(order.size() * vert_floats);
    for (size_t o = 0; o < order.size(); ++o) {
        const int k = order[o];
        const double *s = &cluster_sum[(size_t)k * stride];
        const double n = s[vert_floats] > 0 ? s[vert_floats] : 1.0;
        const double *cs = &cell_sum[(size_t)cluster_cell[(size_t)k] * 4];
        float *v = &out.verts[o * vert_floats];
        for (int c = 0; c < 3; ++c) v[c] = (float)(cs[c] / cs[3]);       // the cell's shared position
        float nx = (float)(s[3] / n), ny = (float)(s[4] / n), nz = (float)(s[5] / n);
        float len = sqrtf(nx * nx + ny * ny + nz * nz);
        if (len > 1e-8f) { nx /= len; ny /= len; nz /= len; } else { nx = 0.f; ny = 1.f; nz = 0.f; }
        v[3] = nx; v[4] = ny; v[5] = nz;
        for (int f = 6; f < vert_floats; ++f) v[f] = (float)(s[f] / n);
        // the slot is an id, not a weight: every member of the cluster has the same one
        v[9] = (float)(int)(s[9] / n + 0.5);
    }
    return true;
}

// A clustering with at most `target_tris` triangles, as close to it as a few passes find.
// The triangle count grows roughly as a power of the grid resolution (2 for smooth surfaces,
// less for scans full of thin parts), so each pass fits that exponent from the last two passes
// (a secant in log space) and aims a little under the target; once a fitting and a failing grid
// bracket the answer the next guess stays between them. `cells` is the starting guess and
// returns the grid that was kept, a good guess for the next, coarser level.
inline bool simplify(const float *verts, int nverts, const unsigned *idx, int nidx, int target_tris,
                     bool uv_channel, Mesh &out, int &cells, int max_passes = 10) {
    out.verts.clear(); out.idx.clear();
    if (target_tris < 1) return false;
    int g = std::clamp(cells, 1, 4096), best = 0, over = 4097;   // best fitting grid, smallest failing one
    int prev_g = 0, prev_got = 0;
    Mesh trial;
    for (int pass = 0; pass < max_passes; ++pass) {
        const bool built = cluster(verts, nverts, idx, nidx, g, uv_channel, trial);
        const int got = built ? trial.tris() : 0;
        if (got <= target_tris) {
            if (built && g > best) { best = g; out = std::move(trial); trial = Mesh{}; }
            if (built && got >= target_tris * 0.85f) break;   // close enough
        } else {
            over = std::min(over, g);
        }
        float power = 2.f;
        if (prev_g > 0 && prev_g != g && prev_got > 0 && got > 0 && prev_got != got)
            power = std::clamp(logf((float)got / prev_got) / logf((float)g / prev_g), 0.7f, 3.f);
        prev_g = g; prev_got = got;
        int next = got > 0 ? (int)floorf(g * powf(target_tris * 0.93f / got, 1.f / power)) : g * 2;
        if (best + 1 > over - 1) break;
        if (next <= best || next >= over) next = best > 0 && over <= 4096 ? (best + over) / 2 : std::clamp(next, best + 1, over - 1);
        next = std::clamp(next, best + 1, over - 1);
        if (next == g) break;
        g = next;
    }
    if (best) cells = best;
    return best > 0;
}

}  // namespace mare::assets::autolod

#endif

// Naval physics: flotsam, the wreckage of a felled mast, grapples, hawsers and boarding (0.23.10 split).
#include "naval_internal.hh"

namespace mare_liberum::sim {


// ---------------------------------------------------------------------------
// 0.22.33: flotsam, the wreckage of a felled mast, grapples, hawsers and boarding.

void NavalPhysics::debris_spawn(int kind, float x, float z, float h, float len, float vx, float vz,
                                int tether, float tlx, float tlz, float life) {
    debris_t *d = NULL;
    for (int k = 0; k < NP_DEBRIS_MAX; ++k) { int i = (db_next_ + k) % NP_DEBRIS_MAX; if (!db_[i].used) { d = &db_[i]; db_next_ = i + 1; break; } }
    if (!d) { d = &db_[db_next_ % NP_DEBRIS_MAX]; db_next_++; }      // full: the oldest slot in the ring goes
    *d = debris_t{}; d->used = 1; d->kind = kind; d->x = x; d->z = z; d->h = h; d->len = len;
    d->vx = vx; d->vz = vz; d->yr = (npf_rand(&db_seed_) - 0.5f) * 0.8f; d->life = life;
    d->tether = tether; d->tlx = tlx; d->tlz = tlz; d->trest = len * 0.55f;
}

// planks and casks scattered from her with `speed`; spars < 0 means ONE spar, tethered to her side
void NavalPhysics::debris_burst(int id, int planks, int casks, int spars, float speed) {
    if (!valid(id)) return;
    const body_t &b = b_[id];
    float c = cosf(b.h), sn = -sinf(b.h), rx = -sn, rz = c;           // forward (c,sn), starboard (rx,rz)
    for (int k = 0; k < planks + casks + (spars > 0 ? spars : 0); ++k) {
        float a = npf_rand(&db_seed_) * 6.2831853f, sp = speed * (0.4f + 0.6f * npf_rand(&db_seed_));
        float along = (npf_rand(&db_seed_) - 0.5f) * 0.7f * b.len, side = (npf_rand(&db_seed_) < 0.5f ? -1.f : 1.f) * b.beam * 0.6f;
        float x = b.x + c * along + rx * side, z = b.z + sn * along + rz * side;
        int kind = k < planks ? NPHYS_DEBRIS_PLANK : k < planks + casks ? NPHYS_DEBRIS_CASK : NPHYS_DEBRIS_SPAR;
        float len = kind == NPHYS_DEBRIS_PLANK ? b.len * (0.032f + 0.040f * npf_rand(&db_seed_))
                  : kind == NPHYS_DEBRIS_CASK ? b.len * 0.018f : b.len * (0.13f + 0.11f * npf_rand(&db_seed_));   // 0.22.40: smaller pieces, more of them
        debris_spawn(kind, x, z, a, len, b.vx + cosf(a) * sp, b.vz + sinf(a) * sp, -1, 0, 0, 90.f + 60.f * npf_rand(&db_seed_));
    }
    if (spars < 0) {   // the felled mast: over the lee side (the side she is heeled to), shrouds still fast
        float side = (b.roll + b.roll_k) >= 0.f ? 1.f : -1.f;
        float tlx = (npf_rand(&db_seed_) - 0.5f) * 0.3f * b.len, tlz = side * b.beam * 0.5f;
        float L = b.len * 0.55f;
        float x = b.x + c * tlx + rx * (tlz + side * L * 0.45f), z = b.z + sn * tlx + rz * (tlz + side * L * 0.45f);
        debris_spawn(NPHYS_DEBRIS_SPAR, x, z, b.h + 0.4f * side, L, b.vx, b.vz, id, tlx, tlz, 240.f);
    }
}

void NavalPhysics::debris_step() {
    const float dt = NPHYS_STEP;
    float wx = wind_on_ ? wdx_ * wstr_ * 0.35f : 0.f, wz = wind_on_ ? wdz_ * wstr_ * 0.35f : 0.f;   // flotsam makes leeway too
    for (int i = 0; i < NP_DEBRIS_MAX; ++i) {
        debris_t &d = db_[i];
        if (!d.used) continue;
        d.age += dt;
        if (d.age > d.life) { d.used = 0; continue; }
        // water drag towards the drift, a little spin that dies away
        float k = d.kind == NPHYS_DEBRIS_SPAR ? 0.9f : 1.4f;
        d.vx += (wx - d.vx) * k * dt; d.vz += (wz - d.vz) * k * dt;
        d.yr *= 1.f - 0.6f * dt;
        // the felled mast's shrouds: a distance constraint to the rail point she hangs from.
        // The spar is a sea anchor - when the shrouds come taut its water drag is handed to
        // her at the rail, so she loses way and is slewed round towards that side.
        if (d.tether >= 0) {
            if (!valid(d.tether) || d.age > NP_CUTAWAY_SECS || part_gone(b_[d.tether])) d.tether = -1;   // cut away (or nothing left to hang from)
            else {
                body_t &B = b_[d.tether];
                float c = cosf(B.h), sn = -sinf(B.h), rx = -sn, rz = c;
                float ax = B.x + c * d.tlx + rx * d.tlz, az = B.z + sn * d.tlx + rz * d.tlz;
                float ex = d.x - ax, ez = d.z - az, dl = sqrtf(ex * ex + ez * ez);
                if (dl > d.trest && dl > 1e-5f) {
                    ex /= dl; ez /= dl;
                    float over = dl - d.trest;
                    d.x -= ex * over; d.z -= ez * over;                      // the spar is light: it comes to her
                    float vax = B.vx - B.yr * (az - B.z), vaz = B.vz + B.yr * (ax - B.x);   // the rail point's velocity
                    float rel = (vax - d.vx) * ex + (vaz - d.vz) * ez;       // how fast she is towing it away
                    if (rel < 0.f) {                                          // she is dragging it after her
                        d.vx += ex * rel; d.vz += ez * rel;
                        // ... and it drags at her rail: an impulse towards the spar, at the rail
                        // point, so she loses way and her head is pulled round to that side
                        float jm = -rel * 0.035f / (B.inv_m > 1e-9f ? B.inv_m : 1.f);
                        float jx = ex * jm, jz = ez * jm;
                        B.vx += jx * B.inv_m; B.vz += jz * B.inv_m;
                        B.yr += ((ax - B.x) * jz - (az - B.z) * jx) * B.inv_i;
                    }
                }
                d.h += ((B.h + (d.tlz > 0 ? 1.f : -1.f) * 1.2f) - d.h) * 0.4f * dt;   // it swings to lie along her side
            }
        }
        d.x += d.vx * dt; d.z += d.vz * dt; d.h += d.yr * dt;
        d.y = surf_ ? surf_(d.x, d.z, surf_user_) : 0.f;
        // shouldered aside by hulls: out of every hull disc it has drifted into
        for (int j = 0; j < n_; ++j) {
            const body_t &B = b_[j];
            if (!B.used || part_gone(B) || j == d.tether) continue;
            float dx = d.x - B.x, dz = d.z - B.z;
            if (dx * dx + dz * dz > 0.6f * 0.6f * B.len * B.len) continue;
            for (int q = 0; q < NPHYS_PARTS; ++q) {
                float px, pz, pr; part(B, q, &px, &pz, &pr);
                float ex = d.x - px, ez = d.z - pz, dd = ex * ex + ez * ez;
                if (dd < pr * pr && dd > 1e-8f) {
                    float l = sqrtf(dd); ex /= l; ez /= l;
                    d.x = px + ex * pr; d.z = pz + ez * pr;
                    float vn = (d.vx - B.vx) * ex + (d.vz - B.vz) * ez;
                    if (vn < 0.f) { d.vx -= ex * vn * 1.2f; d.vz -= ez * vn * 1.2f; }
                }
            }
        }
    }
}

int NavalPhysics::debris_list(float *out, int max) const {
    int n = 0;
    for (int i = 0; i < NP_DEBRIS_MAX && n < max; ++i) {
        const debris_t &d = db_[i]; if (!d.used) continue;
        float sinkf = d.life - d.age < 6.f ? (6.f - (d.life - d.age)) / 6.f : 0.f;   // waterlogged at the end of its life, it goes under
        float *o = out + n * 6; o[0] = d.x; o[1] = d.y - sinkf * 0.4f; o[2] = d.z; o[3] = d.h; o[4] = d.len; o[5] = (float)d.kind; n++;
    }
    return n;
}

int NavalPhysics::grapple(int a, int b) {
    if (!valid(a) || !valid(b) || a == b) return 0;
    for (int i = 0; i < njoint_; ++i) if (jt_[i].used && ((jt_[i].a == a && jt_[i].b == b) || (jt_[i].a == b && jt_[i].b == a))) return 1;
    if (njoint_ >= 64) return 0;
    jt_[njoint_++] = joint_t{ a, b, 1, 1, 0.5f * (b_[a].beam + b_[b].beam) * 1.02f };
    return 1;
}
int NavalPhysics::tow(int a, int b, float len) {
    if (!valid(a) || !valid(b) || a == b || njoint_ >= 64) return 0;
    release(a, b);
    jt_[njoint_++] = joint_t{ a, b, 2, 1, len };
    return 1;
}
void NavalPhysics::release(int a, int b) {
    for (int i = 0; i < njoint_; ++i) if (jt_[i].used && ((jt_[i].a == a && jt_[i].b == b) || (jt_[i].a == b && jt_[i].b == a))) jt_[i].used = 0;
}

void NavalPhysics::joints_step() {
    const float dt = NPHYS_STEP;
    for (int i = 0; i < njoint_; ++i) {
        joint_t &J = jt_[i];
        if (!J.used) continue;
        if (!valid(J.a) || !valid(J.b) || part_gone(b_[J.a]) || part_gone(b_[J.b])) { J.used = 0; continue; }
        body_t &A = b_[J.a], &B = b_[J.b];
        float inv = A.inv_m + B.inv_m; if (inv < 1e-9f) continue;
        float dx = B.x - A.x, dz = B.z - A.z, d = sqrtf(dx * dx + dz * dz); if (d < 1e-5f) continue;
        float nx = dx / d, nz = dz / d;
        if (J.kind == 1) {
            // grapple: hauled to lie alongside, way matched, heads brought parallel
            float k = npf_clamp(NP_GRAPPLE_K * dt, 0.f, 1.f);
            float err = d - J.rest;
            A.x += nx * err * k * A.inv_m / inv; A.z += nz * err * k * A.inv_m / inv;
            B.x -= nx * err * k * B.inv_m / inv; B.z -= nz * err * k * B.inv_m / inv;
            float rvx = B.vx - A.vx, rvz = B.vz - A.vz;
            A.vx += rvx * k * A.inv_m / inv; A.vz += rvz * k * A.inv_m / inv;
            B.vx -= rvx * k * B.inv_m / inv; B.vz -= rvz * k * B.inv_m / inv;
            float dh = remainderf(B.h - A.h, 3.14159265f);                  // parallel, either way round
            float ryr = B.yr - A.yr;
            float w = A.inv_i + B.inv_i; if (w > 1e-9f) {
                float corr = (dh * 0.6f + ryr) * k;
                A.yr += corr * A.inv_i / w; B.yr -= corr * B.inv_i / w;
            }
        } else {
            // tow: a hawser - nothing while it hangs slack, then it carries the prize
            if (d <= J.rest) continue;
            float over = d - J.rest;
            A.x += nx * over * A.inv_m / inv; A.z += nz * over * A.inv_m / inv;
            B.x -= nx * over * B.inv_m / inv; B.z -= nz * over * B.inv_m / inv;
            float vn = (B.vx - A.vx) * nx + (B.vz - A.vz) * nz;              // separating speed along the line
            if (vn > 0.f) {
                A.vx += nx * vn * A.inv_m / inv; A.vz += nz * vn * A.inv_m / inv;
                B.vx -= nx * vn * B.inv_m / inv; B.vz -= nz * vn * B.inv_m / inv;
            }
        }
    }
}

// Men across the rail of grappled hulls: each side puts the other's people out of action in
// proportion to how many it has left over the other, and the side that falls under
// NP_STRIKE_AT strikes - a prize, with no helm and no guns. Nobody sinks for it.
void NavalPhysics::boarding_step() {
    const float dt = NPHYS_STEP;
    for (int i = 0; i < njoint_; ++i) {
        joint_t &J = jt_[i];
        if (!J.used || J.kind != 1 || !valid(J.a) || !valid(J.b)) continue;
        body_t &A = b_[J.a], &B = b_[J.b];
        if (A.struck || B.struck || A.sunk || B.sunk) continue;
        float dx = B.x - A.x, dz = B.z - A.z;
        if (dx * dx + dz * dz > (J.rest * 1.6f) * (J.rest * 1.6f)) continue;   // not yet alongside
        // men by displacement: crew01 is a fraction, the number behind it scales with her size
        float ma = A.crew01 / (A.inv_m > 1e-9f ? A.inv_m : 1.f), mb = B.crew01 / (B.inv_m > 1e-9f ? B.inv_m : 1.f);
        float tot = ma + mb; if (tot < 1e-6f) continue;
        A.crew01 = npf_clamp(A.crew01 - NP_MELEE_RATE * (mb / tot) * 2.f * dt, 0.f, 1.f);
        B.crew01 = npf_clamp(B.crew01 - NP_MELEE_RATE * (ma / tot) * 2.f * dt, 0.f, 1.f);
        int loser = A.crew01 < NP_STRIKE_AT ? J.a : B.crew01 < NP_STRIKE_AT ? J.b : -1;
        if (loser >= 0) {
            body_t &L = b_[loser]; L.struck = 1; L.cmd_v = 0.f;
            event(NPHYS_EV_STRUCK, loser, loser == J.a ? J.b : J.a, L.x, L.heave, L.z, 0.f);
        }
    }
}

}  // namespace mare_liberum::sim

// mare::physics - the planar disc contact solver (0.23.7, todo 411). See rigid2d.hh.
#include "rigid2d.hh"
#include <cmath>

namespace mare::physics {

int resolve_disc_contact(BodyRef A, float ax, float az, float ar,
                         BodyRef B, float bx, float bz, float br,
                         const ContactParams &p, ContactResult *out,
                         ContactHook on_impulse, void *user) {
    ContactResult r;
    float nx = bx - ax, nz = bz - az;
    float d2 = nx * nx + nz * nz, sum = ar + br;
    if (d2 >= sum * sum) { if (out) *out = r; return 0; }
    float d = sqrtf(d2);
    if (d > 1e-5f) { nx /= d; nz /= d; }
    else {
        nx = *B.x - *A.x; nz = *B.z - *A.z;
        float n = sqrtf(nx * nx + nz * nz);
        if (n > 1e-5f) { nx /= n; nz /= n; }
        else {
            nx = *A.vx - *B.vx; nz = *A.vz - *B.vz;
            n = sqrtf(nx * nx + nz * nz);
            if (n > 1e-5f) { nx /= n; nz /= n; }
            else { nx = 1.f; nz = 0.f; }
        }
    }
    float pen = sum - d;
    r.touched = 1;
    float inv_sum = A.inv_m + B.inv_m;
    if (inv_sum < 1e-9f) { if (out) *out = r; return 1; }
    // positional correction, leaving a sliver so resting bodies do not buzz
    float corr = (pen > p.slop ? (pen - p.slop) : 0.f) * p.correct / inv_sum;
    *A.x -= nx * corr * A.inv_m; *A.z -= nz * corr * A.inv_m;
    *B.x += nx * corr * B.inv_m; *B.z += nz * corr * B.inv_m;
    // the contact point and the arms from each centre
    float cxp = ax + nx * ar, czp = az + nz * ar;
    r.x = cxp; r.z = czp; r.nx = nx; r.nz = nz;
    float r1x = cxp - *A.x, r1z = czp - *A.z, r2x = cxp - *B.x, r2z = czp - *B.z;
    // velocity of the contact point on each body (v + w x r, in 2D)
    float v1x = *A.vx - *A.yr * r1z, v1z = *A.vz + *A.yr * r1x;
    float v2x = *B.vx - *B.yr * r2z, v2z = *B.vz + *B.yr * r2x;
    float rvx = v2x - v1x, rvz = v2z - v1z;
    float vn = rvx * nx + rvz * nz;
    if (vn > 0.f) { if (out) *out = r; return 1; }                 // already separating
    float rn1 = r1x * nz - r1z * nx, rn2 = r2x * nz - r2z * nx;
    float denom = inv_sum + rn1 * rn1 * A.inv_i + rn2 * rn2 * B.inv_i;
    if (denom < 1e-9f) { if (out) *out = r; return 1; }
    float jn = -(1.f + p.restitution) * vn / denom;
    *A.vx -= jn * nx * A.inv_m; *A.vz -= jn * nz * A.inv_m; *A.yr -= jn * rn1 * A.inv_i;
    *B.vx += jn * nx * B.inv_m; *B.vz += jn * nz * B.inv_m; *B.yr += jn * rn2 * B.inv_i;
    r.impulse = 1; r.closing = -vn; r.jn = jn;
    if (on_impulse) on_impulse(user, r);
    // friction along the contact, capped by Coulomb against the normal impulse (the contact
    // velocities from before the normal impulse, as the original solver had them)
    float tx = -nz, tz = nx;
    float vt = (v2x - v1x) * tx + (v2z - v1z) * tz;
    float rt1 = r1x * tz - r1z * tx, rt2 = r2x * tz - r2z * tx;
    float dent = inv_sum + rt1 * rt1 * A.inv_i + rt2 * rt2 * B.inv_i;
    if (dent < 1e-9f) { if (out) *out = r; return 1; }
    float jt = -vt / dent, cap = p.friction * fabsf(jn);
    jt = jt < -cap ? -cap : jt > cap ? cap : jt;
    *A.vx -= jt * tx * A.inv_m; *A.vz -= jt * tz * A.inv_m; *A.yr -= jt * rt1 * A.inv_i;
    *B.vx += jt * tx * B.inv_m; *B.vz += jt * tz * B.inv_m; *B.yr += jt * rt2 * B.inv_i;
    r.jt = jt;
    if (out) *out = r;
    return 1;
}

void resolve_ground_contact(BodyRef b, float px, float pz, float over, float nx, float nz,
                            float slope, float dt, const GroundParams &p) {
    // the game's original arithmetic, in its original order (bit-identical, sim_test gates it)
    float push = over / (slope > 1e-4f ? slope : 1e-4f);
    float mx = -nx, mz = -nz;
    *b.x += mx * push * p.push; *b.z += mz * push * p.push;
    float vn = *b.vx * nx + *b.vz * nz;                   // its way toward the ground
    if (vn > 0.f) { *b.vx -= nx * vn * 1.0f; *b.vz -= nz * vn * 1.0f; }
    float rx = px - *b.x, rz = pz - *b.z;
    float fx = -*b.vx * p.drag, fz = -*b.vz * p.drag;
    *b.vx += fx * dt; *b.vz += fz * dt;
    *b.yr += (rx * fz - rz * fx) * b.inv_i * dt * p.yaw_k;
    *b.yr *= p.yaw_damp;
}

}  // namespace mare::physics

// Naval physics: what a blow does - damage_add, the per-step damage model, the shots in flight (0.23.10 split).
#include "naval_internal.hh"

namespace mare_liberum::sim {


// Ballistics (item 8): every shot is a swept sphere under gravity. Against each hull but the
// firer's own, the segment it moved this step is tested against the three discs at the hull's
// height band (the waterline to about a tenth of her length up - gun deck and rail); into the
// sea it is a splash. Either way the shot is gone and an event is left for the caller.
// 0.22.17 (P1.3 "component / zone damage model"): one blow, placed. `where` is 0 below the
// waterline, 1 on the gun deck, 2 aloft. Nothing here repairs: a battle only ever takes.
void NavalPhysics::damage_add(int id, int where, float amount) {
    if (!valid(id) || amount <= 0.f) return;
    body_t &b = b_[id];
    if (b.sunk) return;
    // 0.22.22 (todo 178): a ball that comes aboard kills men. Most of them are at the guns,
    // so a hit on the gun deck costs the most; a hole between wind and water drowns the pumps'
    // crew more slowly; aloft it is the topmen, and there are fewer of them. The splinters do
    // the killing, not the ball, which is why it scales with the damage and not the speed.
    b.crew01 = npf_clamp(b.crew01 - amount * (where == 1 ? NP_CREW_PER_HIT : where == 0 ? NP_CREW_PER_HIT * 0.55f : NP_CREW_PER_HIT * 0.30f), 0.f, 1.f);
    if (where <= 0) { b.d_hull = npf_clamp(b.d_hull + amount * 1.80f, 0.f, 1.f); }          // between wind and water (0.22.40: 1.25 -> 1.80, a ball tells)
    else if (where == 1) { b.d_hull = npf_clamp(b.d_hull + amount * 0.85f, 0.f, 1.f);   // 0.22.40: 0.55 -> 0.85
                           b.d_guns = npf_clamp(b.d_guns + amount * 1.10f, 0.f, 1.f);       // the battery
        // 0.22.19 (todo 152): the gun deck is where the powder, the match and the dry timber
        // are. A heavy blow there sometimes starts a fire - and a ship already alight catches
        // far more readily, because there is already something burning to spread it.
        if (!b.d_fire) {
            float p = NP_FIRE_CHANCE * npf_clamp(amount / NP_DMG_PER_HIT, 0.f, 4.f);
            if (npf_rand(&fire_seed_) < p) { b.d_fire = 0.08f; event(NPHYS_EV_FIRE, id, -1, b.x, b.heave + 0.05f * b.len, b.z, 0.f); }
        } }
    else { b.d_rig = npf_clamp(b.d_rig + amount * 0.85f, 0.f, 1.f); }                       // aloft (0.22.28: 1.30 -> 0.85; a mast is hard to cut through)
    // a mast goes by the board at each threshold of rig damage, once
    int want_down = (int)(b.d_rig / NP_MAST_AT);
    while (b.masts_down < want_down && b.masts_down < 4) {
        b.masts_down++;
        event(NPHYS_EV_MAST_DOWN, id, -1, b.x, b.heave + 0.10f * b.len, b.z, 0.f);
        debris_burst(id, 2, 0, -1, 0.6f);       // 0.22.33: the mast over the side, held by its shrouds
    }
    // 0.22.33 (todo 16): a heavy ball through her side knocks timber loose into the sea
    if (where != 2 && amount > NP_DMG_PER_HIT * 0.75f && npf_rand(&db_seed_) < 0.35f + 0.55f * b.d_hull)
        debris_burst(id, 2 + (int)(4.f * b.d_hull), b.d_hull > 0.5f ? 1 : 0, 0, 2.5f);   // 0.22.40: a battered hull sheds more timber with every blow
}


void NavalPhysics::damage_step(body_t &b, int id, float dt) {
    if (b.sunk) {
        b.sink_t += dt;
        float t = npf_clamp(b.sink_t / NP_SINK_SECS, 0.f, 1.f);
        float side = fabsf(b.flood_side) > 0.001f ? (b.flood_side > 0.f ? 1.f : -1.f) :
            (fabsf(b.roll + b.roll_k + b.ground_roll) > 0.01f ?
            (b.roll + b.roll_k + b.ground_roll >= 0.f ? 1.f : -1.f) : (id & 1 ? -1.f : 1.f));
        if (b.sink_roll != 0.f) side = b.sink_roll >= 0.f ? 1.f : -1.f;
        b.sink_pitch = -(b.stranded ? 0.08f : NP_SINK_PITCH) * t;
        b.sink_roll = side * (b.stranded ? 0.18f : 0.95f) * t;
        b.sink_drop = b.stranded ? 0.f : -NP_SINK_DROP * t * t * b.len;
        return;
    }
    b.incoming_fire *= expf(-dt / 6.f);
    if (b.d_fire > 0.f) {
        float hands = npf_clamp((b.crew01 - .12f) / .48f, 0.f, 1.f);
        float suppression = .12f * hands * (1.f - npf_clamp(b.incoming_fire, 0.f, 1.f));
        b.d_fire = npf_clamp(b.d_fire + (NP_FIRE_GROW * (0.35f + b.d_fire) - suppression) * dt, 0.f, 1.f);
        if (b.d_fire == 0.f)
            event(NPHYS_EV_FIRE_OUT, id, -1, b.x, b.heave + .05f * b.len, b.z, 0.f);
        b.d_rig  = npf_clamp(b.d_rig  + NP_FIRE_RIG  * b.d_fire * dt, 0.f, 1.f);
        b.d_hull = npf_clamp(b.d_hull + NP_FIRE_HULL * b.d_fire * dt, 0.f, 1.f);
        int want_down = (int)(b.d_rig / NP_MAST_AT);
        while (b.masts_down < want_down && b.masts_down < 4) {
            b.masts_down++;
            event(NPHYS_EV_MAST_DOWN, id, -1, b.x, b.heave + 0.10f * b.len, b.z, 0.f);
            debris_burst(id, 2, 0, -1, 0.6f);   // 0.22.33: the mast over the side, held by its shrouds
        }
        if (b.d_fire > NP_BLOW_AT && npf_rand(&fire_seed_) < NP_BLOW_RATE * dt) {
            b.blew_up = 1; b.sunk = 1; wrecks_++; b.cmd_v = 0.f;
            event(NPHYS_EV_EXPLODE, id, -1, b.x, b.heave + 0.08f * b.len, b.z, 0.f);
            event(NPHYS_EV_SUNK, id, -1, b.x, b.heave, b.z, 0.f);
            debris_burst(id, 22, 6, 3, 9.f);    // 0.22.33: she goes up - timbers everywhere
            return;
        }
    }
    // she makes water through the holes below her line; a hull that is already low takes it
    // faster, which is what makes the end of a sinking quick
    if (b.d_hull > 0.02f) {
        float rate = NP_FLOOD_RATE * b.d_hull * b.d_hull * (1.f + 1.6f * b.d_flood);
        b.d_flood = npf_clamp(b.d_flood + rate * dt, 0.f, 1.2f);
    }
    if (b.d_flood >= NP_SINK_AT) {
        b.sunk = 1; wrecks_++;
        b.cmd_v = 0.f;
        event(NPHYS_EV_SUNK, id, -1, b.x, b.heave, b.z, 0.f);
        debris_burst(id, 20, 8, 3, 1.4f);       // 0.22.33/0.22.40: what floats off a ship going down - more, smaller
    }
}

void NavalPhysics::shots_step() {

    const float dt = NPHYS_STEP, G = g_gravity_;   // gravity in the caller's units (nphys_set_gravity; default the old staged scale)
    for (int i = 0; i < nshot_; ) {
        shot_t &sh = sh_[i];
        float x0 = sh.x, y0 = sh.y, z0 = sh.z;
        // 0.22.19: gravity, then the air. A sphere's drag deceleration is
        // 3 rho_air Cd v^2 / (8 rho_iron r), about 2.75e-5 v^2 / r with the scale cancelling
        // between the square of the speed and the radius - so it is written in scene units
        // directly. It is inversely proportional to the ball's radius, which is why a light
        // gun's shot falls away so much sooner than a heavy one's. The drift is the curve a
        // smooth bore puts on the ball, constant across its line of flight.
        float v = sqrtf(sh.vx * sh.vx + sh.vy * sh.vy + sh.vz * sh.vz);
        float k = NP_DRAG_K * v / sh.r;                 // a = k * v, with k itself proportional to v
        sh.vx -= sh.vx * k * dt; sh.vy -= sh.vy * k * dt; sh.vz -= sh.vz * k * dt;
        sh.vy -= G * dt;
        sh.vx += sh.dx_ * dt; sh.vz += sh.dz_ * dt;
        sh.x += sh.vx * dt; sh.y += sh.vy * dt; sh.z += sh.vz * dt;
        int done = 0;
        if (depth_) {
            for (int sample = 1; sample <= 4; ++sample) {
                float t = sample*.25f;
                float h = -coast_depth(x0+(sh.x-x0)*t,z0+(sh.z-z0)*t);
                if (h > 0.f && y0+(sh.y-y0)*t <= h) { done = 1; break; }
            }
        }
        float spd = sqrtf(sh.vx * sh.vx + sh.vy * sh.vy + sh.vz * sh.vz);
        for (int b = 0; b < n_ && !done; ++b) {
            if (!b_[b].used || b == sh.owner || part_gone(b_[b])) continue;   // 0.22.33: a ball passes over a hull that is under
            const body_t &B = b_[b];
            float dx = sh.x - B.x, dz = sh.z - B.z;
            if (dx * dx + dz * dz > 0.6f * 0.6f * B.len * B.len) continue;   // broadphase
            float heave, pitch, roll; attitude(b, &heave, &pitch, &roll);
            float top = heave + 0.16f * B.len, bot = heave - B.draft;
            if (sh.y > top && y0 > top) continue;
            for (int k = 0; k < NPHYS_PARTS && !done; ++k) {
                float px, pz, pr; part(B, k, &px, &pz, &pr);
                // closest approach of the segment (x0,z0)->(x,z) to the disc centre, in the plane
                float ex = sh.x - x0, ez = sh.z - z0, fx = x0 - px, fz = z0 - pz;
                float a = ex * ex + ez * ez, t = a > 1e-9f ? npf_clamp(-(fx * ex + fz * ez) / a, 0.f, 1.f) : 0.f;
                float cx = x0 + ex * t - px, cz = z0 + ez * t - pz;
                float yy = y0 + (sh.y - y0) * t;
                if (cx * cx + cz * cz < pr * pr && yy <= top && yy >= bot) {
                    float metres = 9.81f / G;
                    float radius_m = sh.r * metres;
                    float mass = 4.f / 3.f * 3.14159265f * radius_m * radius_m * radius_m * 7200.f;
                    float speed_m = spd * metres;
                    float energy = 0.5f * mass * speed_m * speed_m;
                    event(NPHYS_EV_HIT, b, sh.owner, x0 + ex * t, yy, z0 + ez * t, spd, energy);
                    // 0.22.17 (P1.3): what the ball breaks follows from where it struck her.
                    // Between wind and water she starts to leak; on the gun deck she loses
                    // guns and timber; aloft it is the rig that suffers. The blow is scaled by
                    // the shot's speed and by her displacement - the same ball that starts a
                    // plank on a fusta is a dent in a great carrack.
                    { body_t &Bd = b_[b];
                      float rel_y = (yy - heave) / (0.13f * Bd.len > 1e-3f ? 0.13f * Bd.len : 1e-3f);
                      float impact = energy / 650000.f;
                      if (impact > 1.f) impact = sqrtf(impact);
                      float scale = NP_SHOT_DAMAGE * impact * npf_clamp(500.f * Bd.inv_m, 0.15f, 3.0f);
                      int where = rel_y < 0.18f ? 0 : rel_y < 0.62f ? 1 : 2;
                      if (where == 0) impact_side(Bd, x0 + ex * t, z0 + ez * t, scale);
                      Bd.incoming_fire = npf_clamp(Bd.incoming_fire +
                          .45f * npf_clamp(energy / 650000.f, 0.f, 1.f), 0.f, 2.f);
                      damage_add(b, where, scale); }
                    // the shot's momentum goes into the hull (a 14 kg ball at 450 m/s is a tonne-metre
                    // a second: nothing a ship of 800 tonnes notices, but a boat does)
                    body_t &Bm = b_[b];
                    if (!Bm.stranded) {
                        Bm.vx += sh.vx * mass * 0.001f * Bm.inv_m;
                        Bm.vz += sh.vz * mass * 0.001f * Bm.inv_m;
                    }
                    done = 1;
                }
            }
        }
        if (!done && sh.y <= 0.f) { event(NPHYS_EV_SPLASH, -1, sh.owner, sh.x, 0.f, sh.z, spd); done = 1; }
        if (!done && (fabsf(sh.x) > 4000.f || fabsf(sh.z) > 4000.f)) done = 1;
        if (done) sh = sh_[--nshot_]; else ++i;
    }
}

}  // namespace mare_liberum::sim

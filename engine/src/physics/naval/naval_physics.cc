// mare_liberum::sim::NavalPhysics - see naval_physics.h. Pure arithmetic: no rendering, no
// assets, no globals from the rest of the game, which is what lets physics_test link it on its
// own and prove the fixed step. 0.23.10: split by responsibility, see naval_internal.hh.
#include "naval_internal.hh"
#include <stdlib.h>

namespace mare_liberum::sim {

NavalPhysics &physics() { static NavalPhysics p; return p; }

int NavalPhysics::add(float x, float z, float h, float len, float beam, float draft, float tonnes) {
    if (n_ >= NPHYS_MAX_BODIES) return -1;
    body_t &b = b_[n_];
    memset(&b, 0, sizeof b);
    b.x = b.px = x; b.z = b.pz = z; b.h = b.ph = h;
    b.len = len > 0.1f ? len : 0.1f; b.beam = beam > 0.05f ? beam : 0.05f; b.draft = draft;
    float m = tonnes > 1.f ? tonnes : 1.f;
    b.inv_m = 1.f / m;
    // a box of len x beam about its centre: I = m (l^2 + b^2) / 12
    b.inv_i = 1.f / (m * (b.len * b.len + b.beam * b.beam) / 12.f);
    b.cmd_h = h; b.cmd_turn = 0.3f;
    // 0.22.22 (todo 178): she comes off the stocks fully manned and with full lockers. The
    // memset above is why this has to be said explicitly - a default member initialiser on
    // body_t is not enough, and without it every ship in the staged exercise started with no
    // crew and no powder, and not one gun fired.
    b.crew01 = 1.f; b.ammo01 = 1.f;
    b.used = 1;
    return n_++;
}

// One fixed sub-step. Order is fixed and never varies: drive and drag, integrate, then
// resolve contacts against other hulls and against the shore.
void NavalPhysics::step() {
    const float dt = NPHYS_STEP;
    for (int i = 0; i < n_; ++i) if (b_[i].used) { b_[i].px = b_[i].x; b_[i].pz = b_[i].z; b_[i].ph = b_[i].h; }
    for (int i = 0; i < n_; ++i) if (b_[i].used) integrate(b_[i]);
    buoyancy();
    shots_step();
    for (int i = 0; i < n_; ++i) if (b_[i].used) damage_step(b_[i], i, dt);   // 0.22.17: she makes water through her holes
    boarding_step();     // 0.22.33: men across the rail of grappled hulls
    collide_ships();
    joints_step();       // 0.22.33: grapples and hawsers, after the contacts so alongside is held, not fought
    collide_coast();
    for (int i = 0; i < n_; ++i) if (b_[i].used && b_[i].stranded) {
        body_t &b = b_[i];
        b.x = b.px; b.z = b.pz; b.h = b.ph;
        b.vx = b.vz = b.yr = b.roll_k = b.roll_kv = 0.f;
    }
    debris_step();       // 0.22.33: flotsam, and the wreckage dragging at a dismasted ship's side
}

// Multi-point buoyancy (item 7). The surface is sampled under the three keel discs and under
// the two bilges of the middle one; the mean is her heave, the fore-aft difference her pitch,
// the port-starboard difference her roll - the attitude a hull of that length and beam takes
// on that water, relaxed towards over a few tenths of a second so she rides rather than jitters.
void NavalPhysics::buoyancy() {
    if (!surf_) {
        for (int i = 0; i < n_; ++i) { body_t &b = b_[i]; b.heave = b.pitch = b.roll = 0.f;
            float w0 = 1.6f, zeta = 0.22f; b.roll_kv += (-w0 * w0 * b.roll_k - 2.f * zeta * w0 * b.roll_kv) * NPHYS_STEP; b.roll_k += b.roll_kv * NPHYS_STEP; }
        return;
    }
    const float dt = NPHYS_STEP;
    for (int i = 0; i < n_; ++i) {
        body_t &b = b_[i];
        if (!b.used) continue;
        float c = cosf(b.h), s = -sinf(b.h), rx = -s, rz = c;
        float d = 0.30f * b.len, w = 0.5f * b.beam;
        float hf = surf_(b.x + c * d, b.z + s * d, surf_user_);
        float ha = surf_(b.x - c * d, b.z - s * d, surf_user_);
        float hm = surf_(b.x, b.z, surf_user_);
        float hp = surf_(b.x - rx * w, b.z - rz * w, surf_user_);
        float hs = surf_(b.x + rx * w, b.z + rz * w, surf_user_);
        float heave = (hf + ha + hm + hp + hs) * 0.2f;
        float pitch = atan2f(hf - ha, 2.f * d);
        float roll  = atan2f(hs - hp, 2.f * w);
        // Displacement lengthens the response period instead of making heavy ships faster.
        float weight = cbrtf(1.f / (b.inv_m * 80.f));
        float rate = npf_clamp(3.f / weight, 0.55f, 3.f);
        float angular = npf_clamp(1.f / sqrtf(weight), 0.35f, 1.f);
        pitch *= angular; roll *= angular;
        float k = 1.f - expf(-dt * rate);
        b.heave += (heave - b.heave) * k; b.pitch += (pitch - b.pitch) * k; b.roll += (roll - b.roll) * k;
        // the recoil heel: a damped spring (period ~4 s, settles in ~8) over the water's own roll
        float w0 = 1.6f, zeta = 0.22f;
        b.roll_kv += (-w0 * w0 * b.roll_k - 2.f * zeta * w0 * b.roll_kv) * dt;
        b.roll_k += b.roll_kv * dt;
    }
}


void NavalPhysics::integrate(body_t &b) {
    const float dt = NPHYS_STEP;
    float c = cosf(b.h), s = -sinf(b.h);                 // forward
    float rx = -s, rz = c;                               // starboard
    float vf = b.vx * c + b.vz * s;                      // through the water, forward
    float vl = b.vx * rx + b.vz * rz;                    // and sideways
    // thrust towards the commanded speed. 0.22.15: a negative command is sternway - a ship
    // caught in the eye of the wind with her canvas aback (staged_scene.cc) - and is driven as asked
    // 0.22.17: a wounded rig drives her less and the water in her drags; a sunk hull is dead
    // in the water and settles by the head.
    float cmd = b.cmd_v * (1.f - 0.65f * b.d_rig) * (1.f - 0.55f * b.d_flood);
    if (b.sunk || b.stranded || b.struck) cmd = 0.f;   // 0.22.33: a struck ship answers no helm either   // 0.22.20: a stranded ship answers no helm
    float thrust = (cmd - vf) * NP_THRUST_K;
    // drag: linear plus quadratic, much harder across than along
    float df = -(NP_DRAG_FWD * (1.f + 1.3f * b.d_flood + (b.sunk ? 3.f : 0.f)) * vf + 0.28f * vf * fabsf(vf));
    float dl = -(NP_DRAG_LAT * vl + 0.9f * vl * fabsf(vl));
    float af = thrust + df, al = dl;
    b.vx += (af * c + al * rx) * dt;
    b.vz += (af * s + al * rz) * dt;
    // Leeway (0.22.27, "move ship in that direction"). The wind has set a ship's *speed* since
    // 0.22.7 and never once pushed her: hove to, in irons or under bare poles she held station
    // as though pinned to the sea, which is the one thing a sailing ship cannot do. She is
    // bodily set to leeward by the wind on her canvas and her topsides.
    //
    //  * the force is across her far more than along - a hull slips sideways and grips
    //    forward, which is the whole reason a keel works - so only the athwartships component
    //    of the wind drives it, and it is applied through the same lateral axis the drag uses;
    //  * canvas counts for most of it and bare topsides for the rest, so taking in sail cuts
    //    her drift to a third rather than stopping it;
    //  * and she makes least leeway when she has way on, because then the keel is biting:
    //    the term falls off with her speed through the water.
    static int lee_on = -1;
    if (lee_on < 0) { const char *e = getenv("MARE_LEEWAY"); lee_on = e ? (atoi(e) != 0) : 1; }   // =0 pins it off, for an A/B
    if (lee_on && wind_on_ && wstr_ > 0.01f && !b.sunk && !b.stranded) {
        float across = wdx_ * rx + wdz_ * rz;            // the wind's athwartships component
        float grip   = 1.f / (1.f + 1.8f * fabsf(vf) / (0.30f * b.len + 1e-3f));
        float sail   = 0.25f + 0.75f * npf_clamp(b.canvas01, 0.f, 1.f);
        float a_lee  = NP_LEEWAY_K * wstr_ * across * sail * grip * (b.aground ? 0.25f : 1.f);
        b.vx += a_lee * rx * dt;
        b.vz += a_lee * rz * dt;
    }
    // the helm: turn towards the ordered course at no more than the class's rate, and only as
    // well as she is moving - a ship with no way on does not answer her rudder
    float err = npf_wrap(b.cmd_h - b.h);
    float authority = npf_clamp(fabsf(vf) / (0.22f * b.len + 1e-3f), 0.08f, 1.f);
    float want_yr = npf_clamp(err * 2.2f, -b.cmd_turn, b.cmd_turn) * authority;
    if (b.sunk || b.stranded || b.struck) want_yr = 0.f;
    // 0.22.17: a hull does not take up the ordered rate of turn at once, nor shed it. inv_m is
    // 1/tonnes, so an 80-tonne fusta swings into her turn four times as readily as a 1500-tonne
    // great carrack, and carries her swing as long.
    float agility = npf_clamp(b.inv_m * 450.f, 0.40f, 1.70f);
    b.yr += (want_yr - b.yr) * npf_clamp(NP_DRAG_YAW * agility * dt, 0.f, 1.f);
    if (b.stranded) b.vx = b.vz = b.yr = 0.f;
    b.x += b.vx * dt; b.z += b.vz * dt; b.h = npf_wrap(b.h + b.yr * dt);
    // how hard she is leaning: the centripetal force on a hull in a turn, smoothed
    float want_heel = npf_clamp(fabsf(b.yr) * fabsf(vf) * 2.6f, 0.f, 1.f);
    b.heel += (want_heel - b.heel) * npf_clamp(2.5f * dt, 0.f, 1.f);
    // The steady heel (0.23.51). The roll above is only the water's and the recoil's: a ship
    // under a press of sail sat bolt upright on a beam reach. The wind's athwartships push
    // on her canvas lays her over to leeward (nothing on a dead run, most on the beam, little
    // under bare poles or with her rig shot away), and a hull answering her rudder heels
    // outward in the turn. Both are eased in over a couple of seconds - she lies over, she
    // does not snap.
    static float heel_scale = -1.f;
    if (heel_scale < 0.f) { const char *e = getenv("MARE_HEEL"); heel_scale = e ? (float)atof(e) : 1.f; }   // =0 off, >1 exaggerated (sign checks)
    float lean = 0.f;
    // a heavy hull stands up to her canvas: the heel falls off with the cube root of her
    // displacement (~300 t is 1; a 1500 t great ship ~0.6, an 80 t fusta ~1.4)
    float stiff = npf_clamp(cbrtf(300.f * b.inv_m), 0.55f, 1.4f);
    if (!b.sunk && !b.stranded && !b.aground) {
        if (wind_on_ && wstr_ > 0.01f) {
            float across = wdx_ * rx + wdz_ * rz;        // + the wind blows towards her starboard side
            float sail   = 0.12f + 0.88f * npf_clamp(b.canvas01, 0.f, 1.f) * (1.f - 0.6f * b.d_rig);
            lean += NP_HEEL_WIND * npf_clamp(wstr_, 0.f, 1.6f) * across * sail * stiff;
        }
        // yr > 0 swings her bow to port, so she heels out to starboard
        lean += (b.yr >= 0.f ? 1.f : -1.f) * NP_HEEL_TURN * want_heel * stiff;
    }
    lean = npf_clamp(lean * heel_scale, -0.2f, 0.2f);
    b.lean += (lean - b.lean) * npf_clamp(0.9f * dt, 0.f, 1.f);
}

// Ship against ship: a broadphase on the bounding circle, then every disc of one hull against
// every disc of the other. Each contact is pushed apart by inverse mass and given a normal
// impulse with restitution, tangential friction, and the yaw its lever arm implies.
void NavalPhysics::collide_ships() {
    contacts_ = 0;
    for (int i = 0; i < n_; ++i) {
        if (!b_[i].used) continue;
        if (part_gone(b_[i])) continue;      // 0.22.33 (P2 "wreck collision"): gone under - nothing left to strike
        for (int j = i + 1; j < n_; ++j) {
            if (!b_[j].used || part_gone(b_[j])) continue;
            body_t &A = b_[i], &B = b_[j];
            float dx = B.x - A.x, dz = B.z - A.z;
            float rr = 0.55f * (A.len + B.len);
            if (dx * dx + dz * dz > rr * rr) continue;        // broadphase
            // 0.23.7 (todo 411): the contact itself is the engine's planar solver
            // (engine/src/physics/rigid2d) - same arithmetic, same order; what a blow DOES to a
            // ship (stove-in timber, split by inverse mass) stays here, in the impulse hook.
            mare::physics::BodyRef RA{ &A.x, &A.z, &A.vx, &A.vz, &A.yr, A.inv_m, A.inv_i };
            mare::physics::BodyRef RB{ &B.x, &B.z, &B.vx, &B.vz, &B.yr, B.inv_m, B.inv_i };
            mare::physics::ContactParams cp; cp.restitution = NP_RESTITUTION; cp.friction = NP_FRICTION; cp.slop = NP_SLOP; cp.correct = NP_CORRECT;
            struct ram_t { float closing, energy, x, z; } ram{};
            for (int a = 0; a < 7; ++a) for (int c2 = 0; c2 < 7; ++c2) {
                float ax, az, ar, bx, bz, br;
                auto contact_part = [](const body_t &b, int k, float *x, float *z, float *r) {
                    float along = (k - 3) * .125f * b.len;
                    *x = b.x + cosf(b.h) * along; *z = b.z - sinf(b.h) * along;
                    float taper = k > 3 ? 1.f - .38f * (k - 3) / 3.f : 1.f - .22f * (3 - k) / 3.f;
                    *r = .5f * b.beam * taper;
                };
                contact_part(A, a, &ax, &az, &ar); contact_part(B, c2, &bx, &bz, &br);
                // 0.22.20 (issue16 "add damage on collision"): oak on oak costs timber. The
                // blow is the closing speed at the contact, and it only counts above a walking
                // pace - ships lying board-and-board grinding in a swell are not stoving each
                // other in. The damage lands between wind and water (where hulls meet), split
                // by inverse mass: the boat takes the worst of touching a carrack, as she must.
                if (mare::physics::resolve_disc_contact(RA, ax, az, ar, RB, bx, bz, br, cp, nullptr,
                        [](void *u, const mare::physics::ContactResult &r) {
                            ram_t *k = (ram_t *)u;
                            if (r.closing > k->closing) {
                                k->closing = r.closing; k->energy = .5f * r.jn * r.closing;
                                k->x = r.x; k->z = r.z;
                            }
                        }, &ram))
                    contacts_++;
            }
            if (ram.closing > NP_RAM_MIN_VN && A.inv_m + B.inv_m > 0.f) {
                float blow = NP_RAM_DMG * (ram.closing - NP_RAM_MIN_VN);
                for (int which = 0; which < 2; ++which) {
                    body_t &hull = which == 0 ? A : B;
                    int id = which == 0 ? i : j;
                    float amount = blow * hull.inv_m / (A.inv_m + B.inv_m) * 2.f;
                    impact_side(hull, ram.x, ram.z, amount);
                    damage_add(id, 0, amount);
                    event(NPHYS_EV_COLLISION, id, which == 0 ? j : i,
                          ram.x, hull.heave + .025f * hull.len, ram.z, ram.closing, ram.energy);
                }
            }
        }
    }
}

// Ship against the coast. Each hull disc asks the shore profile how deep the water under it
// is; where that is less than her draft she is touching the ground. She is pushed back out to
// seaward, her way into the beach is killed, and the ground drags on that end of her - which
// is what slews a ship broadside-on when she takes the putty.
void NavalPhysics::collide_coast() {
    const float dt = NPHYS_STEP;
    for (int i = 0; i < n_; ++i) {
        body_t &b = b_[i];
        if (!b.used) continue;
        b.aground = 0;
        float penetration = 0.f, pitch = 0.f, roll = 0.f, lift = 0.f;
        float c = cosf(b.h), s = -sinf(b.h);
        for (int k = 0; k < NPHYS_PARTS; ++k) {
            if ((!coast_on_ && !depth_) || b.stranded || part_gone(b)) break;
            float px, pz, pr;
            part(b, k, &px, &pz, &pr);
            float depth = coast_depth(px, pz);
            float need = b.draft;
            if (depth >= need) continue;
            b.aground = 1;
            // Hard penetration damages the hull; sustained contact, including light contact,
            // accumulates once per ship below until she is stranded.
            float over = need - depth;                       // how far up the shelf she is
            penetration = fmaxf(penetration, npf_clamp(over / fmaxf(b.draft, 0.01f), 0.f, 1.f));
            if (over > 0.25f * b.draft) {
                damage_add(i, 0, NP_GROUND_DMG * dt * npf_clamp(over / b.draft, 0.f, 1.f));
            }
            // 0.23.9 (todo 411): the contact itself is the engine's (physics/rigid2d
            // resolve_ground_contact) - same arithmetic, same order; stranding and ground damage
            // above are what being aground means to a SHIP, and stay here.
            mare::physics::BodyRef RB{ &b.x, &b.z, &b.vx, &b.vz, &b.yr, b.inv_m, b.inv_i };
            float nx = cnx_, nz = cnz_, slope = cslope_;
            if (depth_) {
                float gx = coast_depth(px-1.f,pz)-coast_depth(px+1.f,pz);
                float gz = coast_depth(px,pz-1.f)-coast_depth(px,pz+1.f);
                float length = std::hypot(gx,gz);
                if (length > 1e-5f) { nx = gx/length; nz = gz/length; slope = length*.5f; }
            }
            mare::physics::resolve_ground_contact(RB, px, pz, over, nx, nz, slope, dt);
        }
        if (b.aground && !b.sunk) {
            b.strand_t += dt;
            if (b.strand_t >= NP_STRAND_SECS) {
                b.stranded = 1; b.cmd_v = 0.f; b.vx = b.vz = b.yr = 0.f;
                event(NPHYS_EV_STRANDED, i, -1, b.x, b.heave, b.z, 0.f);
            }
        } else if (!b.stranded) b.strand_t = 0.f;
        if (b.stranded) {
            b.aground = 1;
            damage_add(i, 0, NP_GROUND_DMG * dt * 0.25f);
        }
        if ((coast_on_ || depth_) && b.aground) {
            auto support = [&](float x, float z) { return fmaxf(0.f, b.draft - coast_depth(x, z)); };
            float bow = support(b.x + c * b.len * 0.3f, b.z + s * b.len * 0.3f);
            float stern = support(b.x - c * b.len * 0.3f, b.z - s * b.len * 0.3f);
            float port = support(b.x + s * b.beam * 0.5f, b.z - c * b.beam * 0.5f);
            float starboard = support(b.x - s * b.beam * 0.5f, b.z + c * b.beam * 0.5f);
            pitch = atan2f(bow - stern, b.len * 0.6f);
            roll = atan2f(starboard - port, b.beam);
            float side = fabsf(roll) > 0.001f ? (roll > 0 ? 1.f : -1.f) : (i & 1 ? -1.f : 1.f);
            roll += side * (b.stranded ? 0.38f : 0.15f * penetration);
            lift = fminf(fmaxf(bow, stern), b.draft) * 0.5f;
        } else if (b.stranded) {
            roll = b.ground_roll; pitch = b.ground_pitch; lift = b.ground_lift;
        }
        float k = 1.f - expf(-dt * 1.5f);
        b.ground_roll += (roll - b.ground_roll) * k;
        b.ground_pitch += (pitch - b.ground_pitch) * k;
        b.ground_lift += (lift - b.ground_lift) * k;
    }
}

void NavalPhysics::advance(float dt) {
    clock_.advance(dt, [this] { step(); });   // 0.23.7 (411): the engine's fixed-step clock (a long stall drops the backlog)
}

void NavalPhysics::pose(int id, float *x, float *z, float *h) const {
    if (!valid(id)) { *x = *z = *h = 0.f; return; }
    const body_t &b = b_[id];
    float a = clock_.alpha();
    *x = b.px + (b.x - b.px) * a;
    *z = b.pz + (b.z - b.pz) * a;
    *h = b.ph + npf_wrap(b.h - b.ph) * a;
}

} // namespace mare_liberum::sim

extern "C" {
void  nphys_reset(void) { mare_liberum::sim::physics().reset(); }
int   nphys_add(float x, float z, float h, float len, float beam, float draft, float tonnes) { return mare_liberum::sim::physics().add(x, z, h, len, beam, draft, tonnes); }
void  nphys_drive(int id, float v, float h, float turn) { mare_liberum::sim::physics().drive(id, v, h, turn); }
void  nphys_set_coast(float ax, float az, float nx, float nz, float amp, float freq, float slope, int on) { mare_liberum::sim::physics().set_coast(ax, az, nx, nz, amp, freq, slope, on); }
void  nphys_advance(float dt) { mare_liberum::sim::physics().advance(dt); }
void  nphys_pose(int id, float *x, float *z, float *h) { mare_liberum::sim::physics().pose(id, x, z, h); }
void  nphys_velocity(int id, float *vx, float *vz, float *yr) { mare_liberum::sim::physics().velocity(id, vx, vz, yr); }
float nphys_speed(int id) { return mare_liberum::sim::physics().speed(id); }
float nphys_heel(int id) { return mare_liberum::sim::physics().heel(id); }
int   nphys_aground(int id) { return mare_liberum::sim::physics().aground(id); }
void  nphys_set_wind(float dx, float dz, float str) { mare_liberum::sim::physics().set_wind(dx, dz, str); }
void  nphys_set_canvas(int id, float c01) { mare_liberum::sim::physics().set_canvas(id, c01); }
float nphys_shoal_ahead(int id, float secs) { return mare_liberum::sim::physics().shoal_ahead(id, secs); }
void  nphys_teleport(int id, float x, float z, float h) { mare_liberum::sim::physics().teleport(id, x, z, h); }
void  nphys_set_gravity(float g) { mare_liberum::sim::physics().set_gravity(g); }
void  nphys_set_surface(nphys_surface_fn fn, void *user) { mare_liberum::sim::physics().set_surface(fn, user); }
void  nphys_set_depth(nphys_depth_fn fn, void *user) { mare_liberum::sim::physics().set_depth(fn, user); }
void  nphys_impulse(int id, float px, float pz, float jx, float jz) { mare_liberum::sim::physics().impulse(id, px, pz, jx, jz); }
void  nphys_kick_roll(int id, float rad) { mare_liberum::sim::physics().kick_roll(id, rad); }
void  nphys_fire(int owner, float x, float y, float z, float dx, float dy, float dz, float speed, float radius, float drift) { mare_liberum::sim::physics().fire(owner, x, y, z, dx, dy, dz, speed, radius, drift); }
void  nphys_attitude(int id, float *heave, float *pitch, float *roll) { mare_liberum::sim::physics().attitude(id, heave, pitch, roll); }
int   nphys_poll_events(nphys_event_t *out, int max) { return mare_liberum::sim::physics().poll_events(out, max); }
int   nphys_shots(void) { return mare_liberum::sim::physics().shots(); }
int   nphys_debris_list(float *o, int max) { return mare_liberum::sim::physics().debris_list(o, max); }
void  nphys_debris_test(int id) { mare_liberum::sim::physics().debris_test(id); }
int   nphys_debris_count(void) { return mare_liberum::sim::physics().debris_count(); }
int   nphys_tethered(void) { return mare_liberum::sim::physics().tethered(); }
int   nphys_grapple(int a, int b) { return mare_liberum::sim::physics().grapple(a, b); }
int   nphys_tow(int a, int b, float len) { return mare_liberum::sim::physics().tow(a, b, len); }
void  nphys_release(int a, int b) { mare_liberum::sim::physics().release(a, b); }
int   nphys_joints(void) { return mare_liberum::sim::physics().joints(); }
int   nphys_struck(int id) { return mare_liberum::sim::physics().struck(id); }
int   nphys_gone(int id) { return mare_liberum::sim::physics().gone(id); }
float nphys_sink01(int id) { return mare_liberum::sim::physics().sink01(id); }   // 0.22.40
int   nphys_wrecks(void) { return mare_liberum::sim::physics().wrecks(); }
void  nphys_damage_get(int id, nphys_damage_t *out) { mare_liberum::sim::physics().damage_get(id, out); }
void  nphys_damage_restore(int id, const nphys_damage_t *damage) { mare_liberum::sim::physics().damage_restore(id, damage); }
void  nphys_damage_add(int id, int where, float amount) { mare_liberum::sim::physics().damage_add_pub(id, where, amount); }
float nphys_speed_factor(int id) { return mare_liberum::sim::physics().speed_factor(id); }
int   nphys_sunk(int id) { return mare_liberum::sim::physics().sunk(id); }
void  nphys_man(int id, float c, float a) { mare_liberum::sim::physics().man(id, c, a); }
int   nphys_spend_ammo(int id, int guns) { return mare_liberum::sim::physics().spend_ammo(id, guns); }
int   nphys_spend_rounds(int id, int requested, int battery_guns) { return mare_liberum::sim::physics().spend_rounds(id, requested, battery_guns); }
int   nphys_shot_list(float *xyzr, int max) { return mare_liberum::sim::physics().shot_list(xyzr, max); }
int   nphys_steps_last(void) { return mare_liberum::sim::physics().steps_last(); }
int   nphys_contacts_last(void) { return mare_liberum::sim::physics().contacts_last(); }
float nphys_alpha(void) { return mare_liberum::sim::physics().alpha(); }
int   nphys_count(void) { return mare_liberum::sim::physics().count(); }
}

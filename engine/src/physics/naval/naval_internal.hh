// Naval physics - internals (0.23.10, todo 416): the one header the naval_*.cc files share.
//
// naval_physics.cc was 940 lines and one class. It is now, by responsibility:
//   naval_physics.cc   the bodies: add, the fixed step, buoyancy, integration, the two contacts, pose; the C ABI
//   naval_damage.cc    what a blow does: damage_add, the per-step damage model (flooding, fire, sinking), the shots in flight
//   naval_wreckage.cc  flotsam, the wreckage of a felled mast, grapples, hawsers and boarding
// Nothing in the bodies changed; the constants, the types and the class are declared here once.
#ifndef MARE_LIBERUM_SIM_NAVAL_INTERNAL_HH
#define MARE_LIBERUM_SIM_NAVAL_INTERNAL_HH

#include <cmath>
#include <cstring>

extern "C" {
#include "naval_physics.h"
}

#include "physics/rigid2d.hh"

namespace mare_liberum::sim {

static inline float npf_clamp(float v, float a, float b) { return v < a ? a : v > b ? b : v; }
static inline float npf_wrap(float a) { while (a > 3.14159265f) a -= 6.28318531f; while (a < -3.14159265f) a += 6.28318531f; return a; }

// Hydrodynamics, in the only terms that matter at this scale: a hull goes where she points
// far more easily than sideways. Longitudinal drag sets her top speed for a given thrust;
// the (much larger) lateral drag is what makes her carve a turn instead of sliding through
// it, and is the whole of "a ship is not a hovercraft".
#define NP_DRAG_FWD   0.42f     // per second, per unit of speed (quadratic term below)
#define NP_DRAG_LAT   3.40f     // the underwater body resisting sideslip
#define NP_DRAG_YAW   2.10f     // and resisting rotation
// Damage (0.22.17, P1.3). A 1000-tonne hull shrugs off a ball; a 90-tonne fusta does not, so
// every blow is scaled by her displacement.
#define NP_DMG_PER_HIT  0.070f  // hull damage from one ball on a 500-tonne hull: fifteen between wind and water hole her through
#define NP_SHOT_DAMAGE 0.028f  // projectile balance; direct damage/ram/restored damage retain their existing units
#define NP_FLOOD_RATE   0.012f  // of her volume a second, at hull damage 1
#define NP_SINK_AT      1.00f   // flooding at which she goes under
// 0.22.28 ("make it hard to destroy masts - multiple hits needed"). This was 0.30 with a 1.30
// multiplier on every hit aloft, so one ball put 0.091 into the rig and a mast went by the
// board at the *fourth* - a single broadside could dismast her. A lower mast is a metre of
// solid pine in a step: she loses her canvas, her yards and her running rigging long before
// the stick itself comes down, and it takes repeated shot in the same place to do it.
// 0.52 against a 0.85 multiplier is nine hits aloft to the first mast, and the sails are in
// ribbons from the fourth (shipyard.cc tears them at rig 0.18 and 0.42).
#define NP_MAST_AT      0.52f   // rig damage that carries a mast away (each threshold, once)
// Fire (0.22.19, todo 152). A ball on the gun deck lands among loose powder, slow match and
// dry timber, and sometimes it takes. Once alight a fire feeds on itself: it grows with what
// is already burning, it eats the rig faster than anything else aboard, it opens her seams,
// and if it gets below it finds the magazine. The numbers are chosen so that a fire left
// alone takes a ship in a minute or two of battle time - long enough to watch, short enough
// to be the emergency it was.
#define NP_FIRE_CHANCE  0.16f   // of a hit on the gun deck starting one (scaled by the blow)
#define NP_FIRE_GROW    0.020f  // per second, times (0.35 + fire): it accelerates
#define NP_FIRE_RIG     0.12f   // what it does to her rig, per unit of fire per second
#define NP_FIRE_HULL    0.045f   // ... and to her timbers
#define NP_BLOW_AT      0.85f   // past this the magazine may go, per second:
#define NP_BLOW_RATE    0.10f
// The wreck remains visible while settling by the head; gameplay loss still starts at flooding.
#define NP_ROUNDS_PER_GUN 26.f  // 0.22.22: broadsides a piece can fire before her lockers are dry
#define NP_CREW_PER_HIT 0.55f   // 0.22.22 (todo 178): of her complement, per unit of gun-deck damage
#define NP_SINK_SECS    32.0f
#define NP_SINK_PITCH   0.42f   // radians by the head at the end
#define NP_SINK_DROP    1.25f   // hull lengths: the rig must pass below the surface too
// Collisions and the ground (0.22.20, issue16): what a blow of timber against timber or
// against the bottom costs. NP_RAM_DMG is hull damage per unit of closing speed above the
// threshold - a fusta at 4 units/s head-on into a hull takes ~0.5, half a sinking.
#define NP_RAM_MIN_VN   0.8f    // closing speed below which a contact is a nudge, not a blow
#define NP_RAM_DMG      0.16f
#define NP_GROUND_DMG   0.03f   // per second hard aground, scaled by how far up the shelf
#define NP_STRAND_SECS  4.0f    // hard aground this long and she is stuck fast
#define NP_HEEL_WIND    0.075f  // 0.23.51: steady heel (rad) per unit wind strength, beam on, all plain sail, a ~300 t hull
#define NP_HEEL_TURN    0.035f  // 0.23.51: outward heel (rad) in the hardest turn at full way
#define NP_LEEWAY_K     0.22f   // 0.22.27: leeway acceleration per unit wind strength, beam on, all plain sail, no way on

// A fire is the one thing in this model that is not deterministic in the hit, so it needs a
// stream of its own - kept here rather than taken from the game's, so that stepping the
// physics never perturbs the simulation's sequence.
static inline float npf_rand(unsigned *s) { *s = *s * 1664525u + 1013904223u; return (float)((*s >> 8) & 0xFFFFFF) / 16777216.f; }
// Air resistance on round shot (0.22.19, issue15). 3 * rho_air * Cd / (8 * rho_iron) with
// rho_air 1.225, Cd 0.47 for a sphere and rho_iron 7850: the deceleration is this times
// v^2 / r, and because the scene's scale cancels between the square of the speed and the
// radius it is the same number in scene units as in SI. A 32-pounder's ball (r 0.074 m) at
// 450 m/s loses about 77 m/s^2, which is round shot to the life.
#define NP_DRAG_K       2.75e-5f
#define NP_THRUST_K   1.60f     // how hard she is driven towards the commanded speed
#define NP_RESTITUTION 0.18f    // oak on oak: mostly a thud, a little bounce
#define NP_FRICTION    0.35f    // tangential loss in a contact (rigging fouling, planks scraping)
// 0.22.33 (todo 16/18, P2 wreck/mast/debris constraints, P3 towing/boarding)
#define NP_DEBRIS_MAX   384     // flotsam pieces in the water at once (oldest replaced)
#define NP_CUTAWAY_SECS 22.f    // a mast over the side drags at her shrouds this long before the crew cut it away
#define NP_GRAPPLE_K    3.2f    // how hard grappled hulls are hauled together and their way matched, per second
#define NP_MELEE_RATE   0.055f  // boarding: share of the enemy's men put out of action per second, per unit of advantage
#define NP_STRIKE_AT    0.18f   // a ship with fewer than this share of her people left strikes
#define NP_SLOP        0.004f   // penetration left unresolved, so resting contacts do not jitter
#define NP_CORRECT     0.55f    // share of the remaining penetration pushed out per step

typedef struct shot_t { float x, y, z, vx, vy, vz; float r, dx_, dz_; int owner, used; } shot_t;   // r = ball radius, (dx_,dz_) = its constant sideways drift (0.22.19)

// 0.22.33: flotsam (todo 16) - a spar, a plank or a cask on the water, drifting downwind,
// riding the swell and shouldered aside by hulls. A spar from a felled mast is *tethered*: its
// shrouds still hold it to her side, so it drags there like a sea anchor and slews her round
// until the crew cut it away (P2 "mast / debris constraints").
typedef struct debris_t {
    float x, z, y, h, vx, vz, yr, len, life, age;
    int   kind, used;                  // NPHYS_DEBRIS_SPAR / PLANK / CASK
    int   tether; float tlx, tlz, trest;   // body it hangs from (-1 free), the rail point in her frame, the shroud length
} debris_t;
// 0.22.33 (P3 "towing / boarding constraints"): a grapple holds two hulls board-and-board with
// their way matched; a tow is a hawser - slack until it is taut, then it carries the prize.
typedef struct joint_t { int a, b, kind, used; float rest; } joint_t;

typedef struct body_t {
    float heave, pitch, roll;      // from the surface under the hull (item 7)
    float roll_k, roll_kv;         // the recoil heel and its rate: a damped spring about the buoyancy roll (0.22.12)
    float x, z, h;                 // the fixed-step state
    float px, pz, ph;              // the step before it (nphys_pose interpolates between them)
    float vx, vz, yr;              // velocity and yaw rate
    float len, beam, draft;
    float inv_m, inv_i;            // a static hull would be 0; every ship here has mass
    float cmd_v, cmd_h, cmd_turn;  // what the helm asked for
    float heel;                    // smoothed |yaw rate| x speed: how hard she is leaning
    float lean;                    // 0.23.51: the steady heel (radians, same sign as roll) - wind on her canvas, outward in a turn
    float d_hull, d_rig, d_guns, d_flood;   // 0.22.17: the damage model (naval_physics.h)
    float d_guns_bank[2];                   // port, starboard
    float flood_side;                       // signed accumulation of waterline damage by side
    float d_fire;                           // 0.22.19 (todo 152): how far she is alight
    float incoming_fire;                    // recent effective projectile hits, decays after six seconds
    float sink_t, sink_pitch, sink_drop, sink_roll;
    float ground_roll, ground_pitch, ground_lift;
    float crew01 = 1.f, ammo01 = 1.f;       // 0.22.22 (todo 178): her people and her powder, as fractions left
    int   blew_up;                          // ... and whether the magazine went
    int   sunk, masts_down;
    int   used, aground, stranded; float strand_t;
    int   struck;                  // 0.22.33: she has struck her colours (boarded and carried) - no helm, no guns, a prize
    float canvas01 = 1.f;          // 0.22.27: how much sail she is carrying - 1 all plain sail, 0 under bare poles. Leeway and windage follow it.
} body_t;

class NavalPhysics {
public:
    void set_gravity(float g) { g_gravity_ = g; }   // 0.22.38: units per second squared in the caller's units
    void reset() { n_ = 0; clock_.reset(); contacts_ = 0; coast_on_ = 0; nshot_ = 0; nev_ = 0; wrecks_ = 0;
        depth_ = nullptr; depth_user_ = nullptr;
        for (int i = 0; i < NP_DEBRIS_MAX; ++i) db_[i].used = 0; njoint_ = 0; db_next_ = 0; }
    void set_surface(nphys_surface_fn fn, void *user) { surf_ = fn; surf_user_ = user; }
    // 0.22.27: the tactical world's wind. The hulls needed it for leeway - until now the wind
    // set a ship's *speed* (staged_scene's wind_factor) but never pushed her, so a ship hove
    // to, in irons or under bare poles held her position as if she were pinned to the sea.
    void set_wind(float dx, float dz, float str) { wdx_ = dx; wdz_ = dz; wstr_ = str; wind_on_ = 1; }
    void impulse(int id, float px, float pz, float jx, float jz) {
        if (!valid(id) || b_[id].stranded) return;
        body_t &b = b_[id];
        b.vx += jx * b.inv_m; b.vz += jz * b.inv_m;
        float rx = px - b.x, rz = pz - b.z;
        b.yr += (rx * jz - rz * jx) * b.inv_i;          // the lever arm: an impulse off the centre turns her
    }
    // 0.22.33: debris, joints, boarding
    int  grapple(int a, int b);
    int  tow(int a, int b, float len);
    void release(int a, int b);
    int  joints() const { int k = 0; for (int i = 0; i < njoint_; ++i) k += jt_[i].used; return k; }
    int  debris_list(float *out, int max) const;   // x, y, z, heading, length, kind per piece
    void debris_test(int id) { debris_burst(id, 6, 5, 1, 1.5f); }   // 0.22.34: a scatter for the review line
    int  debris_count() const { int k = 0; for (int i = 0; i < NP_DEBRIS_MAX; ++i) k += db_[i].used; return k; }
    int  tethered() const { int k = 0; for (int i = 0; i < NP_DEBRIS_MAX; ++i) k += db_[i].used && db_[i].tether >= 0; return k; }
    int  struck(int id) const { return valid(id) && b_[id].struck; }
    int   gone(int id) const { return valid(id) && part_gone(b_[id]); }
    float sink01(int id) const { return valid(id) && b_[id].sunk && !b_[id].stranded ? npf_clamp(b_[id].sink_t / NP_SINK_SECS, 0.f, 1.f) : 0.f; }
    void kick_roll(int id, float rad) {
        if (valid(id) && !b_[id].stranded)
            b_[id].roll_kv += rad * 2.6f * npf_clamp(sqrtf(b_[id].inv_m * 300.f), 0.25f, 1.f);
    }
    void fire(int owner, float x, float y, float z, float dx, float dy, float dz, float speed,
              float radius, float drift) {
        if (nshot_ >= NPHYS_MAX_SHOTS) return;
        float l = sqrtf(dx * dx + dy * dy + dz * dz); if (l < 1e-6f) return;
        shot_t &s = sh_[nshot_++];
        s.x = x; s.y = y; s.z = z; s.vx = dx / l * speed; s.vy = dy / l * speed; s.vz = dz / l * speed;
        s.r = radius > 1e-4f ? radius : 0.03f;
        // the drift is across the line of flight, in the horizontal plane
        float hx = dx / l, hz = dz / l, hl = sqrtf(hx * hx + hz * hz);
        if (hl > 1e-6f) { s.dx_ = -hz / hl * drift; s.dz_ = hx / hl * drift; } else { s.dx_ = s.dz_ = 0.f; }
        s.owner = owner; s.used = 1;
    }
    void attitude(int id, float *heave, float *pitch, float *roll) const {
        if (!valid(id)) { *heave = *pitch = *roll = 0.f; return; }
        const body_t &b = b_[id];
        if (b.stranded) {
            *heave = b.ground_lift; *pitch = b.ground_pitch; *roll = b.ground_roll;
            return;
        }
        float settling = b.draft * 0.85f * npf_clamp(b.d_flood, 0.f, 1.f);
        *heave = b.heave + b.ground_lift + b.sink_drop - settling;
        *pitch = b.pitch + b.ground_pitch + b.sink_pitch;
        *roll  = b.roll + b.roll_k + b.ground_roll + b.sink_roll + b.lean
               + npf_clamp(b.flood_side * 10.f, -1.f, 1.f) * npf_clamp(b.d_flood, 0.f, 1.f) * 0.45f;
    }
    int poll_events(nphys_event_t *out, int max) {
        int n = nev_ < max ? nev_ : max;
        for (int i = 0; i < n; ++i) out[i] = ev_[i];
        nev_ = 0;
        return n;
    }
    int shots() const { return nshot_; }
    int wrecks() const { return wrecks_; }
    void damage_get(int id, nphys_damage_t *o) const {
        if (!o) return;
        if (!valid(id)) { *o = nphys_damage_t{}; return; }
        const body_t &b = b_[id];
        o->hull = b.d_hull; o->rig = b.d_rig; o->guns = b.d_guns; o->flood = b.d_flood;
        o->guns_bank[0] = b.d_guns_bank[0]; o->guns_bank[1] = b.d_guns_bank[1];
        o->flood_side = b.flood_side;
        o->fire = b.d_fire; o->blew_up = b.blew_up;
        o->crew = b.crew01; o->ammo = b.ammo01;
        o->sunk = b.sunk; o->stranded = b.stranded; o->masts_down = b.masts_down;
    }
    float speed_factor(int id) const {
        if (!valid(id)) return 1.f;
        const body_t &b = b_[id];
        if (b.sunk) return 0.f;
        // 0.22.19 (todo 152): a ship fighting a fire is not sailing. Her people are at the
        // buckets, not the braces, and what is burning is her canvas.
        // 0.22.22 (todo 178): and she needs hands to make sail. Below half her complement she
        // cannot work her canvas properly, which costs her up to a third of her way.
        return npf_clamp((1.f - 0.65f * b.d_rig) * (1.f - 0.55f * b.d_flood) * (1.f - 0.45f * b.d_fire)
                       * (0.65f + 0.35f * npf_clamp(b.crew01 / 0.5f, 0.f, 1.f)), 0.f, 1.f);
    }
    void damage_restore(int id, const nphys_damage_t *d) {
        if (!valid(id) || !d) return;
        body_t &b = b_[id];
        b.d_hull = npf_clamp(d->hull, 0.f, 1.f);
        b.d_rig = npf_clamp(d->rig, 0.f, 1.f);
        b.d_guns = npf_clamp(d->guns, 0.f, 1.f);
        b.d_guns_bank[0] = npf_clamp(d->guns_bank[0], 0.f, 1.f);
        b.d_guns_bank[1] = npf_clamp(d->guns_bank[1], 0.f, 1.f);
        if (b.d_guns > 0.f && b.d_guns_bank[0] == 0.f && b.d_guns_bank[1] == 0.f)
            b.d_guns_bank[0] = b.d_guns_bank[1] = b.d_guns;
        b.d_flood = npf_clamp(d->flood, 0.f, 1.f);
        b.flood_side = npf_clamp(d->flood_side, -1.f, 1.f);
        b.masts_down = (int)(b.d_rig / NP_MAST_AT);
    }
    int sunk(int id) const { return valid(id) && b_[id].sunk; }
    void man(int id, float c, float a) { if (valid(id)) { b_[id].crew01 = npf_clamp(c, 0.f, 1.f); b_[id].ammo01 = npf_clamp(a, 0.f, 1.f); } }
    // A broadside she can actually serve: her lockers limit the rounds and her people the
    // pieces. Each gun fired takes a round out of a nominal NP_ROUNDS_PER_GUN per piece.
    int spend_ammo(int id, int guns) {
        if (!valid(id) || guns <= 0) return 0;
        body_t &b = b_[id];
        if (b.struck) return 0;                   // 0.22.33: a prize fires no guns
        int manned = (int)(guns * npf_clamp(b.crew01 * 1.25f, 0.f, 1.f) + 0.5f);
        if (manned <= 0) return 0;
        float need = (float)manned / ((float)guns * NP_ROUNDS_PER_GUN);
        if (b.ammo01 <= 0.f) return 0;
        if (need > b.ammo01) { manned = (int)(manned * (b.ammo01 / need)); b.ammo01 = 0.f; }
        else b.ammo01 -= need;
        return manned < 0 ? 0 : manned;
    }
    int spend_rounds(int id, int requested, int guns) {
        if (!valid(id) || requested <= 0 || guns <= 0) return 0;
        body_t &b = b_[id];
        if (b.struck || b.sunk) return 0;
        int manned = (int)(requested * npf_clamp(b.crew01 * 1.25f, 0.f, 1.f));
        int available = (int)(b.ammo01 * guns * NP_ROUNDS_PER_GUN + 1e-4f);
        int rounds = manned < available ? manned : available;
        b.ammo01 = npf_clamp(b.ammo01 - (float)rounds / (guns * NP_ROUNDS_PER_GUN), 0.f, 1.f);
        return rounds;
    }
    void damage_add_pub(int id, int where, float amount) { damage_add(id, where, amount); }
    int shot_list(float *xyzr, int max) const { int n = 0; for (int i = 0; i < nshot_ && n < max; ++i) { xyzr[n*4] = sh_[i].x; xyzr[n*4+1] = sh_[i].y; xyzr[n*4+2] = sh_[i].z; xyzr[n*4+3] = sh_[i].r; n++; } return n; }
    int  add(float x, float z, float h, float len, float beam, float draft, float tonnes);
    void drive(int id, float v, float h, float turn) {
        if (!valid(id)) return;
        b_[id].cmd_v = v; b_[id].cmd_h = h; b_[id].cmd_turn = turn > 0.f ? turn : 0.3f;
    }
    void set_coast(float ax, float az, float nx, float nz, float amp, float freq, float slope, int on) {
        cax_ = ax; caz_ = az; cnx_ = nx; cnz_ = nz; camp_ = amp; cfreq_ = freq; cslope_ = slope; coast_on_ = on;
    }
    void set_depth(nphys_depth_fn fn, void *user) {
        depth_ = fn; depth_user_ = user;
    }
    void advance(float dt);
    void pose(int id, float *x, float *z, float *h) const;
    void velocity(int id, float *vx, float *vz, float *yr) const {
        if (!valid(id)) { *vx = *vz = *yr = 0; return; }
        *vx = b_[id].vx; *vz = b_[id].vz; *yr = b_[id].yr;
    }
    float speed(int id) const {
        if (!valid(id)) return 0.f;
        const body_t &b = b_[id];
        return b.vx * cosf(b.h) + b.vz * (-sinf(b.h));
    }
    float heel(int id) const { return valid(id) ? b_[id].heel : 0.f; }
    int   aground(int id) const { return valid(id) ? b_[id].aground : 0; }
    void  set_canvas(int id, float c01) { if (valid(id)) b_[id].canvas01 = npf_clamp(c01, 0.f, 1.f); }
    // 0.22.27 ("retract sails if it moves into shoreline"). How hard she is standing into the
    // putty: the water she will be in `secs` ahead on her present course and way, measured
    // against her draft. 0 is plenty of water under her, 1 is her keel already in it.
    // `aground` is no use for this - by then she is on the bottom; a master shortens sail when
    // he sees the water shoaling, not when he feels it.
    float shoal_ahead(int id, float secs) const {
        if (!valid(id) || (!coast_on_ && !depth_)) return 0.f;
        const body_t &b = b_[id];
        if (b.sunk) return 0.f;
        float c = cosf(b.h), s = -sinf(b.h);
        float vf = b.vx * c + b.vz * s;
        float reach = npf_clamp(fabsf(vf), 0.25f, 12.f) * secs;   // where her way takes her, with a floor so a drifting ship still looks
        float worst = 0.f;
        for (int k = 1; k <= 4; ++k) {                            // four probes along the track
            float t = reach * (float)k / 4.f;
            float d = coast_depth(b.x + c * t, b.z + s * t);
            float need = b.draft * 1.6f;                          // she wants half as much again under her as she draws
            if (d >= need) continue;
            float how = (need - d) / npf_clamp(need, 1e-3f, 1e9f);
            float nearer = 1.f - 0.4f * ((float)k - 1.f) / 3.f;   // the next cable matters more than the fourth
            { float v = npf_clamp(how, 0.f, 1.f) * nearer; if (v > worst) worst = v; }
        }
        return worst;
    }
    void  teleport(int id, float x, float z, float h) {
        if (!valid(id)) return;
        body_t &b = b_[id];
        b.x = b.px = x; b.z = b.pz = z; b.h = b.ph = h; b.vx = b.vz = b.yr = 0.f;
    }
    int   steps_last() const { return clock_.steps_last(); }
    int   contacts_last() const { return contacts_; }
    float alpha() const { return clock_.alpha(); }
    int   count() const { return n_; }

private:
    int  valid(int id) const { return id >= 0 && id < n_ && b_[id].used; }
    void step();
    void integrate(body_t &b);
    void collide_ships();
    void collide_coast();
    void buoyancy();
    void shots_step();
    void damage_add(int id, int where, float amount, int bank = -1); // -1 when side is unknown
    void damage_step(body_t &b, int id, float dt);
    int  wrecks_ = 0;
    float g_gravity_ = 9.81f / 2.47f;
    // 0.22.33
    debris_t db_[NP_DEBRIS_MAX] = {}; int db_next_ = 0; unsigned db_seed_ = 0x9E3779B9u;
    joint_t  jt_[64] = {}; int njoint_ = 0;
    void debris_spawn(int kind, float x, float z, float h, float len, float vx, float vz, int tether, float tlx, float tlz, float life);
    void debris_burst(int id, int planks, int casks, int spars, float speed);
    void debris_step();
    void joints_step();
    void boarding_step();
    static int part_gone(const body_t &b) { return b.sunk && !b.stranded && b.sink_t > NP_SINK_SECS; }
    void event(int kind, int body, int owner, float x, float y, float z, float speed, float energy = 0.f) {
        if (nev_ >= NPHYS_MAX_EVENTS) return;
        ev_[nev_++] = nphys_event_t{ kind, body, owner, x, y, z, speed, energy };
    }
    // the compound hull: three discs down the keel, at these fractions of the length from the
    // centre, each of radius `beam * 0.5` shrunk a little at the ends where the hull narrows
    static void part(const body_t &b, int k, float *px, float *pz, float *pr) {
        static const float at[NPHYS_PARTS] = { 0.30f, 0.f, -0.30f };
        static const float rs[NPHYS_PARTS] = { 0.62f, 1.00f, 0.78f };
        float c = cosf(b.h), s = -sinf(b.h), d = at[k] * b.len;
        *px = b.x + c * d; *pz = b.z + s * d; *pr = b.beam * 0.5f * rs[k];
    }
    static void impact_side(body_t &b, float x, float z, float amount) {
        float side = (x - b.x) * sinf(b.h) + (z - b.z) * cosf(b.h);
        float weight = npf_clamp(side / (b.beam * 0.25f + 1e-4f), -1.f, 1.f);
        b.flood_side = npf_clamp(b.flood_side + weight * amount, -1.f, 1.f);
    }
    float coast_depth(float x, float z) const {   // water depth at a point; negative inland
        if (depth_) return depth_(x, z, depth_user_);
        if (!coast_on_) return 1e6f;
        float dx = x - cax_, dz = z - caz_;
        float v = dx * cnx_ + dz * cnz_, u = -dx * cnz_ + dz * cnx_;
        float w = camp_ * (sinf(u * cfreq_) + 0.5f * sinf(u * cfreq_ * 2.3f + 1.7f) + 0.25f * sinf(u * cfreq_ * 5.1f + 0.4f));
        return -(v - w) * cslope_;
    }

    body_t b_[NPHYS_MAX_BODIES]; int n_ = 0;
    shot_t sh_[NPHYS_MAX_SHOTS]; int nshot_ = 0;
    unsigned fire_seed_ = 0x9E3779B9u;   // 0.22.19 (todo 152): the fire's own stream
    nphys_event_t ev_[NPHYS_MAX_EVENTS]; int nev_ = 0;
    nphys_surface_fn surf_ = 0; void *surf_user_ = 0;
    nphys_depth_fn depth_ = nullptr; void *depth_user_ = nullptr;
    mare::physics::FixedStep clock_{ NPHYS_STEP, NPHYS_MAX_STEPS }; int contacts_ = 0;   // 0.23.7 (411)
    float cax_ = 0, caz_ = 0, cnx_ = 0, cnz_ = -1, camp_ = 0, cfreq_ = 0.01f, cslope_ = 0.15f; int coast_on_ = 0;
    float wdx_ = 1, wdz_ = 0, wstr_ = 0; int wind_on_ = 0;   // 0.22.27: the wind, for leeway and the shoal look-ahead
};

NavalPhysics &physics();

}  // namespace mare_liberum::sim

#endif

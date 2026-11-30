// mare::physics - planar rigid bodies (0.23.7, todo 411 / scope item 11).
//
// The generic half of what used to live only in the game's sim/naval_physics.cc: the contact
// solver between two discs carried by two rigid bodies in the plane, and the fixed-step clock
// with interpolation. Nothing here knows about ships, water, wind or damage - the game keeps
// its hull-as-discs layout, broadphase, buoyancy, sailing and damage rules, and calls these.
//
// Bodies are referenced, not owned: a caller's own state struct (whatever else it carries)
// exposes its position, velocity and yaw rate through a BodyRef, so adopting the solver needs no
// change of data layout. The arithmetic is the game's original, in the original order, so a
// simulation moved onto it steps bit-for-bit as before (sim_test / physics_test gate this).
#ifndef MARE_PHYSICS_RIGID2D_HH
#define MARE_PHYSICS_RIGID2D_HH

namespace mare::physics {

// a rigid body in the x-z plane, by reference: position, linear velocity, yaw rate (radians/s,
// positive turning +x towards +z), inverse mass and inverse moment of inertia (0 = immovable)
struct BodyRef {
    float *x, *z, *vx, *vz, *yr;
    float inv_m, inv_i;
};

struct ContactParams {
    float restitution = 0.18f;   // normal bounce
    float friction    = 0.35f;   // Coulomb coefficient against the normal impulse
    float slop        = 0.004f;  // penetration left unresolved, so resting contacts do not jitter
    float correct     = 0.55f;   // share of the remaining penetration pushed out per call
};

struct ContactResult {
    int   touched = 0;           // the discs overlap (positions were corrected)
    int   impulse = 0;           // ... and were closing, so an impulse was applied
    float closing = 0.f;         // closing speed at the contact (>0 when impulse)
    float jn = 0.f, jt = 0.f;    // normal and tangential impulse applied
    float x = 0.f, z = 0.f;     // contact point, in world coordinates
    float nx = 0.f, nz = 0.f;   // unit normal from A to B
};

// called once a closing contact has had its normal impulse and before friction is applied -
// where a caller turns the blow into consequences (damage, sound, debris that inherits the
// body's velocity at that instant)
typedef void (*ContactHook)(void *user, const ContactResult &r);

// Disc (ax, az, ar) of body A against disc (bx, bz, br) of body B. Pushes the bodies apart by
// inverse mass, then - if the contact point is closing - applies a normal impulse with
// restitution, the yaw its lever arm implies, and Coulomb-capped friction. Returns touched.
int resolve_disc_contact(BodyRef A, float ax, float az, float ar,
                         BodyRef B, float bx, float bz, float br,
                         const ContactParams &p, ContactResult *out,
                         ContactHook on_impulse = nullptr, void *user = nullptr);

// 0.23.9 (todo 411, the rest): a disc touching sloping ground - a shore, a shoal, a beach.
// `over` is how far the disc is out of its depth (required depth minus the depth there), (nx, nz)
// the unit ground normal pointing UP-slope (toward the land), `slope` depth per unit distance.
// The body is pushed back down-slope, its way into the ground is killed, and the ground drags on
// that point - which, off the centre, is a yaw: what slews a ship broadside when she takes the
// ground. What being aground MEANS (damage, stranding) is the caller's.
struct GroundParams {
    float push    = 0.35f;   // share of the over-depth (as distance) pushed out per call
    float drag    = 2.2f;    // ground friction on the touching point, per second
    float yaw_k   = 0.5f;    // how much of the off-centre drag becomes a turn
    float yaw_damp = 0.92f;  // the ground also holds her against swinging
};
void resolve_ground_contact(BodyRef b, float px, float pz, float over, float nx, float nz,
                            float slope, float dt, const GroundParams &p = GroundParams());

// The fixed-step clock: feed it frame time, it says how many whole steps to run (never more than
// `max_steps`; a longer stall drops the backlog instead of spiralling), and how far between the
// last two steps the frame lies, for interpolating what is drawn.
class FixedStep {
public:
    FixedStep(float step, int max_steps) : step_(step), max_(max_steps) {}
    template <class F> int advance(float dt, F &&do_step) {
        steps_ = 0;
        if (dt <= 0.f) return 0;
        acc_ += dt;
        while (acc_ >= step_ && steps_ < max_) { do_step(); acc_ -= step_; steps_++; }
        if (acc_ > step_ * max_) acc_ = 0.f;
        return steps_;
    }
    float alpha() const { float a = acc_ / step_; return a < 0.f ? 0.f : a > 1.f ? 1.f : a; }
    int   steps_last() const { return steps_; }
    void  reset() { acc_ = 0.f; steps_ = 0; }
    float step() const { return step_; }
private:
    float step_; int max_;
    float acc_ = 0.f; int steps_ = 0;
};

}  // namespace mare::physics

#endif

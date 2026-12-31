#pragma once
// The walker's world: its geometry, doors, curtains and colliders, and the walk the compiled law steps. Walk / Collide
// owns one; the shell's mirror of its state wire is a copy.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

struct ToolTableObject;

namespace studio {
using Vec = std::array<double, 3>;
using Mat = std::array<float, 16>;  // OpenGL column order
using Point2 = std::array<double, 2>;


inline Vec operator+(const Vec& a, const Vec& b) { return {a[0]+b[0], a[1]+b[1], a[2]+b[2]}; }
inline Vec operator-(const Vec& a, const Vec& b) { return {a[0]-b[0], a[1]-b[1], a[2]-b[2]}; }
inline Vec operator*(const Vec& v, double k) { return {v[0]*k, v[1]*k, v[2]*k}; }
inline double dot(const Vec& a, const Vec& b) { return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; }
inline Vec cross(const Vec& a, const Vec& b) {
    return {a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0]};
}
Vec unit(const Vec& v);
Vec direction(const Mat& matrix, const Vec& v);
Vec point(const Mat& matrix, const Vec& v);
Mat multiply(const Mat& a, const Mat& b);
Mat rigid(const Vec& axis, double radians, const Vec& from, const Vec& to);
inline constexpr Mat identity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};



struct Support {
    Vec origin, u, v;
    int pose{};
    bool contains(double x, double z) const;
};

// A space a machine has claimed (house/confine_claim.h). While it holds contact there, who is inside stands on its ground
// and on nothing else: the machine solves the contact and sends it, and the walker only obeys.
struct Confine {
    int machine{};
    bool contact{}, solved{};
    Vec low{}, high{};
    Point2 foot{}, slope{}, belt{};     // where the contact was solved, how the ground leans there and how it runs
    double height{};
    std::array<double,4> free{};        // how far from that place to a face too high to step on: +x, -x, +z, -z
    // How far the walker has gone over this ground, and how far they had when it was solved, a pass or more ago: it may carry
    // them as they go, so where they are does not tell how old the answer is.
    Point2 gone{}, solved_gone{};
    Point2 since() const { return {gone[0]-solved_gone[0], gone[1]-solved_gone[1]}; }
    double here() const {
        const auto by=since();
        return height + slope[0]*std::clamp(by[0],-.1,.1) + slope[1]*std::clamp(by[1],-.1,.1);
    }
    // The room left that way, along +x, -x, +z and -z as `free` has it.
    double room(std::size_t way) const {
        const auto by=since()[way/2];
        return free[way]-(way%2 ? -by : by);
    }
    bool holds(const Vec& at) const {
        return contact && at[0]>=low[0] && at[0]<=high[0] && at[1]>=low[1] && at[1]<=high[1] && at[2]>=low[2] && at[2]<=high[2];
    }
};

struct Door {
    std::string name;
    Vec threshold, axis, hinge;
    double width{}, initial{}, open{}, value{}, target{};
    bool locked{};
    int pose{}, panels{};
    Vec right{}, up{}, normal{};
    double cabinet_height{};
    bool paper_service{};
    std::vector<std::vector<Point2>> track;
    void update(double dt, std::vector<Mat>& poses);
    std::optional<double> cabinet_hit(const Vec& eye, const Vec& ray, const Mat& matrix) const;
};

struct Curtain {
    Vec pull;
    int open_frame{}, close_frame{};
    double fps{}, frame{};
    bool target_open{};
    // A dial-driven track (the studio divider): its owner names the dimmers
    // that drive it, `amounts` is each opening frame's baked fold amount, and
    // `dial_frame` the baked frame nearest the dial's level.
    std::string dial_owner;
    std::vector<double> amounts;
    double level{};
    std::optional<int> dial_frame;
    void set_level(double value);
    std::optional<std::size_t> socket;
    std::vector<double> configuration, rails, positions;
    std::vector<std::uint32_t> faces;
    std::size_t nodes_per_leaf{};
    std::uint64_t live_revision{};
    int sample() const;
    void step(double dt);
};

struct Collider {
    enum Side { none, west, east, south, north };
    int pose{};
    bool surface{};
    bool walk_support = true;
    double radius_scale = 1;
    Vec center, radius, minimum, maximum;
    std::array<Vec, 3> axes;
    void update(const Mat& matrix);
    std::optional<double> ray_hit(const Mat& matrix,const Vec& eye,const Vec& heading,double reach) const;
};

enum class WalkOperation : std::int64_t { reset = 1, look, use, doors, walk, stop, place, open_door, spawn, dial, fire };
enum class WalkStance { standing, bend, crouch };
struct WalkCommand {
    WalkOperation operation;
    std::array<double, 4> parameters{};
};
struct PlayerCommand { std::uint32_t routed{}, reserved{}; WalkCommand command{}; };   // one the player's walker applied
struct WalkOrder { std::int64_t ticket{}; WalkCommand command{}; };
struct WalkReceipt { std::int64_t ticket{}, result{}; };
// Exact actuator observation for an independently controlled actor, sampled after its accepted command.
struct ActorWalkObservation {
    WalkReceipt receipt{};
    std::int64_t room{-1};
    std::array<double,3> eye{};
    double yaw{},pitch{},eye_level{},sensitivity{},move_speed{};
};

struct WalkActor {
    Vec position{};
    double yaw{}, pitch{};
    static constexpr double eye_height = 1.65;
    double eye_level = eye_height, lean_distance{};
    double height() const { return eye_level; }
    Point2 velocity{};
    double vertical_velocity{};
    bool grounded = true;
    std::vector<Collider::Side> contacts;
};

// The walker's world as data: what Walk / Collide owns and what it sends on its state wire. Copyable, so a reader
// keeps its own mirror.
struct WalkState : WalkActor {
    Vec minimum, maximum, spawn, start_direction;
    double move_speed{}, run_multiplier{}, jump_speed{}, sensitivity{};
    static constexpr double radius = .25;
    // The same rise accepted by the vertical law's stair contact adapter.
    static constexpr double step_height = .202;
    static bool step_support(const Collider& b,double foot) {
        return b.walk_support && b.maximum[1]>foot+1e-5 && b.maximum[1]<=foot+step_height;
    }
    static bool overlaps(const Collider& b,double x,double z) {
        const double pad=radius*b.radius_scale;
        return x>b.minimum[0]-pad && x<b.maximum[0]+pad && z>b.minimum[2]-pad && z<b.maximum[2]+pad;
    }
    static constexpr double bend_eye_height = 1.36, crouch_eye_height = 1.03;
    std::vector<Mat> poses;
    std::vector<Door> doors;
    std::vector<Curtain> curtains;
    std::vector<Collider> colliders;
    std::vector<double> geometry_override;
    std::uint64_t geometry_override_revision{};
    // Counts the doors' and curtains' moves, so a reader sees that they moved without being told by the mover.
    std::uint64_t motion_revision{};
    std::vector<Support> surfaces;
    std::vector<Confine> confines;   // the machines' claims; they arrive on wires and are not saved
    const Confine* confine_at(const Vec& at) const {
        for (const auto& c : confines) if (c.holds(at)) return &c;
        return nullptr;
    }
    Confine* confine_at(const Vec& at) { return const_cast<Confine*>(std::as_const(*this).confine_at(at)); }
    std::map<std::string, std::size_t> physics_in, physics_out;
    std::vector<double> inputs, outputs;
    // The weather vane's cross and arrow: one pose turned about the mast from the heading they were built at.
    int vane_pose{};
    Vec vane_pivot{};
    double vane_built_heading{}, vane_heading{};
    // The compiled vertical law runs as its own CPU law row in the walker's table, on the table object's fields named
    // by physics_in (the law's inputs) and physics_out (its outputs). The walker's row sets physics_object on each of
    // its passes. A walk writes the law's inputs and raises "walk_physics_ask" (the law row's flow_if gate), then waits:
    // physics_pending is true until the walker's row, on its next pass of the table's loop (the same tick), calls
    // finish_vertical, which reads the answer and completes the step. No command is applied between the ask and the
    // answer. A table without those fields has no vertical step.
    const ToolTableObject* physics_object{};
    bool physics_pending{};
    // The walker standing at its spawn looking along its start direction, at rest: a reset's state (WalkWorld::reset),
    // and the state the house is built with.
    void stand_at_spawn() {
        position = spawn;
        eye_level = eye_height;
        lean_distance = 0.;
        yaw = std::atan2(start_direction[2], start_direction[0]);
        pitch = std::asin(start_direction[1] / std::sqrt(start_direction[0]*start_direction[0] +
                                                         start_direction[1]*start_direction[1] +
                                                         start_direction[2]*start_direction[2]));
        velocity = {};
        vertical_velocity = 0;
        grounded = true;
        contacts.assign(colliders.size(), Collider::none);
    }
};

struct WalkWorld : WalkState {
    WalkWorld() = default;
    // A walker of its own from a world's data, with its own copy of the physics law.
    explicit WalkWorld(const WalkState& state) : WalkState(state) {}
    void input(const char* name, double value);
    Vec heading() const;
    Vec eye() const;
    Vec heading(const WalkActor& actor) const;
    Vec eye(const WalkActor& actor) const;
    int apply(const WalkCommand& command);
    int apply(WalkActor& actor, const WalkCommand& command);
    // A control ray the other house machines did not handle, captured at the original press.
    const Door* use(const Vec& camera, const Vec& forward, double reach, int blocked_pose, const Door* expected=nullptr);
    // The doors and curtains move by the time the walker's tick is given.
    bool move_doors(double dt);
    bool turn_vane(double heading_deg);
    // A vertical step is waiting on the law row: nothing else may be applied until finish_vertical has read the answer.
    bool vertical_pending() const { return physics_pending; }
    void finish_vertical();
    // Drops a step awaiting its answer (a place, a reset or a pass limit).
    void cancel_vertical();

private:
    void horizontal(const Vec& previous, Vec& target);
    void vertical(double dt);
    void complete_vertical();
    void reset();
    void look(double x, double y);
    const Door* use();
    void walk(double dt, double forward, double strafe, bool sprint, bool jump,
              WalkStance stance = WalkStance::standing);
    WalkActor* current_owner_{};   // the actor swapped in by apply(actor, ...), null for the world's own walker
    WalkActor* pending_owner_{};   // the actor whose vertical step awaits the law
};

// The house's roof_weather record carries both use targets and landing eyes.
// Use the same E interaction on each side as the authored weather station.
struct WeatherLadder {
    Vec bottom{},top{},ground_eye{},roof_eye{};
    bool enabled() const { return roof_eye[1]>ground_eye[1]; }
    int nearby(const Vec& eye) const {
        if (!enabled()) return 0;
        for (int side:{1,-1}) {
            const auto& target=side>0?bottom:top;
            const auto& landing=side>0?ground_eye:roof_eye;
            if (std::abs(eye[1]-landing[1])<.9 &&
                std::hypot(eye[0]-target[0],eye[2]-target[2])<1.8) return side;
        }
        return 0;
    }
    int aimed(const Vec& eye,const Vec& ray,double reach) const {
        const int side=nearby(eye);
        if(!side)return 0;
        const auto delta=(side>0?bottom:top)-eye;
        const double distance=dot(delta,ray);
        const auto miss=delta-ray*distance;
        return distance>0. && distance<1.8 && distance<=reach+.08 && dot(miss,miss)<.34*.34?side:0;
    }
    bool use(WalkWorld& world,const Vec& eye,const Vec& ray,double reach) const {
        const int side=aimed(eye,ray,reach);
        if(!side||nearby(world.eye())!=side)return false;
        auto dest=side>0?roof_eye:ground_eye;
        dest[1]+=world.height()-WalkActor::eye_height;
        world.apply({WalkOperation::stop});
        world.apply({WalkOperation::place,{dest[0],dest[1],dest[2]}});
        world.vertical_velocity=0.;
        world.grounded=true;
        return true;
    }
};

} // namespace studio

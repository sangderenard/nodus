// The walker's world and its walk. The vertical step is the compiled law, run as its own law row on the walker's table fields.
#include "walk_world.h"
#include "pose_change.h"
#include "tool_api.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace studio {


Vec unit(const Vec& v) { return v * (1 / std::sqrt(dot(v, v))); }

Vec direction(const Mat& matrix, const Vec& v) {
    Vec result{};
    for (int i = 0; i < 3; ++i) result[i] = matrix[i]*v[0] + matrix[4+i]*v[1] + matrix[8+i]*v[2];
    return result;
}

Vec point(const Mat& matrix, const Vec& v) {
    return direction(matrix, v) + Vec{matrix[12], matrix[13], matrix[14]};
}

Mat multiply(const Mat& a, const Mat& b) {
    Mat product{};
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r)
            for (int i = 0; i < 4; ++i) product[4*c+r] += a[4*i+r]*b[4*c+i];
    return product;
}

Mat rigid(const Vec& axis, double radians, const Vec& from, const Vec& to) {
    const auto [x, y, z] = axis;
    const float c = float(std::cos(radians)), s = float(std::sin(radians)), k = 1-c;
    Mat matrix{float(c+x*x*k), float(y*x*k+z*s), float(z*x*k-y*s), 0,
               float(x*y*k-z*s), float(c+y*y*k), float(z*y*k+x*s), 0,
               float(x*z*k+y*s), float(y*z*k-x*s), float(c+z*z*k), 0, 0, 0, 0, 1};
    const Vec translation = to - direction(matrix, from);
    for (int i = 0; i < 3; ++i) matrix[12+i] = float(translation[i]);
    return matrix;
}

bool Support::contains(double x, double z) const {
    const Vec offset{x-origin[0], 0, z-origin[2]};
    for (const Vec& axis : {u, v}) {
        const double t = dot(offset, axis) / dot(axis, axis);
        if (!(t >= -1e-6 && t <= 1+1e-6)) return false;
    }
    return true;
}

void Collider::update(const Mat& matrix) {
    const Vec moved = point(matrix, center);
    Vec extent{};
    for (int j = 0; j < 3; ++j) {
        const Vec axis = direction(matrix, axes[j]);
        for (int i = 0; i < 3; ++i) extent[i] += std::abs(axis[i]) * radius[j];
    }
    minimum = moved - extent;
    maximum = moved + extent;
}

std::optional<double> Collider::ray_hit(const Mat& matrix,const Vec& eye,const Vec& heading,double reach) const {
    // Inventory removes a part by replacing its pose with the native hidden
    // matrix. Its zero axes do not describe a solid: accepting all three
    // degenerate slabs would make the hidden part occlude every aimed ray.
    if(matrix==machines::pose_hidden())return {};
    const auto from=eye-point(matrix,center);
    double enter=.02,leave=reach;
    for(int axis=0;axis<3 && enter<=leave;++axis) {
        const auto along=direction(matrix,axes[axis]);
        const auto speed=dot(heading,along),offset=dot(from,along);
        const auto extent=radius[axis]*dot(along,along);
        if(std::abs(speed)<1e-8) {
            if(std::abs(offset)>extent)leave=-1.;
        } else {
            const auto [near,far]=std::minmax({(-extent-offset)/speed,(extent-offset)/speed});
            enter=std::max(enter,near);
            leave=std::min(leave,far);
        }
    }
    if(enter<=leave && enter<reach)return enter;
    return {};
}

void Door::update(double dt, std::vector<Mat>& poses) {
    const double limit = dt * (track.empty() ? 118 : .52);
    value += std::clamp(target-value, -limit, limit);
    if (track.empty()) {
        poses[pose] = rigid(axis, (value-initial)*std::numbers::pi/180, hinge, hinge);
        return;
    }
    const auto frame = [&](double phase, int k) {
        const double sample = phase * (track.size()-1);
        const auto i = std::size_t(sample), next = std::min(i+1, track.size()-1);
        const auto interpolate = [&](int hinge_index) {
            const auto& a = track[i][hinge_index];
            const auto& b = track[next][hinge_index];
            return Point2{std::lerp(a[0], b[0], sample-i), std::lerp(a[1], b[1], sample-i)};
        };
        const auto a = interpolate(k), b = interpolate(k+1);
        return std::pair{Vec{(a[0]+b[0])/2, (a[1]+b[1])/2, 0}, std::atan2(b[1]-a[1], b[0]-a[0])};
    };
    for (int k = 0; k < panels; ++k) {
        const auto [origin, original] = frame(initial, k);
        const auto [moved, angle] = frame(value, k);
        poses[pose+k] = rigid({0, 0, 1}, angle-original, origin, moved);
    }
}

int Curtain::sample() const { return static_cast<int>(std::round(frame)); }

void Curtain::set_level(double value) {
    level = std::clamp(value,0.,1.);
    int nearest = 0;
    for (int i = 1; i < static_cast<int>(amounts.size()); ++i)
        if (std::abs(amounts[i]-level) < std::abs(amounts[nearest]-level)) nearest = i;
    dial_frame = nearest;
    target_open = level >= .5;
}

void Curtain::step(double dt) {
    if (dial_frame) {
        // A dial moves along the opening half only; fold a closing frame back onto it.
        if (frame > open_frame) frame = close_frame-frame;
        frame += std::clamp(*dial_frame-frame,-fps*dt,fps*dt);
        return;
    }
    if (target_open && frame == close_frame) frame = 0.;
    const auto target = target_open ? open_frame : frame < open_frame ? 0 : close_frame;
    frame += std::clamp(target-frame,-fps*dt,fps*dt);
}

bool WalkWorld::turn_vane(double heading_deg) {
    if (vane_pose<=0 || std::size_t(vane_pose)>=poses.size() || heading_deg==vane_heading) return false;
    vane_heading=heading_deg;
    // North at heading h lies at (sin h, 0, cos h): turning +z toward +x about +y by the change in heading.
    poses[std::size_t(vane_pose)]=rigid({0.,1.,0.},(heading_deg-vane_built_heading)*std::numbers::pi/180.,
                                        vane_pivot,vane_pivot);
    ++motion_revision;
    return true;
}

int WalkWorld::apply(const WalkCommand& command) {
    const auto& p = command.parameters;
    switch (command.operation) {
    case WalkOperation::reset: reset(); break;
    case WalkOperation::look: look(p[0], p[1]); break;
    case WalkOperation::use:
        if (const Door* door = use()) return static_cast<int>(door - doors.data());
        return -1;
    case WalkOperation::doors: return move_doors(p[0]);
    case WalkOperation::walk: {
        const auto flags = static_cast<int>(p[3]);
        const auto stance = flags & 4 ? WalkStance::crouch : flags & 8 ? WalkStance::bend : WalkStance::standing;
        walk(p[0], p[1], p[2], flags & 1, flags & 2, stance);
        break;
    }
    case WalkOperation::stop: velocity = {}; break;
    case WalkOperation::place:
        position = {p[0], p[1], p[2]}; cancel_vertical();
        if (p[3]!=0.) { velocity={}; vertical_velocity=0.; lean_distance=0.; eye_level=WalkActor::eye_height; grounded=true; contacts.clear(); }
        break;
    case WalkOperation::dial: {
        const auto index = static_cast<std::size_t>(p[0]);
        if (index >= curtains.size() || curtains[index].dial_owner.empty()) return 0;
        const auto owner = curtains[index].dial_owner;
        for (auto& curtain : curtains)
            if (curtain.dial_owner == owner) curtain.set_level(p[1]);
        return 1;
    }
    case WalkOperation::spawn: spawn = {p[0], p[1], p[2]}; reset(); break;
    case WalkOperation::open_door: {
        auto& door = doors.at(static_cast<std::size_t>(p[0]));
        door.target = door.open;
        break;
    }
    case WalkOperation::fire: return -2; // only the owning actor's native controller may submit fire intent
    }
    return 0;
}

int WalkWorld::apply(WalkActor& actor, const WalkCommand& command) {
    // The actor owns contact history. Geometry, door poses and the physics law stay shared.
    auto& local = static_cast<WalkActor&>(*this);
    if (&actor==&local) return apply(command);
    std::swap(local, actor);
    current_owner_ = &actor;
    try {
        const auto result = apply(command);
        current_owner_ = nullptr;
        std::swap(local, actor);
        return result;
    } catch (...) {
        current_owner_ = nullptr;
        std::swap(local, actor);
        throw;
    }
}

void WalkWorld::input(const char* name, double value) { inputs[physics_in.at(name)] = value; }

void WalkWorld::reset() {
    stand_at_spawn();
    cancel_vertical();
}

void WalkWorld::look(double x, double y) {
    yaw += x*sensitivity;
    pitch = std::clamp(pitch-y*sensitivity, -1.35, 1.35);
}

Vec WalkWorld::heading() const {
    return heading(*this);
}

Vec WalkWorld::eye() const {
    return eye(*this);
}

Vec WalkWorld::heading(const WalkActor& actor) const {
    const double c=std::cos(actor.pitch);
    return {std::cos(actor.yaw)*c,std::sin(actor.pitch),std::sin(actor.yaw)*c};
}

Vec WalkWorld::eye(const WalkActor& actor) const {
    const auto& position=actor.position;
    if (actor.lean_distance <= 0.) return position;
    const Vec forward{std::cos(actor.yaw),0.,std::sin(actor.yaw)};
    // Sweep the camera's near plane so leaning at a rack cannot put it
    // through the faceplate. The walker's body and feet stay at position.
    double distance = actor.lean_distance;
    constexpr double clearance = .08;
    for (const auto& box : colliders) {
        if (box.surface || position[1]+clearance <= box.minimum[1] ||
            position[1]-clearance >= box.maximum[1]) continue;
        double enter = 0., leave = distance;
        for (int axis : {0,2}) {
            const double low = box.minimum[axis]-clearance-position[axis];
            const double high = box.maximum[axis]+clearance-position[axis];
            const double ray = forward[axis];
            if (std::abs(ray) < 1e-10) {
                if (low > 0. || high < 0.) { enter = 1.; leave = 0.; break; }
                continue;
            }
            const auto [near,far] = std::minmax({low/ray,high/ray});
            enter = std::max(enter,near);
            leave = std::min(leave,far);
        }
        if (enter <= leave) distance = enter;
        if (distance <= 0.) break;
    }
    return position + forward*distance;
}

std::optional<double> Door::cabinet_hit(const Vec& eye, const Vec& ray, const Mat& matrix) const {
    if (cabinet_height <= 0.) return std::nullopt;
    const auto center = point(matrix,threshold);
    const auto facing = direction(matrix,normal);
    const auto along = dot(ray,facing);
    if (std::abs(along) < 1e-6) return std::nullopt;
    const auto hit = dot(center-eye,facing)/along;
    if (hit < .02) return std::nullopt;
    const auto offset = eye+ray*hit-center;
    if (std::abs(dot(offset,direction(matrix,right))) > width*.5 ||
        std::abs(dot(offset,direction(matrix,up))) > cabinet_height*.5) return std::nullopt;
    return hit;
}

const Door* WalkWorld::use() {
    return use(eye(),heading(),2.8,-1);
}

const Door* WalkWorld::use(const Vec& camera, const Vec& forward, double reach, int blocked_pose,const Door* expected) {
    if (!std::isfinite(reach) || reach<0. || std::abs(dot(forward,forward)-1.)>1e-5 ||
        !std::ranges::all_of(camera,[](double x) { return std::isfinite(x); }) ||
        !std::ranges::all_of(forward,[](double x) { return std::isfinite(x); })) return nullptr;
    double nearest = 2.8;
    Door* chosen = nullptr;
    for (auto& door : doors) {
        if (door.cabinet_height > 0.) {
            if (door.pose < 0 || std::size_t(door.pose)>=poses.size()) continue;
            const auto hit = door.cabinet_hit(camera,forward,poses[door.pose]);
            if (hit && *hit < nearest && *hit <= 1.65 && (*hit<=reach+.006 || door.pose==blocked_pose)) {
                nearest = *hit;
                chosen = &door;
            }
            continue;
        }
        const Vec offset = door.threshold + Vec{0, eye_height*.67, 0} - camera;
        const double along = dot(offset, forward);
        if (along <= 0 || along > nearest || (along>reach+.006 && door.pose!=blocked_pose)) continue;
        const Vec miss = offset - forward*along;
        if (dot(miss, miss) > std::pow(door.width*.67, 2)) continue;
        nearest = along;
        chosen = &door;
    }
    Curtain* pull = nullptr;
    for (auto& curtain : curtains) {
        const Vec offset = curtain.pull-camera;
        const double along = dot(offset,forward);
        if (along <= 0. || along >= nearest || along > 1.85 || along>reach+.006) continue;
        const auto miss = offset-forward*along;
        if (dot(miss,miss) > .12*.12) continue;
        nearest = along;
        pull = &curtain;
    }
    if (pull) {
        if(expected)return nullptr;
        pull->target_open = !pull->target_open;
        return nullptr;
    }
    if (!chosen || chosen->locked || (expected&&chosen!=expected)) return nullptr;
    chosen->target = chosen->target == chosen->open ? 0 : chosen->open;
    return chosen;
}

bool WalkWorld::move_doors(double dt) {
    bool dirty = false;
    for (auto& door : doors) {
        if (door.value == door.target) continue;
        door.update(dt, poses);
        dirty = true;
    }
    if (dirty)
        for (auto& box : colliders)
            if (box.pose) box.update(poses[box.pose]);
    for (auto& curtain : curtains) {
        const int before = curtain.sample();
        curtain.step(dt);
        dirty = curtain.sample() != before || dirty;
    }
    if (dirty) ++motion_revision;
    return dirty;
}

// Host contact adapter for the Living Map controller. The numerical world
// step below is the exported Turing law loaded from the property package.
void WalkWorld::horizontal(const Vec& previous, Vec& target) {
    auto& x = target[0];
    auto& z = target[2];
    contacts.resize(colliders.size(), Collider::none);
    const double foot=previous[1]-height();
    // Only attempt a rise when horizontal motion meets a walkable lip.
    // Validate the whole footprint at one height before skipping any sides.
    double landing=foot;
    bool checked=false;
    for (std::size_t index = 0; index < colliders.size(); ++index) {
        const auto& box = colliders[index];
        auto& side = contacts[index];
        if (box.surface || previous[1]+radius <= box.minimum[1]+1e-5 ||
            previous[1]-height() >= box.maximum[1]-1e-5) continue;
        const double clearance = radius*box.radius_scale;
        if (grounded && step_support(box,foot) && overlaps(box,x,z)) {
            if (!checked) {
                checked=true;
                double ceiling=std::numeric_limits<double>::infinity();
                for (const auto& b:colliders) {
                    if (b.maximum[1]<=foot+1e-5 || !overlaps(b,x,z)) continue;
                    if (step_support(b,foot)) landing=std::max(landing,b.maximum[1]);
                    else ceiling=std::min(ceiling,b.minimum[1]);
                }
                if (landing+height()+radius>ceiling+1e-5) landing=foot;
            }
            if (box.maximum[1]<=landing) continue;
        }
        const double left = box.minimum[0]-clearance, right = box.maximum[0]+clearance;
        const double back = box.minimum[2]-clearance, front = box.maximum[2]+clearance;
        if (previous[0] <= left) side = Collider::west;
        else if (previous[0] >= right) side = Collider::east;
        else if (previous[2] <= back) side = Collider::south;
        else if (previous[2] >= front) side = Collider::north;
        if (z > back && z < front) {
            if ((previous[0] <= left && x > left) ||
                (previous[0] > left && previous[0] < right && side == Collider::west && x > previous[0]))
                { x = left; velocity[0] = 0; }
            else if ((previous[0] >= right && x < right) ||
                     (previous[0] > left && previous[0] < right && side == Collider::east && x < previous[0]))
                { x = right; velocity[0] = 0; }
        }
        if (x > left && x < right) {
            if ((previous[2] <= back && z > back) ||
                (previous[2] > back && previous[2] < front && side == Collider::south && z > previous[2]))
                { z = back; velocity[1] = 0; }
            else if ((previous[2] >= front && z < front) ||
                     (previous[2] > back && previous[2] < front && side == Collider::north && z < previous[2]))
                { z = front; velocity[1] = 0; }
        }
    }
    if (landing>foot) target[1]=landing+height();
}

namespace {
double* physics_column(const ToolTableObject* object, const std::string& name) {
    if (!object || !object->field) return nullptr;
    std::uint64_t count{};
    const char* storage{};
    auto* data = object->field(object->host, name.c_str(), &count, &storage);
    return data && count >= 1 && storage && std::string_view(storage) == "float64" ? static_cast<double*>(data) : nullptr;
}
}

// Writes the vertical law's inputs and raises its gate; complete_vertical, on the walker's next pass, reads the answer.
void WalkWorld::vertical(double dt) {
    input("dt", dt);
    input("position_x", position[0]); input("position_y", position[1]); input("position_z", position[2]);
    input("velocity_y", vertical_velocity);
    input("minimum_y",minimum[1]+height()-radius);
    if (!physics_object || !physics_object->field) return;
    for (const auto& [name, i] : physics_in) if (!physics_column(physics_object, name)) return;
    for (const auto& [name, i] : physics_out) if (!physics_column(physics_object, name)) return;
    for (const auto& [name, i] : physics_in) *physics_column(physics_object, name) = inputs[i];
    if (auto* ask = physics_column(physics_object, "walk_physics_ask")) *ask = 1.;
    physics_pending = true;
    pending_owner_ = current_owner_;
}

void WalkWorld::cancel_vertical() {
    if (physics_pending)
        if (auto* ask = physics_column(physics_object, "walk_physics_ask")) *ask = 0.;
    physics_pending = false;
    pending_owner_ = nullptr;
}

// The law answered earlier in this tick: complete the step of the actor that asked.
void WalkWorld::finish_vertical() {
    if (!physics_pending) return;
    auto* owner = std::exchange(pending_owner_, nullptr);
    if (auto* ask = physics_column(physics_object, "walk_physics_ask")) *ask = 0.;
    auto& local = static_cast<WalkActor&>(*this);
    if (owner) std::swap(local, *owner);
    try {
        complete_vertical();
        physics_pending = false;
    } catch (...) {
        physics_pending = false;
        if (owner) std::swap(local, *owner);
        throw;
    }
    if (owner) std::swap(local, *owner);
}

void WalkWorld::complete_vertical() {
    for (const auto& [name, i] : physics_out) {
        const auto* column = physics_column(physics_object, name);
        if (!column) throw std::runtime_error("The walker's vertical law fields went away");
        outputs[i] = *column;
    }
    const double next = outputs[physics_out.at("position_y_next")];
    vertical_velocity = outputs[physics_out.at("velocity_y_next")];
    if (!std::isfinite(next) || !std::isfinite(vertical_velocity))
        throw std::runtime_error("Compiled world physics produced non-finite output");
    const double previous_foot = position[1]-height(), next_foot = next-height();
    double support = -std::numeric_limits<double>::infinity();
    // In a space a machine has claimed the ground is the machine's.
    const auto* confine = confine_at(position);
    if (vertical_velocity <= .18 && !confine) {
        for (const auto& surface : surfaces) {
            const auto& matrix=poses.at(surface.pose);
            const auto origin=point(matrix,surface.origin);
            const double height=origin[1];
            if (height <= support || height > previous_foot+step_height || height < next_foot-.058) continue;
            const Support moved{origin,direction(matrix,surface.u),direction(matrix,surface.v),0};
            if (moved.contains(position[0],position[2])) support=height;
        }
    }
    // The machine's ground is met as it is here, up a slope and down it: who stood on it stays on it while it falls away
    // no faster than a step.
    // Ground that has come up higher than a step since the last pass is too high to stand on, but it is under them all the
    // same: they stay where they are and do not fall through it.
    if (vertical_velocity <= .18 && confine && confine->solved)
        if (const double here = confine->here(); here >= next_foot-(grounded ? step_height : .058))
            support = here <= previous_foot+step_height+.06 ? here : previous_foot;
    // A low tread can overlap the floor below it. Keep the higher contact
    // while supported, then let the normal falling law handle the descent.
    if (!confine && support<previous_foot-1e-5 && vertical_velocity <= .15) {
        for (const auto& box : colliders) {
            const double top = box.maximum[1];
            if (box.walk_support && top>support && previous_foot>=top-.035 && next_foot<=top+.012 &&
                overlaps(box,position[0],position[2])) support=top;
        }
    }
    grounded = std::isfinite(support) || next <= minimum[1]+height()+.035;
    position[1] = std::isfinite(support) ? support+height() : next;
    if (grounded) vertical_velocity = 0;
}

void WalkWorld::walk(double dt, double forward, double strafe, bool sprint, bool jump, WalkStance stance) {
    const double target_height = stance == WalkStance::bend ? bend_eye_height :
                                 stance == WalkStance::crouch ? crouch_eye_height : eye_height;
    double lift = std::clamp(target_height-eye_level,-2.8*dt,2.8*dt);
    if (lift > 0.) {
        const double head = position[1]+radius;
        for (const auto& box : colliders) {
            const double clearance = radius*box.radius_scale;
            if (box.minimum[1] < head+lift && box.maximum[1] > head &&
                position[0] > box.minimum[0]-clearance && position[0] < box.maximum[0]+clearance &&
                position[2] > box.minimum[2]-clearance && position[2] < box.maximum[2]+clearance)
                lift = std::max(0.,box.minimum[1]-head);
        }
    }
    position[1] += lift;
    eye_level += lift;
    const double target_lean = stance == WalkStance::bend && eye_level > bend_eye_height-.05 ? .15 : 0.;
    lean_distance += std::clamp(target_lean-lean_distance,-1.5*dt,1.5*dt);
    const bool standing = stance == WalkStance::standing && eye_level >= eye_height-1e-6;
    if (jump && grounded && standing) { vertical_velocity = jump_speed; grounded = false; }
    const double speed = move_speed * (standing ? (sprint ? run_multiplier : 1.) :
                                      eye_level >= bend_eye_height-.05 ? .72 : .49);
    const double x = std::cos(yaw), z = std::sin(yaw);
    if (std::hypot(forward, strafe) > .05) {
        const Point2 delta{(x*forward-z*strafe)*speed-velocity[0], (z*forward+x*strafe)*speed-velocity[1]};
        const double length = std::hypot(delta[0], delta[1]);
        const double scale = length > 18*dt ? 18*dt/length : 1;
        for (int i = 0; i < 2; ++i) velocity[i] += delta[i]*scale;
    } else {
        const double friction = std::exp(-18*dt);
        for (auto& value : velocity) value *= friction;
        if (std::hypot(velocity[0], velocity[1]) < .008) velocity = {};
    }
    const Vec previous = position;
    // On a machine's ground the walker's own step ends at a face too high to step on, and then the ground carries them.
    auto* confine = confine_at(previous);
    const bool stands = confine && confine->solved && grounded && std::abs(confine->here()-(previous[1]-height())) < .06;
    if (confine && confine->solved) for (std::size_t axis = 0; axis < 2; ++axis) {
        // Off the ground nobody is carried by it: it runs on beneath them, and a face it brings along pushes them.
        const double runs = stands ? 0. : confine->belt[axis], against = velocity[axis]-runs;
        const double room = std::max(0., confine->room(2*axis+(against < 0))-radius);
        if (std::abs(against)*dt > room) velocity[axis] = runs+std::copysign(room/dt, against);
    }
    Vec target = previous + Vec{velocity[0]*dt, 0, velocity[1]*dt};
    if (stands) {
        target[0] += confine->belt[0]*dt;
        target[2] += confine->belt[1]*dt;
    }
    horizontal(previous, target);
    for (int axis : {0, 2}) target[axis] = std::clamp(target[axis], minimum[axis]+radius, maximum[axis]-radius);
    // However long the step, nobody who is in a space whose contact a machine holds leaves it through a wall.
    if (confine) for (const std::size_t axis : {0, 2})
        target[axis] = std::clamp(target[axis], std::min(previous[axis], confine->low[axis]+radius), std::max(previous[axis], confine->high[axis]-radius));
    if (confine) for (std::size_t axis = 0; axis < 2; ++axis) confine->gone[axis] += target[2*axis]-previous[2*axis]-confine->belt[axis]*dt;
    position = target;
    vertical(dt);
}
} // namespace studio

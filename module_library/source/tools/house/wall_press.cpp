// The wall press (wall_press.h). Machine code: compiled with STUDIO_MACHINE_ROW.
#include "wall_press.h"

#include "card_asker.h"
#include "house_map.h"
#include "inventory.h"
#include "occupant_places.h"
#include "pond_ground.h"
#include "tool_api.h"
#include "walk_signals.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <map>
#include <optional>
#include <set>

namespace studio::machines {
namespace {

constexpr double kReach = 2.4;          // from the eye to the wall
constexpr double kBehind = .09;         // what may stand this close before the wall and still be the wall's own
constexpr double kClearance = .34;      // the player's: a wall that comes this close waits
constexpr double kLongestTurn = .25;    // seconds of one question at most, so a late answer does not make a wall leap
constexpr double kTold = .01;           // the ground is told of each centimetre, and of the last one when the wall stops
constexpr double kOrder = 4.;           // of one order to the ground, which takes 4.8 m at most
constexpr double kTolerance = 1e-7;
constexpr double kAway = 1024.;         // the height of a part that is put away
constexpr int kAcross = 8, kDeep = 6;   // the tiles of the raised soil

enum Pin : int { use_in, use_out, fire_in, fire_out, hand_in, aim_in, ask_out, answer_in, edits_out, ground_out,
                actor_use_in, actor_use_out, occupants_in, pins };
using Pose = std::array<double, 16>;
constexpr Pose kAsBuilt{1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1.};

class WallPress final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "wall_press"; }
    const char* name_cstr() const noexcept override { return "Wall press"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        if (!s_.deserialize(in)) return false;
        walls_of_.clear();
        for (std::size_t w = 0; w < s_.walls.size(); ++w)
            for (const auto& m : s_.walls[w].members)
                if (auto& of = walls_of_[m.pose]; of.empty() || of.back() != w) of.push_back(w);
        direction_ = 0;
        asked_.reset();
        heaved_ = -1;
        poses_.clear();
        due_.clear();
        for (std::size_t w = 0; w < s_.walls.size(); ++w) if (s_.walls[w].moved != 0.) place(w);
        return true;
    }
    int32_t row_port_count() const override { return pins; }
    ToolRowPort row_port(int32_t pin) const override {
        switch (pin) {
        case use_in: return {ToolPortKind::Argument, 0.f, .1f, "use ray", sizeof(InventoryPickupRay)};
        case use_out: return {ToolPortKind::Return, 1.f, .1f, "unclaimed use", sizeof(InventoryPickupRay)};
        case fire_in: return {ToolPortKind::Argument, 0.f, .3f, "trigger", sizeof(AdmittedFire)};
        case fire_out: return {ToolPortKind::Return, 1.f, .3f, "unclaimed fire", sizeof(AdmittedFire)};
        case hand_in: return {ToolPortKind::Argument, 0.f, .5f, "hands", sizeof(ActorHand)};
        case aim_in: return {ToolPortKind::Argument, 0.f, .7f, "aim", sizeof(InventoryPickupRay)};
        case ask_out: return {ToolPortKind::Return, 1.f, .5f, "ask", sizeof(CardAsk)};
        case answer_in: return {ToolPortKind::Argument, 0.f, .9f, "answer", sizeof(CardAnswer)};
        case edits_out: return {ToolPortKind::Return, 1.f, .7f, "walker edits", sizeof(WalkEdit)};
        case actor_use_in: return {ToolPortKind::Argument, 0.f, .2f, "actor use ray", sizeof(ActorUseRay)};
        case actor_use_out: return {ToolPortKind::Return, 1.f, .2f, "actor unclaimed use", sizeof(ActorUseRay)};
        case occupants_in: return {ToolPortKind::Argument, 0.f, .8f, "occupants", sizeof(std::uint64_t)};
        default: return {ToolPortKind::Return, 1.f, .9f, "ground order", sizeof(GroundOrder)};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        // The ground takes the soil a wall raises; with no ground the lawn shows it on the tiles.
        if (const bool ground = connected(ports, ground_out); ground != ground_) {
            ground_ = ground;
            for (std::size_t w = 0; w < s_.walls.size(); ++w) if (s_.walls[w].heave > 0.) place(w);
        }
        std::size_t used{};
        for (ActorHand hand{}; ports.consume(ports.host, hand_in, &hand, sizeof(hand), &used);)
            if (used == sizeof(hand)) hands_.hear(hand);
        for (std::uint64_t state{}; ports.consume(ports.host, occupants_in, &state, sizeof(state), &used);) {
            if (used != sizeof(state)) continue;
            if (auto places = occupant_places(state)) places_ = std::move(*places);
            if (state) nodus_tensor_destroy(state);
        }
        for (InventoryPickupRay aim{}; ports.consume(ports.host, aim_in, &aim, sizeof(aim), &used);)
            if (used == sizeof(aim)) aim_ = aim;
        const auto holds = [&](std::optional<std::uint64_t> actor) { return actor && s_.tool >= 0 && hands_.of(*actor) == s_.tool + 1; };
        if (!holds(driver_)) direction_ = 0;
        // What is not a wall's goes on, whole and in order; while the next taker is full it waits on its cable here.
        pass<InventoryPickupRay>(ports, use_in, use_out, [&](const auto& ray) { return holds(hands_.here()) && pull(ray, -1, hands_.here()); });
        pass<ActorUseRay>(ports, actor_use_in, actor_use_out, [&](const auto& use) { return holds(use.actor) && pull(use.ray, -1, use.actor); });
        pass<AdmittedFire>(ports, fire_in, fire_out, [&](const auto& fire) {
            const bool here = hands_.here() == fire.actor;
            return holds(fire.actor) && pull({fire.eye, fire.direction, here && aim_ ? aim_->reach : kReach, -1}, 1, fire.actor);
        });
        for (CardAnswer answer{}; ports.consume(ports.host, answer_in, &answer, sizeof(answer), &used);)
            if (used == sizeof(answer) && asked_ && asked_->ticket == answer.ticket) {
                if (direction_ && asked_->wall == wall_ && asked_->direction == direction_) step(answer);
                asked_.reset();
            }
        if (direction_) {
            if (context.dt > 0. && std::isfinite(context.dt)) elapsed_ = std::min(elapsed_ + context.dt, kLongestTurn);
            if (in_the_way()) elapsed_ = 0.;
            else if (!asked_ && elapsed_ > 0.) ask(ports);
        }
        while (!due_.empty() && ports.can_publish(ports.host, edits_out, 1)) {
            const int pose = *due_.begin();
            const WalkEdit edit{WalkEdit::pose, pose, 0, poses_.at(pose)};
            if (!ports.publish(ports.host, edits_out, &edit, sizeof(edit))) break;
            due_.erase(due_.begin());
        }
        if (ground_) tell_ground(ports);
    }

private:
    struct Asked { std::uint64_t ticket{}; std::size_t wall{}; int direction{}; };

    static bool connected(const ToolRowPortAccess& ports, int pin) { return !ports.connected || ports.connected(ports.host, pin); }

    template <class Packet, class Take> void pass(const ToolRowPortAccess& ports, int from, int to, Take take) {
        const bool onward = connected(ports, to);
        std::size_t used{};
        for (Packet packet{}; (!onward || ports.can_publish(ports.host, to, 1)) &&
                              ports.consume(ports.host, from, &packet, sizeof(packet), &used);)
            if (used == sizeof(packet) && !take(packet) && onward) ports.publish(ports.host, to, &packet, sizeof(packet));
    }

    // The tool was used on what `ray` meets: true when that was for a wall.
    bool pull(const InventoryPickupRay& ray, int direction, std::optional<std::uint64_t> actor) {
        if (direction_) { direction_ = 0; return true; }
        const auto wall = aimed(ray);
        if (!wall) return false;
        wall_ = *wall;
        driver_ = actor;
        direction_ = direction;
        elapsed_ = 0.;
        return true;
    }

    // The nearest wall on the ray, where it now stands, with nothing before it.
    std::optional<std::size_t> aimed(const InventoryPickupRay& ray) const {
        std::optional<std::size_t> found;
        double reach = std::min(kReach, ray.reach + kBehind);
        for (std::size_t w = 0; w < s_.walls.size(); ++w) {
            const auto& wall = s_.walls[w];
            double near = .02, far = reach;
            for (std::size_t a = 0; a < 3 && near < far; ++a) {
                const double shift = int(a) == wall.axis ? wall.sign * wall.moved : 0.;
                const double low = wall.low[a] + shift - ray.eye[a], high = wall.high[a] + shift - ray.eye[a];
                if (std::abs(ray.direction[a]) < 1e-8) {
                    if (low > 0. || high < 0.) far = 0.;
                    continue;
                }
                const double first = low / ray.direction[a], second = high / ray.direction[a];
                near = std::max(near, std::min(first, second));
                far = std::min(far, std::max(first, second));
            }
            if (near < far) { reach = near; found = w; }
        }
        return found;
    }

    // Somebody stands where the wall is about to go: the player here, by the newest aim, or any occupant of the map.
    bool in_the_way() const {
        return (aim_ && in_the_way(aim_->eye)) || std::ranges::any_of(places_, [&](std::array<double, 3> at) {
            at[1] += WalkActor::eye_height;
            return in_the_way(at);
        });
    }
    bool in_the_way(const std::array<double, 3>& eye) const {
        const auto& wall = s_.walls[wall_];
        const auto a = std::size_t(wall.axis), across = 2 - a;
        const double gap = (eye[a] - (wall.plane + wall.sign * wall.moved)) * direction_ * wall.sign;
        const auto beside = [&](std::size_t k) { return eye[k] >= wall.low[k] - .25 && eye[k] <= wall.high[k] + .25; };
        return gap > 0. && gap <= kClearance && beside(1) && beside(across);
    }

    void ask(const ToolRowPortAccess& ports) {
        if (!ports.can_publish(ports.host, ask_out, 1)) return;
        const auto& w = s_.walls[wall_];
        // The card's contacts in their order (room_edit_rows.INPUTS); the last seven, its margin and its loose soil, are 0.
        CardAsk question{++ticket_, {w.moved, double(direction_), w.speed, elapsed_, w.inward, w.forward, w.soil_start, w.cavity,
                                     w.saved_heave, w.area}};
        if (!ports.publish(ports.host, ask_out, &question, sizeof(question))) return;
        asked_ = Asked{question.ticket, wall_, direction_};
        elapsed_ = 0.;
    }

    // The card's answer: distance, frontier, heave, allowed. One outside the wall's limits stops the press and moves nothing.
    void step(const CardAnswer& answer) {
        auto& wall = s_.walls[wall_];
        const auto [distance, frontier, heave, allowed] =
            std::array{answer.values[0], answer.values[1], answer.values[2], answer.values[3]};
        const bool sound = std::isfinite(distance) && std::isfinite(frontier) && std::isfinite(heave) && allowed >= 1. - 1e-8 &&
                           distance >= -wall.inward - kTolerance && distance <= wall.forward + kTolerance &&
                           frontier >= std::max(wall.soil_start, distance) - kTolerance && heave >= wall.saved_heave - kTolerance;
        if (!sound || std::abs(distance - wall.moved) < kTolerance) { direction_ = 0; return; }   // refused, or at its limit
        wall.moved = std::abs(distance) < kTolerance ? 0. : distance;
        wall.heave = heave;
        wall.frontier = frontier;
        place(wall_);
    }

    void send(int pose, const Pose& matrix) {
        if (const auto at = poses_.find(pose); at != poses_.end() && at->second == matrix) return;
        poses_[pose] = matrix;
        due_.insert(pose);
    }

    // Where a part stands with every wall it goes with. A slab between two walls follows both: each wall's own term is its
    // move at that wall and nothing at the slab's anchor, so the terms add.
    Pose pose_of(int pose) const {
        Pose out = kAsBuilt;
        for (const auto w : walls_of_.at(pose)) {
            const auto& wall = s_.walls[w];
            const auto a = std::size_t(wall.axis);
            for (const auto& m : wall.members) {
                if (m.pose != pose) continue;
                const double distance = wall.sign * wall.moved, length = wall.plane - m.anchor;
                if (m.mode == WallPressMember::moves) out[12 + a] += distance;
                else if (m.mode == WallPressMember::stretches && std::abs(length) > 1e-6) {
                    out[a * 5] += distance / length;
                    out[12 + a] -= distance / length * m.anchor;
                } else if (m.mode == WallPressMember::berm && heaved_ == std::ptrdiff_t(w)) out[13] = kAway;
            }
        }
        return out;
    }

    // Sends the parts of wall `w` where they now go. There is one set of tiles: the last wall that raised soil has it.
    void place(std::size_t w) {
        const auto& wall = s_.walls[w];
        const auto before = heaved_;
        const auto tiles = ground_ ? std::vector<Pose>{} : raised(wall);
        if (!tiles.empty()) heaved_ = std::ptrdiff_t(w);
        else if (heaved_ == std::ptrdiff_t(w)) heaved_ = -1;
        if (heaved_ == std::ptrdiff_t(w))
            for (std::size_t i = 0; i < tiles.size(); ++i) send(s_.tiles[i], tiles[i]);
        else if (before == std::ptrdiff_t(w)) {
            Pose away = kAsBuilt;
            away[13] = kAway;
            for (const int tile : s_.tiles) send(tile, away);
        }
        for (const auto& m : wall.members) send(m.pose, pose_of(m.pose));
        if (before >= 0 && before != heaved_ && before != std::ptrdiff_t(w))
            for (const auto& m : s_.walls[std::size_t(before)].members) send(m.pose, pose_of(m.pose));
    }

    // The soil the card says a wall raised, as a low mound on the lawn before it, up to 3 m deep; none when it raised none.
    std::vector<Pose> raised(const WallPressWall& wall) const {
        std::vector<Pose> out;
        if (!(wall.heave > 0.) || s_.tiles.size() < std::size_t(kAcross * kDeep)) return out;
        auto [left, right, back, front] = wall.lawn;
        const double face = wall.plane + wall.sign * wall.frontier;
        double& low = wall.axis == 0 ? left : back;
        double& high = wall.axis == 0 ? right : front;
        if (wall.sign > 0) { low = std::max(low, face); high = std::min(high, low + 3.); }
        else { high = std::min(high, face); low = std::max(low, high - 3.); }
        if (!(right > left && front > back)) return out;
        const double dx = (right - left) / kAcross, dz = (front - back) / kDeep;
        for (int i = 0; i < kAcross; ++i) for (int j = 0; j < kDeep; ++j) {
            // The weights sum to 240, so the mound holds the heave.
            const double rise = wall.heave * std::min(i + 1, kAcross - i) * std::min(j + 1, kDeep - j) / (240. * dx * dz);
            const double top = s_.grade - .006 + rise, depth = std::max(.024, top - (s_.grade - .024));
            Pose tile = kAsBuilt;
            tile[0] = dx; tile[5] = depth; tile[10] = dz;
            tile[12] = left + (i + .5) * dx;
            tile[13] = top - depth * .5;
            tile[14] = back + (j + .5) * dz;
            out.push_back(tile);
        }
        return out;
    }

    // What each wall that stands in soil has pressed since the ground was last told. Inside its place as built is the
    // house's own room, so only what is past that counts.
    void tell_ground(const ToolRowPortAccess& ports) {
        for (std::size_t w = 0; w < s_.walls.size(); ++w) {
            auto& wall = s_.walls[w];
            if (wall.low[1] >= s_.grade) continue;
            const double now = std::max(0., wall.moved);
            const bool moving = direction_ && wall_ == w;
            while (now != wall.told && !(moving && std::abs(now - wall.told) < kTold)) {
                const auto a = std::size_t(wall.axis), across = 2 - a;
                const double face = wall.sign > 0 ? wall.high[a] : wall.low[a];
                const double to = std::abs(now - wall.told) <= kOrder ? now : wall.told + std::copysign(kOrder, now - wall.told);
                GroundOrder order{};
                order.kind = GroundOrder::press_wall;
                order.which = std::int32_t(a) + (wall.sign < 0);        // the way it looks: +x, -x, +z, -z
                order.value = {face + wall.sign * wall.told, face + wall.sign * to, wall.low[across], wall.high[across], wall.low[1]};
                if (!ports.can_publish(ports.host, ground_out, 1) || !ports.publish(ports.host, ground_out, &order, sizeof(order)))
                    return;
                wall.told = to;
            }
        }
    }

    WallPressSettings s_;
    std::map<int, std::vector<std::size_t>> walls_of_;   // by pose, the walls it goes with
    std::map<int, Pose> poses_;                          // what each moved part was last given
    std::set<int> due_;                                  // the parts whose place is still to be sent
    ActorHands hands_;
    std::vector<std::array<double, 3>> places_;          // the feet of everybody in the house
    std::optional<std::uint64_t> driver_;                // who set the wall moving
    std::optional<InventoryPickupRay> aim_;
    int direction_{};                                    // 1 outward, -1 inward, 0 no wall moves
    std::size_t wall_{};                                 // the wall that moves
    double elapsed_{};                                   // since the last question
    std::uint64_t ticket_{};
    std::optional<Asked> asked_;
    std::ptrdiff_t heaved_{-1};                          // the wall whose raised soil the tiles show
    bool ground_{};
};

}  // namespace

ITool* make_wall_press() { return new WallPress(); }

}  // namespace studio::machines

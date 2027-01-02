#pragma once
// Walk / Collide: the walker's world, its walk, the Resident's walk, the doors and curtains and the curtains'
// fabric cards, all in its own tick. It reads only its pins; its state leaves on its state wire.
//
// The row "walk_collide", made with no arguments; its saved settings (magic 'WALK', WalkCollideSettings below) are the
// walker's world as it starts: the geometry, doors, curtains and colliders, the controls, the vertical law's column
// names, the map's places and crossings the feet move through, and which roles the walker plays (Resident, AI
// controller, player) and which curtains it drives. A row with no settings has no world and takes empty turns.
#include "row_settings.h"
#include "walk_world.h"
#include "pather_signals.h"
#include "freight_lift.h"
#include "journey_follow.h"
#include "fps_route.h"
#include "walk_signals.h"
#include "machine_signals.h"
#include "house_map.h"
#include "avatar_io_trace.h"
#include "inventory.h"
#include "hal_panel.h"
#include "pond_ground.h"
#include "confine_claim.h"
#include "fabric_spring_state_tool.h"
#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace studio {
namespace walk_collide_detail {
template<class Values>
inline uint64_t walk_tensor(int dtype, const Values& values) {
    const uint64_t shape[] = {values.size()};
    const auto bytes = values.size() * sizeof(typename Values::value_type);
    const auto handle = nodus_tensor_create(dtype, 1, shape);
    if (!handle || nodus_tensor_write(handle, 0, values.data(), bytes) != int64_t(bytes)) {
        if (handle) nodus_tensor_destroy(handle);
        throw std::runtime_error("Cannot create the walker's tensor");
    }
    return handle;
}

// The walker's world in its row's saved format: every field the walk reads, in a fixed order. A reader that does not
// find the whole record refuses it.
inline void write_world(house::Writer& w, const WalkState& s) {
    w(s.position)(s.yaw)(s.pitch)(s.eye_level)(s.lean_distance)(s.velocity)(s.vertical_velocity)(s.grounded);
    w(s.minimum)(s.maximum)(s.spawn)(s.start_direction)(s.move_speed)(s.run_multiplier)(s.jump_speed)(s.sensitivity);
    w(s.poses)(s.colliders)(s.surfaces)(s.geometry_override)(s.geometry_override_revision)(s.motion_revision);
    w(s.vane_pose)(s.vane_pivot)(s.vane_built_heading)(s.vane_heading);
    w(std::uint64_t(s.doors.size()));
    for (const auto& d : s.doors) {
        w(d.name)(d.threshold)(d.axis)(d.hinge)(d.width)(d.initial)(d.open)(d.value)(d.target)(d.locked)(d.pose)(d.panels);
        w(d.right)(d.up)(d.normal)(d.cabinet_height)(d.paper_service)(d.track);
    }
    w(std::uint64_t(s.curtains.size()));
    for (const auto& c : s.curtains) {
        w(c.pull)(c.open_frame)(c.close_frame)(c.fps)(c.frame)(c.target_open)(c.dial_owner)(c.amounts)(c.level);
        w(std::int32_t(c.dial_frame ? *c.dial_frame : -1))(std::int64_t(c.socket ? std::int64_t(*c.socket) : -1));
        w(c.configuration)(c.rails)(c.faces)(c.nodes_per_leaf)(c.live_revision);
    }
    // The vertical law's columns, in the law's buffer order (index order), each with the value it starts with.
    for (const auto* names : {&s.physics_in, &s.physics_out}) {
        std::vector<std::string> ordered(names->size());
        for (const auto& [name, index] : *names) if (index < ordered.size()) ordered[index] = name;
        w(ordered);
    }
    w(s.inputs)(s.outputs);
}
inline void read_world(house::Reader& r, WalkState& s) {
    r(s.position)(s.yaw)(s.pitch)(s.eye_level)(s.lean_distance)(s.velocity)(s.vertical_velocity)(s.grounded);
    r(s.minimum)(s.maximum)(s.spawn)(s.start_direction)(s.move_speed)(s.run_multiplier)(s.jump_speed)(s.sensitivity);
    r(s.poses)(s.colliders)(s.surfaces)(s.geometry_override)(s.geometry_override_revision)(s.motion_revision);
    r(s.vane_pose)(s.vane_pivot)(s.vane_built_heading)(s.vane_heading);
    std::uint64_t count{};
    r(count);
    if (!r.ok || count > house::Reader::kMaxCount) { r.ok = false; return; }
    s.doors.assign(std::size_t(count), Door{});
    for (auto& d : s.doors) {
        r(d.name)(d.threshold)(d.axis)(d.hinge)(d.width)(d.initial)(d.open)(d.value)(d.target)(d.locked)(d.pose)(d.panels);
        r(d.right)(d.up)(d.normal)(d.cabinet_height)(d.paper_service)(d.track);
    }
    r(count);
    if (!r.ok || count > house::Reader::kMaxCount) { r.ok = false; return; }
    s.curtains.assign(std::size_t(count), Curtain{});
    for (auto& c : s.curtains) {
        std::int32_t dial{};
        std::int64_t socket{};
        r(c.pull)(c.open_frame)(c.close_frame)(c.fps)(c.frame)(c.target_open)(c.dial_owner)(c.amounts)(c.level);
        r(dial)(socket);
        r(c.configuration)(c.rails)(c.faces)(c.nodes_per_leaf)(c.live_revision);
        c.dial_frame = dial < 0 ? std::nullopt : std::optional<int>(dial);
        c.socket = socket < 0 ? std::nullopt : std::optional<std::size_t>(std::size_t(socket));
        c.positions.clear();
    }
    std::vector<std::string> in_names, out_names;
    r(in_names)(out_names)(s.inputs)(s.outputs);
    if (!r.ok || in_names.size() != s.inputs.size() || out_names.size() != s.outputs.size()) { r.ok = false; return; }
    s.physics_in.clear();
    s.physics_out.clear();
    for (std::size_t i = 0; i < in_names.size(); ++i) s.physics_in.emplace(in_names[i], i);
    for (std::size_t i = 0; i < out_names.size(); ++i) s.physics_out.emplace(out_names[i], i);
    s.contacts.assign(s.colliders.size(), Collider::none);
}
} // namespace walk_collide_detail
using walk_collide_detail::walk_tensor;

// A place of the house map, with the surfaces its floor is made of, and a crossing between two places with the point
// the feet approach it by: what Walk / Collide needs to tell which place the walker's feet put it in.
struct WalkPlace {
    std::string name;
    std::vector<Support> surfaces;
};
struct WalkCrossing {
    std::string from, to;
    Vec approach{};
};

// The row's settings in its own format (magic 'WALK', version 3): the one definition, used by the row and by the house build.
struct WalkCollideSettings {
    struct ActorSeat { std::string identity; Vec eye{}; std::int64_t room{-1}; };
    WalkState world;                       // the walker's world as it starts
    bool resident{}, controller{}, player{};   // the Resident's walk, the AI controller, the player's controls
    std::int32_t avatar_pose{};            // the pose of the Resident's body
    Vec eye{}, target{};                   // where the walker starts and what it looks at; spawn and direction follow
    double authored_eye{};                 // the eye's height above the floor the camera was authored at
    std::vector<std::uint64_t> driven;     // the curtains it drives through spring fabric cards, in pin order
    std::vector<WalkPlace> places;
    std::vector<WalkCrossing> crossings;
    freight::Layout lift{};
    WeatherLadder ladder{};
    bool separate_bake{};
    std::vector<ActorSeat> actors;
    std::int64_t local_room{-1};
    bool keyed_live_actors{};
    bool loop_end{};
    bool player_journeys{};
    bool player_service{};
    // Its last three pins: machines' claims in and the contacts they solved in (house/confine_claim.h), and out who may be in
    // one: F64[8], the eye x y z, the yaw and pitch, the walking speed along x and z, 1 when standing.
    bool confines{};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if ((player_service && !player_journeys) || (player_journeys && !keyed_live_actors)) return false;
        if (!house::open_settings(w, house::magic("WALK"), confines ? 11 : player_service ? 10 : player_journeys ? 9 : loop_end ? 8 : keyed_live_actors ? 7 : 6)) return false;
        walk_collide_detail::write_world(w, world);
        w(resident)(controller)(player)(avatar_pose)(eye)(target)(authored_eye)(driven);
        w(std::uint64_t(places.size()));
        for (const auto& p : places) w(p.name)(p.surfaces);
        w(std::uint64_t(crossings.size()));
        for (const auto& c : crossings) w(c.from)(c.to)(c.approach);
        w(lift)(ladder)(separate_bake);
        w(std::uint64_t(actors.size()));
        for(const auto& actor:actors)w(actor.identity)(actor.eye)(actor.room);
        w(local_room);
        if (confines) return w(keyed_live_actors)(loop_end)(player_journeys)(player_service).ok;
        if (keyed_live_actors || loop_end) w(keyed_live_actors);
        return w.ok && (!player_journeys || w(loop_end).ok);
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t magic{},version{};
        if (!r(magic)(version).ok || magic!=house::magic("WALK") || version<2 || version>11) return false;
        WalkCollideSettings read;
        walk_collide_detail::read_world(r, read.world);
        r(read.resident)(read.controller)(read.player)(read.avatar_pose)(read.eye)(read.target)(read.authored_eye)(read.driven);
        std::uint64_t count{};
        r(count);
        if (!r.ok || count > house::Reader::kMaxCount) return false;
        read.places.resize(std::size_t(count));
        for (auto& p : read.places) r(p.name)(p.surfaces);
        r(count);
        if (!r.ok || count > house::Reader::kMaxCount) return false;
        read.crossings.resize(std::size_t(count));
        for (auto& c : read.crossings) r(c.from)(c.to)(c.approach);
        r(read.lift);
        if (version>=3) r(read.ladder);
        if (version>=4) r(read.separate_bake);
        if (version>=5) {
            r(count);
            if(!r.ok || count>64)return false;
            read.actors.resize(std::size_t(count));
            for(auto& actor:read.actors) {
                r(actor.identity)(actor.eye)(actor.room);
                if(actor.identity.empty()||actor.identity.size()>=64||actor.room<0||std::size_t(actor.room)>=read.places.size())return false;
            }
            if (35+2*read.driven.size()+(read.separate_bake?4:0)+2*read.actors.size()+(!read.actors.empty())>64)return false;
        }
        if (version>=6 && (!r(read.local_room).ok || read.local_room < -1 ||
            (read.local_room >= 0 && std::size_t(read.local_room) >= read.places.size()))) return false;
        if (version >= 7 && (!r(read.keyed_live_actors).ok || (version == 7 && !read.keyed_live_actors))) return false;
        read.confines = version == 11;
        if (read.confines) {
            if (!r(read.loop_end)(read.player_journeys)(read.player_service).ok ||
                (read.player_service && !read.player_journeys) || (read.player_journeys && !read.keyed_live_actors)) return false;
        } else {
            read.loop_end = version == 8;
            read.player_journeys = version >= 9;
            read.player_service = version == 10;
            if (read.player_journeys && (!read.keyed_live_actors || !r(read.loop_end).ok)) return false;
        }
        if (read.lift.enabled()) for (int pose:{read.lift.car,read.lift.gate,read.lift.west,read.lift.east})
            if (pose<1 || size_t(pose)>=read.world.poses.size()) return false;
        if (!r.ok) return false;
        for (const auto curtain : read.driven)
            if (curtain >= read.world.curtains.size() || !read.world.curtains[std::size_t(curtain)].socket) return false;
        *this = std::move(read);
        return true;
    }
};

// The AI's motion order: a walk command for the player's walker or the Resident's.
struct AiMotion {
    WalkCommand command;
    int64_t resident;
};
using signals::PlayerControl;
using machines::KeyedActorSeat;using machines::KeyedActorControl;using machines::WalkActorIdentity;
using machines::MapOrder;using machines::MapActorMovement;using machines::LiveUseIntent;
using signals::merge_control;
using signals::player_sprint, signals::player_jump, signals::player_crouch, signals::player_bend;
using nodus::gpu::kFabricBatch;
using nodus::gpu::kFabricNodes;
using nodus::gpu::kFabricFields;
using nodus::gpu::kFabricNetworks;

class WalkCollideTool final : public ITool {
public:
    using Order = std::array<double,6>;
    using Receipt = std::array<double,8>;
    using WalkOrder=studio::WalkOrder;
    // A player command Walk / Collide applied, or routed to the Resident when the receivers are swapped.
    using PlayerCommand=studio::PlayerCommand;
    using Edit = studio::machines::WalkEdit;
    // A curtain card fitted in or pulled from its slot: the hand's order to the walker, which drives the card.
    struct CurtainSeat { int32_t curtain{}, seated{}; };
    // The curtains Walk / Collide drives through their spring fabric cards: one cable out with each command and one
    // back with each answer. Its own record of where each card is in its setup.
    struct CurtainDrive {
        std::size_t curtain{};
        std::uint64_t pending{};
        int phase{};
        double rail_frame{-1.};
        bool seated{}, discard{};
    };
    using WalkReceipt=studio::WalkReceipt;
    // Walk / Collide owns its world: nothing outside reads or writes it; the world's state leaves on its state wire.
    // Made with no arguments; the world, its roles and its map come from the saved settings.
    WalkCollideTool() = default;
    ~WalkCollideTool() override { for (auto& drive : drives_) if (drive.pending) nodus_tensor_destroy(drive.pending); }
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        WalkCollideSettings read;
        if (!read.deserialize(in)) return false;
        adopt(std::move(read));
        return true;
    }
    const char* id_cstr() const noexcept override { return "walk_collide"; }
    const char* name_cstr() const noexcept override { return "Walk / Collide"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    ToolFlow flow_role() const override { return settings_.loop_end ? ToolFlow::End : ToolFlow::None; }
    static constexpr int32_t state_pin=14, edit_pin=15, player_pin=16, avatar_pin=17, resident_place_pin=18,
                             resident_move_pin=19, ai_receipt_pin=20, poses_pin=21, samples_pin=22, cloth_pin=23, first_drive=24;
    int32_t pickup_pin() const { return first_drive+2*int32_t(drives_.size()); }
    int32_t bake_pin() const { return pickup_pin()+9; }
    int32_t actor_pin() const { return bake_pin()+(settings_.separate_bake?4:0); }
    int32_t actor_moves_pin() const { return actor_pin()+2*int32_t(settings_.actors.size()); }
    int32_t aim_pin() const { return actor_moves_pin()+(!settings_.actors.empty()||settings_.keyed_live_actors); }
    int32_t local_move_pin() const { return aim_pin()+1; }
    int32_t actor_use_pin() const {return local_move_pin()+1;}
    int32_t live_fire_pin() const {return actor_use_pin()+3;}
    int32_t actor_observation_pin() const {return live_fire_pin()+1;}
    int32_t actor_live_use_pin() const {return actor_observation_pin()+int32_t(settings_.actors.size());}
    int32_t resident_navigation_pin() const {return actor_live_use_pin()+1;}
    static int32_t configured_port_count(const WalkCollideSettings& settings) {
        return first_drive+21+2*int32_t(settings.driven.size())+(settings.separate_bake?4:0)+
            3*int32_t(settings.actors.size())+(!settings.actors.empty()||settings.keyed_live_actors)+(settings.player_journeys?2:0)+settings.player_service+3*settings.confines;
    }
    int32_t fps_pin() const {return resident_navigation_pin()+2;}
    int32_t row_port_count() const override { return fps_pin()+3+(settings_.player_journeys?2:0)+settings_.player_service+3*settings_.confines; }
    ToolRowPort row_port(int32_t pin) const override {
        if(settings_.confines&&pin==row_port_count()-3)return {ToolPortKind::Argument,0.f,.99f,"confine claim",sizeof(std::uint64_t)};
        if(settings_.confines&&pin==row_port_count()-2)return {ToolPortKind::Argument,0.f,.99f,"confine contact",sizeof(std::uint64_t)};
        if(settings_.confines&&pin==row_port_count()-1)return {ToolPortKind::Return,1.f,.99f,"occupant",sizeof(std::uint64_t)};
        if(pin==fps_pin())return {ToolPortKind::Return,1.f,.99f,"FPS navigation",sizeof(navigation::Position)};
        if(pin==fps_pin()+1)return {ToolPortKind::Argument,0.f,.99f,"FPS route",sizeof(std::uint64_t)};
        if(pin==fps_pin()+2)return {ToolPortKind::Return,1.f,.99f,"FPS result",sizeof(navigation::JourneyResult)};
        if(settings_.player_journeys&&pin==fps_pin()+3)return {ToolPortKind::Argument,0.f,.99f,"player journey route",sizeof(std::uint64_t)};
        if(settings_.player_journeys&&pin==fps_pin()+4)return {ToolPortKind::Return,1.f,.99f,"player journey result",sizeof(navigation::PlayerJourneyResult)};
        if(settings_.player_service&&pin==fps_pin()+5)return {ToolPortKind::Return,1.f,.99f,"player service use",sizeof(machines::InventoryServiceOrder)};
        if(pin==resident_navigation_pin())return {ToolPortKind::Return,1.f,.99f,"Resident navigation",sizeof(navigation::ResidentNavigationReport)};
        if(pin==resident_navigation_pin()+1)return {ToolPortKind::Argument,0.f,.99f,"Resident journey plan",sizeof(std::uint64_t)};
        if(pin==actor_live_use_pin())return {ToolPortKind::Return,1.f,.99f,"live actor use",sizeof(studio::machines::LiveUseIntent)};
        if(pin>=actor_observation_pin())return {ToolPortKind::Return,1.f,.99f,
            actor_observation_names_.at(pin-actor_observation_pin()).c_str(),sizeof(ActorWalkObservation)};
        if(pin==live_fire_pin())return {ToolPortKind::Return,1.f,.99f,"live fire",sizeof(studio::machines::LiveFireIntent)};
        if(pin==actor_use_pin())return {ToolPortKind::Argument,0.f,.99f,"admitted use",sizeof(studio::machines::AdmittedUse)};
        if(pin==actor_use_pin()+1)return {ToolPortKind::Return,1.f,.99f,"actor use ray",sizeof(studio::machines::ActorUseRay)};
        if(pin==actor_use_pin()+2)return {ToolPortKind::Argument,0.f,.99f,"actor unclaimed use",sizeof(studio::machines::ActorUseRay)};
        if(pin==local_move_pin())return {ToolPortKind::Return,1.f,.99f,"local move",sizeof(studio::machines::MapOrder)};
        if(pin==aim_pin())return {ToolPortKind::Return,1.f,.99f,"control aim",sizeof(studio::machines::InventoryPickupRay)};
        if((!settings_.actors.empty()||settings_.keyed_live_actors) && pin>=actor_pin()) {
            if(pin==actor_moves_pin())return {ToolPortKind::Return,1.f,.99f,"actor moves",settings_.keyed_live_actors?sizeof(studio::machines::MapActorMovement):sizeof(studio::machines::MapOrder)};
            const auto index=pin-actor_pin();
            const bool receipt=index%2;
            return {receipt?ToolPortKind::Return:ToolPortKind::Argument,receipt?1.f:0.f,.99f,
                    actor_ports_.at(index).c_str(),receipt?sizeof(WalkReceipt):sizeof(WalkOrder)};
        }
        if(settings_.separate_bake) {
            if(pin==bake_pin()) return {ToolPortKind::Argument,0.f,.98f,"bake walk order",sizeof(WalkOrder)};
            if(pin==bake_pin()+1) return {ToolPortKind::Return,1.f,.98f,"bake walk receipt",sizeof(WalkReceipt)};
            if(pin==bake_pin()+2) return {ToolPortKind::Return,1.f,.98f,"bake navigation",sizeof(navigation::Position)};
            if(pin==bake_pin()+3) return {ToolPortKind::Return,1.f,.98f,"bake camera",sizeof(std::uint64_t)};
        }
        if (pin == pickup_pin()+8) return {ToolPortKind::Argument,0.f,.98f,"journey tick",sizeof(navigation::JourneyTick)};
        if (pin == pickup_pin()+6) return {ToolPortKind::Argument,0.f,.97f,"journey plan",sizeof(std::uint64_t)};
        if (pin == pickup_pin()+7) return {ToolPortKind::Return,1.f,.97f,"journey result",sizeof(navigation::JourneyResult)};
        if (pin == pickup_pin()+3) return {ToolPortKind::Argument,0.f,.93f,"lift key",1};
        if (pin == pickup_pin()+4) return {ToolPortKind::Return,1.f,.95f,"lift buttons",sizeof(freight::Request)};
        if (pin == pickup_pin()+5) return {ToolPortKind::Argument,0.f,.95f,"lift car",sizeof(freight::State)};
        if (pin == pickup_pin()+2) return {ToolPortKind::Return,1.f,.93f,"navigation",sizeof(navigation::Position)};
        if (pin == pickup_pin())
            return {ToolPortKind::Return,1.f,.1f,"pickup ray",sizeof(studio::machines::InventoryPickupRay)};
        if (pin == pickup_pin()+1)
            return {ToolPortKind::Argument,0.f,.1f,"unclaimed use",sizeof(studio::machines::InventoryPickupRay)};
        if (pin>=first_drive) {
            const bool answer=(pin-first_drive)%2==1;
            return {answer?ToolPortKind::Argument:ToolPortKind::Return,answer?0.f:1.f,.95f,
                    answer?"curtain answer":"curtain command",sizeof(uint64_t)};
        }
        if (pin==ai_receipt_pin) return {ToolPortKind::Return,1.f,.06f,"AI receipt",sizeof(Receipt)};
        if (pin==poses_pin) return {ToolPortKind::Return,1.f,.08f,"poses",sizeof(uint64_t)};
        if (pin==cloth_pin) return {ToolPortKind::Return,1.f,.1f,"curtain cloth",sizeof(uint64_t)};
        if (pin==samples_pin) return {ToolPortKind::Return,1.f,.09f,"curtain samples",sizeof(uint64_t)};
        if (pin==resident_move_pin) return {ToolPortKind::Return,1.f,.05f,"Resident move",sizeof(studio::machines::MapOrder)};
        if (pin==resident_place_pin)
            return {ToolPortKind::Argument,0.f,.05f,"Resident place",sizeof(studio::machines::ResidentPlace)};
        if (pin==avatar_pin) return {ToolPortKind::Argument,0.f,.04f,"avatar pose",sizeof(Edit)};
        if (pin==player_pin) return {ToolPortKind::Return,1.f,.04f,"player commands",sizeof(PlayerCommand)};
        if (pin==edit_pin) return {ToolPortKind::Argument,0.f,.01f,"edits",sizeof(Edit)};
        if (pin==state_pin) return {ToolPortKind::Return,1.f,.01f,"walk state",sizeof(uint64_t)};
        if (pin==13) return {ToolPortKind::Return,1.f,.02f,"door openings",sizeof(uint64_t)};
        if (pin==12) return {ToolPortKind::Return,1.f,.03f,"walker place",sizeof(studio::machines::WalkerPlace)};
        if (pin==11) return {ToolPortKind::Argument,0.f,.03f,"door to open",sizeof(int32_t)};
        if (pin==10) return {ToolPortKind::Argument,0.f,.02f,"curtain seat",sizeof(CurtainSeat)};
        if (pin==9) return {ToolPortKind::Argument,0.f,.05f,"vane heading",sizeof(double)};
        if (pin==8) return {ToolPortKind::Argument,0.f,.1f,"geometry override",sizeof(uint64_t)};
        if (pin==7) return {ToolPortKind::Return,1.f,.1f,"walker",sizeof(uint64_t)};
        if (pin==6) return {ToolPortKind::Argument,0.f,.5f,"player control",sizeof(PlayerControl)};
        if (pin==3) return {ToolPortKind::Argument,0.f,.7f,"AI motion",sizeof(AiMotion)};
        if (pin==4) return {ToolPortKind::Argument,0.f,.9f,"walk_order",sizeof(WalkOrder)};
        if (pin==5) return {ToolPortKind::Return,1.f,.9f,"walk_receipt",sizeof(WalkReceipt)};
        constexpr const char* names[]{"resident_order","resident_receipt","avatar_pose"};
        return {pin ? ToolPortKind::Return : ToolPortKind::Argument, pin ? 1.f : 0.f,
                pin == 2 ? .7f : .3f, names[pin], pin ? sizeof(Receipt) : sizeof(Order)};
    }
    void execute_stack(ToolStackContext& context) override {
        const auto world = world_;
        if (!world || !context.object) return;
        world->physics_object = context.object;   // the vertical law's fields (WalkState::physics_object)
        // The walk's vertical step is one law call, answered in the same tick by the table's loop. The table is
        //   flow_loop | walk_collide | flow_break (walk_done) | flow_if walk_physics_ask | vertical law | flow_end | end
        // (walk_done, walk_physics_ask: float64, 1 value each; both optional). A pass first completes the step the
        // previous pass asked; commands are taken only while no step awaits its answer; the doors and curtains
        // move, and the wires publish, once per tick (the first and the last pass). With no loop in the table the
        // step is completed at the start of the next tick's pass instead.
        if (world->vertical_pending()) world->finish_vertical();
        const bool first_pass=!continuing_;
        auto& route_actor=settings_.separate_bake?bake_actor_:static_cast<WalkActor&>(*world);
        const auto& lift=settings_.lift;
        if (first_pass && lift.enabled() && context.row_ports) {
            const auto& p=*context.row_ports;
            size_t used{};
            for (uint8_t held{};p.consume(p.host,pickup_pin()+3,&held,1,&used);)
                if (used==1) { has_key_=held!=0; station_dirty_=true; }
            for (freight::State s{};p.consume(p.host,pickup_pin()+5,&s,sizeof(s),&used);)
                if (used==sizeof(s) && std::isfinite(s.height) && s.height>=0 && s.height<=lift.travel+1e-6) {
                    freight::apply(*world,lift,car_,s);
                    car_=s; lift_live_=true;
                }
        }
        bool blocked=false;
        if (const auto* ports = context.row_ports) {
            std::size_t used{};
            for (Edit edit{}; !(blocked=world->vertical_pending()) && ports->consume(ports->host,edit_pin,&edit,sizeof(edit),&used);)
                if (used==sizeof(edit)) apply(*world,edit);
            // The machines' claims on their own spaces and the contacts they solve there: the newest of each machine.
            if (settings_.confines && !blocked) for (const int which : {3,2})
                for (std::uint64_t handle{}; ports->consume(ports->host,row_port_count()-which,&handle,sizeof(handle),&used);) {
                    if (used!=sizeof(handle) || !handle) continue;
                    const auto g=machines::claim_numbers(handle);
                    if (g.empty()) continue;
                    auto confine=std::ranges::find(world->confines,int(g[0]),&Confine::machine);
                    if (confine==world->confines.end()) confine=world->confines.insert(confine,Confine{int(g[0])});
                    if (which==3) {
                        if (const auto claim=machines::ConfineClaim::of(g)) {
                            confine->contact=claim->contact;confine->low=claim->low;confine->high=claim->high;
                        }
                    } else if (g.size()==14 && std::ranges::all_of(g,[](double v){return std::isfinite(v);})) {
                        confine->foot={g[1],g[2]};confine->height=g[3];confine->slope={g[4],g[5]};confine->belt={g[6],g[7]};
                        std::copy(g.begin()+8,g.begin()+12,confine->free.begin());
                        confine->solved_gone={g[12],g[13]};
                        confine->solved=true;
                    }
                }
            // The Avatar Projector's pose for the Resident's body.
            for (Edit edit{}; !(blocked=world->vertical_pending()) && ports->consume(ports->host,avatar_pin,&edit,sizeof(edit),&used);)
                if (used==sizeof(edit) && edit.kind==Edit::pose && avatar_pose_>0) {
                    edit.index=avatar_pose_;
                    apply(*world,edit);
                }
        }
        if(context.row_ports && settings_.keyed_live_actors)service_keyed_actors(*world,*context.row_ports,context.dt,first_pass);
        if (context.row_ports && !actor_states_.empty()) service_actors(*world,*context.row_ports,context.tick_id);
        if (first_pass) resident_stride_.pass(context.dt);
        if (resident_ && context.row_ports && !(blocked=blocked||world->vertical_pending())) {
            const auto& ports = *context.row_ports;
            std::size_t size{};
            // The Resident's entry from the House Map: adopted unless it is the echo of a move not yet applied there.
            for (studio::machines::ResidentPlace place{};
                 ports.consume(ports.host,resident_place_pin,&place,sizeof(place),&size);)
                if (size==sizeof(place)) {
                    resident_place_.present=place.present;
                    resident_place_.flags=place.flags;
                    if(int64_t(place.tag)>=move_tag_ || !place.present ||
                       (int64_t(place.flags)&(studio::machines::map_console::frozen|studio::machines::map_console::banned|studio::machines::map_console::unconscious))) {
                        resident_place_=place;
                        move_tag_=int64_t(place.tag);
                    }
                }
            if (!avatar_placed_ && resident_place_.present && ports.can_publish(ports.host,2,1)) {
                const auto receipt=run_resident({},*world,ports);
                avatar_placed_=ports.publish(ports.host,2,&receipt,sizeof(receipt))!=0;
            }
            if(first_pass && avatar_placed_) service_resident_journey(*world,ports,context.dt);
            Order order{};
            if (!resident_journey_.active() && !resident_journey_result_ && ports.can_publish(ports.host,1,1) && ports.can_publish(ports.host,2,1) &&
                ports.consume(ports.host,0,&order,sizeof(order),&size)) {
                if (size != sizeof(order)) throw std::runtime_error("Invalid Resident walk order");
                const auto receipt = run_resident(order,*world,ports);
                if (!ports.publish(ports.host,1,&receipt,sizeof(receipt)) ||
                    !ports.publish(ports.host,2,&receipt,sizeof(receipt)))
                    throw std::runtime_error("Cannot publish the Resident walk receipt");
            }
        }
        const auto& object = *context.object;
        uint64_t count{};
        const char* storage{};
        // Every walk order on the edge is applied in order, each answered on the receipt edge.
        if (const auto* ports = context.row_ports) {
            WalkOrder order{};
            std::size_t used{};
            while (!(blocked=blocked||world->vertical_pending()) && ports->can_publish(ports->host,5,1) &&
                   ports->consume(ports->host,4,&order,sizeof(order),&used)) {
                if (used != sizeof(order)) throw std::runtime_error("Invalid walk order");
                const auto result=local_admission_blocked_?-2:order.command.operation==WalkOperation::fire
                    ? (queue_fire(*world,*world,{},*ports)?0:-2):world->apply(order.command);
                const WalkReceipt receipt{order.ticket,result};
                if (!ports->publish(ports->host,5,&receipt,sizeof(receipt)))
                    throw std::runtime_error("Cannot publish the walk receipt");
            }
            if(settings_.separate_bake && !journey_.active() && !journey_result_ && !bake_receipt_ && !bake_camera_pending_) {
                if (!(blocked=blocked||world->vertical_pending()) && ports->can_publish(ports->host,bake_pin()+1,1) &&
                       ports->consume(ports->host,bake_pin(),&order,sizeof(order),&used)) {
                    if(used!=sizeof(order)) throw std::runtime_error("Invalid bake walk order");
                    const auto result=world->apply(bake_actor_,order.command);
                    bake_receipt_=WalkReceipt{order.ticket,result};
                    bake_camera_pending_=result==0;
                }
            }
        }
        // The Game I/O's control frames for this tick: the latest movement, every look added. Look, then walk, on
        // the player's world; each command goes out on the player wire, or there alone when it belongs to the Resident.
        double motion_dt=journey_.active() ? 0. : context.dt;
        if (const auto* ports=context.row_ports; ports && player_ && !(blocked=blocked||world->vertical_pending())) {
            if (first_pass && (settings_.separate_bake || (!frozen_ && !swapped_))) {
                if (!settings_.separate_bake && journey_result_ && ports->can_publish(ports->host,pickup_pin()+7,1) &&
                    ports->publish(ports->host,pickup_pin()+7,&*journey_result_,sizeof(*journey_result_)))
                    journey_result_.reset();
                if (!journey_.active() && !journey_result_) {
                    std::uint64_t handle{};
                    std::size_t used{};
                    if (ports->consume(ports->host,pickup_pin()+6,&handle,sizeof(handle),&used)) {
                        if (auto plan=read_journey_plan(handle,used)) {
                            journey_.start(plan->first,std::move(plan->second));
                            motion_dt=0.;
                        }
                    }
                }
                navigation::JourneyTick clock{};
                std::size_t used{};
                if (!bake_camera_pending_ && (!journey_result_ || ports->can_publish(ports->host,pickup_pin()+7,1)) &&
                    ports->consume(ports->host,pickup_pin()+8,&clock,sizeof(clock),&used) &&
                    used==sizeof(clock) && std::isfinite(clock.seconds)) {
                    // The recorded DVI interval is simulation time. Rendering
                    // delays change the arrival time of this FIFO token only.
                    const auto dt=std::clamp(clock.seconds,0.,.1);
                    if (settings_.separate_bake && journey_result_) {
                        if (ports->publish(ports->host,pickup_pin()+7,&*journey_result_,sizeof(*journey_result_)))
                            journey_result_.reset();
                    } else if (journey_.active()) {
                        motion_dt=dt;
                        if (clock.cancel) journey_result_=journey_.cancel(*world,route_actor,clock.ticket);
                        else journey_result_=journey_.tick(*world,route_actor,dt);
                        if (settings_.separate_bake) bake_camera_pending_=true;
                    }
                }
            }
            PlayerControl control{};
            std::size_t used{};
            for (studio::machines::InventoryPickupRay ray{};
                 ports->consume(ports->host,pickup_pin()+1,&ray,sizeof(ray),&used);)
                if (used==sizeof(ray) && !frozen_ && !swapped_ && !local_admission_blocked_) {
                    if (settings_.ladder.use(*world,ray.eye,ray.direction,ray.reach)) {
                        if (std::getenv("NODUS_VIDEO_PROFILE"))
                            std::fprintf(stderr,"[weather ladder] eye=%.3f %.3f %.3f\n",world->position[0],world->position[1],world->position[2]);
                        continue;
                    }
                    const int order=freight::press(lift,car_,ray.eye,ray.direction,ray.reach,lift.aboard(*world,car_));
                    if (!order) world->use(ray.eye,ray.direction,ray.reach,ray.blocked_pose);
                    else if (has_key_ && lift_live_) { station_order_=order; station_dirty_=true; }
                }
            std::vector<std::array<double,4>> fire_looks;
            for (PlayerControl frame{}; !world->vertical_pending() && ports->consume(ports->host,6,&frame,sizeof(frame),&used);) {
                if (used!=sizeof(frame)) throw std::runtime_error("Invalid player control frame");
                control=merge_control(control,frame);
                if(int64_t(frame[6])&signals::player_fire)
                    fire_looks.push_back({control[2],control[3],control[4],control[5]});
            }
            const bool manual=control[0]!=0. || control[1]!=0. || (std::int64_t(control[6])&signals::player_jump);
            if (first_pass) service_fps_route(*world,*ports,manual,context.dt);
            if (control[7]!=0. && fps_route_.empty() && !frozen_ && !local_admission_blocked_ &&
                (settings_.separate_bake || (!journey_.active() && !journey_result_)) &&
                !world->vertical_pending()) {
                const double dt=resident_stride_.take(context.dt), sensitivity=world->sensitivity>0.?world->sensitivity:1.;
                double applied_x{},applied_y{};
                if(!swapped_)for(const auto& checkpoint:fire_looks) {
                    const double x=checkpoint[0]+checkpoint[2]/sensitivity,y=checkpoint[1]+checkpoint[3]/sensitivity;
                    const WalkCommand aim{WalkOperation::look,{x-applied_x,y-applied_y}};
                    if(aim.parameters[0]||aim.parameters[1]) {
                        world->apply(aim);
                        const PlayerCommand sent{0u,0u,aim};
                        if(ports->can_publish(ports->host,player_pin,1))ports->publish(ports->host,player_pin,&sent,sizeof(sent));
                    }
                    queue_fire(*world,*world,{},*ports);
                    applied_x=x;applied_y=y;
                }
                const WalkCommand look{WalkOperation::look,{control[2]+control[4]/sensitivity-applied_x,
                                                            control[3]+control[5]/sensitivity-applied_y}};
                const auto flags=int64_t(control[6]);
                const WalkCommand walk{WalkOperation::walk,{std::clamp(dt,1e-4,.1),control[0],control[1],
                                                             double(flags & ~(signals::player_pickup|signals::player_fire))}};
                for (const auto* command:{&look,&walk}) {
                    if (command==&look && !look.parameters[0] && !look.parameters[1]) continue;
                    if (command==&walk && dt<=0.) continue;
                    if (!swapped_) world->apply(*command);
                    const PlayerCommand sent{swapped_?1u:0u,0u,*command};
                    if (ports->can_publish(ports->host,player_pin,1))
                        ports->publish(ports->host,player_pin,&sent,sizeof(sent));
                    if (command==&look && (flags & signals::player_pickup)) press_as_player(*world,*ports);
                }
                if (!look.parameters[0] && !look.parameters[1] && (flags & signals::player_pickup)) press_as_player(*world,*ports);
            }
        }
        if (const auto* ports=context.row_ports; ports) {
            while (!pickups_.empty() && ports->can_publish(ports->host,pickup_pin(),1) &&
                   ports->publish(ports->host,pickup_pin(),&pickups_.front(),sizeof(pickups_.front())))
                pickups_.pop_front();
            while(!fire_pending_.empty()&&ports->can_publish(ports->host,live_fire_pin(),1)&&
                  ports->publish(ports->host,live_fire_pin(),&fire_pending_.front(),sizeof(fire_pending_.front())))
                fire_pending_.pop_front();
            if(first_pass) {
                using namespace studio::machines;
                std::size_t used{};
                const bool has_handler=!ports->connected||ports->connected(ports->host,actor_use_pin()+1);
                for(AdmittedUse request{};(!has_handler||ports->can_publish(ports->host,actor_use_pin()+1,1))&&
                    ports->consume(ports->host,actor_use_pin(),&request,sizeof(request),&used);) {
                    if(used!=sizeof(request)||!request.actor.valid())continue;
                    const ActorUseRay aimed{aim_ray(*world,request.eye,request.direction),request.actor};
                    if(!has_handler) {
                        if(!request.actor.guest)use_unclaimed_actor(*world,aimed.ray);
                    }
                    else if(!ports->publish(ports->host,actor_use_pin()+1,&aimed,sizeof(aimed)))
                        throw std::runtime_error("Cannot publish the admitted actor use ray");
                }
                for(ActorUseRay event{};ports->consume(ports->host,actor_use_pin()+2,&event,sizeof(event),&used);) {
                    if(used!=sizeof(event)||!event.actor.valid()||event.actor.guest)continue;
                    use_unclaimed_actor(*world,event.ray);
                }
            }
        }
        // The doors and curtains move in the walker's own tick, by the time it is given.
        if (first_pass && motion_dt>0.) world->move_doors(motion_dt);
        if (const auto* ports=context.row_ports) {
            if (first_pass) drive_curtains(*world,*ports,motion_dt);
            // A door another machine opens (the pond ground's failed aquarium hatch).
            std::size_t used{};
            for (int32_t door{};ports->consume(ports->host,11,&door,sizeof(door),&used);)
                if (used==sizeof(door) && door>=0) world->apply({WalkOperation::open_door,{double(door)}});
            // The walker's place and the doors' openings, when they change, to the machines that need them.
            const studio::machines::WalkerPlace place{world->position[0],world->position[1],world->position[2],
                                                      world->height()};
            if (std::memcmp(&place,&place_,sizeof(place)) && ports->can_publish(ports->host,12,1) &&
                ports->publish(ports->host,12,&place,sizeof(place))) place_=place;
            if (settings_.confines && ports->can_publish(ports->host,row_port_count()-1,1)) {
                const auto eye=world->eye();
                const auto* in=world->confine_at(world->position);
                const Point2 gone=in ? in->gone : Point2{};
                auto signal=walk_tensor(NODUS_DTYPE_F64,std::vector<double>{eye[0],eye[1],eye[2],world->yaw,world->pitch,
                    world->velocity[0],world->velocity[1],world->position[1]-world->height(),gone[0],gone[1]});
                if (!ports->publish(ports->host,row_port_count()-1,&signal,sizeof(signal))) nodus_tensor_destroy(signal);
            }
            std::vector<double> openings;
            for (const auto& door:world->doors)
                openings.push_back(door.open==door.initial?0.:std::clamp((door.value-door.initial)/(door.open-door.initial),0.,1.));
            if (openings!=openings_ && ports->can_publish(ports->host,13,1)) {
                auto signal=walk_tensor(NODUS_DTYPE_F64,openings);
                if (ports->publish(ports->host,13,&signal,sizeof(signal))) openings_=std::move(openings);
                else nodus_tensor_destroy(signal);
            }
        }
        // The weather vane turns to the heading the heavens send.
        if (const auto* ports=context.row_ports) {
            std::size_t used{};
            for (double heading{};ports->consume(ports->host,9,&heading,sizeof(heading),&used);)
                if (used==sizeof(heading) && std::isfinite(heading)) world->turn_vane(heading);
        }
        {
            AiMotion motion{};
            const auto* ports=context.row_ports;
            std::size_t used{};
            if (ports && !(blocked=blocked||world->vertical_pending()) && (!controller_ || ports->can_publish(ports->host,2,1)) &&
                ports->consume(ports->host,3,&motion,sizeof(motion),&used) && used==sizeof(motion)) {
                if (motion.resident && controller_) {
                    Order order{double(++ai_sequence_),static_cast<double>(motion.command.operation)};
                    std::copy(motion.command.parameters.begin(),motion.command.parameters.end(),order.begin()+2);
                    const auto receipt=run_resident(order,*world,*ports);
                    if (!ports->publish(ports->host,2,&receipt,sizeof(receipt)))
                        throw std::runtime_error("Cannot update the Resident Avatar Projector");
                    if (ports->can_publish(ports->host,ai_receipt_pin,1))
                        ports->publish(ports->host,ai_receipt_pin,&receipt,sizeof(receipt));
                } else if (!motion.resident) world->apply(motion.command);
                ++ai_count_;
            }
            context.succeeded=true;
        }
        // The Geometry Filter's override, through the pose output board: one value per instance, revision last;
        // a revision alone clears it.
        if (const auto* ports=context.row_ports) {
            uint64_t signal{};
            std::size_t used{};
            while (ports->consume(ports->host,8,&signal,sizeof(signal),&used)) {
                NodusTensorDesc desc{};
                std::vector<double> override;
                if (used==sizeof(signal) && nodus_tensor_describe(signal,&desc)==NODUS_OK &&
                    desc.dtype==NODUS_DTYPE_F64 && desc.rank==1 && desc.shape[0]) {
                    override.resize(desc.shape[0]);
                    const auto bytes=int64_t(override.size()*sizeof(double));
                    if (nodus_tensor_read(signal,0,override.data(),bytes)!=bytes) override.clear();
                }
                if (used==sizeof(signal)) nodus_tensor_destroy(signal);
                if (override.empty()) throw std::runtime_error("Walk / Collide received an invalid geometry override");
                world->geometry_override_revision=static_cast<uint64_t>(override.back());
                override.pop_back();
                world->geometry_override.assign(override.begin(),override.end());
            }
        }
        // The loop's exit: no vertical step awaits the law and no command was held back for one. A walker whose law
        // never answers is given up after a few passes rather than looped on.
        blocked=blocked||world->vertical_pending();
        // Every live actor's walk takes a pass of its own on top of the limit.
        if (blocked && ++passes_>16+int(keyed_actors_.size())) { world->cancel_vertical(); blocked=false; }
        const bool final=!blocked;
        if (auto* done=walk_column(context.object,"walk_done")) {
            *done=final?1.:0.;
            continuing_=!final;
        }
        if (final) passes_=0;
        if (const auto* p=context.row_ports; final && p && lift.enabled()) {
            const bool riding=lift.aboard(*world,car_);
            station_dirty_|=riding!=riding_;
            if (station_dirty_ && p->can_publish(p->host,pickup_pin()+4,1)) {
                const freight::Request request{has_key_?station_order_:0,riding,has_key_};
                if (p->publish(p->host,pickup_pin()+4,&request,sizeof(request))) {
                    if (std::getenv("NODUS_VIDEO_PROFILE"))
                        std::fprintf(stderr,"[lift station] key=%d aboard=%d command=%d eye=%.2f %.2f %.2f\n",
                            int(has_key_),int(riding),request.command,world->position[0],world->position[1],world->position[2]);
                    station_order_=0; station_dirty_=false; riding_=riding;
                }
            }
        }
        if (const auto* p=context.row_ports; final && p) {
            const navigation::Position at{world->position[0],world->position[1],world->position[2],world->height(),
                car_.height,car_.direction,has_key_,lift.enabled() && lift.aboard(*world,car_),
                car_.bottom,car_.top,car_.gate>=1.,lift_live_};
            if (p->can_publish(p->host,pickup_pin()+2,1)) p->publish(p->host,pickup_pin()+2,&at,sizeof(at));
            if (!frozen_ && !swapped_ && !local_admission_blocked_ && p->can_publish(p->host,fps_pin(),1))
                p->publish(p->host,fps_pin(),&at,sizeof(at));
        }
        if (const auto* p=context.row_ports; final && p && settings_.separate_bake &&
            p->can_publish(p->host,bake_pin()+2,1)) {
            const navigation::Position at{bake_actor_.position[0],bake_actor_.position[1],bake_actor_.position[2],bake_actor_.height()};
            // The ordinary walk receipt follows the resulting position on
            // the navigation wire. A new route can only start after that move.
            if(p->publish(p->host,bake_pin()+2,&at,sizeof(at)) && bake_receipt_ &&
                p->can_publish(p->host,bake_pin()+1,1) &&
                p->publish(p->host,bake_pin()+1,&*bake_receipt_,sizeof(*bake_receipt_))) bake_receipt_.reset();
        }
        // The walker wire: eye, heading, then every part pose, to the Player Camera.
        if (const auto* ports=context.row_ports; final && ports) {
            const auto camera=[&](int pin,const WalkActor& actor) {
                if(ports->connected&&!ports->connected(ports->host,pin))return false;
                if(!ports->can_publish(ports->host,pin,1))return false;
                const auto eye=world->eye(actor), heading=world->heading(actor);
                std::vector<double> walker{eye[0],eye[1],eye[2],heading[0],heading[1],heading[2]};
                walker.reserve(6+16*world->poses.size());
                for (const auto& pose : world->poses) walker.insert(walker.end(),pose.begin(),pose.end());
                if (settings_.separate_bake && pin==7 && live_camera_sent_==walker) return true;
                auto signal=walk_tensor(NODUS_DTYPE_F64,walker);
                if (ports->publish(ports->host,pin,&signal,sizeof(signal))) {
                    if (pin==7) {
                        if (ports->connected && ports->connected(ports->host,aim_pin()))
                            aim_pending_=aim_ray(*world);
                        if (settings_.separate_bake) live_camera_sent_=std::move(walker);
                    }
                    return true;
                }
                nodus_tensor_destroy(signal);
                return false;
            };
            camera(7,*world);
            if(settings_.separate_bake && bake_camera_pending_ && camera(bake_pin()+3,bake_actor_))
                bake_camera_pending_=false;
            if (aim_pending_ && ports->can_publish(ports->host,aim_pin(),1) &&
                ports->publish(ports->host,aim_pin(),&*aim_pending_,sizeof(*aim_pending_))) aim_pending_.reset();
        }
        if (const auto* ports=context.row_ports; ports && final) {
            send_local_move(*world,*ports);
            send_state(*world,*ports);
        }
    }
private:
    bool queue_fire(const WalkWorld& world,const WalkActor& actor,std::string_view identity,const ToolRowPortAccess& ports) {
        if((ports.connected&&!ports.connected(ports.host,live_fire_pin()))||identity.size()>=64)return false;
        studio::machines::LiveFireIntent event{};
        std::copy(identity.begin(),identity.end(),event.identity.begin());
        event.eye=world.eye(actor);event.direction=world.heading(actor);
        fire_pending_.push_back(event);
        return true;
    }
    void use_unclaimed_actor(WalkWorld& world,const studio::machines::InventoryPickupRay& ray) {
        // Global doors and curtains use the accepted actor's ray. A ladder ride or freight trip
        // needs that actor's own moving walker and keyed station state; never use the local walker.
        WalkActor actor{};actor.position=ray.eye;
        const auto& lift=settings_.lift;
        if(settings_.ladder.aimed(ray.eye,ray.direction,ray.reach)||
           freight::press(lift,car_,ray.eye,ray.direction,ray.reach,lift.aboard(actor,car_)))return;
        world.use(ray.eye,ray.direction,ray.reach,ray.blocked_pose);
    }
    // The same reach and oriented collider test used when the house's inventory was aimed from the old scene.
    // Capture this on the walker's tick: later inventory turns may take the request without reading the walker.
    studio::machines::InventoryPickupRay aim_ray(const WalkWorld& world) const {
        return aim_ray(world,world.eye(),world.heading());
    }
    studio::machines::InventoryPickupRay aim_ray(const WalkWorld& world,const Vec& eye,const Vec& heading) const {
        studio::machines::InventoryPickupRay ray{eye,heading,2.8,-1};
        for (const auto& door : world.doors) {
            if (door.pose < 0 || std::size_t(door.pose) >= world.poses.size()) continue;
            if (const auto hit=door.cabinet_hit(ray.eye,ray.direction,world.poses[door.pose]); hit && *hit < ray.reach) {
                ray.reach=*hit;
                ray.blocked_pose=door.pose;
            }
        }
        for (const auto& box : world.colliders) {
            if (box.pose < 0 || std::size_t(box.pose) >= world.poses.size()) continue;
            if (const auto hit=box.ray_hit(world.poses[box.pose],ray.eye,ray.direction,ray.reach)) {
                ray.reach=*hit;
                ray.blocked_pose=box.pose;
            }
        }
        return ray;
    }
    // The player's use: by the player's own hand unless the receivers are swapped, and told with the other commands.
    void press_as_player(WalkWorld& world,const ToolRowPortAccess& ports) {
        if (!swapped_) queue_pickup(world,ports);
        const PlayerCommand sent{swapped_?1u:0u,0u,{WalkOperation::use}};
        if (ports.can_publish(ports.host,player_pin,1)) ports.publish(ports.host,player_pin,&sent,sizeof(sent));
    }
    void queue_pickup(WalkWorld& world,const ToolRowPortAccess& ports) {
        const auto ray=aim_ray(world);
        if (ports.connected && !ports.connected(ports.host,pickup_pin()))
            world.use(ray.eye,ray.direction,ray.reach,ray.blocked_pose);
        else pickups_.push_back(ray);
    }
    static double* walk_column(const ToolTableObject* object,const char* name) {
        if (!object || !object->field) return nullptr;
        uint64_t count{};
        const char* storage{};
        auto* data=object->field(object->host,name,&count,&storage);
        return data && count>=1 && storage && std::string_view(storage)=="float64" ? static_cast<double*>(data) : nullptr;
    }
    // The Resident's walk: its own walker on this world, its feet and room back to the House Map as a move.
    static std::optional<std::pair<navigation::JourneyHeader,std::vector<Vec>>> read_journey_plan(
        std::uint64_t handle,std::size_t used,std::uint64_t offset=0) {
        NodusTensorDesc desc{};
        navigation::JourneyHeader header{};
        std::vector<Vec> points;
        const bool valid=used==sizeof(handle) && handle && nodus_tensor_describe(handle,&desc)==NODUS_OK &&
            desc.dtype==NODUS_DTYPE_U8 && desc.rank==1 && desc.shape[0]>=offset+sizeof(header) &&
            nodus_tensor_read(handle,offset,&header,sizeof(header))==sizeof(header) &&
            header.count<=(desc.shape[0]-offset-sizeof(header))/sizeof(Vec) &&
            desc.shape[0]==offset+sizeof(header)+header.count*sizeof(Vec);
        if(valid) {
            points.resize(static_cast<std::size_t>(header.count));
            if((!points.empty() && nodus_tensor_read(handle,offset+sizeof(header),points.data(),points.size()*sizeof(Vec))!=
                static_cast<int64_t>(points.size()*sizeof(Vec))) ||
               std::ranges::any_of(points,[](const Vec& p){
                   return !std::ranges::all_of(p,[](double x){return std::isfinite(x);});
               }))points.clear();
        }
        if(handle)nodus_tensor_destroy(handle);
        if(!valid)return {};
        return std::pair{header,std::move(points)};
    }
    void service_fps_route(WalkWorld& world,const ToolRowPortAccess& ports,bool manual,double dt) {
        using namespace navigation;
        if (fps_result_ && ports.can_publish(ports.host,fps_pin()+2,1) &&
            ports.publish(ports.host,fps_pin()+2,&*fps_result_,sizeof(*fps_result_))) fps_result_.reset();
        const bool allowed=!frozen_ && !swapped_ && !local_admission_blocked_ &&
                           (settings_.separate_bake || !journey_.active());
        if (fps_route_.empty() && !fps_result_) {
            std::uint64_t handle{};
            std::size_t bytes{};
            if (ports.consume(ports.host,fps_pin()+1,&handle,sizeof(handle),&bytes)) {
                fps_route_=take_fps_route(handle,bytes);
                fps_leg_=0;
            }
        }
        if (fps_route_.empty()) return;
        auto& leg=fps_route_[fps_leg_];
        const auto ticket=leg.plan.ticket;
        if (manual || !allowed) {
            if (fps_follower_.active()) fps_result_=fps_follower_.cancel(world,ticket);
            else fps_result_=JourneyResult{ticket,leg.plan.room,leg.plan.portal,0,JourneyAction::cancelled,world.eye()};
            fps_route_.clear();
            return;
        }
        if (!fps_follower_.active()) {
            const auto offset=world.position-leg.plan.departure_eye;
            if (leg.plan.action==JourneyAction::blocked || leg.spline.empty() ||
                (fps_leg_==0 && dot(offset,offset)>WalkState::radius*WalkState::radius)) {
                fps_result_=JourneyResult{ticket,leg.plan.room,leg.plan.portal,0,JourneyAction::blocked,world.eye()};
                fps_route_.clear();
                return;
            }
            fps_follower_.start(leg.plan,std::move(leg.spline),true);
        }
        if (auto result=fps_follower_.tick(world,dt)) {
            if (!result->status || ++fps_leg_==fps_route_.size()) {
                fps_result_=*result;
                fps_route_.clear();
            }
        }
    }

    void service_resident_journey(WalkWorld& world,const ToolRowPortAccess& ports,double dt) {
        using namespace studio::machines;
        const auto authorized=resident_place_.present && !(int64_t(resident_place_.flags)&(map_console::frozen|map_console::banned|map_console::unconscious));
        auto& actor=resident_actor_;
        const int pin=resident_navigation_pin();
        const auto power_allowed=[&]{return authorized && resident_journey_supply_.powered && resident_journey_supply_.connected && resident_journey_supply_.socket;};
        const auto synchronize=[&] {
            const Vec feet=resident_place_.feet;
            if(dot(feet-(actor.position-Vec{0.,actor.height(),0.}),feet-(actor.position-Vec{0.,actor.height(),0.}))>1e-12) {
                actor={};
                actor.position=feet+Vec{0.,actor.height(),0.};
                actor.yaw=world.yaw;
            }
        };
        if(!resident_journey_.active() && !resident_journey_result_)synchronize();
        std::uint64_t handle{};std::size_t used{};
        if(ports.consume(ports.host,pin+1,&handle,sizeof(handle),&used)) {
            navigation::ResidentJourneyKind kind{};
            NodusTensorDesc desc{};
            if(used==sizeof(handle)&&handle&&nodus_tensor_describe(handle,&desc)==NODUS_OK&&
               desc.dtype==NODUS_DTYPE_U8&&desc.rank==1&&
               nodus_tensor_read(handle,0,&kind,sizeof(kind))==sizeof(kind)) {
                if(kind==navigation::ResidentJourneyKind::supply) {
                    HalSupply supply{};
                    if(desc.shape[0]==sizeof(kind)+sizeof(supply)&&nodus_tensor_read(handle,sizeof(kind),&supply,sizeof(supply))==sizeof(supply))
                        resident_journey_supply_=supply;
                } else if(kind==navigation::ResidentJourneyKind::plan && !resident_journey_.active() && !resident_journey_result_) {
                    auto plan=read_journey_plan(handle,used,sizeof(kind));handle=0;
                    if(plan) {
                        const auto& header=plan->first;
                        const auto difference=actor.position-header.departure_eye;
                        if(!power_allowed() || header.room!=int(resident_place_.room) || dot(difference,difference)>.02*.02 ||
                           header.action==navigation::JourneyAction::blocked || plan->second.empty()) {
                            resident_journey_result_=navigation::JourneyResult{header.ticket,header.room,header.portal,0,
                                navigation::JourneyAction::blocked,world.eye(actor),int(resident_place_.room)};
                        } else {
                            resident_route_ticket_=header.ticket;
                            resident_journey_.start(header,std::move(plan->second));
                        }
                    }
                }
            }
            if(handle)nodus_tensor_destroy(handle);
        }
        const auto allowed=power_allowed();
        if(resident_journey_.active()) {
            if(!allowed) {
                resident_journey_result_=resident_journey_.cancel(world,actor,resident_route_ticket_);
                if(!authorized)synchronize();
                if(resident_journey_result_) {
                    resident_journey_result_->eye=world.eye(actor);
                    resident_journey_result_->arrival_room=int(resident_place_.room);
                }
            }
            else if(dt>0. && std::isfinite(dt) && ports.can_publish(ports.host,resident_move_pin,1) &&
                    ports.can_publish(ports.host,2,1)) {
                const auto previous=resident_place_.feet;
                const auto previous_room=int64_t(resident_place_.room);
                resident_journey_result_=resident_journey_.tick(world,actor,std::min(dt,.1));
                const auto next=actor.position-Vec{0.,actor.height(),0.};
                auto room=previous_room;
                if(const auto crossing_to=crossing(room,actor.position,actor.height()))room=*crossing_to;
                if(previous!=next || room!=previous_room) {
                    MapOrder move{MapOrder::occupant,0,room,0,++move_tag_};
                    move.feet=next;std::ranges::copy(std::string_view("Resident"),move.identity.begin());
                    if(!ports.publish(ports.host,resident_move_pin,&move,sizeof(move)))
                        throw std::runtime_error("Cannot publish Resident journey motion");
                    resident_place_.room=double(room);
                    resident_place_.feet=next;
                }
                const Receipt body{double(resident_route_ticket_),0.,double(room),next[0],next[1],next[2],actor.yaw,actor.height()};
                if(!ports.publish(ports.host,2,&body,sizeof(body)))throw std::runtime_error("Cannot publish Resident journey pose");
                if(resident_journey_result_) {
                    const auto expected=resident_journey_result_->arrival_room;
                    resident_journey_result_->arrival_room=int(room);
                    if(expected!=room)resident_journey_result_->status=0;
                }
            }
        }
        if(ports.connected && ports.connected(ports.host,pin) && ports.can_publish(ports.host,pin,1)) {
            const navigation::ActorNavigation present{{actor.position[0],actor.position[1],actor.position[2],actor.height()},
                int(resident_place_.room),static_cast<std::uint32_t>(resident_place_.flags),bool(resident_place_.present)};
            const bool completed=resident_journey_result_ && (!allowed || int64_t(resident_place_.tag)>=move_tag_);
            const auto changed=[&]{
                if(!resident_report_)return true;
                const auto& last=*resident_report_;
                return last.room!=present.room || last.flags!=present.flags || last.present!=present.present ||
                    last.position.x!=present.position.x || last.position.y!=present.position.y || last.position.z!=present.position.z ||
                    last.position.height!=present.position.height;
            };
            if(completed || changed()) {
                navigation::ResidentNavigationReport report{present};
                if(completed) {
                    if(!allowed)resident_journey_result_->status=0;
                    report.result=*resident_journey_result_;report.completed=true;
                }
                if(ports.publish(ports.host,pin,&report,sizeof(report))) {
                    resident_report_=present;
                    if(completed)resident_journey_result_.reset();
                }
            }
        }
    }
    Receipt run_resident(const Order& order,WalkWorld& world,const ToolRowPortAccess& ports) {
        namespace map=studio::machines::map_console;
        const auto& place=resident_place_;
        if (!place.present || resident_journey_.active()) return {order[0],-3.};
        const Vec feet{place.feet[0],place.feet[1],place.feet[2]};
        auto& actor=resident_actor_;
        const auto delta=feet-(actor.position-Vec{0,actor.height(),0});
        if (dot(delta,delta)>1e-12 || order[0]==0.) {
            actor={};
            actor.position=feet+Vec{0,actor.height(),0};
            actor.yaw=world.yaw;
        }
        int result=-2;
        auto room=int64_t(place.room);
        WalkCommand command{};
        std::copy(order.begin()+2,order.end(),command.parameters.begin());
        auto& p=command.parameters;
        const double op=order[1];
        const auto flags=int64_t(place.flags);
        const bool allowed=!(flags & (map::frozen | map::banned | map::unconscious));
        auto next=feet;
        if (allowed && std::all_of(p.begin(),p.end(),[](double value) { return std::isfinite(value); })) {
            if (op==0.) result=0;   // Read the authoritative pose without advancing it.
            else if (op==static_cast<double>(WalkOperation::look) && std::abs(p[0])<=8192. && std::abs(p[1])<=8192.)
                command.operation=WalkOperation::look;
            else if (op==static_cast<double>(WalkOperation::use)) command.operation=WalkOperation::use;
            else if(op==static_cast<double>(WalkOperation::fire))result=queue_fire(world,actor,"Resident",ports)?0:-2;
            else if (op==static_cast<double>(WalkOperation::dial) && p[0]>=0. && p[0]==std::floor(p[0]) &&
                     p[1]>=0. && p[1]<=1.) command.operation=WalkOperation::dial;
            else if (op==static_cast<double>(WalkOperation::stop)) command.operation=WalkOperation::stop;
            else if (op==static_cast<double>(WalkOperation::walk) && p[0]>0. && p[0]<=1./30. &&
                     std::hypot(p[1],p[2])<=1.000001 && p[3]>=0. && p[3]<=15. && p[3]==std::floor(p[3]))
                command.operation=WalkOperation::walk;
            if (command.operation!=WalkOperation{}) {
                result=world.apply(actor,command);
                if (const auto target=crossing(room,actor.position,actor.height())) room=*target;
                next=actor.position-Vec{0,actor.height(),0};
                studio::machines::MapOrder move{studio::machines::MapOrder::occupant,0,room,0,++move_tag_};
                move.feet={next[0],next[1],next[2]};
                std::ranges::copy(std::string_view("Resident"),move.identity.begin());
                if (ports.can_publish(ports.host,resident_move_pin,1))
                    ports.publish(ports.host,resident_move_pin,&move,sizeof(move));
                resident_place_.room=double(room);
                resident_place_.feet={next[0],next[1],next[2]};
            }
        }
        return {order[0],static_cast<double>(result),static_cast<double>(room),next[0],next[1],next[2],actor.yaw,
                actor.height()};
    }
    void apply(WalkWorld& world,const Edit& edit) {
        const auto& v=edit.values;
        switch (edit.kind) {
        case Edit::pose:
            if (edit.index>=0 && std::size_t(edit.index)<world.poses.size()) {
                auto& pose=world.poses[std::size_t(edit.index)];
                for (int i=0;i<16;++i) pose[i]=float(v[i]);
                for (auto& box:world.colliders) if (box.pose==edit.index) box.update(pose);
            }
            break;
        case Edit::terrain_bottom: world.minimum[1]=std::min(world.minimum[1],v[0]); break;
        case Edit::actor:
            world.position={v[0],v[1],v[2]};
            world.yaw=v[3];
            world.pitch=v[4];
            world.eye_level=v[5];
            world.velocity={};
            world.vertical_velocity=0.;
            break;
        case Edit::door:
            if (edit.index>=0 && std::size_t(edit.index)<world.doors.size()) {
                auto& door=world.doors[std::size_t(edit.index)];
                door.value=v[0];
                door.target=v[1];
                door.locked=v[2]!=0.;
                door.update(0.,world.poses);
                ++world.motion_revision;
            }
            break;
        case Edit::actor_admission:
            if(edit.index==-1)local_admission_blocked_=v[0]!=0.;
            else if(edit.index>=0&&std::size_t(edit.index)<actor_states_.size())actor_states_[edit.index].blocked=v[0]!=0.;
            break;
        case Edit::keyed_seat: {
            if(!settings_.keyed_live_actors)break;
            const auto seat=keyed_edit_value<KeyedActorSeat>(edit);
            const auto identity=std::string(seat.identity.data(),std::ranges::find(seat.identity,'\0')-seat.identity.begin());
            if(defer_while_leaving(identity,edit))break;
            if(identity.empty()||seat.room<0||std::size_t(seat.room)>=settings_.places.size()||keyed_actors_.contains(identity))break;
            WalkActor actor{};actor.position=seat.eye;actor.yaw=std::atan2(seat.direction[2],seat.direction[0]);actor.pitch=std::asin(std::clamp(seat.direction[1],-1.,1.));
            actor.contacts.assign(world.colliders.size(),Collider::none);
            auto entry=keyed_actors_.emplace(identity,ActorState{std::move(actor),seat.room}).first;
            entry->second.session=seat.session;
            keyed_pending_[identity].moved=true;break;
        }
        // Controls waiting for one actor merge as the local player's do: the latest movement, every look, each shot aimed.
        case Edit::keyed_control: {
            if(!settings_.keyed_live_actors)break;
            const auto control=keyed_edit_value<KeyedActorControl>(edit);
            const auto identity=std::string(control.identity.data(),std::ranges::find(control.identity,'\0')-control.identity.begin());
            if(defer_while_leaving(identity,edit)||!keyed_actors_.contains(identity))break;
            auto& work=keyed_pending_[identity];
            work.control=merge_control(work.control,control.control);
            work.controlled=true;
            if(int64_t(control.control[6])&signals::player_fire)
                work.fire_looks.push_back({work.control[2],work.control[3],work.control[4],work.control[5]});
            break;
        }
        case Edit::keyed_service: {
            if(!settings_.player_service)break;
            const auto request=keyed_edit_value<machines::KeyedActorService>(edit);
            const auto id=std::string(request.identity.data(),std::ranges::find(request.identity,'\0')-request.identity.begin());
            const auto at=keyed_actors_.find(id);
            if(!request.session || !request.ticket || request.target<0 || !request.actor.valid() || request.actor.guest ||
               at==keyed_actors_.end() || at->second.session!=request.session)break;
            auto& work=keyed_pending_[id];
            if(!work.departing)
                work.service.push_back({request.ticket,request.actor,machines::inventory_use,request.target});
            break;
        }
        case Edit::keyed_leave: {
            if(!settings_.keyed_live_actors)break;
            const auto key=keyed_edit_value<WalkActorIdentity>(edit);
            const auto identity=std::string(key.data(),std::ranges::find(key,'\0')-key.begin());
            if(defer_while_leaving(identity,edit)||!keyed_actors_.contains(identity))break;
            auto& work=keyed_pending_[identity];
            work.moved=work.departing=true;break;
        }
        case Edit::player_gate:
            frozen_=v[0]!=0.;
            swapped_=v[1]!=0.;
            break;
        }
    }
    // The world's state on its wire whenever it differs from what was last sent; a curtain's cloth only when it changed.
    void send_state(const WalkWorld& world,const ToolRowPortAccess& ports) {
        // The poses alone, for the Phong board's draw: a U8 record of 16 floats each, sent when they move.
        if (world.poses!=sent_poses_ && ports.can_publish(ports.host,poses_pin,1)) {
            const uint64_t shape[]{world.poses.size()*sizeof(Mat)};
            const auto record=nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
            if (record && nodus_tensor_write(record,0,world.poses.data(),int64_t(shape[0]))==int64_t(shape[0]) &&
                ports.publish(ports.host,poses_pin,&record,sizeof(record))) sent_poses_=world.poses;
            else if (record) nodus_tensor_destroy(record);
        }
        // Each curtain's pose track sample (its frame), for the Phong raster row's curtain input, when one changes.
        {
            std::vector<double> samples;
            for (const auto& curtain:world.curtains) samples.push_back(double(curtain.sample()));
            if (!samples.empty() && samples!=sent_samples_ && ports.can_publish(ports.host,samples_pin,1)) {
                auto record=walk_tensor(NODUS_DTYPE_F64,samples);
                if (ports.publish(ports.host,samples_pin,&record,sizeof(record))) sent_samples_=samples;
                else nodus_tensor_destroy(record);
            }
        }
        // Each driven curtain's cloth as it moves, for the curtain mesh row: F64 [curtain, live revision, positions...].
        cloth_mesh_sent_.resize(world.curtains.size(),~std::uint64_t{});
        for (std::size_t i=0;i<world.curtains.size();++i) {
            const auto& curtain=world.curtains[i];
            if (curtain.positions.empty() || curtain.live_revision==cloth_mesh_sent_[i] || !ports.can_publish(ports.host,cloth_pin,1)) continue;
            std::vector<double> record{double(i),double(curtain.live_revision)};
            record.insert(record.end(),curtain.positions.begin(),curtain.positions.end());
            auto tensor=walk_tensor(NODUS_DTYPE_F64,record);
            if (ports.publish(ports.host,cloth_pin,&tensor,sizeof(tensor))) cloth_mesh_sent_[i]=curtain.live_revision;
            else nodus_tensor_destroy(tensor);
        }
        namespace w=studio::machines::walk_state;
        state_.assign(w::header,0.);
        for (int i=0;i<3;++i) state_[w::position+i]=world.position[i];
        state_[w::yaw]=world.yaw;
        state_[w::pitch]=world.pitch;
        state_[w::eye_level]=world.eye_level;
        state_[w::lean]=world.lean_distance;
        state_[w::velocity]=world.velocity[0];
        state_[w::velocity+1]=world.velocity[1];
        state_[w::vertical_velocity]=world.vertical_velocity;
        state_[w::grounded]=world.grounded;
        state_[w::motion_revision]=double(world.motion_revision);
        state_[w::override_revision]=double(world.geometry_override_revision);
        state_[w::minimum_y]=world.minimum[1];
        state_[w::vane_heading]=world.vane_heading;
        state_[w::ai_sequence]=double(ai_count_);
        state_[w::poses]=double(world.poses.size());
        state_[w::doors]=double(world.doors.size());
        state_[w::curtains]=double(world.curtains.size());
        state_[w::overrides]=double(world.geometry_override.size());
        for (const auto& pose:world.poses) state_.insert(state_.end(),pose.begin(),pose.end());
        for (const auto& door:world.doors) state_.insert(state_.end(),{door.value,door.target,double(door.locked)});
        for (const auto& curtain:world.curtains)
            state_.insert(state_.end(),{curtain.frame,double(curtain.target_open),curtain.level,
                                        curtain.dial_frame?double(*curtain.dial_frame):-1.,double(curtain.live_revision)});
        state_.insert(state_.end(),world.geometry_override.begin(),world.geometry_override.end());
        cloth_sent_.resize(world.curtains.size(),~std::uint64_t{});
        std::vector<std::size_t> cloths;
        for (std::size_t i=0;i<world.curtains.size();++i)
            if (world.curtains[i].live_revision!=cloth_sent_[i] && !world.curtains[i].positions.empty()) cloths.push_back(i);
        if ((state_==sent_ && cloths.empty()) || !ports.can_publish(ports.host,state_pin,1)) return;
        auto packet=state_;
        packet[w::cloths]=double(cloths.size());
        for (const auto i:cloths) {
            const auto& cloth=world.curtains[i].positions;
            packet.push_back(double(i));
            packet.push_back(double(cloth.size()));
            packet.insert(packet.end(),cloth.begin(),cloth.end());
        }
        auto signal=walk_tensor(NODUS_DTYPE_F64,packet);
        if (!ports.publish(ports.host,state_pin,&signal,sizeof(signal))) {
            nodus_tensor_destroy(signal);
            return;
        }
        sent_.swap(state_);
        for (const auto i:cloths) cloth_sent_[i]=world.curtains[i].live_revision;
    }

    // Each curtain's spring fabric card: its configuration once fitted, its substeps, then a tick per walker tick
    // carrying the rails where the curtain's track has moved them. One command in flight per card; its answer is the
    // card's fabric positions, which become the curtain's cloth.
    void drive_curtains(WalkWorld& world,const ToolRowPortAccess& ports,double dt) {
        using namespace nodus::gpu;
        std::size_t used{};
        for (CurtainSeat seat{}; ports.consume(ports.host,10,&seat,sizeof(seat),&used);) {
            if (used!=sizeof(seat)) continue;
            for (auto& drive : drives_) if (int32_t(drive.curtain)==seat.curtain && drive.seated!=(seat.seated!=0)) {
                drive.seated=seat.seated!=0;
                drive.phase=0;
                drive.rail_frame=-1.;
                drive.discard=drive.pending!=0;   // a command still with the card: its answer is dropped
                world.curtains[drive.curtain].positions.clear();
            }
        }
        for (std::size_t k=0;k<drives_.size();++k) {
            auto& drive=drives_[k];
            auto& motion=world.curtains[drive.curtain];
            const int out=first_drive+2*int(k), in=out+1;
            for (uint64_t reply{}; drive.pending && ports.consume(ports.host,in,&reply,sizeof(reply),&used);) {
                nodus_tensor_destroy(std::exchange(drive.pending,0));
                std::vector<double> positions(kFabricBatch);
                const auto bytes=int64_t(positions.size()*sizeof(double));
                const bool valid=used==sizeof(reply) && reply && nodus_tensor_read(reply,0,positions.data(),bytes)==bytes &&
                    std::ranges::all_of(positions,[](double v) { return std::isfinite(v); });
                if (reply) nodus_tensor_destroy(reply);
                if (std::exchange(drive.discard,false) || !drive.seated) continue;
                if (!valid) throw std::runtime_error("The curtain card published an invalid fabric position tensor");
                if (drive.phase<2) ++drive.phase;
                else {
                    motion.positions=std::move(positions);
                    ++motion.live_revision;
                }
            }
            if (!drive.seated || drive.pending || dt<=0. || !ports.can_publish(ports.host,out,1)) continue;
            const auto count=motion.nodes_per_leaf*2;
            const auto frame=static_cast<std::size_t>(motion.frame);
            const auto next=std::min(frame+1,static_cast<std::size_t>(motion.close_frame));
            const auto point_at=[&](std::size_t node,int coordinate) {
                return std::lerp(motion.rails[(frame*count+node)*6+coordinate],
                                 motion.rails[(next*count+node)*6+coordinate],motion.frame-frame);
            };
            const auto each_node=[&](auto write) {
                for (std::size_t index=0;index<count;++index) {
                    const auto leaf=index/motion.nodes_per_leaf;
                    const auto slot=leaf*kFabricNodes+index%motion.nodes_per_leaf;
                    write(index,slot,leaf*motion.nodes_per_leaf);
                }
            };
            const auto rail_value=[&](std::size_t index,std::size_t slot,std::size_t leaf,int binding,int axis) {
                if (binding==0) return point_at(index,axis);
                const auto neighbor=static_cast<std::size_t>(motion.configuration[slot*kFabricFields+17+binding-18]);
                return point_at(leaf+neighbor,axis)-point_at(index,axis);
            };
            std::vector<std::uint64_t> shape;
            std::vector<double> value;
            if (drive.phase==0) {
                shape={kFabricNetworks,kFabricNodes,kFabricFields};
                value=motion.configuration;
                each_node([&](auto index,auto slot,auto leaf) {
                    auto* row=value.data()+slot*kFabricFields;
                    for (int axis=0;axis<3;++axis) {
                        row[axis]=point_at(index,axis+3);
                        row[8+axis]=rail_value(index,slot,leaf,0,axis);
                        for (int direction=0;direction<4;++direction)
                            if (row[33+direction])
                                row[21+direction*3+axis]=rail_value(index,slot,leaf,18+direction,axis);
                    }
                });
            } else if (drive.phase==1) {
                shape={2};
                value={3.,8.};
            } else if (drive.rail_frame!=motion.frame) {
                // The tick with the track's rails: dt, then the anchor and the four rest offsets, NaN where unchanged.
                shape={6,std::uint64_t(kFabricBatch)};
                value.assign(std::size_t(6)*kFabricBatch,std::numeric_limits<double>::quiet_NaN());
                value[0]=dt;
                constexpr int bindings[5]{0,18,19,20,21};
                for (int row=0;row<5;++row) {
                    auto* column=value.data()+std::size_t(row+1)*kFabricBatch;
                    each_node([&](auto index,auto slot,auto leaf) {
                        if (bindings[row]!=0 && !motion.configuration[slot*kFabricFields+33+bindings[row]-18]) return;
                        for (int axis=0;axis<3;++axis)
                            column[slot*3+axis]=rail_value(index,slot,leaf,bindings[row],axis);
                    });
                }
            } else value={dt};
            const auto command=nodus_tensor_create(NODUS_DTYPE_F64,int(shape.size()),shape.data());
            const auto bytes=int64_t(value.size()*sizeof(double));
            if (!command || nodus_tensor_write(command,0,value.data(),bytes)!=bytes ||
                !ports.publish(ports.host,out,&command,sizeof(command))) {
                if (command) nodus_tensor_destroy(command);
                continue;
            }
            drive.pending=command;
            if (drive.phase!=1) drive.rail_frame=motion.frame;
        }
    }

    // The settings the row was given become its running state: a world of its own, its roles, its drives, its map.
    void adopt(WalkCollideSettings read) {
        for (auto& drive : drives_) if (drive.pending) nodus_tensor_destroy(drive.pending);
        drives_.clear();
        pickups_.clear();
        fire_pending_.clear();
        aim_pending_.reset();
        live_camera_sent_.clear();
        settings_ = std::move(read);
        world_ = std::make_shared<WalkWorld>(settings_.world);
        start(*world_, settings_);
        bake_actor_=static_cast<const WalkActor&>(*world_);
        bake_receipt_.reset();
        keyed_actors_.clear();keyed_pending_.clear();route_refusal_.reset();
        actor_ports_.clear();actor_observation_names_.clear();actor_states_.clear();actor_pending_.reset();actor_cursor_=0;
        for(const auto& seat:settings_.actors) {
            actor_ports_.push_back(seat.identity+" order");actor_ports_.push_back(seat.identity+" receipt");
            actor_observation_names_.push_back(seat.identity+" observation");
            WalkActor actor=static_cast<const WalkActor&>(*world_);
            actor.position=seat.eye;
            actor_states_.push_back({std::move(actor),seat.room});
        }
        lift_live_=has_key_=riding_=false;
        station_order_=0; station_dirty_=true; car_={};
        journey_={}; journey_result_.reset();
        fps_route_.clear(); fps_follower_={}; fps_result_.reset(); fps_leg_=0;
        resident_journey_={};resident_journey_result_.reset();resident_route_ticket_=0;resident_journey_supply_={};resident_report_.reset();
        if (settings_.lift.enabled()) {
            world_->colliders.resize(world_->colliders.size()+freight::guard_count);
            freight::fit_guards(*world_,settings_.lift,car_);
        }
        resident_ = settings_.resident;
        controller_ = settings_.controller;
        player_ = settings_.player;
        local_room_ = settings_.local_room;
        local_sent_room_ = -1;
        avatar_pose_ = settings_.avatar_pose;
        for (const auto curtain : settings_.driven) drives_.push_back({std::size_t(curtain)});
        crossings_.clear();
        const auto place = [&](const std::string& name) {
            const auto found = std::ranges::find_if(settings_.places,[&](const WalkPlace& p) { return p.name==name; });
            return found==settings_.places.end() ? int64_t(-1) : int64_t(found-settings_.places.begin());
        };
        for (const auto& edge : settings_.crossings) crossings_.push_back({place(edge.from),place(edge.to),edge.approach});
    }
    // The world as the walker starts: its colliders fitted to their poses, its dial curtains at their dials, its start
    // spawn (a step back from the eye where a floor supports it) and direction, and the vertical law's fixed inputs.
    static void start(WalkWorld& world, const WalkCollideSettings& given) {
        for (auto& box : world.colliders)
            box.update(box.pose>0 && std::size_t(box.pose)<world.poses.size() ? world.poses[std::size_t(box.pose)] : identity);
        for (auto& curtain : world.curtains)
            if (!curtain.amounts.empty()) curtain.set_level(curtain.amounts[std::size_t(curtain.sample())]);
        const auto direction=given.target-given.eye;
        if (dot(direction,direction)>0.) {
            world.start_direction=direction;
            const Vec setback=given.eye-Vec{direction[0],0,direction[2]}*.34;
            const bool supported=std::any_of(world.surfaces.begin(),world.surfaces.end(),[&](const Support& surface) {
                return std::abs(surface.origin[1]-(setback[1]-given.authored_eye))<.046 && surface.contains(setback[0],setback[2]);
            });
            world.spawn=supported?setback:given.eye;
            world.stand_at_spawn();
        }
        const auto set=[&](const char* name,double value) {
            if (const auto found=world.physics_in.find(name); found!=world.physics_in.end()) world.inputs[found->second]=value;
        };
        set("radius",WalkState::radius);
        set("minimum_x",world.minimum[0]); set("maximum_x",world.maximum[0]);
        set("minimum_y",world.minimum[1]+WalkActor::eye_height-WalkState::radius); set("maximum_y",world.maximum[1]);
        set("minimum_z",world.minimum[2]); set("maximum_z",world.maximum[2]);
    }
    // The place somebody put down here stands in, wherever he was before; -1 on no ground of the map's.
    int64_t place_under(const Vec& position,double height) const {
        for (std::size_t i=0;i<settings_.places.size();++i)
            for (const auto& s:settings_.places[i].surfaces)
                if (std::abs(position[1]-height-s.origin[1])<.075 && s.contains(position[0],position[2])) return int64_t(i);
        return -1;
    }
    // Which place the walker's feet put it in when it leaves `room`: the map's crossings, a fixed part of its build.
    std::optional<int64_t> crossing(int64_t at,const Vec& position,double height) const {
        if (at<0 || std::size_t(at)>=settings_.places.size()) return std::nullopt;
        const auto on=[&](const WalkPlace& p) {
            return std::any_of(p.surfaces.begin(),p.surfaces.end(),[&](const Support& s) {
                return std::abs(position[1]-height-s.origin[1])<.075 && s.contains(position[0],position[2]);
            });
        };
        if (on(settings_.places[std::size_t(at)])) return std::nullopt;
        double distance=std::numeric_limits<double>::infinity();
        int64_t target=-1;
        for (const auto& edge:crossings_) {
            if (edge.from!=at && edge.to!=at) continue;
            const auto next=edge.from==at?edge.to:edge.from;
            if (next<0 || !on(settings_.places[std::size_t(next)])) continue;
            const auto delta=edge.approach-position;
            if (dot(delta,delta)>=distance) continue;
            distance=dot(delta,delta);
            target=next;
        }
        if (target<0) return std::nullopt;
        return target;
    }
    // Only the local walker's accepted position is published here. The bake
    // actor and independent actor orders have their own output fibers.
    void send_local_move(const WalkWorld& world,const ToolRowPortAccess& ports) {
        if (!player_) return;
        if (const auto room=crossing(local_room_,world.position,world.height())) local_room_=*room;
        if (local_room_<0) {
            const auto found=std::ranges::find_if(settings_.places,[&](const WalkPlace& place) {
                return std::ranges::any_of(place.surfaces,[&](const Support& support) {
                    return std::abs(world.position[1]-world.height()-support.origin[1])<.075 &&
                        support.contains(world.position[0],world.position[2]);
                });
            });
            if (found==settings_.places.end()) return;
            local_room_=found-settings_.places.begin();
        }
        if (!ports.can_publish(ports.host,local_move_pin(),1)) return;
        const auto feet=world.position-Vec{0.,world.height(),0.};
        if (local_room_==local_sent_room_ && feet==local_sent_feet_) return;
        studio::machines::MapOrder move{studio::machines::MapOrder::occupant,0,local_room_};
        move.feet=feet;
        if (ports.publish(ports.host,local_move_pin(),&move,sizeof(move))) {
            local_sent_room_=local_room_;
            local_sent_feet_=feet;
        }
    }
    struct ResolvedCrossing { int64_t from{}, to{}; Vec approach{}; };

    // A player's control moves them by the time since their last one, however often the table runs. After a pause it is
    // worth the run it came in: standing still saves up no steps.
    struct Stride {
        double since{1.};
        void pass(double dt) { if(dt>0.&&std::isfinite(dt))since=std::min(since+dt,1.); }
        double take(double dt) { const double worth=since<=.1?since:dt;since=0.;return worth; }
    };
    struct ActorState { WalkActor actor; std::int64_t room; bool observed{},blocked{}; Stride stride{}; std::uint64_t session{}; };
    struct KeyedPending {
        PlayerControl control{};
        std::deque<machines::InventoryOrder> service;
        std::vector<std::array<double,4>> fire_looks;
        std::vector<Edit> after_leave;
        bool controlled{},due{},moved{},departing{};
        navigation::PlayerJourneySeat route_seat{};
        std::vector<navigation::FpsRouteLeg> route;
        navigation::JourneyFollower follower;
        std::optional<navigation::PlayerJourneyResult> route_result;
        std::size_t route_leg{};
        bool route_due{};
    };
    struct ActorPending { std::size_t index; WalkReceipt receipt; bool moved{},observed{}; };
    bool send_actor_observation(WalkWorld& world,const ToolRowPortAccess& ports,std::size_t index,WalkReceipt receipt,uint64_t tick) {
        const int pin=actor_observation_pin()+int(index);
        if(!ports.connected||!ports.connected(ports.host,pin))return true;
        const auto& state=actor_states_[index];
        const ActorWalkObservation observation{receipt,state.room,world.eye(state.actor),state.actor.yaw,state.actor.pitch,
            state.actor.height(),world.sensitivity,world.move_speed};
        const bool sent = ports.can_publish(ports.host,pin,1)&&ports.publish(ports.host,pin,&observation,sizeof(observation));
        const auto& identity = settings_.actors[index].identity;
        if (sent && pose_trace_.first(identity, ports)) AvatarIoTrace::pose("send", identity.c_str(), tick, observation, true);
        return sent;
    }
    bool publish_actor_move(WalkWorld& world,const ToolRowPortAccess& ports,const MapOrder& move,const WalkActor& actor,std::uint64_t keyed=0) {
        if(!ports.can_publish(ports.host,actor_moves_pin(),1))return false;
        if(!settings_.keyed_live_actors)return ports.publish(ports.host,actor_moves_pin(),&move,sizeof(move));
        const MapActorMovement movement{move,world.eye(actor),world.heading(actor),UINT64_MAX,keyed};
        return ports.publish(ports.host,actor_moves_pin(),&movement,sizeof(movement));
    }
    // An identity whose leave is not yet published keeps its later edits until the actor is gone.
    bool defer_while_leaving(const std::string& identity,const Edit& edit) {
        const auto found=keyed_pending_.find(identity);
        if(found==keyed_pending_.end()||!found->second.departing)return false;
        found->second.after_leave.push_back(edit);
        return true;
    }
    void receive_player_route(const ToolRowPortAccess& ports,WalkWorld& world) {
        if (route_refusal_) {
            if (!ports.can_publish(ports.host,fps_pin()+4,1) ||
                !ports.publish(ports.host,fps_pin()+4,&*route_refusal_,sizeof(*route_refusal_))) return;
            route_refusal_.reset();
        }
        std::uint64_t handle{};
        std::size_t bytes{};
        if (!ports.consume(ports.host,fps_pin()+3,&handle,sizeof(handle),&bytes)) return;
        navigation::PlayerJourneySeat seat{};
        auto route=navigation::take_fps_route(handle,bytes,&seat);
        if (route.empty() || !seat.session) return;
        const std::string identity(seat.identity.data(),std::ranges::find(seat.identity,'\0')-seat.identity.begin());
        const auto state=keyed_actors_.find(identity);
        if (state==keyed_actors_.end() || state->second.session!=seat.session) return;
        auto& work=keyed_pending_[identity];
        if (!work.route.empty() || work.route_result || work.departing) {
            const auto& plan=route.front().plan;
            route_refusal_=navigation::PlayerJourneyResult{seat,{plan.ticket,plan.room,plan.portal,0,
                navigation::JourneyAction::blocked,world.eye(state->second.actor)}};
            return;
        }
        work.route_seat=seat;
        work.route=std::move(route);
        work.route_leg=0;
    }
    void advance_player_route(WalkWorld& world,ActorState& state,KeyedPending& work,bool cancel,double dt) {
        using namespace navigation;
        auto& leg=work.route[work.route_leg];
        const auto& plan=leg.plan;
        std::optional<JourneyResult> result;
        if (cancel) {
            result=work.follower.cancel(world,state.actor,plan.ticket);
            if (!result) result=JourneyResult{plan.ticket,plan.room,plan.portal,0,JourneyAction::cancelled,world.eye(state.actor)};
        } else {
            if (!work.follower.active()) {
                const auto offset=world.eye(state.actor)-plan.departure_eye;
                if (plan.action==JourneyAction::blocked || (work.route_leg==0 && dot(offset,offset)>WalkState::radius*WalkState::radius))
                    result=JourneyResult{plan.ticket,plan.room,plan.portal,0,JourneyAction::blocked,world.eye(state.actor)};
                else work.follower.start(plan,std::move(leg.spline),true);
            }
            if (!result) result=work.follower.tick(world,state.actor,dt,settings_.player_service);
        }
        if (result && (!result->status || ++work.route_leg==work.route.size())) {
            work.route_result=PlayerJourneyResult{work.route_seat,*result};
            work.route.clear();
        }
    }
    // Each live actor's waiting controls are applied once a tick. A walk's vertical step ends the pass; the actors
    // still due take theirs on the tick's next passes. A blocked output holds back only its own actor.
    void service_keyed_actors(WalkWorld& world,const ToolRowPortAccess& ports,double dt,bool first_pass) {
        if(first_pass) {
            for(auto& [identity,state]:keyed_actors_)state.stride.pass(dt);
            if (settings_.player_journeys) receive_player_route(ports,world);
            for(auto& [identity,work]:keyed_pending_) {
                work.due=work.controlled;
                work.route_due=!work.route.empty();
            }
        }
        std::vector<Edit> replay;
        for(auto at=keyed_pending_.begin();at!=keyed_pending_.end()&&!world.vertical_pending();) {
            const auto& identity=at->first;auto& work=at->second;
            auto& state=keyed_actors_.at(identity);auto& actor=state.actor;
            if ((work.route_due || work.departing) && !work.route.empty() && (!work.moved || work.departing)) {
                const auto& control=work.control;
                const bool manual=work.due && ((std::int64_t(control[6])&(signals::player_jump|signals::player_fire|signals::player_pickup))
                    || std::ranges::any_of(control.begin(),control.begin()+6,[](double value){return value!=0.;}));
                work.route_due=false;
                advance_player_route(world,state,work,manual||work.departing,dt);
                if (!manual && !work.departing) {
                    work.controlled=work.due=false;work.moved=true;
                    if (world.vertical_pending()) break;
                }
            }
            if (work.route_result && (!work.moved || work.departing)) {
                if (!ports.can_publish(ports.host,fps_pin()+4,1) ||
                    !ports.publish(ports.host,fps_pin()+4,&*work.route_result,sizeof(*work.route_result))) {++at;continue;}
                work.route_result.reset();
            }
            if(work.due) {
                const auto& control=work.control;const auto flags=std::int64_t(control[6]);
                if(((flags&signals::player_fire)&&!ports.can_publish(ports.host,live_fire_pin(),1)) ||
                   ((flags&signals::player_pickup)&&!ports.can_publish(ports.host,actor_live_use_pin(),1))) { ++at;continue; }
                const auto sensitivity=world.sensitivity>0.?world.sensitivity:1.;
                double applied_x{},applied_y{};
                const auto look_to=[&](double x,double y) {
                    const WalkCommand look{WalkOperation::look,{x-applied_x,y-applied_y}};
                    if(look.parameters[0]||look.parameters[1])world.apply(actor,look);
                    applied_x=x;applied_y=y;
                };
                for(const auto& aim:work.fire_looks) {
                    look_to(aim[0]+aim[2]/sensitivity,aim[1]+aim[3]/sensitivity);
                    queue_fire(world,actor,identity,ports);
                }
                look_to(control[2]+control[4]/sensitivity,control[3]+control[5]/sensitivity);
                if(flags&signals::player_pickup) {
                    LiveUseIntent use{};std::ranges::copy(identity,use.identity.begin());
                    use.eye=world.eye(actor);use.direction=world.heading(actor);
                    if(!ports.publish(ports.host,actor_live_use_pin(),&use,sizeof(use)))throw std::runtime_error("Cannot publish admitted keyed actor use");
                }
                if(const double worth=state.stride.take(dt);worth>0.)
                    world.apply(actor,WalkCommand{WalkOperation::walk,{std::clamp(worth,1e-4,.1),control[0],control[1],double(flags&~(signals::player_pickup|signals::player_fire))}});
                work.control={};work.fire_looks.clear();
                work.controlled=work.due=false;work.moved=true;
                if(world.vertical_pending())break;
            }
            // An admitted service action uses the same physical eye,
            // heading, door and collider clipping as an ordinary Use. The
            // requested item never steers the ray. Inventory checks the hit.
            if(work.departing)work.service.clear();
            while(!work.service.empty() && ports.can_publish(ports.host,fps_pin()+5,1)) {
                const machines::InventoryServiceOrder use{work.service.front(),
                    aim_ray(world,world.eye(actor),world.heading(actor))};
                if(!ports.publish(ports.host,fps_pin()+5,&use,sizeof(use)))break;
                work.service.pop_front();
            }
            if(!work.service.empty()){++at;continue;}
            if (!work.moved) {
                if (work.controlled || !work.route.empty() || work.route_result) ++at;
                else at=keyed_pending_.erase(at);
                continue;
            }
            if(work.departing&&work.controlled) { ++at;continue; }
            if(const auto room=crossing(state.room,actor.position,actor.height()))state.room=*room;
            MapOrder move{MapOrder::occupant,0,state.room,0,++actor_move_tag_};
            move.feet=actor.position-Vec{0.,actor.height(),0.};std::ranges::copy(identity,move.identity.begin());
            if(!publish_actor_move(world,ports,move,actor,work.departing?2:1)) { ++at;continue; }
            work.moved=false;
            if(work.departing) {
                replay.insert(replay.end(),work.after_leave.begin(),work.after_leave.end());
                keyed_actors_.erase(identity);
            } else if(work.controlled || !work.route.empty() || work.route_result) { ++at;continue; }
            at=keyed_pending_.erase(at);
        }
        for(const auto& edit:replay)apply(world,edit);
    }
    // A look and a use go on at once; a step waits for the law, and the next order waits for the step.
    void service_actors(WalkWorld& world,const ToolRowPortAccess& ports,uint64_t tick) {
        for (std::size_t orders=0;orders<=4*settings_.actors.size() && service_actor(world,ports,tick);++orders) {}
    }
    // Settles the last order and takes the next. True when it took one.
    bool service_actor(WalkWorld& world,const ToolRowPortAccess& ports,uint64_t tick) {
        if(world.vertical_pending())return false;
        if(actor_pending_) {
            auto& pending=*actor_pending_;
            auto& state=actor_states_[pending.index];
            if(!pending.moved) {
                if(const auto room=crossing(state.room,state.actor.position,state.actor.height()))state.room=*room;
                const auto feet=state.actor.position-Vec{0.,state.actor.height(),0.};
                studio::machines::MapOrder move{studio::machines::MapOrder::occupant,0,state.room,0,++actor_move_tag_};
                move.feet=feet;
                std::ranges::copy(settings_.actors[pending.index].identity,move.identity.begin());
                if(!publish_actor_move(world,ports,move,state.actor))return false;
                pending.moved=true;
            }
            if(!pending.observed) {
                if(!send_actor_observation(world,ports,pending.index,pending.receipt,tick))return false;
                pending.observed=true;
                state.observed=true;
            }
            const int receipt=actor_pin()+2*int(pending.index)+1;
            if(!ports.can_publish(ports.host,receipt,1)||!ports.publish(ports.host,receipt,&pending.receipt,sizeof(pending.receipt)))return false;
            actor_pending_.reset();
        }
        for(std::size_t offset=0;offset<actor_states_.size();++offset) {
            const auto index=(actor_cursor_+offset)%actor_states_.size();
            auto& state=actor_states_[index];
            if(!state.observed) {
                if(!send_actor_observation(world,ports,index,{},tick))continue;
                state.observed=true;
            }
            const int pin=actor_pin()+2*int(index);
            WalkOrder order{};std::size_t bytes{};
            if(!ports.can_publish(ports.host,pin+1,1)||!ports.can_publish(ports.host,actor_moves_pin(),1)||
                !ports.consume(ports.host,pin,&order,sizeof(order),&bytes))continue;
            if(bytes!=sizeof(order))throw std::runtime_error("Invalid actor walk order");
            auto result=-2;
            const auto op=order.command.operation;
            const auto& parameters=order.command.parameters;
            if(!state.blocked&&std::ranges::all_of(parameters,[](double x){return std::isfinite(x);})) {
                if(op==WalkOperation::reset) {
                    state.actor={};state.actor.position=settings_.actors[index].eye;
                    state.actor.yaw=std::atan2(world.start_direction[2],world.start_direction[0]);
                    state.actor.contacts.assign(world.colliders.size(),Collider::none);
                    state.room=settings_.actors[index].room;result=0;
                } else if(op==WalkOperation::fire) {
                    result=queue_fire(world,state.actor,settings_.actors[index].identity,ports)?0:-2;
                } else if(op==WalkOperation::use&&ports.connected&&ports.connected(ports.host,actor_live_use_pin())) {
                    studio::machines::LiveUseIntent use{};
                    std::ranges::copy(settings_.actors[index].identity,use.identity.begin());
                    use.eye=world.eye(state.actor);use.direction=world.heading(state.actor);
                    if(ports.can_publish(ports.host,actor_live_use_pin(),1)&&ports.publish(ports.host,actor_live_use_pin(),&use,sizeof(use)))result=0;
                } else if(op==WalkOperation::place&&parameters[3]==1.) {      // a door between levels puts a body down here, or out of the way (seat_door.h)
                    result=world.apply(state.actor,order.command);
                    state.room=place_under(state.actor.position,state.actor.height());
                } else if(op==WalkOperation::look||op==WalkOperation::use||op==WalkOperation::stop||op==WalkOperation::dial||
                         (op==WalkOperation::walk&&parameters[0]>0.&&parameters[0]<=.1&&std::hypot(parameters[1],parameters[2])<=1.000001)) {
                    result=world.apply(state.actor,order.command);
                }
            }
            actor_cursor_=(index+1)%actor_states_.size();
            actor_pending_=ActorPending{index,{order.ticket,result},false};
            return true;
        }
        return false;
    }

    freight::State car_{};
    bool lift_live_{},has_key_{},riding_{},station_dirty_{};
    int station_order_{};
    WalkCollideSettings settings_;
    std::shared_ptr<WalkWorld> world_;
    std::vector<ResolvedCrossing> crossings_;
    std::vector<Mat> sent_poses_;
    std::vector<double> sent_samples_;
    bool resident_{}, controller_{};
    WalkActor resident_actor_;
    Stride resident_stride_;
    WalkActor bake_actor_;
    std::optional<WalkReceipt> bake_receipt_;
    bool bake_camera_pending_{};
    std::vector<double> live_camera_sent_;
    std::optional<studio::machines::InventoryPickupRay> aim_pending_;
    std::vector<std::string> actor_ports_;
    std::vector<std::string> actor_observation_names_;
    std::map<std::string,ActorState> keyed_actors_;
    std::map<std::string,KeyedPending> keyed_pending_;
    std::optional<navigation::PlayerJourneyResult> route_refusal_;
    std::vector<ActorState> actor_states_;
    AvatarIoTrace pose_trace_;
    std::optional<ActorPending> actor_pending_;
    std::size_t actor_cursor_{};
    std::int64_t actor_move_tag_{};
    std::int64_t local_room_{-1}, local_sent_room_{-1};
    Vec local_sent_feet_{};
    studio::machines::ResidentPlace resident_place_{};
    int64_t move_tag_{}, ai_sequence_{}, ai_count_{};
    bool avatar_placed_{};
    bool player_{}, frozen_{}, swapped_{}, continuing_{},local_admission_blocked_{};
    int passes_{};
    int avatar_pose_{};
    std::vector<double> state_, sent_;
    std::vector<std::uint64_t> cloth_sent_, cloth_mesh_sent_;
    std::vector<CurtainDrive> drives_;
    std::deque<studio::machines::InventoryPickupRay> pickups_;
    std::deque<studio::machines::LiveFireIntent> fire_pending_;
    studio::machines::WalkerPlace place_{std::nan(""),0.,0.,0.};
    std::vector<double> openings_;
    navigation::JourneyFollower journey_;
    navigation::JourneyFollower fps_follower_;
    std::vector<navigation::FpsRouteLeg> fps_route_;
    std::optional<navigation::JourneyResult> fps_result_;
    std::size_t fps_leg_{};
    std::optional<navigation::JourneyResult> journey_result_;
    navigation::JourneyFollower resident_journey_;
    machines::HalSupply resident_journey_supply_{};
    std::optional<navigation::ActorNavigation> resident_report_;
    std::optional<navigation::JourneyResult> resident_journey_result_;
    std::uint64_t resident_route_ticket_{};
};
} // namespace studio

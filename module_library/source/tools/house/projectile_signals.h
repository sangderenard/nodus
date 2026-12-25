#pragma once
// Projectile machine's native FIFO records and the calibre table exported
// from Engine Sim. All spatial coordinates are in the house world frame.
#include "row_settings.h"

#include <array>
#include <cstdint>
#include <vector>

namespace studio::machines {

using ShotVector = std::array<double,3>;

struct ShotRequest {
    std::uint64_t ticket{};       // correlation with the recorded panorama
    ShotVector eye{}, direction{};
    std::array<char,32> calibre{}; // canonical Engine Sim CALIBRES key
};
static_assert(sizeof(ShotRequest)==88);
// Native inventory alone supplies this identity after actual custody permits
// a shot. The legacy un-attributed request remains a separate fixed wire.
struct ActorShotRequest {
    ShotRequest request{};
    std::uint64_t actor{}, item{};
};

struct ShotCartridge {
    std::array<char,32> calibre{};
    double mass_kg{}, diameter_m{}, length_m{}, muzzle_m_s{}, hardness_pa{}, yaw_rad{};
};
static_assert(sizeof(ShotCartridge)==80);

// The regular Engine Sim Projectile/ProjectileState fields. The flight
// and terminal-law rows share one set of physical readings.
struct FlightState {
    std::uint64_t ticket{}, shot{};
    std::array<char,32> calibre{};
    ShotVector origin{}, position{}, velocity{};
    double mass_kg{}, diameter_m{}, length_m{}, hardness_pa{}, yaw_rad{}, tumble_rad_s{},
           integrity{1.}, flight_s{};
};
struct ShotLaunch {
    enum class Status : std::uint32_t { accepted, bad_request, unknown_calibre };
    Status status{Status::bad_request};
    std::uint32_t reserved{};
    FlightState state{};
};
struct ActorShotLaunch {
    ShotLaunch launch{};
    std::uint64_t actor{}, item{};
};
struct ProjectileTriggerSettings {
    std::vector<ShotCartridge> cartridges;
    std::uint64_t next_shot{1};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HPRJ"),1) && w(cartridges)(next_shot).ok;
    }
};

// The flight owner sends one advance per active projectile on the
// ballistic clock. Atmospheric readings are supplied by that owner.
struct FlightAdvance {
    FlightState state{};
    ShotVector wind_m_s{};
    double air_density_kg_m3{}, drag_coefficient{}, gravity_m_s2{}, dt_s{};
};
struct FlightSegment {
    FlightState end{};
    ShotVector start{};
    double dt_s{}, speed_m_s{}, kinetic_energy_j{};
};

// Ordered geometric entry/exit pair from the actual posed mesh owner.
// The instance is the index understood by MaterialQuery in material_library.h.
struct ProjectileTraversal {
    std::uint64_t ticket{}, shot{};
    std::uint32_t instance{}, reserved{};
    ShotVector entry{}, exit{}, normal{};
    double t_in_m{}, t_out_m{};
};

// Inputs to the terminal law after the geometry/material owner has
// resolved the Engine Sim resisting thickness and fluid path.
struct ImpactRequest {
    FlightState state{};
    ProjectileTraversal traversal{};
    double speed_m_s{}, crossed_thickness_m{}, incidence_cos{}, incidence_angle_deg{};
    double target_toughness_j_m3{}, target_hardness_pa{}, target_ductility{}, target_ricochet_angle_deg{};
    double fluid_density_kg_m3{}, fluid_drag_coefficient{}, fluid_pressure_pa{}, fluid_path_m{};
};

// The distinct numerical outputs of projectile_laws.impact_equations()
// before the owning traversal classifies damage and applies the new state.
struct ImpactCandidates {
    double effective_thickness_m{}, energy_before_j{}, work_required_j{}, normal_energy_j{},
           critical_angle_deg{}, diameter_after_m{}, ricochet_energy_spent_j{},
           ricochet_speed_after_m_s{}, ricochet_yaw_after_rad{}, ricochet_integrity_after{},
           penetration_partial_depth_m{}, solid_energy_spent_j{}, fluid_energy_spent_j{},
           penetration_speed_after_m_s{}, penetration_yaw_after_rad{},
           penetration_tumble_after_rad_s{}, penetration_integrity_after{};
};
struct ImpactResponse {
    ImpactRequest request{};
    ImpactCandidates values{};
};

// A native flight/impact adjudicator owns confirmation. The map resolves the
// actual hit instance to its authored avatar slot; the sender never chooses
// the victim. A stop request is a resolved gameplay consequence, not a damage
// inference from the authored visual weight or a client command.
struct ConfirmedAvatarImpact {
    ImpactResponse impact{};
    std::uint64_t actor{}, item{}, ordinal{};
    std::uint32_t stop_actor{}, reserved{};
};
struct AvatarHitFeedback {
    std::uint64_t ticket{}, shot{}, ordinal{}, shooter{}, victim{}, item{};
    std::uint32_t credited_hits{}, received_hits{}, stopped{}, reserved{};
    double zone_weight{};
};

// The separate continuous fluid/yaw law. For a free-air trajectory
// that already accounted for drag, the owner supplies zero fluid density
// here and advances only the yaw, so drag is charged once.
struct TumbleRequest {
    FlightState state{};
    double speed_m_s{}, fluid_density_kg_m3{}, fluid_drag_coefficient{}, dt_s{};
};
struct TumbleResponse {
    TumbleRequest request{};
    double speed_next_m_s{}, yaw_next_rad{};
};

struct PresentedAreaRequest {
    FlightState state{};
};
struct PresentedAreaResponse {
    PresentedAreaRequest request{};
    double presented_area_m2{};
};

static_assert(sizeof(FlightState)==184 && sizeof(ShotLaunch)==192 &&
              sizeof(ActorShotRequest)==104 && sizeof(ActorShotLaunch)==208 &&
              sizeof(FlightAdvance)==240 && sizeof(FlightSegment)==232 &&
              sizeof(ProjectileTraversal)==112 && sizeof(ImpactRequest)==392 &&
              sizeof(ImpactCandidates)==136 && sizeof(ImpactResponse)==528 &&
              sizeof(TumbleRequest)==216 && sizeof(TumbleResponse)==232 &&
              sizeof(PresentedAreaRequest)==184 && sizeof(PresentedAreaResponse)==192);

ITool* make_projectile_trigger();
ITool* make_projectile_trajectory_in();
ITool* make_projectile_trajectory_out();
ITool* make_projectile_impact_in();
ITool* make_projectile_impact_out();

} // namespace studio::machines

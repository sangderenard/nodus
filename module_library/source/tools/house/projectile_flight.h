#pragma once
// The native flight owner retains launch custody and correlates existing CPU
// trajectory law, exact posed geometry crossing, and actual Material Library receipts.
#include "projectile_signals.h"
#include "material_library.h"

namespace studio::machines {
struct BallisticMaterialProfile {
    double toughness_j_m3{},yield_strength_pa{},hardness_pa{},density_kg_m3{},ductility{},ricochet_angle_deg{};
    std::uint32_t has_shell{},reserved{};
    double shell_wall_m{};
};
static_assert(sizeof(BallisticMaterialProfile)==64);
struct BallisticMaterialEntry {
    std::string material,profile;
    BallisticMaterialProfile terminal{};
};
struct ProjectileFlightSettings {
    std::vector<BallisticMaterialEntry> materials;
    std::uint64_t capacity{64};
    double max_flight_s{};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        const auto version=max_flight_s>0.?2u:1u;
        if(!house::open_settings(w,house::magic("HPFL"),version)||!w(capacity)(std::uint64_t(materials.size())).ok)return false;
        for(const auto& material:materials)w(material.material)(material.profile)(material.terminal);
        if(version==2)w(max_flight_s);
        return w.ok;
    }
};
// Time and atmosphere are readings from the actual ballistic clock, never
// chosen by the flight owner. One request advances a particular active shot.
struct ProjectileFlightTick {
    std::uint64_t ticket{},shot{};
    ShotVector wind_m_s{};
    double air_density_kg_m3{},drag_coefficient{},gravity_m_s2{},dt_s{},expected_flight_s{};
    std::uint64_t geometry_stream{},geometry_sequence{};
};
struct ProjectileGeometryQuery {
    FlightSegment segment{};
    std::uint64_t geometry_stream{},geometry_sequence{};
};
// Exact existing posed traversal owner must return the first ordered complete
// entry/exit pair on the segment. A miss and unavailable geometry are distinct.
struct ProjectileGeometryResult {
    enum class Kind : std::uint32_t {miss,crossing,unavailable};
    FlightSegment segment{};
    std::uint64_t geometry_stream{},geometry_sequence{};
    Kind kind{Kind::unavailable};
    std::uint32_t reserved{};
    ProjectileTraversal traversal{};
};
struct BoundProjectileImpact {
    std::uint64_t actor{},item{},geometry_stream{},geometry_sequence{},ordinal{};
    FlightAdvance advance{};
    FlightSegment segment{};
    ProjectileTraversal traversal{};
    MaterialAnswer material{};
    BallisticMaterialProfile terminal{};
};
// The actual compiled preparation/impact/classification owner supplies the
// resolved next state. It separately publishes actual damage receipts to the map.
struct ProjectileFlightResolution {
    FlightState state{};
    std::uint64_t geometry_stream{},geometry_sequence{},ordinal{};
    std::uint32_t continued{},reserved{};
};
struct ProjectileFlightProgress {
    enum class Status : std::uint32_t {ready,stopped,geometry_unavailable,material_unavailable};
    std::uint64_t actor{},item{};
    FlightState state{};
    Status status{Status::ready};
    std::uint32_t reserved{};
};
ITool* make_projectile_flight();

struct ProjectileClockSettings {
    double period_s{},air_density_kg_m3{},drag_coefficient{},gravity_m_s2{};
    ShotVector wind_m_s{};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HPCK"),1) &&
            w(period_s)(air_density_kg_m3)(drag_coefficient)(gravity_m_s2)(wind_m_s).ok;
    }
};
ITool* make_projectile_clock();
}

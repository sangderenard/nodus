#pragma once
// The circulation belongs to the actual posed actor. Projectile resolution
// supplies the admitted wound in that actor's body-local metre frame.
#include "row_settings.h"

#include <array>
#include <limits>

namespace studio::machines {
struct AvatarVesselWound {
    enum Kind : std::uint32_t { tissue, vessel_hit };
    std::uint64_t ticket{}, shot{}, ordinal{}, actor{}, instance{};
    std::uint64_t vessel{std::numeric_limits<std::uint64_t>::max()};
    Kind kind{tissue};
    std::uint32_t reserved{};
    double aperture_m{};
    std::array<double,3> local_entry{};
    bool operator==(const AvatarVesselWound&) const=default;
};
static_assert(sizeof(AvatarVesselWound)==88);

struct AvatarCirculationHealth {
    std::uint64_t actor{};
    double volume_fraction{}, pressure{};
    std::uint32_t unconscious{}, reserved{};
    bool operator==(const AvatarCirculationHealth&) const=default;
};
static_assert(sizeof(AvatarCirculationHealth)==32);

struct AvatarVesselLine {
    enum Kind : std::uint32_t { arterial, venous, exchange, pump };
    std::uint32_t region{}, from{}, to{};
    Kind kind{arterial};
    double diameter_m{};
};
struct AvatarVesselPart {
    std::uint64_t instance{}, actor{}, pose{};
    std::uint32_t region{}, reserved{};
};

// Both the tube topology and all physical bindings are authored by the
// property package. All volumes and pressures below are normalized game
// quantities, with no claimed clinical calibration.
struct AvatarCirculationSettings {
    static constexpr std::uint64_t batch=64;
    static constexpr std::uint32_t signature=house::magic("AVCI");
    static constexpr double unconscious_pressure=.35;
    static constexpr double normalized_viscosity=50.;
    std::uint64_t actors{};
    std::vector<std::array<double,3>> junctions;
    std::vector<AvatarVesselLine> lines;
    std::vector<AvatarVesselPart> parts;
    bool write(house::Writer& w) const {
        return house::open_settings(w,signature,1) && w(actors)(junctions)(lines)(parts).ok;
    }
    bool read(house::Reader& r) {
        return house::open_settings(r,signature,1) && r(actors)(junctions)(lines)(parts).ok;
    }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return write(w) && w(std::uint64_t{}).ok;
    }
};

struct AvatarCirculationLaw {
    static constexpr std::array<const char*,14> inputs{
        "volume_a","volume_b","capacity_a","capacity_b","pump_head","radius","length",
        "step_seconds","one_way","system_volume","core_volume","core_capacity",
        "pressure_threshold","viscosity"};
    static constexpr std::array<const char*,3> outputs{"transfer","system_pressure","is_unconscious"};
};
ITool* make_avatar_circulation();
}

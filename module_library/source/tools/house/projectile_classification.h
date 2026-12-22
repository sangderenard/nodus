#pragma once
#include "projectile_signals.h"

namespace studio::machines {
// Numerical outputs of the authored Engine Sim impact classification chip.
// Retain the complete input receipt, so no result can be attributed to another
// shot or material crossing when the law chip's output arrives later.
struct ClassifiedProjectileImpact {
    ImpactResponse impact{};
    std::int64_t mode{};
    double depth_m{},energy_spent_j{},fluid_energy_j{},speed_m_s{},yaw_rad{},tumble_rad_s{},integrity{};
    bool perforated{},ricocheted{},disrupted{};
};
struct ProjectileClassificationColumns {
    static constexpr std::array<const char*,19> inputs{
        "incidence_angle","critical_angle","normal_energy","work_required","energy_before","ductility",
        "effective_thickness","partial_depth","ricochet_energy_spent","ricochet_speed","ricochet_yaw",
        "ricochet_integrity","solid_energy_spent","fluid_energy","penetration_speed","penetration_yaw",
        "penetration_tumble","penetration_integrity","tumble_before"};
    static constexpr std::array<const char*,11> outputs{
        "mode","perforated","ricocheted","penetration_depth","energy_spent","fluid_energy_after",
        "speed_after","yaw_after","tumble_after","integrity_after","disrupted"};
};
ITool* make_projectile_classification();
}

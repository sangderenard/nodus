#pragma once
#include "projectile_flight.h"
#include "projectile_classification.h"
#include "avatar_circulation.h"

namespace studio::machines {
struct ProjectileFluidBinding {
    std::uint32_t instance{},present{};
    double density_kg_m3{},drag{},pressure_pa{};
};
struct ProjectileTerminalSettings {
    std::string geometry_log;
    std::vector<ProjectileFluidBinding> fluids;
    AvatarCirculationSettings anatomy;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HPTM"),1)&&w(geometry_log)(fluids).ok&&anatomy.write(w);
    }
};
ITool* make_projectile_terminal();
}

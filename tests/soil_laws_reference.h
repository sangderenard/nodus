#pragma once
// The ground's laws in plain C++ doubles, for tests that run pond_ground without its law rows. Written by
// engine_toy/soil_laws_reference.py from the symbols of excavation_water.py; the house runs the compiled law rows, not this.
#include <algorithm>
#include <cmath>

namespace soil_laws {
// in: pore_water_l, free_water_l, pore_capacity_l, incoming_l, infiltration_limit_l, drainage_limit_l, free_capacity_l
// out: pore_next_l, free_next_l, spill_l, drained_l
inline void balance(const double* in, double* out) {
    const double pore_water_l = in[0], free_water_l = in[1], pore_capacity_l = in[2], incoming_l = in[3], infiltration_limit_l = in[4], drainage_limit_l = in[5], free_capacity_l = in[6];
    const double t0 = std::min<double>(pore_capacity_l, pore_water_l);
    const double t1 = std::min<double>(drainage_limit_l, std::min<double>(pore_capacity_l, pore_water_l));
    const double t2 = free_water_l + incoming_l + std::max<double>(0, -pore_capacity_l + pore_water_l);
    const double t3 = std::min<double>(infiltration_limit_l, std::min<double>(t2, t1 + std::max<double>(0, pore_capacity_l - t0)));
    const double t4 = std::max<double>(0, t2 - t3);
    out[0] = std::min<double>(pore_capacity_l, std::max<double>(0, t0 - t1 + t3));
    out[1] = std::min<double>(free_capacity_l, t4);
    out[2] = std::max<double>(0, -free_capacity_l + t4);
    out[3] = t1;
}
// in: donor_mass, donor_water_l, donor_pore_capacity_l, receiver_mass, gravity_open, exposed, saturation_limit, motion_limit, packing
// out: moved_mass, moved_water_l, packed_height
inline void collapse(const double* in, double* out) {
    const double donor_mass = in[0], donor_water_l = in[1], donor_pore_capacity_l = in[2], receiver_mass = in[3], gravity_open = in[4], exposed = in[5], saturation_limit = in[6], motion_limit = in[7], packing = in[8];
    const double t0 = std::min<double>(1, std::max<double>(0, -saturation_limit + std::min<double>(1, donor_water_l/std::max<double>(1.0/1000000000000.0, donor_pore_capacity_l)))/std::max<double>(1.0/1000000000000.0, 1 - saturation_limit));
    const double t1 = std::min<double>(donor_mass, std::min<double>(std::max<double>(0, 1 - receiver_mass), std::max<double>(donor_mass*std::min<double>(1, gravity_open), motion_limit*t0*std::min<double>(1, exposed))));
    out[0] = t1;
    out[1] = donor_water_l*t1/std::max<double>(1.0/1000000000000.0, donor_mass);
    out[2] = t1*(1 - std::min<double>(19.0/20.0, packing + (7.0/50.0)*t0));
}
// in: solid, packing, room, settle, resting_pa, past_pa, void_ratio, compression_index, densest_void_ratio, loose_packing, water_l, cell_l, friction_rad, cohesion_pa, distance_m, rise_m, cell_m, contact_pa, contact_radius_m, depth_m
// out: solid_next, packing_next, pushed_on, water_next_l, water_on_l, height, reach
inline void press(const double* in, double* out) {
    const double solid = in[0], packing = in[1], room = in[2], settle = in[3], resting_pa = in[4], past_pa = in[5], void_ratio = in[6], compression_index = in[7], densest_void_ratio = in[8], loose_packing = in[9], water_l = in[10], cell_l = in[11], friction_rad = in[12], cohesion_pa = in[13], distance_m = in[14], rise_m = in[15], cell_m = in[16], contact_pa = in[17], contact_radius_m = in[18], depth_m = in[19];
    const double t0 = void_ratio + 1;
    const double t1 = -t0/packing;
    const double t2 = std::sin(friction_rad);
    const double t3 = (t2 + 1)/(1 - t2);
    const double t4 = std::sqrt(t3);
    const double t5 = std::max<double>(settle, std::min<double>(1, std::max<double>(0, 1.0/2.0 + (-distance_m + rise_m*t4)/cell_m)));
    const double t6 = 1.0/std::log(10.);
    const double t7 = settle*(contact_pa*(-std::pow(depth_m, 3)/std::pow(std::pow(contact_radius_m, 2) + std::pow(depth_m, 2), 3.0/2.0) + 1) + resting_pa) + (1 - settle)*(2*cohesion_pa*t4 + resting_pa*t3);
    const double t8 = -compression_index*t6*std::log(std::max<double>(1, t7/std::max<double>(1, std::max<double>(past_pa, resting_pa))));
    const double t9 = 1.0/loose_packing;
    const double t10 = t0/(-t1 - t5*std::max<double>(0, -t1 - std::max<double>(densest_void_ratio, t8 + void_ratio + std::max<double>(0, t0*t9 - t0 - t6*(compression_index + (3.0/10.0)*t0*t9 - 3.0/10.0*void_ratio - 3.0/10.0)*std::log(std::max<double>(1, t7/std::max<double>(1, resting_pa))) - t8)*std::min<double>(1, std::max<double>(0, 1000000 - 1000000*packing))) - 1));
    const double t11 = std::min<double>(solid, room*t10);
    const double t12 = std::max<double>(packing, std::min<double>(t10, std::max<double>(t10*std::min<double>(1, settle), t11/std::max<double>(1.0/1000000000000.0, room))));
    const double t13 = 1.0/t12;
    const double t14 = std::min<double>(t11*water_l/std::max<double>(1.0/1000000000000.0, solid), cell_l*t11*(t0*t13 - 1)/t0);
    out[0] = t11;
    out[1] = t12;
    out[2] = solid - t11;
    out[3] = t14;
    out[4] = -t14 + water_l;
    out[5] = t11*t13;
    out[6] = t5;
}
}  // namespace soil_laws

#pragma once
// The CPU law row runs between these two column adapters, gated by
// batch_ready. Both adapters work on the same table object and no
// content row advances a graph.
#include "projectile_signals.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>

namespace studio::machines {
namespace projectile_batch {

class Fields {
public:
    explicit Fields(const ToolTableObject& object):object_(object) {}
    template<class T> T* column(const char* name,const char* type,std::uint64_t count) const {
        std::uint64_t actual{};
        const char* storage{};
        auto* p=object_.field(object_.host,name,&actual,&storage);
        if (!p || actual!=count || !storage || std::strcmp(storage,type))
            throw std::runtime_error(name);
        return static_cast<T*>(p);
    }
    double& value(const char* name,std::uint64_t width,std::uint64_t lane) const {
        return column<double>(name,"float64",width)[lane];
    }
    std::int64_t& count(const char* name) const { return *column<std::int64_t>(name,"int64",1); }
    double& ready() const { return *column<double>("batch_ready","float64",1); }
    void select_width(std::int64_t count) const {
        // Old saved classes have no independent scalar/batch selector. A
        // newly laid board's existing flow gates use this physical field.
        std::uint64_t size{};
        const char* storage{};
        auto* field=object_.field(object_.host,"batch_many",&size,&storage);
        if (field && size==1 && storage && !std::strcmp(storage,"float64"))
            *static_cast<double*>(field)=count>1?1.:0.;
    }
    template<class T> T record(std::uint64_t width,std::uint64_t lane) const {
        T record{};
        const auto* base=column<std::uint8_t>("batch_records","uint8",width*sizeof(T));
        std::memcpy(&record,base+lane*sizeof(T),sizeof(T));
        return record;
    }
    template<class T> void record(std::uint64_t width,std::uint64_t lane,const T& record) const {
        auto* base=column<std::uint8_t>("batch_records","uint8",width*sizeof(T));
        std::memcpy(base+lane*sizeof(T),&record,sizeof(T));
    }
private:
    const ToolTableObject& object_;
};

struct Trajectory {
    using Order=FlightAdvance;
    using Result=FlightSegment;
    static constexpr const char* input_id="projectile_trajectory_in";
    static constexpr const char* output_id="projectile_trajectory_out";
    static constexpr const char* input_pin="advance";
    static constexpr const char* output_pin="segment";
    static void fill(const Fields& f,std::uint64_t width,std::uint64_t lane,const Order& o) {
        const auto& s=o.state;
        const auto put=[&](const char* field,double v){f.value(field,width,lane)=v;};
        put("dt",o.dt_s);
        put("air_density_kg_m3",o.air_density_kg_m3);
        put("drag_coefficient",o.drag_coefficient);
        put("gravity_m_s2",o.gravity_m_s2);
        put("mass_kg",s.mass_kg);
        put("diameter_m",s.diameter_m);
        put("position_x_m",s.position[0]); put("position_y_m",s.position[1]); put("position_z_m",s.position[2]);
        put("velocity_x_m_s",s.velocity[0]); put("velocity_y_m_s",s.velocity[1]); put("velocity_z_m_s",s.velocity[2]);
        put("wind_x_m_s",o.wind_m_s[0]); put("wind_y_m_s",o.wind_m_s[1]); put("wind_z_m_s",o.wind_m_s[2]);
    }
    static Result read(const Fields& f,std::uint64_t width,std::uint64_t lane,const Order& o) {
        const auto get=[&](const char* field){return f.value(field,width,lane);};
        Result result{};
        result.end=o.state;
        result.start=o.state.position;
        result.end.position={get("position_next_x_m"),get("position_next_y_m"),get("position_next_z_m")};
        result.end.velocity={get("velocity_next_x_m_s"),get("velocity_next_y_m_s"),get("velocity_next_z_m_s")};
        result.dt_s=o.dt_s;
        result.end.flight_s+=o.dt_s;
        result.speed_m_s=get("speed_m_s");
        result.kinetic_energy_j=get("kinetic_energy_j");
        return result;
    }
};

struct Impact {
    using Order=ImpactRequest;
    using Result=ImpactResponse;
    static constexpr const char* input_id="projectile_impact_in";
    static constexpr const char* output_id="projectile_impact_out";
    static constexpr const char* input_pin="impact";
    static constexpr const char* output_pin="candidates";
    static void fill(const Fields& f,std::uint64_t width,std::uint64_t lane,const Order& o) {
        const auto& s=o.state;
        const auto put=[&](const char* field,double v){f.value(field,width,lane)=v;};
        put("mass_kg",s.mass_kg);
        put("diameter_m",s.diameter_m);
        put("length_m",s.length_m);
        put("speed_m_s",o.speed_m_s);
        put("yaw_rad",s.yaw_rad);
        put("tumble_rad_s",s.tumble_rad_s);
        put("hardness_pa",s.hardness_pa);
        put("integrity",s.integrity);
        put("crossed_thickness_m",o.crossed_thickness_m);
        put("incidence_cos",o.incidence_cos);
        put("incidence_angle_deg",o.incidence_angle_deg);
        put("target_toughness_j_m3",o.target_toughness_j_m3);
        put("target_hardness_pa",o.target_hardness_pa);
        put("target_ductility",o.target_ductility);
        put("target_ricochet_angle_deg",o.target_ricochet_angle_deg);
        put("fluid_density_kg_m3",o.fluid_density_kg_m3);
        put("fluid_drag_coefficient",o.fluid_drag_coefficient);
        put("fluid_pressure_pa",o.fluid_pressure_pa);
        put("fluid_path_m",o.fluid_path_m);
    }
    static Result read(const Fields& f,std::uint64_t width,std::uint64_t lane,const Order& o) {
        const auto get=[&](const char* field){return f.value(field,width,lane);};
        return {o,{
            get("effective_thickness_m"),get("energy_before_j"),get("work_required_j"),get("normal_energy_j"),
            get("critical_angle_deg"),get("diameter_after_m"),get("ricochet_energy_spent_j"),
            get("ricochet_speed_after_m_s"),get("ricochet_yaw_after_rad"),get("ricochet_integrity_after"),
            get("penetration_partial_depth_m"),get("solid_energy_spent_j"),get("fluid_energy_spent_j"),
            get("penetration_speed_after_m_s"),get("penetration_yaw_after_rad"),
            get("penetration_tumble_after_rad_s"),get("penetration_integrity_after"),
        }};
    }
};

struct Tumble {
    using Order=TumbleRequest;
    using Result=TumbleResponse;
    static constexpr const char* input_id="projectile_tumble_in";
    static constexpr const char* output_id="projectile_tumble_out";
    static constexpr const char* input_pin="tumble";
    static constexpr const char* output_pin="tumble_result";
    static void fill(const Fields& f,std::uint64_t width,std::uint64_t lane,const Order& o) {
        const auto& s=o.state;
        const auto put=[&](const char* field,double v){f.value(field,width,lane)=v;};
        put("dt_s",o.dt_s);
        put("mass_kg",s.mass_kg);
        put("diameter_m",s.diameter_m);
        put("length_m",s.length_m);
        put("speed_m_s",o.speed_m_s);
        put("yaw_rad",s.yaw_rad);
        put("tumble_rad_s",s.tumble_rad_s);
        put("fluid_density_kg_m3",o.fluid_density_kg_m3);
        put("fluid_drag_coefficient",o.fluid_drag_coefficient);
    }
    static Result read(const Fields& f,std::uint64_t width,std::uint64_t lane,const Order& o) {
        return {o,f.value("speed_next_m_s",width,lane),f.value("yaw_next_rad",width,lane)};
    }
};

struct Area {
    using Order=PresentedAreaRequest;
    using Result=PresentedAreaResponse;
    static constexpr const char* input_id="projectile_area_in";
    static constexpr const char* output_id="projectile_area_out";
    static constexpr const char* input_pin="area";
    static constexpr const char* output_pin="area_result";
    static void fill(const Fields& f,std::uint64_t width,std::uint64_t lane,const Order& o) {
        f.value("diameter_m",width,lane)=o.state.diameter_m;
        f.value("length_m",width,lane)=o.state.length_m;
        f.value("yaw_rad",width,lane)=o.state.yaw_rad;
    }
    static Result read(const Fields& f,std::uint64_t width,std::uint64_t lane,const Order& o) {
        return {o,f.value("presented_area_m2",width,lane)};
    }
};

// The input opens one batch by consuming at most the product's declared
// width. A partly occupied batch uses its first valid record in unused
// lanes; only the real records have outputs returned. The output adapter
// runs outside the law gate, so a full FIFO delays publication without
// evaluating the law again or advancing another tick. The existing
// field_init row writes batch_computed = 1 inside that gate following
// the CPU law row, so a failed calculation cannot publish old columns.
template<class Law,bool Input> class Adapter final : public ITool {
public:
    using Order=typename Law::Order;
    using Result=typename Law::Result;
    const char* id_cstr() const noexcept override { return Input?Law::input_id:Law::output_id; }
    const char* name_cstr() const noexcept override { return id_cstr(); }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HPBA"),1) && w(width_).ok;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::uint64_t width{};
        if (!house::open_settings(r,house::magic("HPBA"),1) || !r(width).ok || !width ||
            width>house::Reader::kMaxCount/sizeof(Order)) return false;
        width_=width;
        return true;
    }
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t) const override {
        if constexpr (Input) return {ToolPortKind::Argument,0.f,.5f,Law::input_pin,sizeof(Order)};
        return {ToolPortKind::Return,1.f,.5f,Law::output_pin,sizeof(Result)};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded=true;
        if (!ctx.row_ports || !ctx.object) return;
        const auto& p=*ctx.row_ports;
        const Fields fields(*ctx.object);
        auto& count=fields.count("batch_count");
        auto& sent=fields.count("batch_sent");
        auto& computed=fields.count("batch_computed");
        if (count<0 || std::uint64_t(count)>width_ || sent<0 || sent>count)
            throw std::runtime_error("Projectile batch counters");
        if constexpr (Input) {
            fields.ready()=0.;
            if (count) { fields.select_width(count); fields.ready()=computed?0.:1.; return; }
            Order first{};
            for (;std::uint64_t(count)<width_;) {
                Order order{};
                std::size_t bytes{};
                if (!p.consume(p.host,0,&order,sizeof(order),&bytes)) break;
                if (bytes!=sizeof(order)) continue;
                if (!count) first=order;
                fields.record(width_,std::uint64_t(count),order);
                Law::fill(fields,width_,std::uint64_t(count),order);
                ++count;
            }
            if (!count) return;
            for (std::uint64_t lane=std::uint64_t(count);lane<width_;++lane)
                Law::fill(fields,width_,lane,first);
            fields.ready()=1.;
            fields.select_width(count);
        } else {
            if (!computed) return;
            while (sent<count && p.can_publish(p.host,0,1)) {
                const auto lane=std::uint64_t(sent);
                const auto result=Law::read(fields,width_,lane,fields.record<Order>(width_,lane));
                if (!p.publish(p.host,0,&result,sizeof(Result))) return;
                ++sent;
            }
            if (sent==count) count=sent=computed=0;
        }
    }
private:
    std::uint64_t width_{1};
};

} // namespace projectile_batch
} // namespace studio::machines

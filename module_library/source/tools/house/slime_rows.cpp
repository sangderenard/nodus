// The DT rack's stateless slime rows. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "slime_rows.h"
#include "row_settings.h"
#include "pixel_frame.h"

#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <vector>

namespace studio::machines {
namespace {
using V = std::array<double,3>;
V operator+(const V& a, const V& b) { return {a[0]+b[0],a[1]+b[1],a[2]+b[2]}; }
V operator-(const V& a, const V& b) { return {a[0]-b[0],a[1]-b[1],a[2]-b[2]}; }
V operator*(const V& v, double k) { return {v[0]*k,v[1]*k,v[2]*k}; }
double dot(const V& a, const V& b) { return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; }
V cross(const V& a, const V& b) { return {a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]}; }
V unit(const V& v) { const auto n = std::sqrt(dot(v,v)); return n > 0. ? v*(1./n) : v; }
constexpr SlimeMat identity{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};

template<class T> bool receive(const ToolRowPortAccess& ports, T& packet, int pin) {
    std::size_t bytes{};
    if (!ports.consume(ports.host,pin,&packet,sizeof(packet),&bytes)) return false;
    if (bytes != sizeof(packet)) throw std::runtime_error("Invalid slime wire packet size");
    return true;
}

// One pixel frame off a pin (the caller owns the handle it gets); a token that is not a pixel frame is freed and skipped.
bool take_frame(const ToolRowPortAccess& ports, std::uint64_t& frame, int pin) {
    std::size_t bytes{};
    while (ports.consume(ports.host,pin,&frame,sizeof(frame),&bytes)) {
        if (bytes == sizeof(frame) && pixel_frame_valid(frame)) return true;
        if (bytes == sizeof(frame) && frame) nodus_tensor_destroy(frame);
    }
    return false;
}

class Row final : public ITool {
public:
    enum Kind { geometry, scene, dvi, video };
    explicit Row(Kind kind) : kind_(kind) {}
    const char* id_cstr() const noexcept override { return names[kind_]; }
    const char* name_cstr() const noexcept override { return names[kind_]; }
    // No settings: the row's record is its magic and version only.
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w,magics[kind_],1);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        return house::open_settings(r,magics[kind_],1);
    }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return kind_ == scene || kind_ == dvi ? 3 : 2; }
    ToolRowPort row_port(int32_t pin) const override {
        const auto at = .22f+.18f*pin;
        switch (kind_) {
        case geometry: return pin == 0 ? ToolRowPort{ToolPortKind::Argument,0.f,at,"state",sizeof(SlimeState)}
                                       : ToolRowPort{ToolPortKind::Return,1.f,at,"scene",sizeof(SlimeGeometry)};
        case scene: return pin == 0 ? ToolRowPort{ToolPortKind::Argument,0.f,at,"scene",sizeof(SlimeGeometry)}
                         : pin == 1 ? ToolRowPort{ToolPortKind::Return,1.f,at,"slime_scene",8}
                                    : ToolRowPort{ToolPortKind::Return,1.f,at,"geometry",sizeof(SlimeGeometry)};
        case dvi: return pin == 0 ? ToolRowPort{ToolPortKind::Argument,0.f,at,"DVI in",8}
                                  : ToolRowPort{ToolPortKind::Return,1.f,at,pin == 1 ? "DVI" : "VCR",8};
        default: return pin == 0 ? ToolRowPort{ToolPortKind::Argument,0.f,at,"rendered frame",8}
                                 : ToolRowPort{ToolPortKind::Return,1.f,at,"DT mixer",8};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        try {
            switch (kind_) {
            case geometry: {
                if (!sample_) sample_ = std::make_unique<SlimeState>();
                if (!frame_) frame_ = std::make_unique<SlimeGeometry>();
                bool received{};
                while (receive(ports,*sample_,0)) received = true;
                if (received && ports.can_publish(ports.host,1,1)) {
                    slime_model(*sample_,*frame_);
                    ports.publish(ports.host,1,frame_.get(),sizeof(SlimeGeometry));
                }
                break;
            }
            case scene: {
                if (!frame_) frame_ = std::make_unique<SlimeGeometry>();
                while (receive(ports,*frame_,0)) {}
                if (frame_->revision > announced_ && ports.can_publish(ports.host,1,1)) {
                    const std::uint64_t shape[1]{sizeof(SlimeGeometry)};
                    const auto h = nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
                    if (!h || nodus_tensor_write(h,0,frame_.get(),sizeof(SlimeGeometry)) != std::int64_t(sizeof(SlimeGeometry)) ||
                        !ports.publish(ports.host,1,&h,sizeof(h))) {
                        if (h) nodus_tensor_destroy(h);
                        break;
                    }
                    ports.publish(ports.host,2,frame_.get(),sizeof(SlimeGeometry));
                    announced_ = frame_->revision;
                }
                break;
            }
            case dvi: {
                // Pixel frames in; the row owns each handle it takes and keeps the newest, freeing the ones it replaces.
                std::uint64_t latest{};
                for (std::uint64_t frame{}; take_frame(ports,frame,0);) {
                    if (latest) nodus_tensor_destroy(latest);
                    latest = frame;
                }
                if (!latest) break;
                // The two DVI jacks use separate pins, so unplugging one receiver leaves the other live. A handle is
                // consumed once, so the jack that is plugged in last gets the original and the other a copy.
                const bool dvi_ready = ports.can_publish(ports.host,1,1), vcr_ready = ports.can_publish(ports.host,2,1);
                if (dvi_ready && vcr_ready) {
                    auto copy = pixel_frame_copy(latest);
                    if (copy && !ports.publish(ports.host,1,&copy,sizeof(copy))) nodus_tensor_destroy(copy);
                    if (!ports.publish(ports.host,2,&latest,sizeof(latest))) nodus_tensor_destroy(latest);
                } else if (dvi_ready || vcr_ready) {
                    if (!ports.publish(ports.host,dvi_ready ? 1 : 2,&latest,sizeof(latest))) nodus_tensor_destroy(latest);
                } else nodus_tensor_destroy(latest);
                break;
            }
            case video: {
                if (!ports.can_publish(ports.host,1,1)) break;
                std::uint64_t frame{};
                if (!take_frame(ports,frame,0)) break;
                if (!ports.publish(ports.host,1,&frame,sizeof(frame))) nodus_tensor_destroy(frame);
                break;
            }
            }
        } catch (...) {
            context.succeeded = false;
        }
    }
private:
    static constexpr const char* names[]{"slime_geometry","slime_scene","slime_dvi","slime_video"};
    static constexpr std::uint32_t magics[]{house::magic("HSLG"),house::magic("HSLS"),house::magic("HSLD"),house::magic("HSLV")};
    Kind kind_;
    std::unique_ptr<SlimeState> sample_;
    std::unique_ptr<SlimeGeometry> frame_;
    std::uint64_t announced_{};
};
} // namespace

void slime_model(const SlimeState& sample, SlimeGeometry& result) {
    result.revision = sample.revision;
    result.cloud.count = sample.cloud.count;
    if (sample.cloud.count) {
        std::copy_n(sample.cloud.points.begin(),sample.cloud.count,result.cloud.points.begin());
        return;
    }
    result.poses[0] = identity;
    const auto ring = [](const V& center, const V& tangent, double radius) {
        const auto right = unit(cross(V{0.,0.,1.},tangent));
        const auto depth = cross(right,tangent);
        auto pose = identity;
        for (std::size_t axis = 0; axis < 3; ++axis) {
            pose[axis] = float(right[axis]*radius);
            pose[4+axis] = float(tangent[axis]*radius);
            pose[8+axis] = float(depth[axis]*radius);
            pose[12+axis] = float(center[axis]);
        }
        return pose;
    };
    const auto& strand = sample.strand;
    constexpr double pixels_per_unit = 120.;
    const auto strand_y = std::max(strand.y,.6*strand.radius);
    std::array<V,SlimeGeometry::body_rings> centers{}, tangents{};
    std::array<double,SlimeGeometry::body_rings> arc{};
    for (std::size_t i = 0; i < centers.size(); ++i) {
        const auto t = double(i)/(centers.size()-1);
        const double phase = t*std::numbers::pi;
        centers[i] = V{strand.x*t*t,330.-strand_y*t,5.*std::sin(phase)}*(1./pixels_per_unit);
        tangents[i] = unit(V{2.*strand.x*t,-strand_y,5.*std::numbers::pi*std::cos(phase)});
        if (i) {
            const auto delta = centers[i]-centers[i-1];
            arc[i] = arc[i-1]+std::sqrt(dot(delta,delta));
        }
    }
    const double rest = sample.rest_length/pixels_per_unit;
    // Hold cross-sectional area times centerline length roughly constant in tension. Compression keeps the authored
    // maximum thickness.
    const double stretch = std::max(1.,arc.back()/rest);
    const double thickness = strand.radius/(pixels_per_unit*std::sqrt(stretch));
    for (std::size_t i = 0; i < centers.size(); ++i) {
        const auto t = arc[i]/arc.back();
        const auto radius = thickness*(.65+.35*t*t*(3.-2.*t));
        result.poses[1+SlimeGeometry::cap_rings+i] = ring(centers[i],tangents[i],radius);
    }
    for (std::size_t i = 0; i < SlimeGeometry::cap_rings; ++i) {
        const auto angle = SlimeGeometry::cap_angle(i);
        const auto root_radius = .65*thickness;
        result.poses[1+i] = ring(centers.front()-tangents.front()*(root_radius*std::sin(angle)),tangents.front(),root_radius);
        result.poses[SlimeGeometry::tube_rings-i] = ring(centers.back()+tangents.back()*(thickness*std::sin(angle)),
                                                         tangents.back(),thickness);
    }
    for (std::size_t i = 0; i < sample.drops.size(); ++i) {
        const auto& drop = sample.drops[i];
        auto pose = identity;
        pose[0] = pose[5] = pose[10] = float(drop.radius/pixels_per_unit);
        pose[12] = float(drop.x/pixels_per_unit);
        pose[13] = float((330.-drop.y)/pixels_per_unit);
        pose[14] = float((drop.radius ? 17. : 10000.)/pixels_per_unit);
        result.poses[1+SlimeGeometry::tube_rings+i] = pose;
    }
}

ITool* make_slime_geometry() { return new Row(Row::geometry); }
ITool* make_slime_scene() { return new Row(Row::scene); }
ITool* make_slime_dvi() { return new Row(Row::dvi); }
ITool* make_slime_video() { return new Row(Row::video); }
} // namespace studio::machines

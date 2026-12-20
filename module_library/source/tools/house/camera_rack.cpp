// The camera rack's boards. Machine code: compiled with STUDIO_MACHINE_ROW.
#include "camera_rack.h"
#include "row_settings.h"
#include "nodus_shell_contract.h"
#include "phong_view_packet.h"

#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace studio::machines {
namespace {
using Vec = RackVec;
Vec operator+(const Vec& a, const Vec& b) { return {a[0]+b[0],a[1]+b[1],a[2]+b[2]}; }
Vec operator-(const Vec& a, const Vec& b) { return {a[0]-b[0],a[1]-b[1],a[2]-b[2]}; }
Vec operator*(const Vec& v, double k) { return {v[0]*k,v[1]*k,v[2]*k}; }
double dot(const Vec& a, const Vec& b) { return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; }
Vec cross(const Vec& a, const Vec& b) { return {a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]}; }
Vec unit(const Vec& v) { const auto l = std::sqrt(dot(v,v)); return l > 0. ? v*(1./l) : v; }

constexpr double near_plane = .055, far_plane = 175.; // Studio camera clip planes.
constexpr std::size_t box_values = 12;
constexpr int max_sources = 500;                      // LightBudget::max_sources
// Negative tags distinguish layout and pose payloads on their ordered fibers
// and validate the dedicated shadow and group snapshot inputs.
constexpr double shadow_packet = -1.;
constexpr double layout_packet = -2.;
constexpr double rendered_poses_packet = -3.;
constexpr double group_packet = -4.;
constexpr double light_influence_packet = -6.;
constexpr double view_with_light_packet = -7.;
constexpr double clear_override_packet = -9.;
constexpr double light_influence_threshold = 1e-5;
constexpr std::size_t light_view_header = 10;
constexpr std::size_t camera_controls = 5;   // lens, focus, iris, back, finder

struct Tensor {
    uint64_t id{};
    ~Tensor() { if (id) nodus_tensor_destroy(id); }
};

bool publish(const ToolRowPortAccess& cable, int pin, std::span<const double> values) {
    if (!cable.can_publish(cable.host, pin, 1)) return false;
    Tensor packet;
    const uint64_t shape[]{values.size()};
    const auto size = values.size()*sizeof(double);
    packet.id = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
    if (!packet.id || nodus_tensor_write(packet.id, 0, values.data(), size) != int64_t(size))
        throw std::runtime_error("Cannot write view rack optical tensor");
    if (!cable.publish(cable.host, pin, &packet.id, sizeof(packet.id))) return false;
    packet.id = 0;
    return true;
}

bool receive(const ToolRowPortAccess& cable, int pin, std::vector<double>& values) {
    Tensor packet;
    std::size_t bytes{};
    if (!cable.consume(cable.host, pin, &packet.id, sizeof(packet.id), &bytes)) return false;
    NodusTensorDesc shape{};
    if (bytes != sizeof(packet.id) || nodus_tensor_describe(packet.id, &shape) != NODUS_OK ||
        shape.dtype != NODUS_DTYPE_F64 || shape.rank != 1 || !shape.shape[0] || shape.shape[0] > (1u<<24))
        throw std::runtime_error("Invalid view rack optical tensor on pin " + std::to_string(pin) + " (" +
                                 std::to_string(bytes) + " bytes, dtype " + std::to_string(int(shape.dtype)) + ", rank " +
                                 std::to_string(shape.rank) + ", length " + std::to_string(shape.rank ? shape.shape[0] : 0) + ")");
    values.resize(shape.shape[0]);
    const auto size = values.size()*sizeof(double);
    if (nodus_tensor_read(packet.id, 0, values.data(), size) != int64_t(size))
        throw std::runtime_error("Incomplete view rack optical tensor");
    return true;
}

bool publish_view(const ToolRowPortAccess& ports,int pin,std::span<const double> view,std::vector<double>& light) {
    if (light.empty()) return !view.empty() && publish(ports,pin,view);
    if (view.empty()) {
        if (!publish(ports,pin,light)) return false;
    } else {
        std::vector<double> packet(view.begin(),view.end());
        packet.insert(packet.end(),light.begin(),light.end());
        packet.insert(packet.end(),{double(view.size()),view_with_light_packet});
        if (!publish(ports,pin,packet)) return false;
    }
    light.clear();
    return true;
}

std::vector<double> split_light_view(std::vector<double>& view) {
    if (view.back()==light_influence_packet) return std::exchange(view,{});
    if (view.back()!=view_with_light_packet) return {};
    if (view.size()<5) throw std::runtime_error("Incomplete camera and light packet");
    const auto width=view[view.size()-2];
    if (width<1. || width>double(view.size()-4) || width!=std::floor(width) ||
        view[view.size()-3]!=light_influence_packet)
        throw std::runtime_error("Invalid camera and light packet");
    std::vector<double> light(view.begin()+std::size_t(width),view.end()-2);
    view.resize(std::size_t(width));
    return light;
}

Vec instance_center(std::span<const double> bound,const std::map<int,Vec>& translations) {
    Vec center{bound[0],bound[1],bound[2]};
    if (bound[4] < 0.) {
        if (const auto pose = translations.find(int(-bound[4])); pose != translations.end())
            center = center+pose->second;
    }
    return center;
}

std::vector<double> visible_instances(std::span<const double> bounds, const std::vector<double>& pose,
                                      const std::vector<double>& lens,const std::map<int,Vec>& translations) {
    const Vec eye{pose[0],pose[1],pose[2]}, forward{pose[3],pose[4],pose[5]};
    const Vec right = unit(cross(forward, {0,1,0})), up = cross(right, forward);
    const double ty = std::tan(lens[0]*std::numbers::pi/360.), tx = ty*lens[1];
    const double edge_x = std::hypot(1.,tx), edge_y = std::hypot(1.,ty);
    std::vector<double> mask(bounds.size()/5);
    for (std::size_t i = 0; i < mask.size(); ++i) {
        const auto instance = bounds.subspan(5*i,5);
        const Vec delta = instance_center(instance,translations)-eye;
        const double radius = instance[3], z = dot(delta, forward);
        mask[i] = instance[4] > 0. || (z+radius >= near_plane && z-radius <= far_plane &&
            std::abs(dot(delta,right)) <= z*tx+radius*edge_x && std::abs(dot(delta,up)) <= z*ty+radius*edge_y);
    }
    return mask;
}

std::vector<double> shadow_masks(std::span<const double> bounds, std::span<const double> views,
                                 const std::map<int,Vec>& translations,std::span<const double> allowed) {
    const auto count = bounds.size()/5;
    const auto words = (count+31)/32;
    std::vector<Vec> centers;
    centers.reserve(count);
    for (std::size_t i = 0; i < count; ++i)
        centers.push_back(instance_center(bounds.subspan(5*i,5),translations));
    std::vector<double> reply;
    reply.reserve((views.size()/16)*words+1);
    for (std::size_t offset = 0; offset < views.size(); offset += 16) {
        const auto m = views.subspan(offset,16);
        std::array<std::array<double,4>,6> planes;
        for (int p = 0; p < 6; ++p) {
            auto& plane = planes[p];
            const double sign = p%2 ? -1. : 1.;
            for (int j = 0; j < 4; ++j) plane[j] = m[4*j+3]+sign*m[4*j+p/2];
            const double length = std::hypot(plane[0],plane[1],plane[2]);
            for (auto& value : plane) value /= length;
        }
        for (std::size_t first = 0; first < count; first += 32) {
            std::uint32_t word{};
            for (std::size_t i = first; i < std::min(first+32,count); ++i) {
                if (!allowed[i]) continue;
                const auto& center = centers[i];
                const double radius = bounds[5*i+3];
                if (bounds[5*i+4] > 0. || std::none_of(planes.begin(),planes.end(),[&](const auto& plane) {
                    return plane[0]*center[0]+plane[1]*center[1]+plane[2]*center[2]+plane[3] < -radius-.001;
                })) word |= std::uint32_t{1} << (i-first);
            }
            reply.push_back(word);
        }
    }
    return reply;
}

std::vector<std::size_t> occluded_instances(std::span<const double> bounds, std::span<const double> boxes,
                                           const std::vector<double>& pose, std::span<const double> visible,
                                           const std::map<int,Vec>& translations) {
    struct Face {
        Vec outward;
        double depth;
        std::array<Vec,4> sides;
    };
    // Keep a margin for the GPU's float transforms and depth tests.
    constexpr double margin = .001;
    const Vec eye{pose[0],pose[1],pose[2]}, forward{pose[3],pose[4],pose[5]};
    std::vector<Face> faces;
    for (std::size_t offset=0; offset<boxes.size(); offset+=box_values) {
        const auto box = boxes.subspan(offset,box_values);
        const auto center = Vec{box[0],box[1],box[2]}-eye;
        const Vec axes[]{{box[3],box[4],box[5]}, {box[6],box[7],box[8]}, {box[9],box[10],box[11]}};
        for (int axis=0; axis<3; ++axis) for (double sign : {-1.,1.}) {
            const auto normal = unit(axes[axis]*sign);
            const auto face = center+axes[axis]*sign;
            const auto depth = -dot(normal,face);
            if (depth <= margin) continue;
            const auto& u = axes[(axis+1)%3];
            const auto& v = axes[(axis+2)%3];
            const std::array<Vec,4> corners{face-u-v,face+u-v,face+u+v,face-u+v};
            if (std::any_of(corners.begin(),corners.end(),[&](const Vec& corner) {
                const auto distance = dot(corner,forward);
                return distance < near_plane+margin || distance > far_plane-margin;
            })) continue;
            Face planes{normal,depth,{}};
            for (std::size_t edge=0; edge<corners.size(); ++edge) {
                const auto side = unit(cross(corners[edge],corners[(edge+1)%4]));
                planes.sides[edge] = dot(side,face) < 0 ? side*-1. : side;
            }
            faces.push_back(planes);
        }
    }
    std::vector<std::size_t> hidden;
    for (std::size_t i=0; i<visible.size(); ++i) {
        const auto instance = bounds.subspan(5*i,5);
        if (!visible[i] || instance[4] > 0.) continue;
        const auto center = instance_center(instance,translations)-eye;
        const auto radius = instance[3]+margin;
        if (std::any_of(faces.begin(),faces.end(),[&](const Face& face) {
            return dot(face.outward,center) <= -face.depth-radius &&
                   std::all_of(face.sides.begin(),face.sides.end(),
                               [&](const Vec& side) { return dot(side,center) >= radius; });
        })) hidden.push_back(i);
    }
    return hidden;
}

// A board: its pins, its step, and a last pin that carries the reason it stopped.
// The pins the house names on each board (its fibers' flanges, engine_toy's view rack), so its cables are declared by
// machine and pin: the geometry index, the walker's pose output, the Player Camera, the Geometry Filter.
const char* board_pin_name(int kind, int32_t pin) {
    switch (kind) {
    case 0: return pin == 0 ? "bounds" : pin == 1 ? "backup" : nullptr;
    case 1: return pin == 0 ? "view_pose" : pin == 1 ? "geometry_override" : pin == 2 ? "camera_pose" : nullptr;
    case 2: switch (pin) {
        case 0: return "view";
        case 1: return "plan";
        case 2: return "backup";
        case 3: return "phong";
        case 5: return "groups";
        case 6: return "shadow_views";
        case 7: return "shadow_masks";
        case 8: return "importance";
        case 9: return "phong_importance";
        case 10: return "display";
        case 11: return "walker";
        case 12: return "geometry_pose";
        case 17: return "status";
        case 18: return "frame_orders";
        case 20: return "shadow_caster_masks";
        case 21: return "light_influence_mask";
        case 22: return "geometry_group_names";
        case 23: return "phong_studio";
        default: return nullptr;
        }
    case 3: switch (pin) {
        case 0: return "bounds";
        case 1: return "pose";
        case 2: return "view";
        case 3: return "plan";
        case 4: return "override";
        case 7: return "group_mask";
        case 8: return "shadow_views";
        case 9: return "shadow_masks";
        case 10: return "importance";
        case 11: return "room_proximity";
        case 13: return "mesh";
        case 16: return "sample_mask";
        case 17: return "chip_folder";
        case 18: return "chip_mesh";
        case 19: return "chip_layout";
        case 20: return "chip_poses";
        case 21: return "chip_view";
        case 22: return "chip_allowed";
        default: return nullptr;
        }
    default: return nullptr;
    }
}

class Board : public ITool {
public:
    Board(int kind, int pins) : kind_(kind), pins_(pins) {}
    const char* id_cstr() const noexcept override {
        static constexpr const char* rows[]{"rack_desk","rack_pose","rack_camera","rack_filter","rack_importance_in",
                                            "rack_importance_out"};
        return rows[kind_];
    }
    // Settings: each board writes its own (magic 'HRxx', version 1); a board with none writes only the magic.
    bool serialize(OutputArchive& out) const override {
        static constexpr std::uint32_t tags[]{house::magic("HRDK"),house::magic("HRPO"),house::magic("HRCM"),
                                              house::magic("HRFL"),house::magic("HRII"),house::magic("HRIO")};
        house::Writer w{out};
        return house::open_settings(w,tags[kind_],1) && save(w).ok;
    }
    bool deserialize(InputArchive& in) override {
        static constexpr std::uint32_t tags[]{house::magic("HRDK"),house::magic("HRPO"),house::magic("HRCM"),
                                              house::magic("HRFL"),house::magic("HRII"),house::magic("HRIO")};
        house::Reader r{in};
        return house::open_settings(r,tags[kind_],1) && load(r);
    }
    const char* name_cstr() const noexcept override { return camera_rack_tools[kind_]; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return pins_; }
    ToolRowPort row_port(int32_t pin) const override {
        const bool input = is_input(pin);
        return {input ? ToolPortKind::Argument : ToolPortKind::Return, input ? 0.f : 1.f, .05f+.9f*float(pin)/float(pins_),
                pin == fault_pin() ? "fault" : board_pin_name(kind_,pin) ? board_pin_name(kind_,pin) : "fiber",
                uint32_t(pin_bytes(pin))};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        if (!fault_.empty()) {
            if (!fault_sent_ && ports.can_publish(ports.host,fault_pin(),1)) {
                const uint64_t shape[]{fault_.size()};
                Tensor text;
                text.id = nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
                if (text.id && nodus_tensor_write(text.id,0,fault_.data(),fault_.size()) == int64_t(fault_.size()) &&
                    ports.publish(ports.host,fault_pin(),&text.id,sizeof(text.id))) { text.id = 0; fault_sent_ = true; }
            }
            context.succeeded = false;
            return;
        }
        stack_ = context.stack.raw;
        try { step(ports,context.object); }
        catch (const std::exception& error) {
            fault_ = error.what();
            context.succeeded = false;
            // Said once on stderr too: a board's fault pin is not always cabled, and a stopped board is otherwise silent.
            std::fprintf(stderr,"[board fault] %s: %s\n",name_cstr(),fault_.c_str());
        }
    }
protected:
    RawStackFrame* stack_{};   // the table's stack this turn: where a row's order to a Python row goes
    virtual house::Writer& save(house::Writer& w) const { return w; }
    virtual bool load(house::Reader&) { return true; }
    virtual bool is_input(int32_t pin) const = 0;
    virtual int32_t pin_bytes(int32_t) const { return 8; }
    // The pin that carries the reason the board stopped: the last, unless a board names it.
    virtual int32_t fault_pin() const { return pins_-1; }
    virtual void step(const ToolRowPortAccess& ports, const ToolTableObject* object) = 0;
    template<class T> static T* own_field(const ToolTableObject* object, const char* name, uint64_t want) {
        if (!object) return nullptr;
        uint64_t count{};
        const char* storage{};
        auto* data = static_cast<T*>(object->field(object->host,name,&count,&storage));
        return data && count == want ? data : nullptr;
    }
private:
    int kind_, pins_;
    std::string fault_;
    bool fault_sent_{};
};

class Desk final : public Board {
public:
    // Settings: the geometry index (instances x 5 values, then the solid-face boxes), the mesh layout (empty, or
    // instances x 18 values and the layout tag) and the instance count.
    Desk() : Board(0,3) {}
private:
    house::Writer& save(house::Writer& w) const override {
        return RackDeskSettings{instances_,bounds_,layout_}.write(w);
    }
    bool load(house::Reader& r) override {
        std::uint64_t instances{};
        std::vector<double> bounds, layout;
        if (!r(instances)(bounds)(layout).ok || instances > bounds.size()/5 ||
            (!layout.empty() && layout.size() != instances*18+1)) return false;
        instances_ = std::size_t(instances);
        bounds_ = std::move(bounds);
        layout_ = std::move(layout);
        desk_sent_ = backup_sent_ = layout_sent_ = false;
        return true;
    }
    bool is_input(int32_t) const override { return false; }
    void step(const ToolRowPortAccess& p, const ToolTableObject*) override {
        if (bounds_.empty()) return;
        if (!desk_sent_) desk_sent_ = publish(p,0,bounds_);
        if (!backup_sent_) backup_sent_ = publish(p,1,std::span(bounds_).first(instances_*5));
        if (desk_sent_ && !layout_.empty() && !layout_sent_ && publish(p,0,layout_)) layout_sent_ = true;
    }
    std::vector<double> bounds_, layout_;
    std::size_t instances_{};
    bool desk_sent_{}, backup_sent_{}, layout_sent_{};
};

class PoseOutput final : public Board {
public:
    // Settings: the instance count.
    PoseOutput() : Board(1,6) {}
private:
    house::Writer& save(house::Writer& w) const override { return RackPoseSettings{instances_}.write(w); }
    bool load(house::Reader& r) override {
        std::uint64_t instances{};
        if (!r(instances).ok || instances > (1u<<24)) return false;
        instances_ = std::size_t(instances);
        return true;
    }
    bool is_input(int32_t pin) const override { return pin == 1 || pin == 2; }
    int32_t pin_bytes(int32_t pin) const override { return pin == 4 ? int32_t(sizeof(uint64_t)) : 8; }
    void step(const ToolRowPortAccess& p, const ToolTableObject*) override {
        // From the camera: its plan floor, then a geometry pose (or rendered poses) for the filter; or a clear.
        for (std::vector<double> signal; receive(p,2,signal);) {
            if (signal.size() < 2) throw std::runtime_error("Walk / Collide pose output received an invalid pose");
            if (signal.back() == clear_override_packet) {
                if (signal.size() != 3) throw std::runtime_error("Invalid walker override clear");
                clear_ = true;
                seated_ = signal[1] != 0.;
                continue;
            }
            floor_ = signal.front();
            signal.erase(signal.begin());
            if (signal.back() != rendered_poses_packet) request_ = signal.back();
            relay_.push_back(std::move(signal));
        }
        while (!relay_.empty() && publish(p,0,relay_.front())) relay_.pop_front();
        // To Walk / Collide: the filter's override, or an empty one that clears it; revision last.
        if (clear_ && publish(p,3,std::array{0.})) {
            clear_ = false;
            revision_ = 0;
        }
        if (receive(p,1,override_) && seated_) {
            if (override_.size() <= instances_+10 || override_.back() > request_)
                throw std::runtime_error("Walk / Collide received an invalid geometry override");
            if (override_.back() >= floor_) {
                std::vector<double> next(override_.begin(),override_.begin()+std::ptrdiff_t(instances_));
                next.push_back(override_.back());
                if (publish(p,3,next)) revision_ = static_cast<uint64_t>(override_.back());
            }
        }
        if (revision_ != sent_ && p.can_publish(p.host,4,1) && p.publish(p.host,4,&revision_,sizeof(revision_)))
            sent_ = revision_;
    }
    std::size_t instances_{};
    std::deque<std::vector<double>> relay_;
    std::vector<double> override_;
    double request_{}, floor_{};
    bool clear_{}, seated_ = true;
    uint64_t revision_{}, sent_{~uint64_t{}};
};

class Camera final : public Board {
public:
    // Settings: its CameraRackSetup (instance count, group members and defaults, optics shape and profiles, head
    // placements, the sampled-visibility and Phong flags).
    Camera() : Board(2,24) { apply(); }
private:
    house::Writer& save(house::Writer& w) const override {
        return s_.write(w);
    }
    bool load(house::Reader& r) override {
        std::uint64_t instances{};
        std::vector<std::uint64_t> members;
        std::vector<std::uint8_t> defaults;
        CameraRackSetup s;
        std::uint8_t sampled{}, phong{}, feeds{};
        if (!r(instances)(members)(defaults)(s.optics_shape)(s.optics_profiles)(s.heads)(sampled)(phong)(s.group_names)
                (s.lens_fov)(s.lamps)(feeds).ok ||
            instances > (1u<<24) || !(s.lens_fov >= 0. && s.lens_fov < 180.) || s.lamps > 4096) return false;
        if (!s.group_names.empty() && s.group_names.size() != defaults.size()) return false;
        for (const auto member : members) if (member >= defaults.size()) return false;
        if (!s.optics_profiles.empty()) {
            std::size_t rows = 1;
            for (const auto n : s.optics_shape) {
                if (n < 1 || n > 1024) return false;
                rows *= std::size_t(n);
            }
            if (rows != s.optics_profiles.size()) return false;
        }
        s.instances = std::size_t(instances);
        s.group_members.assign(members.begin(),members.end());
        s.group_defaults.assign(defaults.begin(),defaults.end());
        s.sampled_visibility = sampled != 0;
        s.has_phong = phong != 0;
        s.video_feeds = feeds != 0;
        s_ = std::move(s);
        names_sent_ = false;
        apply();
        return true;
    }
    void apply() {
        instances_ = s_.instances;
        // The fitted lens is the camera's own part; a lens order still changes it while the house runs.
        lens_fov_ = s_.lens_fov;
        lamps_ = std::size_t(s_.lamps);
        buffered_ = s_.video_feeds;
        detents_ = {};
        seated_.fill(true);
        selected_.reset();
        head_pose_.clear();
        overrides_.assign(s_.group_defaults.size(),-1);
        head_poses_.assign(s_.heads.size(),{});
        head_detents_.assign(s_.heads.size(),{});
        if (!s_.optics_profiles.empty()) {
            detents_ = {0,s_.optics_shape[1]/2,0,s_.optics_shape[3]/2,0};
            for (auto& d : head_detents_) std::copy_n(detents_.begin(),4,d.begin());
        }
        refresh_groups();
    }
    struct Shot {
        int width, height, tile, group_size;
        int x{}, y{};
        std::size_t pass{};
        std::vector<unsigned> passes;
        std::vector<CameraExposure> issued;
        bool scheduled{}, sent{};
    };
    static constexpr std::size_t shot_orders = 4;

    bool is_input(int32_t pin) const override {
        return pin == 1 || pin == 2 || pin == 4 || pin == 7 || pin == 8 || pin == 10 || pin == 11 || pin == 13;
    }
    int32_t pin_bytes(int32_t pin) const override {
        return pin == 10 ? int32_t(sizeof(NodusShellDisplayInfo)) : pin == 18 ? int32_t(sizeof(FrameOrder)) : 8;
    }
    // Pin 19 stays the fault pin; 20, 21 and 22 are the filtered answers for the Phong raster row.
    int32_t fault_pin() const override { return 19; }

    bool guidance_connected() const {
        for (const auto link : {rack_link::geometry_bounds,rack_link::geometry_pose,rack_link::camera_view,
                                rack_link::camera_groups,rack_link::camera_plan})
            if (!seated_[link]) return false;
        return true;
    }
    std::int64_t& detent(std::size_t control) {
        if (selected_ && control < 4) return head_detents_.at(*selected_)[control];
        return detents_[control];
    }
    std::optional<CameraOptics> optics() {
        if (s_.optics_profiles.empty() || detent(4) == 0) return std::nullopt;
        std::size_t row = 0;
        for (std::size_t axis = 0; axis < s_.optics_shape.size(); ++axis)
            row = row*std::size_t(s_.optics_shape[axis])+std::size_t(detent(axis));
        return s_.optics_profiles.at(row);
    }
    bool group_enabled(std::size_t g) const {
        return overrides_[g] < 0 ? bool(s_.group_defaults[g]) : overrides_[g] != 0;
    }
    void refresh_groups() {
        group_mask_.assign(instances_,1.);
        for (std::size_t i=0; i<s_.group_members.size() && i<instances_; ++i)
            group_mask_[i] = group_enabled(s_.group_members[i]);
        ++group_revision_;
        group_source_ = group_mask_;
        group_source_.insert(group_source_.end(),{double(group_revision_),group_packet});
    }

    void order(const std::vector<double>& o) {
        const auto arg = [&](std::size_t i) {
            if (i >= o.size()) throw std::runtime_error("Incomplete Player Camera order");
            return o[i];
        };
        switch (int(arg(0))) {
        case camera_order::lens: lens_fov_ = arg(1); lamps_ = std::size_t(arg(2)); break;
        case camera_order::buffered: buffered_ = arg(1) != 0.; break;
        case camera_order::guidance: guidance_ = arg(1) != 0.; last_view_.clear(); break;
        case camera_order::occlusion: occlusion_ = arg(1) != 0.; last_view_.clear(); break;
        case camera_order::detail: {
            const int steps = int(arg(1));
            detail_ = steps ? steps > 0 : !detail_;
            last_view_.clear();
            break;
        }
        case camera_order::sampled: {
            const int steps = int(arg(1));
            if (s_.sampled_visibility) sampled_on_ = steps ? steps > 0 : !sampled_on_;
            break;
        }
        case camera_order::group: {
            const auto index = std::size_t(arg(1));
            if (index >= overrides_.size()) break;
            const bool enabled = !group_enabled(index);
            overrides_[index] = enabled == s_.group_defaults[index] ? -1 : int(enabled);
            refresh_groups();
            break;
        }
        case camera_order::head: {
            const auto index = std::size_t(arg(1));
            if (index >= s_.heads.size()) break;
            if (selected_ == index) { adjust(4,-1); break; }
            selected_ = index;
            head_pose_ = head_poses_[index];
            detents_[4] = 1;
            last_view_.clear();
            break;
        }
        case camera_order::detent: adjust(std::size_t(arg(1)),int(arg(2))); break;
        case camera_order::invalidate:
            // A discontinuous placement is a different view. Never reuse the mask of
            // the room we left, even if its reply arrives after the teleport.
            last_view_.clear();
            minimum_plan_ = request_+1;
            clear_override_ = true;
            break;
        case camera_order::translate: {
            const auto pose = int(arg(1));
            current_geometry_[pose] = pending_geometry_[pose] = Vec{arg(2),arg(3),arg(4)};
            break;
        }
        case camera_order::seat: {
            const auto link = std::size_t(arg(1));
            const bool seated = arg(2) != 0.;
            if (link >= seated_.size()) break;
            seated_[link] = seated;
            if (link == rack_link::walk_override) {
                walk_seated_ = seated;
                clear_override_ = clear_override_ || !seated;
            }
            if (link == rack_link::shadow_views || link == rack_link::shadow_masks || link == rack_link::camera_groups ||
                link == rack_link::geometry_bounds || link == rack_link::geometry_pose) shadow_request_.clear();
            if (link == rack_link::camera_groups && seated) {
                group_source_ = group_mask_;
                group_source_.insert(group_source_.end(),{double(group_revision_),group_packet});
            }
            if (link == rack_link::geometry_pose && seated) {
                pending_geometry_ = current_geometry_;
                last_rendered_poses_.clear();
            }
            if (link == rack_link::camera_view || link == rack_link::camera_plan) light_request_.clear();
            if (link == rack_link::camera_plan || link == rack_link::camera_groups || link == rack_link::geometry_bounds ||
                link == rack_link::geometry_pose || link == rack_link::camera_view || link == rack_link::walk_override) {
                last_view_.clear();
                minimum_plan_ = request_+1;
            }
            break;
        }
        case camera_order::shadow: {
            if (o.size() < 2 || (o.size()-2)%16) throw std::runtime_error("Invalid shadow order");
            shadow_serial_ = uint64_t(o[1]);
            shadow_request_.assign(o.begin()+2,o.end());
            shadow_request_.insert(shadow_request_.end(),{double(group_revision_),double(shadow_serial_),shadow_packet});
            break;
        }
        case camera_order::light: {
            if (o.size() < 2+light_view_header) throw std::runtime_error("Invalid light order");
            light_request_.assign(o.begin()+2,o.end());
            light_request_.insert(light_request_.end(),{o[1],light_influence_packet});
            break;
        }
        case camera_order::shot: {
            Shot shot{int(arg(1)),int(arg(2)),int(arg(3)),int(arg(4))};
            if (shot.width < 1 || shot.height < 1 || shot.tile < 1 || shot.group_size < 1) break;
            const auto same = std::find_if(shots_.begin(),shots_.end(),[&](const Shot& s) {
                return s.width == shot.width && s.height == shot.height && s.tile == shot.tile &&
                       s.group_size == shot.group_size;
            });
            if (same != shots_.end()) { same->sent = false; break; }
            if (shots_.size() == shot_orders) shots_.erase(shots_.begin());
            shots_.push_back(std::move(shot));
            break;
        }
        default: throw std::runtime_error("Unknown Player Camera order");
        }
    }

    void adjust(std::size_t index, int steps) {
        if (s_.optics_profiles.empty() || index >= camera_controls) return;
        auto& value = detent(index);
        const int stops = index < s_.optics_shape.size() ? s_.optics_shape[index] : 2;
        if (index == 4 && !steps) value = !value;
        else value = std::clamp<std::int64_t>(value+(steps ? steps : 1),0,stops-1);
        if (index == 4 && !value) {
            selected_.reset();
            head_pose_.clear();
        }
        last_view_.clear();
    }

    std::optional<CameraStill> video_camera(const Vec& eye, const Vec& heading, double fov, double aspect, int feed) {
        const auto o = optics();
        if (o) fov = o->field(aspect);
        if (!feed) return CameraStill{eye,heading,fov,o};
        if (s_.heads.empty()) return {};
        const auto& pose = s_.heads.at(selected_.value_or(0));
        return CameraStill{{pose[0],pose[1],pose[2]},{pose[3],pose[4],pose[5]},fov,o};
    }

    // One view of the camera: what it asks the filter for, and the plan it holds until the filter answers.
    const CameraPlan& plan_view(const Vec& walk_eye, const Vec& walk_heading, double fov, double aspect,
                                double exposure, std::size_t lights, std::span<const RackMat> poses, int width,
                                int height, const CameraStill* still, const ToolTableObject* object) {
        const auto o = still ? still->optics : optics();
        if (still) fov = still->fov;
        if (o) fov = o->field(aspect);
        const auto heading = still ? still->direction : walk_heading;
        const auto eye = still ? still->eye : walk_eye;
        // Until the selected head's pose arrives, the view stays on the walker's eye.
        const bool mounted = !still && selected_.has_value() && head_pose_.size() == 7;
        const std::vector<double> pose{eye[0],eye[1],eye[2],heading[0],heading[1],heading[2]};
        std::vector<double> view{fov,aspect,exposure,double(lights)};
        if (mounted) view.insert(view.end(),head_pose_.begin(),head_pose_.begin()+6);
        const bool sampled = s_.sampled_visibility && guidance_ && !poses.empty() && width>0 && height>0;
        const bool changed_poses = sampled && !std::equal(poses.begin(),poses.end(),
            last_rendered_poses_.begin(),last_rendered_poses_.end());
        if (sampled) view.insert(view.end(),{double(width),double(height)});
        if (pose == last_pose_ && view == last_view_ && pending_geometry_.empty() && !changed_poses &&
            last_group_revision_ == group_revision_) return plan_;
        if (last_group_revision_ != group_revision_ || last_view_.empty() || last_view_.size() != view.size())
            minimum_plan_ = request_+1;
        last_group_revision_ = group_revision_;
        plan_.optics = o;
        last_pose_ = pose_source_ = pose;
        for (const auto& [id,translation] : pending_geometry_)
            pose_source_.insert(pose_source_.end(),{double(id),translation[0],translation[1],translation[2]});
        pose_source_.push_back(double(++request_));
        if (sampled) {
            if (!rendered_poses_source_.empty()) rendered_poses_source_.resize(rendered_poses_source_.size()-2);
            if (changed_poses) {
                rendered_poses_source_.clear();
                last_rendered_poses_.assign(poses.begin(),poses.end());
                for (const auto& matrix : poses)
                    rendered_poses_source_.insert(rendered_poses_source_.end(),matrix.begin(),matrix.end());
            }
            rendered_poses_source_.insert(rendered_poses_source_.end(),{double(request_),rendered_poses_packet});
        }
        for (const auto& [name,value] : {std::pair{"fov",fov},{"aspect",aspect},{"exposure",exposure}})
            if (auto* field = own_field<double>(object,name,1)) *field = value;
        last_view_ = view;
        view_source_ = view;
        view_source_.insert(view_source_.end(),{double(group_revision_),double(detail_),
            (guidance_ ? 1. : 0.)+(occlusion_ ? 2. : 0.),double(request_)});
        plan_.eye = mounted ? Vec{head_pose_[0],head_pose_[1],head_pose_[2]} : eye;
        plan_.direction = mounted ? Vec{head_pose_[3],head_pose_[4],head_pose_[5]} : heading;
        plan_.fov = fov;
        plan_.aspect = aspect;
        plan_.exposure = exposure;
        plan_.high_detail = detail_ != 0;
        if (still || !guidance_ || !guidance_connected() || filter_revision_ < minimum_plan_) {
            plan_.from_filter = false;
            plan_.sampled = false;
            plan_.scene_occluded = 0;
            plan_.visible = group_mask_;
        }
        if (plan_.linear_passes.size() != lights) {
            plan_.linear_passes.clear();
            for (unsigned i = 0; i < lights; ++i) plan_.linear_passes.push_back(i);
        }
        ++rendered_revision_;
        return plan_;
    }

    void step(const ToolRowPortAccess& p, const ToolTableObject* object) override {
        for (std::vector<double> o; receive(p,13,o);) order(o);
        // The window the camera serves: the shell's display info (nodus_shell_contract.h).
        NodusShellDisplayInfo shown{};
        std::size_t used{};
        while (p.consume(p.host,10,&shown,sizeof(shown),&used))
            if (used == sizeof(shown) && shown.width > 0 && shown.height > 0) {
                display_ = {double(shown.width),double(shown.height),0.};
                display_live_ = true;
            }
        // The walker wire: eye, heading, then every part pose (16 values each).
        for (std::vector<double> signal; receive(p,11,signal);) {
            if (signal.size() < 6 || (signal.size()-6) % 16)
                throw std::runtime_error("Player Camera received an invalid walker signal");
            walker_ = std::array<Vec,2>{Vec{signal[0],signal[1],signal[2]},Vec{signal[3],signal[4],signal[5]}};
            walker_poses_.resize((signal.size()-6)/16);
            for (std::size_t i = 0; i < walker_poses_.size(); ++i)
                for (std::size_t k = 0; k < 16; ++k) walker_poses_[i][k] = float(signal[6+16*i+k]);
        }
        // Every head's pose, by its index; the selected head's is the mounted view.
        for (std::vector<double> head; receive(p,4,head);) {
            if (head.size() != 7 || head[6] < 0 || std::size_t(head[6]) >= head_poses_.size())
                throw std::runtime_error("Invalid Studio camera head pose");
            if (selected_ == std::size_t(head[6])) head_pose_ = head;
            head_poses_[std::size_t(head[6])] = std::move(head);
        }
        if (display_live_ && walker_ && lens_fov_ > 0) {
            const auto [eye,heading] = *walker_;
            const auto [width,height,exposure] = display_;
            const double aspect = width/height;
            const auto poses = s_.sampled_visibility && sampled_on_ ? std::span<const RackMat>(walker_poses_)
                                                                     : std::span<const RackMat>{};
            // Every view due is planned on this turn: the walker's alone, or each video feed the camera has.
            const auto send = [&](int feed, const CameraPlan& made) {
                frame_due_ = true;
                auto packet = encode_camera_view(feed,made,rendered_revision_,++phong_sequence_);
                if (s_.has_phong) phong_views_.push_back(packet);
                planned_views_.push_back(std::move(packet));
            };
            if (!buffered_) send(-1,plan_view(eye,heading,lens_fov_,aspect,exposure,lamps_,poses,int(width),int(height),
                                              nullptr,object));
            else for (int feed = 0; feed < 2; ++feed) {
                feed_views_[feed] = video_camera(eye,heading,lens_fov_,aspect,feed);
                if (!feed_views_[feed]) continue;
                feed_plans_[feed] = plan_view(eye,heading,lens_fov_,aspect,exposure,lamps_,poses,int(width),
                                              int(height),&*feed_views_[feed],object);
                send(feed,*feed_plans_[feed]);
            }
            // A view the wire could not yet take is superseded by a newer one of the same feed.
            const auto newest = [](std::deque<std::vector<double>>& queue) {
                for (std::size_t i = 0; i < queue.size(); ++i)
                    for (std::size_t k = i+1; k < queue.size(); ++k)
                        if (queue[k][phong_view_feed] == queue[i][phong_view_feed]) {
                            queue.erase(queue.begin()+std::ptrdiff_t(i--));
                            break;
                        }
            };
            newest(phong_views_);
            newest(planned_views_);
        }
        // The camera's geometry poses go to the Walk / Collide pose output board, its plan floor first.
        const auto send_pose = [&](std::vector<double>& source) {
            if (source.empty()) return false;
            std::vector<double> signal{double(minimum_plan_)};
            signal.insert(signal.end(),source.begin(),source.end());
            if (!publish(p,12,signal)) return false;
            source.clear();
            return true;
        };
        if (clear_override_ && publish(p,12,std::array{0.,walk_seated_ ? 1. : 0.,clear_override_packet}))
            clear_override_ = false;
        if (send_pose(pose_source_)) pending_geometry_.clear();
        if (pose_source_.empty()) send_pose(rendered_poses_source_);
        collect(p,object);
        publish_status(p);
    }

    void collect(const ToolRowPortAccess& ports, const ToolTableObject* object) {
        // Each feed's view on its own latest-only fiber: the player's (and the walker's single view) on pin 3, the studio
        // head's on pin 23. A view the fiber cannot take yet waits; the next of its feed supersedes it.
        for (auto it = phong_views_.begin(); it != phong_views_.end();)
            if (publish(ports,(*it)[phong_view_feed] == 1. ? 23 : 3,*it)) it = phong_views_.erase(it);
            else ++it;
        // Every turn that planned a view orders the frame drawing it, sized for the window (pin 18, to the render
        // timing card and on to the Phong board): the camera, not the window loop, asks for frames.
        if (frame_due_ && ports.can_publish(ports.host,18,1)) {
            const FrameOrder order{display_[0],display_[1],1.,0.,double(++frame_sequence_)};
            if (ports.publish(ports.host,18,order.data(),sizeof(order))) frame_due_ = false;
        }
        while (!planned_views_.empty() && publish(ports,15,planned_views_.front())) planned_views_.pop_front();
        if (receive(ports,8,importance_phong_) && importance_phong_.back() != phong_emissive_importance)
            throw std::runtime_error("Invalid emissive importance on Camera fiber");
        if (s_.has_phong && !importance_phong_.empty() && publish(ports,9,importance_phong_)) importance_phong_.clear();
        if (!group_source_.empty() && publish(ports,5,group_source_)) group_source_.clear();
        if (publish_view(ports,0,view_source_,light_request_)) view_source_.clear();
        if (!shadow_request_.empty() && publish(ports,6,shadow_request_)) shadow_request_.clear();
        // Drain the reply fiber: answers to superseded requests never hold back the current one.
        std::vector<double> masks;
        while (receive(ports,7,masks)) {
            if (masks.back() != double(shadow_serial_)) continue;
            shadow_out_ = masks;   // the words, then the order's serial: the Phong raster row's answer (pin 20)
            masks.push_back(shadow_reply_packet);
            shadow_reply_ = std::move(masks);
        }
        if (!shadow_reply_.empty() && publish(ports,16,shadow_reply_)) shadow_reply_.clear();
        if (!shadow_out_.empty() && publish(ports,20,shadow_out_)) shadow_out_.clear();
        // The geometry groups' names, once: the Phong raster row maps the emissive importance's group numbers to its lights' groups.
        if (!names_sent_ && !s_.group_names.empty() && ports.can_publish(ports.host,22,1)) {
            std::string text;
            for (const auto& name : s_.group_names) text += '"' + name + "\"\n";
            const uint64_t shape[]{text.size()};
            Tensor names;
            names.id = nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
            if (names.id && nodus_tensor_write(names.id,0,text.data(),int64_t(text.size())) == int64_t(text.size()) &&
                ports.publish(ports.host,22,&names.id,sizeof(names.id))) { names.id = 0; names_sent_ = true; }
        }
        if (receive(ports, 2, backup_) && backup_.size() != instances_*5)
            throw std::runtime_error("Blueprint backup geometry differs from the loaded scene");
        // Every posted shot order gets its whole exposure schedule on this tick, issued again when the light plan
        // it was issued for changes. The order is not a queue that releases one tile per tick.
        for (auto& s : shots_) {
            if (plan_.linear_passes.empty()) continue;
            if (s.scheduled && s.passes != plan_.linear_passes) s = Shot{s.width,s.height,s.tile,s.group_size};
            if (!s.scheduled) {
                while (s.y < s.height) {
                    const int first = s.pass ? int(s.pass-1) : -1;
                    const int remaining = int(plan_.linear_passes.size())-first;
                    const int count = first < 0 ? 0 : std::min(s.group_size,remaining);
                    const CameraExposure exposure{s.x, s.y, std::min(s.tile,s.width-s.x), std::min(s.tile,s.height-s.y),
                        first < 0 ? -1 : int(plan_.linear_passes[std::size_t(first)]),count,
                        first >= 0 && count == remaining};
                    s.issued.push_back(exposure);
                    if (exposure.last) {
                        s.pass = 0;
                        s.x += exposure.width;
                        if (s.x == s.width) {
                            s.x = 0;
                            s.y += exposure.height;
                        }
                    } else s.pass += first < 0 ? 1 : std::size_t(count);
                }
                for (const auto& [name,value] : {std::pair{"tile_x",double(s.issued.back().x)},
                                                 {"tile_y",double(s.issued.back().y)},
                                                 {"light",double(s.issued.back().light)}})
                    if (auto* field = own_field<double>(object,name,1)) *field = value;
                s.passes = plan_.linear_passes;
                s.scheduled = true;
                s.sent = false;
            }
            if (!s.sent) {
                std::vector<double> reply{double(s.width),double(s.height),double(s.tile),double(s.group_size)};
                for (const auto& e : s.issued)
                    reply.insert(reply.end(),{double(e.x),double(e.y),double(e.width),double(e.height),double(e.light),
                                              double(e.light_count),e.last ? 1. : 0.});
                reply.push_back(shot_reply_packet);
                s.sent = publish(ports,16,reply);
            }
        }
        if (!light_reply_.empty() && publish(ports,16,light_reply_)) light_reply_.clear();
        if (!light_out_.empty() && publish(ports,21,light_out_)) light_out_.clear();
        if (!receive(ports, 1, plan_frame_)) return;
        if (auto light=split_light_view(plan_frame_); !light.empty()) {
            if (light.size()<3) throw std::runtime_error("Invalid light influence response");
            light.back() = light_reply_packet;   // the mask, its serial, then the reply's tag
            light_out_.assign(light.begin(),light.end()-1);   // the mask and its serial: the Phong raster row's answer (pin 21)
            light_reply_ = std::move(light);
        }
        if (plan_frame_.empty()) return;
        constexpr std::size_t camera_values = 12;
        const auto first_light = instances_+camera_values;
        if (plan_frame_.size() <= first_light+1 || plan_frame_.size() > first_light+max_sources+1 ||
            plan_frame_.back() > double(request_))
            throw std::runtime_error("Player Camera received an invalid geometry and exposure plan");
        if (!guidance_ || !guidance_connected() || plan_frame_.back() < double(minimum_plan_) ||
            plan_frame_.back() < double(filter_revision_)) return;
        filter_revision_ = uint64_t(plan_frame_.back());
        plan_.visible.assign(plan_frame_.begin(), plan_frame_.begin()+std::ptrdiff_t(instances_));
        const auto camera = plan_frame_.begin()+std::ptrdiff_t(instances_);
        // Late guidance changes visibility only. Never rewind a moving player's camera.
        if (camera[9] != 0. && camera[9] != 1.)
            throw std::runtime_error("Player Camera received an invalid mesh detail detent");
        if (!std::isfinite(camera[10]) || camera[10] < 0 || camera[10] > double(instances_) ||
            std::floor(camera[10]) != camera[10])
            throw std::runtime_error("Player Camera received an invalid scene cull count");
        plan_.scene_occluded = static_cast<std::size_t>(camera[10]);
        plan_.from_filter = true;
        plan_.sampled = camera[11] != 0.;
        std::vector<unsigned> passes;
        for (auto it = plan_frame_.begin()+std::ptrdiff_t(first_light); it != plan_frame_.end()-1; ++it) {
            if (!std::isfinite(*it) || *it < 0 || *it >= max_sources || std::floor(*it) != *it)
                throw std::runtime_error("Player Camera received an invalid light index");
            passes.push_back(static_cast<unsigned>(*it));
        }
        if (filter_revision_ == request_) plan_.linear_passes = std::move(passes);
        ++rendered_revision_;
    }

    void publish_status(const ToolRowPortAccess& p) {
        std::vector<double> status(camera_status::header);
        status[camera_status::request] = double(request_);
        status[camera_status::filter_revision] = double(filter_revision_);
        status[camera_status::rendered_revision] = double(rendered_revision_);
        status[camera_status::from_filter] = plan_.from_filter ? 1. : 0.;
        status[camera_status::group_revision] = double(group_revision_);
        status[camera_status::detail] = double(detail_);
        status[camera_status::sampled] = sampled_on_ ? 1. : 0.;
        status[camera_status::selected_head] = selected_ ? double(*selected_) : -1.;
        status[camera_status::mounted] = selected_ && head_pose_.size() == 7 ? 1. : 0.;
        for (std::size_t i = 0; i < camera_controls; ++i) status[camera_status::detents+i] = double(detent(i));
        status[camera_status::instances] = double(instances_);
        status.insert(status.end(),group_mask_.begin(),group_mask_.end());
        status.push_back(double(overrides_.size()));
        status.insert(status.end(),overrides_.begin(),overrides_.end());
        if (status != status_sent_ && publish(p,14,status)) {
            // The same status to the Phong board, whose draw reads the groups and the detail from the library.
            publish(p,17,status);
            status_sent_ = std::move(status);
        }
    }

    CameraRackSetup s_;
    std::size_t instances_{};
    std::array<bool,rack_link::count> seated_{};
    std::vector<std::int64_t> overrides_;
    std::vector<double> group_mask_, group_source_;
    std::uint64_t group_revision_{}, last_group_revision_{};
    std::array<std::int64_t,camera_controls> detents_{};
    std::vector<std::array<std::int64_t,4>> head_detents_;
    std::vector<std::vector<double>> head_poses_;
    std::optional<std::size_t> selected_;
    std::vector<double> head_pose_;
    double lens_fov_{};
    std::size_t lamps_{};
    bool buffered_{}, guidance_ = true, occlusion_ = true, sampled_on_{}, walk_seated_ = true, clear_override_{};
    std::int64_t detail_ = 1;
    CameraDisplay display_{};
    bool display_live_{}, frame_due_{};
    std::uint64_t frame_sequence_{};
    std::optional<std::array<Vec,2>> walker_;
    std::vector<RackMat> walker_poses_, last_rendered_poses_;
    std::array<std::optional<CameraStill>,2> feed_views_;
    std::array<std::optional<CameraPlan>,2> feed_plans_;
    std::uint64_t phong_sequence_{}, request_{}, minimum_plan_{}, filter_revision_{}, rendered_revision_{};
    std::uint64_t shadow_serial_{};
    std::map<int,Vec> pending_geometry_, current_geometry_;
    std::vector<double> last_pose_, last_view_, pose_source_, view_source_, rendered_poses_source_;
    std::vector<double> plan_frame_, backup_, importance_phong_;
    std::deque<std::vector<double>> phong_views_, planned_views_;   // views planned, each feed's newest, for the wires
    std::vector<double> shadow_request_, shadow_reply_, light_request_, light_reply_, shadow_out_, light_out_;
    bool names_sent_{};
    std::vector<double> status_sent_;
    std::vector<Shot> shots_;
    CameraPlan plan_;
};

class Filter final : public Board {
public:
    // Settings: the instance count and the Blueprint folder the sampled visibility chip reads its materials from.
    // The chip is the Python row of its own board (house/rack_sampled_visibility.pyrow), a table that waits for every
    // input: when the Camera's view asks for sampled visibility this row sends the chip's six byte arguments on pins
    // 17-22 (folder, mesh, layout, poses, view, allowed), all six in one turn or none, the chip's board runs once all
    // six have arrived, and its mask comes back on pin 16 "sample_mask" on a later turn. Pin 23 is the fault.
    Filter() : Board(3,24) {}
private:
    int32_t fault_pin() const override { return 23; }
    house::Writer& save(house::Writer& w) const override { return RackFilterSettings{instances_,chip_folder_}.write(w); }
    bool load(house::Reader& r) override {
        std::uint64_t instances{};
        std::string folder;
        if (!r(instances)(folder).ok || instances > (1u<<24)) return false;
        instances_ = std::size_t(instances);
        chip_folder_ = std::move(folder);
        return true;
    }
    bool is_input(int32_t pin) const override {
        return pin < 3 || pin == 5 || pin == 7 || pin == 8 || pin == 11 || pin == 12 || pin == 13 || pin == 16;
    }
    // The chip's mask, if one has come back on its pin.
    bool take_mask(const ToolRowPortAccess& ports, std::vector<std::uint8_t>& mask) {
        Tensor handle;
        std::size_t bytes{};
        if (!ports.consume(ports.host,16,&handle.id,sizeof(handle.id),&bytes)) return false;
        if (bytes != sizeof(handle.id)) return false;
        NodusTensorDesc desc{};
        if (!handle.id || nodus_tensor_describe(handle.id,&desc) != NODUS_OK || desc.dtype != NODUS_DTYPE_U8 ||
            desc.element_count != instances_)
            throw std::runtime_error("Geometry Filter chip returned a mask for a different scene");
        mask.resize(instances_);
        if (instances_ && nodus_tensor_read(handle.id,0,mask.data(),instances_) != int64_t(instances_))
            throw std::runtime_error("Geometry Filter chip mask is incomplete");
        return true;
    }
    // The chip's six arguments on its pins (folder, mesh, layout, poses, view, allowed), mesh and layout only until
    // the chip has answered once. All six are sent in one turn or none is: each pin must have room first. False when
    // there is nothing to ask with yet (no folder, mesh, layout, rendered poses or groups) or no room: the frustum
    // plan stands and the next view asks again.
    bool request_sample(const ToolRowPortAccess& ports, std::span<const double> view) {
        if (chip_folder_.empty() || mesh_.empty() || rendered_poses_.empty() || allowed_groups_.empty() || view.empty() ||
            (!chip_loaded_ && layout_.empty()))
            return false;
        for (int32_t pin = 17; pin <= 22; ++pin)
            if ((ports.connected && !ports.connected(ports.host,pin)) || !ports.can_publish(ports.host,pin,1)) return false;
        std::vector<std::uint8_t> enabled(allowed_groups_.size());
        std::transform(allowed_groups_.begin(),allowed_groups_.end(),enabled.begin(),[](double v) { return v != 0.; });
        const std::uint8_t retained{};
        const std::array<std::span<const std::byte>,6> values{
            std::as_bytes(std::span(chip_folder_)),
            chip_loaded_ ? std::span<const std::byte>(std::as_bytes(std::span(&retained,1))) : std::as_bytes(std::span(mesh_)),
            chip_loaded_ ? std::span<const std::byte>(std::as_bytes(std::span(&retained,1))) : std::as_bytes(std::span(layout_)),
            std::as_bytes(std::span(rendered_poses_)),std::as_bytes(view),std::as_bytes(std::span(enabled))};
        std::array<Tensor,6> tensors;
        for (std::size_t i=0; i<values.size(); ++i) {
            const std::uint64_t size[]{values[i].size()};
            tensors[i].id = nodus_tensor_create(NODUS_DTYPE_U8,1,size);
            if (!tensors[i].id ||
                nodus_tensor_write(tensors[i].id,0,values[i].data(),values[i].size()) != int64_t(values[i].size()))
                throw std::runtime_error("Cannot make the Camera sample for the Geometry Filter chip");
        }
        for (std::size_t i=0; i<tensors.size(); ++i) {
            if (!ports.publish(ports.host,int32_t(17+i),&tensors[i].id,sizeof(tensors[i].id)))
                throw std::runtime_error("The Geometry Filter chip's pin refused a sample it had room for");
            tensors[i].id = 0;
        }
        return true;
    }
    void step(const ToolRowPortAccess& ports, const ToolTableObject*) override {
        if (awaiting_) {
            std::vector<std::uint8_t> mask;
            if (take_mask(ports,mask)) {
                chip_loaded_ = true;
                awaiting_ = false;
                std::copy(mask.begin(),mask.end(),sample_data_.begin());
                sample_data_[instances_+10] = 0.;
                sample_data_[instances_+11] = 1.;
                sampled_reply_ = std::move(sample_data_);
            }
        }
        for (std::vector<double> o; receive(ports,12,o);) {
            if (o.size() >= 2 && o[0] == 1.) emitters_ = o[1] != 0.;
            else if (o.size() >= 2 && o[0] == 2. && o.size() == 2+std::size_t(o[1])) {
                group_rooms_.assign(o.begin()+2,o.end());
                rooms_dirty_ = true;
            } else throw std::runtime_error("Invalid Geometry Filter order");
        }
        for (Tensor mesh;;) {
            std::size_t bytes{};
            if (!ports.consume(ports.host,13,&mesh.id,sizeof(mesh.id),&bytes)) break;
            // The mesh is the Blueprint's geometry file as it comes off its file row: the file's bytes (u8), which are
            // floats, six to a vertex; or those floats as an f32 tensor.
            NodusTensorDesc desc{};
            if (bytes != sizeof(mesh.id) || nodus_tensor_describe(mesh.id,&desc) != NODUS_OK || desc.rank != 1 ||
                !((desc.dtype == NODUS_DTYPE_F32) || (desc.dtype == NODUS_DTYPE_U8 && desc.total_bytes % sizeof(float) == 0)))
                throw std::runtime_error("Invalid Blueprint mesh on the Geometry Filter");
            mesh_.resize(desc.total_bytes/sizeof(float));
            if (nodus_tensor_read(mesh.id,0,mesh_.data(),mesh_.size()*sizeof(float)) != int64_t(mesh_.size()*sizeof(float)))
                throw std::runtime_error("Incomplete Blueprint mesh");
            nodus_tensor_destroy(std::exchange(mesh.id,0));
        }
        if (receive(ports,11,room_proximity_)) rooms_dirty_ = true;
        if (rooms_dirty_ && !group_rooms_.empty()) {
            std::vector<double> rooms{double(group_rooms_.size())};
            rooms.insert(rooms.end(),group_rooms_.begin(),group_rooms_.end());
            rooms.insert(rooms.end(),room_proximity_.begin(),room_proximity_.end());
            if (publish(ports,14,rooms)) rooms_dirty_ = false;
        }
        const double received = room_proximity_.empty() ? 0. : 1.;
        if (received != status_sent_ && publish(ports,15,std::array{received})) status_sent_ = received;
        filter(ports);
    }

    void filter(const ToolRowPortAccess& ports) {
        std::vector<double> incoming;
        bool geometry = false, movement = false;
        if (receive(ports,0,incoming)) {
            if (incoming.back() == layout_packet) {
                incoming.pop_back();
                if (incoming.size() != instances_*18) throw std::runtime_error("Invalid Blueprint mesh layout");
                layout_ = std::move(incoming);
            } else {
                bounds_ = std::move(incoming);
                geometry = true;
            }
        }
        if (receive(ports,1,incoming)) {
            if (incoming.back() == rendered_poses_packet) {
                if (incoming.size() < 2 || (incoming.size()-2)%16)
                    throw std::runtime_error("Invalid rendered poses on the Geometry Filter fiber");
                rendered_poses_revision_ = std::uint64_t(incoming[incoming.size()-2]);
                if (incoming.size() > 2) {
                    rendered_poses_.resize((incoming.size()-2)/16);
                    for (std::size_t i=0; i<rendered_poses_.size(); ++i)
                        for (std::size_t k=0; k<16; ++k) rendered_poses_[i][k] = static_cast<float>(incoming[16*i+k]);
                }
            } else {
                pose_ = std::move(incoming);
                movement = true;
            }
        }
        bool settings = false;
        if (receive(ports,7,incoming)) {
            if (incoming.size() != instances_+2 || incoming.back() != group_packet)
                throw std::runtime_error("Invalid Geometry Filter group mask");
            filter_groups_ = uint64_t(incoming[instances_]);
            incoming.resize(instances_);
            allowed_groups_ = std::move(incoming);
            dirty_ = true;
        }
        while (receive(ports,8,shadow_input_)) {}   // drain: the newest shadow request is the one answered
        if (receive(ports,2,incoming)) {
            const auto light=split_light_view(incoming);
            if (!light.empty()) {
                constexpr std::size_t record=9;
                if (light.size()<light_view_header+2 || (light.size()-light_view_header-2)%record)
                    throw std::runtime_error("Invalid light influence view");
                light_reply_.clear();
                for (std::size_t i=light_view_header;i+record<=light.size()-2;i+=record)
                    light_reply_.push_back(light_reaches_view({light[i],light[i+1],light[i+2]},
                        std::max({light[i+3],light[i+4],light[i+5]}),light[i+6],light[i+7],light[i+8],
                        {light[0],light[1],light[2]},{light[3],light[4],light[5]},light[6],light[7],
                        light_influence_threshold,light[8],light[9]));
                light_reply_.insert(light_reply_.end(),light.end()-2,light.end());
            }
            if (!incoming.empty()) {
                if (incoming.size() < 8) throw std::runtime_error("Incomplete Camera view request");
                const auto revision = incoming.back();
                view_groups_ = uint64_t(incoming[incoming.size()-4]);
                view_high_ = incoming[incoming.size()-3] != 0.;
                const int flags = int(incoming[incoming.size()-2]);
                view_guidance_ = flags & 1;
                view_occlusion_ = flags & 2;
                incoming.resize(incoming.size()-4);
                incoming.push_back(revision);
                view_ = std::move(incoming);
                settings = true;
            }
        }
        if (movement) {
            if (pose_.size() < 7 || (pose_.size()-7)%4)
                throw std::runtime_error("Invalid Walk / Collide geometry pose");
            for (std::size_t i=6; i+4<pose_.size(); i+=4)
                translations_[int(pose_[i])] = {pose_[i+1],pose_[i+2],pose_[i+3]};
        }
        if (!shadow_input_.empty() && bounds_.size() >= instances_*5 && !allowed_groups_.empty()) {
            const auto n = shadow_input_.size();
            if (n < 19 || (n-3)%16 || shadow_input_.back() != shadow_packet)
                throw std::runtime_error("Geometry Filter received an invalid shadow view");
            if (shadow_input_[n-3] == double(filter_groups_)) {
                shadow_reply_ = shadow_masks(std::span(bounds_).first(instances_*5),
                    std::span(shadow_input_).first(n-3),translations_,allowed_groups_);
                shadow_reply_.push_back(shadow_input_[n-2]);
                shadow_input_.clear();
            } else if (shadow_input_[n-3] < double(filter_groups_)) shadow_input_.clear();
        }
        if (!shadow_reply_.empty() && publish(ports,9,shadow_reply_)) shadow_reply_.clear();
        if (emitters_) {
            if (movement) {
                const Vec eye{pose_[0],pose_[1],pose_[2]};
                if (last_importance_eye_ != eye) {
                    last_importance_eye_ = eye;
                    importance_view_ = {eye[0],eye[1],eye[2],pose_.back()};
                }
            }
            if (!importance_view_.empty() && publish(ports,6,importance_view_)) importance_view_.clear();
            receive(ports,5,importance_relay_);
            if (!importance_relay_.empty() && publish(ports,10,importance_relay_)) importance_relay_.clear();
        }
        dirty_ = dirty_ || geometry || movement || settings;
        if (!sampled_reply_.empty()) {
            const auto had_light=!light_reply_.empty();
            if (!publish_view(ports,3,sampled_reply_,light_reply_)) return;
            sampled_reply_.clear();
            if (had_light) return;
        }
        if (!view_guidance_ || !dirty_ || bounds_.empty() || allowed_groups_.empty() || pose_.empty() || view_.empty() ||
            !ports.can_publish(ports.host, 3, 1)) {
            if (!light_reply_.empty()) publish_view(ports,3,{},light_reply_);
            return;
        }
        const bool sampled = view_.size() == 7 || view_.size() == 13;
        const bool mounted = view_.size() == 11 || view_.size() == 13;
        const auto instance_values = instances_*5;
        if (bounds_.size() < instance_values || (bounds_.size()-instance_values)%box_values ||
            (!mounted && !sampled && view_.size() != 5) || view_[3] < 1 || view_[3] > max_sources)
            throw std::runtime_error("Geometry Filter inputs disagree with the installed camera and map");
        if (pose_.back() != view_.back() || filter_groups_ != view_groups_ ||
            (sampled && (layout_.empty() || rendered_poses_revision_ != std::uint64_t(view_.back())))) {
            if (!light_reply_.empty()) publish_view(ports,3,{},light_reply_);
            return;
        }
        const auto active_pose = mounted ? std::vector<double>(view_.begin()+4,view_.begin()+10) : pose_;
        const auto instance_bounds = std::span(bounds_).first(instance_values);
        auto data = visible_instances(instance_bounds,active_pose,view_,translations_);
        const auto hidden = view_occlusion_
            ? occluded_instances(instance_bounds,std::span(bounds_).subspan(instance_values),active_pose,data,translations_)
            : std::vector<std::size_t>{};
        for (const auto index : hidden) data[index] = 0.;
        data.insert(data.end(),active_pose.begin(),active_pose.begin()+6);
        data.insert(data.end(), view_.begin(), view_.begin()+3);
        data.push_back(double(view_high_));
        data.push_back(double(hidden.size()));
        data.push_back(0.);
        // Each light contributes a full linear exposure. Resolve and normalize once after accumulation.
        for (unsigned i = 0; i < unsigned(view_[3]); ++i) data.push_back(i);
        data.push_back(view_.back());
        auto walk_data = data;
        for (std::size_t i=0; i<instances_; ++i)
            if (!allowed_groups_[i]) data[i] = 0.;
        if (!publish_view(ports,3,data,light_reply_)) return;
        // The camera's occlusion result does not remove solids from walking.
        if (mounted) std::fill_n(walk_data.begin(),instances_,1.);
        else for (const auto index : hidden) walk_data[index] = 1.;
        publish(ports,4,walk_data);
        dirty_ = false;
        if (sampled && !awaiting_) {
            // The frustum plan stands until the chip answers; a view that finds no chip (no stack, no folder, no mesh)
            // keeps it, and the next view asks again.
            std::vector<double> rays(active_pose.begin(),active_pose.begin()+6);
            rays.insert(rays.end(),{view_[0],view_[view_.size()-3],view_[view_.size()-2],double(view_high_)});
            if (request_sample(ports,rays)) {
                sample_data_ = std::move(data);
                awaiting_ = true;
            }
        }
    }

    std::size_t instances_{};
    std::string chip_folder_;
    bool chip_loaded_{}, awaiting_{};
    std::vector<double> sample_data_;
    std::vector<float> mesh_;
    bool emitters_{}, rooms_dirty_{};
    double status_sent_ = -1.;
    std::vector<double> group_rooms_, room_proximity_;
    std::vector<double> bounds_, layout_, pose_, view_, allowed_groups_, shadow_input_, shadow_reply_;
    std::vector<double> light_reply_, sampled_reply_, importance_view_, importance_relay_;
    std::vector<RackMat> rendered_poses_;
    std::uint64_t rendered_poses_revision_{}, filter_groups_{}, view_groups_{};
    std::map<int,Vec> translations_;
    std::optional<Vec> last_importance_eye_;
    bool dirty_{}, view_guidance_{}, view_occlusion_{}, view_high_{};
};

// The two rows around the emissive sphere chip share its table: the input row writes a batch into the chip's
// columns and the batch fields, the chip fills the margins, the output row reads them and marks the batch taken.
class ImportanceIn final : public Board {
public:
    ImportanceIn() : Board(4,3) {}
private:
    bool is_input(int32_t pin) const override { return pin < 2; }
    void step(const ToolRowPortAccess& port, const ToolTableObject* object) override {
        std::vector<double> packet;
        if (receive(port,1,packet)) {
            if (packet.size()%5) throw std::runtime_error("Invalid emitter list");
            emitters_.clear();
            for (std::size_t i = 0; i < packet.size(); i += 5)
                emitters_.push_back({{packet[i],packet[i+1],packet[i+2]},packet[i+3],packet[i+4]});
        }
        auto* batch = own_field<double>(object,"batch",4);
        auto* groups = own_field<double>(object,"batch_group",emissive_batch);
        auto* pending = own_field<double>(object,"result_pending",1);
        std::array<double*,importance_fields.size()> columns{};
        for (std::size_t i = 0; i < columns.size(); ++i)
            columns[i] = own_field<double>(object,importance_fields[i],emissive_batch);
        if (!batch || !groups || !pending || std::count(columns.begin(),columns.end(),nullptr))
            throw std::runtime_error("Emissive importance table is missing its columns");
        if ((!revision_ || offset_ >= emitters_.size()) && batch[2] == 0. && *pending == 0. && receive(port,0,packet)) {
            if (packet.size() != 4) throw std::runtime_error("Invalid Geometry Filter emissive view");
            eye_ = {packet[0],packet[1],packet[2]};
            revision_ = packet[3];
            offset_ = 0;
        }
        if (revision_ <= 0. || offset_ >= emitters_.size() || batch[2] != 0.) return;
        const auto count = std::min(emissive_batch,emitters_.size()-offset_);
        for (std::size_t i=0; i<count; ++i) {
            const auto& emitter = emitters_[offset_+i];
            const auto delta = emitter.position-eye_;
            for (std::size_t axis=0; axis<3; ++axis) columns[axis][i] = delta[axis];
            columns[3][i] = emitter.radius;
            columns[4][i] = 6.; // The current live-view sphere, in world metres.
            groups[i] = emitter.group;
        }
        batch[0] = revision_;
        batch[1] = double(offset_);
        batch[2] = double(count);
        batch[3] = double(emitters_.size());
        offset_ += count;
    }
    struct Emitter { Vec position; double group, radius; };
    std::vector<Emitter> emitters_;
    Vec eye_{};
    double revision_{};
    std::size_t offset_{};
};

class ImportanceOut final : public Board {
public:
    ImportanceOut() : Board(5,3) {}
private:
    bool is_input(int32_t pin) const override { return pin == 1; }
    void step(const ToolRowPortAccess& port, const ToolTableObject* object) override {
        std::vector<double> rooms;
        if (receive(port,1,rooms)) {
            if (rooms.size() < 1+std::size_t(rooms[0])) throw std::runtime_error("Invalid room proximity");
            group_rooms_.assign(rooms.begin()+1,rooms.begin()+1+std::ptrdiff_t(rooms[0]));
            proximity_.assign(rooms.begin()+1+std::ptrdiff_t(rooms[0]),rooms.end());
        }
        auto* batch = own_field<double>(object,"batch",4);
        auto* groups = own_field<double>(object,"batch_group",emissive_batch);
        auto* pending = own_field<double>(object,"result_pending",1);
        const auto* margins = own_field<double>(object,importance_fields[5],emissive_batch);
        if (!batch || !groups || !pending || !margins)
            throw std::runtime_error("Emissive importance table is missing its columns");
        if (batch[2] > 0.) {
            if (batch[1] == 0. || batch[0] != revision_) { scores_.clear(); revision_ = batch[0]; }
            const auto count = std::size_t(batch[2]);
            for (std::size_t i=0; i<count; ++i) {
                const double score = margins[i];
                if (!std::isfinite(score)) throw std::runtime_error("Emissive chip returned a non-finite margin");
                if (score < 0.) continue;
                auto& group = scores_[std::size_t(groups[i])];
                group = std::max(group,score);
            }
            const bool done = batch[1]+batch[2] >= batch[3];
            batch[2] = 0.;
            if (done) {
                std::vector<std::size_t> order;
                for (const auto& item : scores_) order.push_back(item.first);
                std::stable_sort(order.begin(),order.end(),[&](auto a,auto b) {
                    const auto distance=[&](std::size_t group) {
                        if (group>=group_rooms_.size()) return std::numeric_limits<double>::infinity();
                        const int room=int(group_rooms_[group]);
                        if (room<0 || std::size_t(room)>=proximity_.size() || proximity_[std::size_t(room)]<0.)
                            return std::numeric_limits<double>::infinity();
                        return proximity_[std::size_t(room)];
                    };
                    const auto da=distance(a), db=distance(b);
                    if (da!=db) return da<db;
                    return scores_.at(a) > scores_.at(b);
                });
                result_.clear();
                for (const auto group : order) result_.push_back(double(group));
                result_.insert(result_.end(),{revision_,phong_emissive_importance});
                *pending = 1.;
            }
        }
        if (!result_.empty() && publish(port,0,result_)) {
            result_.clear();
            *pending = 0.;
        }
    }
    std::vector<double> group_rooms_, proximity_, result_;
    std::map<std::size_t,double> scores_;
    double revision_{};
};

class Head final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "camera_head"; }
    // Settings: none (magic 'HRCH', version 1).
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HRCH"),1);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        return house::open_settings(r,house::magic("HRCH"),1);
    }
    const char* name_cstr() const noexcept override { return "Studio camera head"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t) const override { return {ToolPortKind::Return,1.f,.5f,"pose",8}; }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports || !context.object) return;
        const auto& object = *context.object;
        uint64_t count{};
        const char* storage{};
        const auto* pose = static_cast<double*>(object.field(object.host,"pose",&count,&storage));
        if (!pose || count != 7) { context.succeeded = false; return; }
        std::vector<double> now(pose,pose+count);
        if (now != sent_ && publish(*context.row_ports,0,now)) sent_ = std::move(now);
    }
private:
    std::vector<double> sent_;
};
} // namespace

bool light_reaches_view(const Vec& position, double max_color, double intensity, double gain, double falloff,
                        const Vec& eye, const Vec& direction, double fov, double aspect,
                        double threshold, double near, double far) {
    const auto strength=intensity*gain*max_color;
    if (strength<=0.) return false;
    if (!(threshold>0. && falloff>=0. && near>=0. && far>near)) return true;
    if (falloff==0.) return strength>=threshold;
    const auto emitter_r2=intensity/(4.*std::numbers::pi);
    if (strength/std::pow(std::max(emitter_r2,1e-8),.5*falloff)<threshold) return false;
    const auto radius_sq=std::pow(strength/threshold,2./falloff)-emitter_r2;
    if (radius_sq<0.) return false;
    const auto axis=unit(direction);
    const auto offset=position-eye;
    const auto depth=dot(offset,axis);
    const auto radial=std::sqrt(std::max(0.,dot(offset,offset)-depth*depth));
    const auto slope=std::tan(fov*std::numbers::pi/360.)*std::hypot(1.,aspect);
    if (!(slope>=0. && std::isfinite(slope))) return true;
    if (depth>=near && depth<=far && radial<=depth*slope) return true;
    const auto segment=[&](double z0,double r0,double z1,double r1) {
        const auto dz=z1-z0, dr=r1-r0;
        const auto length=dz*dz+dr*dr;
        const auto t=length>0. ? std::clamp(((depth-z0)*dz+(radial-r0)*dr)/length,0.,1.) : 0.;
        const auto z=depth-z0-t*dz, r=radial-r0-t*dr;
        return z*z+r*r;
    };
    return std::min({segment(near,0.,near,near*slope),segment(near,near*slope,far,far*slope),
                     segment(far,far*slope,far,0.)})<=radius_sq;
}

double CameraOptics::field(double aspect) const {
    const double height = std::min(gate_height,gate_width/aspect);
    return 2.*std::atan(height/(2.*image_distance))*180./std::numbers::pi;
}

std::vector<double> encode_camera_view(int feed, const CameraPlan& plan, std::uint64_t render_revision,
                                       std::uint64_t sequence) {
    const auto& o = plan.optics.value_or(CameraOptics{});
    std::vector<double> packet{double(feed),plan.eye[0],plan.eye[1],plan.eye[2],
        plan.direction[0],plan.direction[1],plan.direction[2],plan.fov,plan.aspect,plan.exposure,
        plan.high_detail ? 1. : 0.,plan.from_filter ? 1. : 0.,double(plan.scene_occluded),plan.optics ? 1. : 0.,
        o.focal_mm,o.focus_m,o.f_number,o.gate_width,o.gate_height,o.image_distance,o.pupil_radius,o.film_irradiance,
        plan.sampled ? 1. : 0.,double(render_revision),double(plan.visible.size()),double(plan.linear_passes.size())};
    packet.insert(packet.end(),plan.visible.begin(),plan.visible.end());
    packet.insert(packet.end(),plan.linear_passes.begin(),plan.linear_passes.end());
    packet.push_back(double(sequence));
    return packet;
}

std::optional<CameraViewPacket> decode_camera_view(std::span<const double> p) {
    if (!phong_view_valid(p)) return std::nullopt;
    const auto visible = p[phong_view_visible];
    CameraViewPacket view{int(p[phong_view_feed])};
    auto& plan = view.plan;
    plan.eye = {p[1],p[2],p[3]};
    plan.direction = {p[4],p[5],p[6]};
    plan.fov = p[7];
    plan.aspect = p[8];
    plan.exposure = p[9];
    plan.high_detail = p[10] != 0.;
    plan.from_filter = p[11] != 0.;
    plan.scene_occluded = static_cast<std::size_t>(p[12]);
    if (p[13] != 0.) plan.optics = CameraOptics{p[14],p[15],p[16],p[17],p[18],p[19],p[20],p[21]};
    plan.sampled = p[22] != 0.;
    view.render_revision = static_cast<std::uint64_t>(p[23]);
    const auto mask = p.begin()+phong_view_header;
    plan.visible.assign(mask,mask+std::ptrdiff_t(visible));
    for (auto it = mask+std::ptrdiff_t(visible); it != p.end()-1; ++it)
        plan.linear_passes.push_back(static_cast<unsigned>(*it));
    return view;
}

ITool* make_rack_desk() { return new Desk; }
ITool* make_rack_pose() { return new PoseOutput; }
ITool* make_rack_camera() { return new Camera; }
ITool* make_rack_filter() { return new Filter; }
ITool* make_rack_importance_in() { return new ImportanceIn; }
ITool* make_rack_importance_out() { return new ImportanceOut; }
ITool* make_camera_head() { return new Head; }
} // namespace studio::machines

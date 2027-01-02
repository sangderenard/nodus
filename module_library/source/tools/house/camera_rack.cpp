// The camera rack's boards. Machine code: compiled with STUDIO_MACHINE_ROW.
#include "camera_rack.h"
#include "panorama_projection.h"
#include "machine_signals.h"
#include "row_settings.h"
#include "pose_change.h"
#include "nodus_shell_contract.h"
#include "phong_view_packet.h"
#include "photo_order.h"
#include "studio_view_geometry.h"
#include "vcr_capture.h"

#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <limits>
#include <numbers>
#include <iomanip>
#include <sstream>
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
constexpr double finder_step = .35;          // metres from it that leave a finder
constexpr std::size_t camera_controls = 5;   // lens, focus, iris, back, finder
constexpr int live_view_flag = 16;          // interactive feeds can carry sparse light indices
constexpr int posed_view_flag = 8;           // the pose fiber also carries the rendered matrices for this request
constexpr int studio_view_flag = 4;          // the studio video feed never controls the walker's geometry override

bool video_profile() {
    static const bool enabled=[] { const auto* v=std::getenv("NODUS_VIDEO_PROFILE"); return v && *v && *v!='0'; }();
    return enabled;
}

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
    const StudioViewFrustum frustum(eye,forward,lens[0],lens[1]);
    std::vector<double> mask(bounds.size()/5);
    for (std::size_t i = 0; i < mask.size(); ++i) {
        const auto instance = bounds.subspan(5*i,5);
        mask[i] = instance[4] > 0. || frustum.intersects(instance_center(instance,translations),instance[3]);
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

struct Solid {
    std::size_t source;
    Vec center;
    std::array<Vec,3> axes;
};

// Prove the surface from the same interleaved float vertices the worker draws. Each
// face must have two triangles sharing a diagonal. A frame, an opening, or even
// two overlapping triangles with the right outer bounds do not pass.
std::optional<Solid> solid_box(std::span<const float> mesh,std::span<const double> layout,std::size_t source) {
    if (layout[1]!=36 || layout[3]!=0 || !(layout[0]>=0 && layout[0]<=mesh.size()/6)) return {};
    const auto first=std::size_t(layout[0]);
    if (first+36>mesh.size()/6) return {};
    Vec lo{},hi{};
    for (int i=0;i<36;++i) for (int a=0;a<3;++a) {
        const double x=mesh[6*(first+i)+a];
        if (!std::isfinite(x)) return {};
        if (!i || x<lo[a]) lo[a]=x;
        if (!i || x>hi[a]) hi[a]=x;
    }
    for (int a=0;a<3;++a) if (hi[a]<=lo[a]) return {};
    int triangles[6]{}, missing[6]{};
    for (int t=0;t<12;++t) {
        int corners[3]{};
        for (int k=0;k<3;++k) for (int a=0;a<3;++a) {
            const double v=mesh[6*(first+t*3+k)+a];
            if (v==hi[a]) corners[k]|=1<<a;
            else if (v!=lo[a]) return {};
        }
        const auto [a,b,c]=corners;
        if (a==b || b==c || a==c) return {};
        const int varying=(a^b)|(a^c);
        const int fixed=7^varying;
        if (fixed!=1 && fixed!=2 && fixed!=4) return {};
        const int side=2*(fixed==1?0:fixed==2?1:2)+bool(a&fixed);
        const int absent=a^b^c;
        if (++triangles[side]>2 || (triangles[side]==2 && (missing[side]^absent)!=varying)) return {};
        missing[side]=absent;
    }
    Solid box{source,{layout[6],layout[7],layout[8]},{}};
    for (int a=0;a<3;++a) {
        const Vec axis{layout[9+3*a],layout[10+3*a],layout[11+3*a]};
        box.center=box.center+axis*((lo[a]+hi[a])*.5);
        box.axes[a]=axis*((hi[a]-lo[a])*.5);
    }
    if (!(dot(cross(box.axes[0],box.axes[1]),box.axes[2])>0.)) return {};
    return box;
}

Vec transformed(const RackMat& m,const Vec& v,double w) {
    return studio_view_transformed(m,v,w);
}

// The maximum absolute row sum of A^T A bounds the squared stretch, including
// nonuniformly scaled terrain. A rigid hinge leaves the radius unchanged.
double radius_scale(const RackMat& m) {
    return studio_view_radius_scale(m);
}

std::vector<std::size_t> occluded_instances(std::span<const double> bounds, std::span<const double> boxes,
                                           const std::vector<double>& pose, std::span<const double> visible,
                                           const std::map<int,Vec>& translations,
                                           std::span<const double> lens, double& covered_depth) {
    return studio_view_occluded(bounds,boxes,pose,visible,[&](auto instance){return instance_center(instance,translations);},lens,covered_depth);
}
// A board: its pins, its step, and a last pin that carries the reason it stopped.
// The pins the house names on each board (its fibers' flanges, engine_toy's view rack), so its cables are declared by
// machine and pin: the geometry index, the walker's pose output, the Player Camera, the Geometry Filter.
const char* board_pin_name(int kind, int32_t pin) {
    switch (kind) {
    case 0: return pin == 0 ? "bounds" : pin == 1 ? "backup" :
                   pin == 3 ? "projectile backup" : nullptr;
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
        case 24: return "inventory_poses";
        case 25: return "bake walker";
        case 26: return "phong_bake";
        case 27: return "player lens";
        case 28: return "navigation poses";
        case 29: return "player photo pose";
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
    Desk() : Board(0,4) {}
private:
    int32_t fault_pin() const override { return 2; }
    house::Writer& save(house::Writer& w) const override {
        return RackDeskSettings{instances_,bounds_,layout_}.write(w);
    }
    bool load(house::Reader& r) override {
        std::uint64_t instances{};
        std::vector<double> bounds, layout;
        if (!r(instances)(bounds)(layout).ok || instances > bounds.size()/5 ||
            (!layout.empty() && (layout.back()==emissive_layout_packet ? layout.size()<instances*19+2 :
                                layout.size() != instances*(layout.back()==indexed_layout_packet ? 19 : 18)+1))) return false;
        instances_ = std::size_t(instances);
        bounds_ = std::move(bounds);
        layout_ = std::move(layout);
        desk_sent_ = backup_sent_ = layout_sent_ = projectile_backup_sent_ = false;
        return true;
    }
    bool is_input(int32_t) const override { return false; }
    void step(const ToolRowPortAccess& p, const ToolTableObject*) override {
        if (bounds_.empty()) return;
        if (!desk_sent_) desk_sent_ = publish(p,0,bounds_);
        if (!backup_sent_) backup_sent_ = publish(p,1,std::span(bounds_).first(instances_*5));
        if (!projectile_backup_sent_ && p.can_publish(p.host,3,1))
            projectile_backup_sent_=publish(p,3,std::span(bounds_).first(instances_*5));
        if (desk_sent_ && !layout_.empty() && !layout_sent_ && publish(p,0,layout_)) layout_sent_ = true;
    }
    std::vector<double> bounds_, layout_;
    std::size_t instances_{};
    bool desk_sent_{}, backup_sent_{}, layout_sent_{}, projectile_backup_sent_{};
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
    Camera() : Board(2,30) { apply(); }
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
        s.video_feeds = (feeds & 1) != 0;
        s.ordered_video = (feeds & 2) != 0;
        s.independent_bake = (feeds & 4) != 0;
        if(feeds&8) {
            if(!r(s.navigation_pose_ids).ok || s.navigation_pose_ids.empty() ||
               !std::ranges::is_sorted(s.navigation_pose_ids) ||
               std::adjacent_find(s.navigation_pose_ids.begin(),s.navigation_pose_ids.end())!=s.navigation_pose_ids.end()||
               !s.navigation_pose_ids.front())return false;
        }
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
        feeds_={};
        navigation_sent_.clear();navigation_pending_=true;navigation_source_seen_=false;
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
    struct FeedPlan {
        CameraPlan plan;
        std::vector<double> pose, view;
        std::array<double,9> submitted_camera{}, accepted_camera{};
        std::uint64_t submitted{}, accepted{}, pose_revision{};
        bool sampled{}, dirty{true}, active{};
    };

    FeedPlan& primary() { return feeds_[buffered_?1:0]; }
    static bool wants_surround(const CameraPlan& plan) {
        return plan.player_focal_mm>0. && !panorama::perspective_field(static_cast<panorama::Projection>(plan.player_projection),
                                                                      plan.player_focal_mm,plan.aspect);
    }
    void invalidate_plans() {
        for (auto& feed : feeds_) feed=FeedPlan{};
        inflight_.reset();
        pose_source_.clear();
        rendered_poses_source_.clear();
        view_source_.clear();
        last_rendered_poses_.clear();
        if (!s_.ordered_video || !frame_due_) {
            phong_views_.clear();
            frame_due_=false;
        }
        planned_views_.clear();
        redraw_pending_=true;
        minimum_plan_=request_+1;
    }
    static constexpr std::size_t shot_orders = 4;

    bool is_input(int32_t pin) const override {
        return pin == 1 || pin == 2 || pin == 4 || pin == 7 || pin == 8 || pin == 10 || pin == 11 || pin == 13 || pin == 24 || pin == 25 || pin==27;
    }
    int32_t pin_bytes(int32_t pin) const override {
        if (pin == 29) return sizeof(PlayerPhotoPose);
        return pin == 10 ? int32_t(sizeof(NodusShellDisplayInfo)) : pin == 18 ? int32_t(sizeof(FrameOrder)) : pin==27?int32_t(sizeof(signals::LensAdjustment)):8;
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
    // Whether the player looks through the finder. In the house a placed head's finder shows on the studio feed instead.
    bool looking() const { return detents_[4]!=0 && !s_.optics_profiles.empty() && !(buffered_&&selected_); }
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
        invalidate_plans();
    }

    void order(const std::vector<double>& o) {
        const auto arg = [&](std::size_t i) {
            if (i >= o.size()) throw std::runtime_error("Incomplete Player Camera order");
            return o[i];
        };
        switch (int(arg(0))) {
        case camera_order::lens: lens_fov_ = arg(1); lamps_ = std::size_t(arg(2)); break;
        case camera_order::buffered: buffered_ = arg(1) != 0.; invalidate_plans(); break;
        case camera_order::guidance: guidance_ = arg(1) != 0.; invalidate_plans(); break;
        case camera_order::occlusion: occlusion_ = arg(1) != 0.; invalidate_plans(); break;
        case camera_order::detail: {
            const int steps = int(arg(1));
            detail_ = steps ? steps > 0 : !detail_;
            invalidate_plans();
            break;
        }
        case camera_order::sampled: {
            const int steps = int(arg(1));
            if (s_.sampled_visibility) sampled_on_ = steps ? steps > 0 : !sampled_on_;
            invalidate_plans();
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
            invalidate_plans();
            break;
        }
        case camera_order::detent: adjust(std::size_t(arg(1)),int(arg(2))); break;
        case camera_order::invalidate:
            // A discontinuous placement is a different view. Never reuse the mask of
            // the room we left, even if its reply arrives after the teleport.
            invalidate_plans();
            clear_override_ = true;
            break;
        case camera_order::translate: {
            const auto pose = int(arg(1));
            current_geometry_[pose] = pending_geometry_[pose] = Vec{arg(2),arg(3),arg(4)};
            for (auto& feed : feeds_) feed.dirty=true;
            redraw_pending_=true;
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
                invalidate_plans();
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
        else if (!steps) value = (value+1)%stops;   // a press on the faceplate knows no direction: past the last stop, the first
        else value = std::clamp<std::int64_t>(value+steps,0,stops-1);
        if (index == 4 && !value) {
            selected_.reset();
            head_pose_.clear();
        }
        invalidate_plans();
        live_view_pending_=true;
    }

    std::optional<CameraStill> video_camera(const Vec& eye, const Vec& heading, double fov, double aspect, int feed) {
        // With a placed head selected, the finder is that head's and shows on the studio feed. The player keeps their own eye.
        const auto o = !feed && selected_ ? std::nullopt : optics();
        if (o) fov = o->field(aspect);
        if (!feed) return CameraStill{eye,heading,fov,o};
        if (s_.heads.empty()) return {};
        const auto index=selected_.value_or(0);
        const auto& live=head_poses_.at(index);
        if (live.size()==7) return CameraStill{{live[0],live[1],live[2]},{live[3],live[4],live[5]},fov,o};
        const auto& pose = s_.heads.at(index);
        return CameraStill{{pose[0],pose[1],pose[2]},{pose[3],pose[4],pose[5]},fov,o};
    }

    // One view of the camera: what it asks the filter for, and the plan it holds until the filter answers.
    const CameraPlan& plan_view(int feed, const Vec& walk_eye, const Vec& walk_heading, double fov, double aspect,
                                double exposure, std::size_t lights, std::span<const RackMat> poses, int width,
                                int height, const CameraStill* still, const ToolTableObject* object) {
        auto& state=feeds_[std::size_t(feed+1)];
        auto& plan=state.plan;
        state.active=true;
        auto o = still ? still->optics : optics();
        if (still) fov = still->fov;
        if (o) fov = o->field(aspect);
        // The player looks through the lens they walk with, or, with the finder open, through the Player Camera's own.
        const bool player=feed==0||feed==-1, player_lens=player_lens_enabled_ && player && !o;
        // The finder's meter gives back the light the iris takes, so an opening is chosen for its depth, not its darkness.
        if(player && o)o->film_irradiance=1.;
        const auto projection=static_cast<panorama::Projection>(player_projection_);
        const auto field=player_lens?panorama::perspective_field(projection,player_focal_mm_,aspect):std::optional<double>{};
        if(player_lens)fov=field.value_or(175.);
        // Until the selected head's pose arrives, the view stays on the walker's eye.
        const bool mounted = !still && selected_.has_value() && head_pose_.size() == 7;
        // Always put the actual player's pose on the geometry/importance wire. A studio feed uses the existing
        // mounted-view fields, together with a flag that keeps its mask off the walker override wire.
        const std::vector<double> pose{walk_eye[0],walk_eye[1],walk_eye[2],walk_heading[0],walk_heading[1],walk_heading[2]};
        std::vector<double> view{fov,aspect,exposure,double(lights)};
        if (mounted) view.insert(view.end(),head_pose_.begin(),head_pose_.begin()+6);
        else if (feed==1 && still) view.insert(view.end(),{still->eye[0],still->eye[1],still->eye[2],
                                                          still->direction[0],still->direction[1],still->direction[2]});
        const bool sampled = s_.sampled_visibility && guidance_ && !poses.empty() && width>0 && height>0 &&
                             (!player_lens||projection==panorama::Projection::rectilinear);
        if (sampled) view.insert(view.end(),{double(width),double(height)});
        const bool changed=state.view!=view || (feed!=1 && state.pose!=pose) ||
                           state.pose_revision!=walker_pose_revision_;
        state.dirty=state.dirty || changed;
        state.pose=pose;
        state.view=std::move(view);
        state.sampled=sampled;
        state.pose_revision=walker_pose_revision_;
        plan.optics=o;
        plan.player_focal_mm=player_lens?player_focal_mm_:0.;
        plan.player_projection=player_lens?player_projection_:0;
        for (const auto& [name,value] : {std::pair{"fov",fov},{"aspect",aspect},{"exposure",exposure}})
            if (auto* field = own_field<double>(object,name,1)) *field = value;
        plan.eye = mounted ? Vec{head_pose_[0],head_pose_[1],head_pose_[2]} : still ? still->eye : walk_eye;
        plan.direction = mounted ? Vec{head_pose_[3],head_pose_[4],head_pose_[5]} : still ? still->direction : walk_heading;
        plan.fov = fov;
        plan.aspect = aspect;
        plan.exposure = exposure;
        plan.high_detail = detail_ != 0;
        if (!guidance_ || !guidance_connected() || (player_lens&&!field)) {
            plan.from_filter = false;
            if(player_lens&&!field)state.dirty=false; // a surround has no single forward frustum to request
            plan.sampled = false;
            plan.scene_occluded = 0;
            plan.visible = group_mask_;
        }
        if ((!plan.from_filter || !buffered_) && plan.linear_passes.size() != lights) {
            plan.linear_passes.clear();
            for (unsigned i = 0; i < lights; ++i) plan.linear_passes.push_back(i);
        }
        if (changed) ++rendered_revision_;
        return plan;
    }

    // The existing view fiber keeps one packet. Keep at most one geometry request in flight until its
    // frustum plan returns; otherwise the next feed could replace its view before the matching pose arrives.
    void request_plan() {
        if (inflight_ || !guidance_ || !guidance_connected()) return;
        const auto eligible=[&](std::size_t index) { return feeds_[index].active && feeds_[index].dirty; };
        std::size_t index=0;
        if (buffered_) {
            index=next_feed_;
            if (!eligible(index)) index=3-index;
        }
        if (!eligible(index)) return;
        auto& state=feeds_[index];
        inflight_=index;
        if (buffered_) next_feed_=3-index;
        state.dirty=false;
        state.submitted=++request_;
        const auto& plan=state.plan;
        state.submitted_camera={plan.eye[0],plan.eye[1],plan.eye[2],plan.direction[0],plan.direction[1],
                                plan.direction[2],plan.fov,plan.aspect,plan.exposure};
        pose_source_=state.pose;
        requested_geometry_=pending_geometry_;
        for (const auto& [id,translation] : requested_geometry_)
            pose_source_.insert(pose_source_.end(),{double(id),translation[0],translation[1],translation[2]});
        pose_source_.push_back(double(request_));
        if (!walker_poses_.empty()) {
            if (last_rendered_poses_!=walker_poses_) {
                last_rendered_poses_=walker_poses_;
                for (const auto& matrix : last_rendered_poses_)
                    rendered_poses_source_.insert(rendered_poses_source_.end(),matrix.begin(),matrix.end());
            }
            rendered_poses_source_.insert(rendered_poses_source_.end(),{double(request_),rendered_poses_packet});
        }
        view_source_=state.view;
        view_source_.insert(view_source_.end(),{double(group_revision_),double(detail_),
            double(1+(occlusion_?2:0)+(buffered_?live_view_flag:0)+(index==2?studio_view_flag:0)+(walker_poses_.empty()?0:posed_view_flag)),double(request_)});
        if (video_profile()) std::fprintf(stderr,"[camera-profile] request feed=%d serial=%llu sample=%s visible=%zu/%zu\n",
            int(index)-1,static_cast<unsigned long long>(request_),state.sampled?"sampled":"frustum",
            std::size_t(std::ranges::count_if(plan.visible,[](double v) { return v!=0.; })),instances_);
    }

    void step(const ToolRowPortAccess& p, const ToolTableObject* object) override {
        for (std::vector<double> o; receive(p,13,o);) order(o);
        std::size_t lens_bytes{};
        for(signals::LensAdjustment lens{};p.consume(p.host,27,&lens,sizeof(lens),&lens_bytes);) {
            if(lens_bytes!=sizeof(lens)||!std::isfinite(lens.focal_steps)||!std::isfinite(lens.projection_steps)||
               !std::isfinite(lens.focus_steps)||!std::isfinite(lens.iris_steps)||!std::isfinite(lens.finder_presses))continue;
            live_view_pending_=true;
            if(std::fmod(lens.finder_presses,2.)!=0.) {
                dial_turn_={};
                if(detents_[4]&&!looking()) {selected_.reset();head_pose_.clear();invalidate_plans();}   // from a placed head to the player
                else adjust(4,0);
            }
            if(looking()||selected_) {
                // The finder is open, or a placed camera's is: the hand turns that camera's lens, focus and iris dials, a stop for each whole step.
                const std::array<double,3> turn{lens.focal_steps,lens.focus_steps,lens.iris_steps};
                for(std::size_t dial=0;dial<turn.size();++dial) {
                    dial_turn_[dial]+=std::clamp(turn[dial],-32.,32.);
                    const auto whole=std::trunc(dial_turn_[dial]);
                    dial_turn_[dial]-=whole;
                    if(whole!=0.)adjust(dial,int(whole));
                }
                continue;
            }
            player_lens_enabled_=true;
            player_focal_mm_=std::clamp(player_focal_mm_+lens.focal_steps,panorama::player_focal_min_mm,panorama::player_focal_max_mm);
            player_projection_=((player_projection_+int(std::fmod(lens.projection_steps,5.)))%5+5)%5;
            invalidate_plans();
        }
        // Read back the actual selected head or player stops, including changes from the lens wire.
        static constexpr const char* controls[]{"lens","focus","iris","back","finder"};
        for (std::size_t k=0; k<std::size(controls); ++k)
            if (auto* value=own_field<std::int64_t>(object,controls[k],1)) *value=detent(k);
        if (auto* value=own_field<std::int64_t>(object,"mesh_detail",1)) *value=detail_;
        // The window the camera serves: the shell's display info (nodus_shell_contract.h).
        NodusShellDisplayInfo shown{};
        std::size_t used{};
        while (p.consume(p.host,10,&shown,sizeof(shown),&used))
            if (used == sizeof(shown)) {
                const bool valid=shown.width>0 && shown.width<=8192 && shown.height>0 && shown.height<=8192;
                if (valid) display_={double(shown.width),double(shown.height),0.};
                if (shown.visible && valid && !display_live_) live_view_pending_=true;
                display_live_=shown.visible && valid;
            }
        bool poses_changed=false;
        // A full lossless navigation backup retains the source pose input on
        // its existing edge. A Free camera can then wake on that waiting
        // input once the Pather has taken the previous backup.
        const bool navigation_can_sample=s_.navigation_pose_ids.empty()||!p.connected||
            !p.connected(p.host,28)||p.can_publish(p.host,28,1);
        for (Tensor packet; navigation_can_sample&&p.consume(p.host,24,&packet.id,sizeof(packet.id),&used);) {
            NodusTensorDesc desc{};
            if (used!=sizeof(packet.id) || !packet.id || nodus_tensor_describe(packet.id,&desc)!=NODUS_OK ||
                desc.dtype!=NODUS_DTYPE_U8 || desc.rank!=1 || !desc.total_bytes || desc.total_bytes%sizeof(PoseChange))
                throw std::runtime_error("Invalid inventory poses on the camera");
            std::vector<PoseChange> changes(desc.total_bytes/sizeof(PoseChange));
            if (nodus_tensor_read(packet.id,0,changes.data(),desc.total_bytes)!=std::int64_t(desc.total_bytes))
                throw std::runtime_error("Incomplete inventory pose set");
            nodus_tensor_destroy(std::exchange(packet.id,0));
            if (changes!=inventory_poses_) { inventory_poses_=std::move(changes); poses_changed=true; }
        }
        // The walker wire: eye, heading, then every part pose (16 values each).
        for (std::vector<double> signal; navigation_can_sample&&receive(p,11,signal);) {
            if (signal.size() < 6 || (signal.size()-6) % 16)
                throw std::runtime_error("Player Camera received an invalid walker signal");
            live_view_pending_=true;
            navigation_source_seen_=true;
            walker_ = std::array<Vec,2>{Vec{signal[0],signal[1],signal[2]},Vec{signal[3],signal[4],signal[5]}};
            std::vector<RackMat> matrices((signal.size()-6)/16);
            for (std::size_t i = 0; i < matrices.size(); ++i)
                for (std::size_t k = 0; k < 16; ++k) matrices[i][k] = float(signal[6+16*i+k]);
            if (matrices!=base_poses_) { base_poses_=std::move(matrices); poses_changed=true; }
        }
        if (walker_ && lens_fov_ > 0. && (!p.connected || p.connected(p.host, 29))) {
            const auto [eye, heading] = *walker_;
            const double aspect = display_[0] > 0. && display_[1] > 0. ? display_[0] / display_[1] : 1.5;
            const PlayerPhotoPose pose{eye, heading, lens_fov_, aspect};
            if (pose != photo_pose_ && p.can_publish(p.host, 29, 1) &&
                p.publish(p.host, 29, &pose, sizeof(pose))) photo_pose_ = pose;
        }
        if (poses_changed) {
            walker_poses_=base_poses_;
            apply_pose_changes(walker_poses_,inventory_poses_);
            ++walker_pose_revision_;
            redraw_pending_=true;
        }
        if(poses_changed)navigation_pending_=true;
        if(navigation_pending_&&navigation_source_seen_&&!s_.navigation_pose_ids.empty()&&!walker_poses_.empty()&&p.can_publish(p.host,28,1)) {
            const bool initial=navigation_sent_.empty();
            if(s_.navigation_pose_ids.back()>=walker_poses_.size())throw std::runtime_error("Missing live navigation pose");
            std::vector<PoseChange> changes;
            std::vector<std::size_t> indices;
            for(std::size_t i=0;i<s_.navigation_pose_ids.size();++i) {
                const auto id=s_.navigation_pose_ids[i];
                const auto& matrix=walker_poses_[id];
                if(initial||navigation_sent_[i]!=matrix) {
                    changes.push_back({id,pose_replace,matrix});indices.push_back(i);
                }
            }
            if(changes.empty())navigation_pending_=false;
            else {
                const auto token=pose_changes_tensor(std::move(changes));
                if(token&&p.publish(p.host,28,&token,sizeof(token))) {
                    if(initial)navigation_sent_.resize(s_.navigation_pose_ids.size());
                    for(const auto i:indices)navigation_sent_[i]=walker_poses_[s_.navigation_pose_ids[i]];
                    navigation_pending_=false;
                } else if(token)nodus_tensor_destroy(token);
            }
        }
        // Every head's pose, by its index; the selected head's is the mounted view.
        for (std::vector<double> head; receive(p,4,head);) {
            if (head.size() != 7 || head[6] < 0 || std::size_t(head[6]) >= head_poses_.size())
                throw std::runtime_error("Invalid Studio camera head pose");
            if (selected_ == std::size_t(head[6])) head_pose_ = head;
            head_poses_[std::size_t(head[6])] = std::move(head);
        }
        // Accept the reply on the turn that brought it. In a scheduled FIFO
        // path that reply may be the only input ready for this turn, so the
        // next view and its pose must be offered before the turn returns.
        while (receive(p,1,plan_frame_)) {
            if (auto light=split_light_view(plan_frame_); !light.empty()) {
                if (light.size()<3) throw std::runtime_error("Invalid light influence response");
                light.back() = light_reply_packet;
                light_out_.assign(light.begin(),light.end()-1);
                light_reply_ = std::move(light);
            }
            if (!plan_frame_.empty()) accept_plan();
        }
        // The bake camera has its own input and full-sphere exposure. The
        // live camera retains its filtered view and never consumes bake poses.
        if (s_.independent_bake && !frame_due_ && phong_views_.empty() &&
            (!display_live_ || !last_frame_bake_ || !live_view_pending_)) {
            std::vector<double> signal;
            if (receive(p,25,signal)) {
                if (signal.size()<6 || (signal.size()-6)%16)
                    throw std::runtime_error("Invalid bake camera signal");
                CameraPlan plan;
                plan.eye={signal[0],signal[1],signal[2]};
                plan.direction={signal[3],signal[4],signal[5]};
                plan.fov=lens_fov_;
                plan.aspect=2.;
                plan.visible.assign(instances_,1.);
                auto packet=encode_camera_view(phong_bake_feed,plan,++rendered_revision_,++phong_sequence_);
                packet.back()=-double(frame_sequence_+1);
                phong_views_.push_back(std::move(packet));
                // Bake dimensions remain independent of an interactive window resize.
                pending_frame_={640.,320.,1.,-double(1u<<phong_bake_feed),double(frame_sequence_+1)};
                frame_due_=true;
                last_frame_bake_=true;
            }
        }
        if (display_live_ && walker_ && (!s_.independent_bake || live_view_pending_) && lens_fov_ > 0 && !frame_due_ && phong_views_.empty()) {
            const auto [eye,heading] = *walker_;
            const auto [width,height,exposure] = display_;
            // Whoever looks through a camera's finder has left it when they step away from where they did so.
            if (!selected_) finder_from_.reset();
            else if (!finder_from_) finder_from_ = eye;
            else if (std::hypot(eye[0]-(*finder_from_)[0],eye[2]-(*finder_from_)[2]) > finder_step) adjust(4,-1);
            const double aspect = width/height;
            const auto poses = s_.sampled_visibility && sampled_on_ ? std::span<const RackMat>(walker_poses_)
                                                                     : std::span<const RackMat>{};
            // Every view due is planned on this turn: the walker's alone, or each video feed the camera has.
            std::deque<std::vector<double>> prepared;
            const auto send = [&](int feed, const CameraPlan& made) {
                if (guidance_ && guidance_connected() && !made.from_filter && !wants_surround(made)) return;
                auto packet = encode_camera_view(feed,made,rendered_revision_,++phong_sequence_);
                if (s_.has_phong) {
                    if (s_.ordered_video && buffered_) prepared.push_back(packet);
                    else phong_views_.push_back(packet);
                }
                planned_views_.push_back(std::move(packet));
            };
            if (!buffered_) send(-1,plan_view(-1,eye,heading,lens_fov_,aspect,exposure,lamps_,poses,int(width),int(height),
                                              nullptr,object));
            else for (int feed = 0; feed < 2; ++feed) {
                const auto video=video_camera(eye,heading,lens_fov_,aspect,feed);
                if (!video) continue;
                send(feed,plan_view(feed,eye,heading,lens_fov_,aspect,exposure,lamps_,poses,int(width),int(height),&*video,object));
            }
            // A frame order serves the whole window. In guided video mode do not draw until each installed feed
            // has its own mask; each can then continue on its last good mask while a new request is in flight.
            frame_due_=!guidance_ || !guidance_connected() || std::ranges::all_of(feeds_,[](const auto& state) {
                return !state.active || state.plan.from_filter || wants_surround(state.plan);
            });
            if (s_.ordered_video && buffered_ && s_.has_phong) {
                if (frame_due_ && !prepared.empty()) {
                    unsigned mask=0;
                    for (auto& packet:prepared) {
                        mask|=1u<<unsigned(packet[phong_view_feed]);
                        // A negative closing sequence is a view belonging
                        // exclusively to this frame order.
                        packet.back()=-double(frame_sequence_+1);
                    }
                    phong_views_=std::move(prepared);
                    pending_frame_={width,height,redraw_pending_?1.:0.,-double(mask),double(frame_sequence_+1)};
                    redraw_pending_=false;
                    live_view_pending_=false;
                    last_frame_bake_=false;
                } else frame_due_=false;
            }
            request_plan();
            // A view the wire could not yet take is superseded by a newer one of the same feed.
            const auto newest = [](std::deque<std::vector<double>>& queue) {
                for (std::size_t i = 0; i < queue.size(); ++i)
                    for (std::size_t k = i+1; k < queue.size(); ++k)
                        if (queue[k][phong_view_feed] == queue[i][phong_view_feed]) {
                            queue.erase(queue.begin()+std::ptrdiff_t(i--));
                            break;
                        }
            };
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
        if (send_pose(pose_source_)) {
            // An edit received after this request was prepared must remain pending for the next request.
            for (const auto& [id,translation] : requested_geometry_)
                if (const auto at=pending_geometry_.find(id); at!=pending_geometry_.end() && at->second==translation)
                    pending_geometry_.erase(at);
            requested_geometry_.clear();
        }
        if (pose_source_.empty()) send_pose(rendered_poses_source_);
        collect(p,object);
        publish_status(p);
    }

    void collect(const ToolRowPortAccess& ports, const ToolTableObject* object) {
        // Each feed's view on its own latest-only fiber: the player's (and the walker's single view) on pin 3, the studio
        // head's on pin 23. A view the fiber cannot take yet waits; the next of its feed supersedes it.
        for (auto it = phong_views_.begin(); it != phong_views_.end();)
            if (publish(ports,(*it)[phong_view_feed] == phong_bake_feed ? 26 : (*it)[phong_view_feed] == 1. ? 23 : 3,*it)) it = phong_views_.erase(it);
            else ++it;
        // Every turn that planned a view orders the frame drawing it, sized for the window (pin 18, to the render
        // timing card and on to the Phong board): the camera, not the window loop, asks for frames.
        if (frame_due_ && phong_views_.empty() && ports.can_publish(ports.host,18,1)) {
            const bool paired=s_.ordered_video && buffered_ && s_.has_phong;
            const FrameOrder order=paired ? pending_frame_ :
                FrameOrder{display_[0],display_[1],redraw_pending_?1.:0.,0.,double(frame_sequence_+1)};
            if (ports.publish(ports.host,18,order.data(),sizeof(order))) {
                ++frame_sequence_;
                frame_due_=false;
                if (!paired) redraw_pending_=false;
            }
        }
        while (!planned_views_.empty() && publish(ports,15,planned_views_.front())) planned_views_.pop_front();
        if (receive(ports,8,importance_phong_) && importance_phong_.back() != phong_emissive_importance)
            throw std::runtime_error("Invalid emissive importance on Camera fiber");
        if (s_.has_phong && !importance_phong_.empty() && publish(ports,9,importance_phong_)) importance_phong_.clear();
        if (!group_source_.empty() && publish(ports,5,group_source_)) group_source_.clear();
        // The view and plan fibers keep only the latest packet. Do not let a light-only
        // request replace an outstanding geometry request or its returning plan.
        if ((!inflight_ || !view_source_.empty()) && publish_view(ports,0,view_source_,light_request_)) view_source_.clear();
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
        const auto& plan=primary().plan;
        std::vector<unsigned> complete;
        if (buffered_ && !shots_.empty()) for (unsigned i=0;i<lamps_;++i) complete.push_back(i);
        const auto& shot_passes=buffered_ ? complete : plan.linear_passes;
        for (auto& s : shots_) {
            if (shot_passes.empty() || (guidance_ && guidance_connected() && !plan.from_filter)) continue;
            if (s.scheduled && s.passes != shot_passes) s = Shot{s.width,s.height,s.tile,s.group_size};
            if (!s.scheduled) {
                while (s.y < s.height) {
                    const int first = s.pass ? int(s.pass-1) : -1;
                    const int remaining = int(shot_passes.size())-first;
                    const int count = first < 0 ? 0 : std::min(s.group_size,remaining);
                    const CameraExposure exposure{s.x, s.y, std::min(s.tile,s.width-s.x), std::min(s.tile,s.height-s.y),
                        first < 0 ? -1 : int(shot_passes[std::size_t(first)]),count,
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
                s.passes = shot_passes;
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
    }

    void accept_plan() {
        constexpr std::size_t camera_values = 12;
        const auto first_light = instances_+camera_values;
        if (plan_frame_.size() <= first_light+1 || plan_frame_.size() > first_light+max_sources+1 ||
            !std::isfinite(plan_frame_.back()) || plan_frame_.back()<1. ||
            std::floor(plan_frame_.back())!=plan_frame_.back() || plan_frame_.back() > double(request_))
            throw std::runtime_error("Player Camera received an invalid geometry and exposure plan");
        const auto serial=std::uint64_t(plan_frame_.back());
        if (!guidance_ || !guidance_connected() || serial<minimum_plan_) return;
        const auto camera = plan_frame_.begin()+std::ptrdiff_t(instances_);
        const bool sampled=camera[11]!=0.;
        const auto found=std::ranges::find_if(feeds_,[&](const auto& state) {
            return state.active && (state.submitted==serial || (sampled && state.accepted==serial));
        });
        if (found==feeds_.end()) return;
        auto& state=*found;
        if (serial<state.accepted || (serial==state.accepted && state.plan.sampled && !sampled)) return;
        const auto& expected=state.submitted==serial ? state.submitted_camera : state.accepted_camera;
        if (!std::equal(expected.begin(),expected.end(),camera)) {
            if (inflight_==std::size_t(found-feeds_.begin()) && serial==state.submitted) {
                state.dirty=true;
                inflight_.reset();
            }
            return;
        }
        // Late guidance changes visibility only. Never rewind a moving player's camera.
        if (camera[9] != 0. && camera[9] != 1.)
            throw std::runtime_error("Player Camera received an invalid mesh detail detent");
        if (!std::isfinite(camera[10]) || camera[10] < 0 || camera[10] > double(instances_) ||
            std::floor(camera[10]) != camera[10])
            throw std::runtime_error("Player Camera received an invalid scene cull count");
        auto& plan=state.plan;
        plan.visible.assign(plan_frame_.begin(), plan_frame_.begin()+std::ptrdiff_t(instances_));
        plan.scene_occluded = static_cast<std::size_t>(camera[10]);
        plan.from_filter = true;
        plan.sampled = sampled;
        std::vector<unsigned> passes;
        for (auto it = plan_frame_.begin()+std::ptrdiff_t(first_light); it != plan_frame_.end()-1; ++it) {
            if (!std::isfinite(*it) || *it < 0 || *it >= max_sources || std::floor(*it) != *it)
                throw std::runtime_error("Player Camera received an invalid light index");
            passes.push_back(static_cast<unsigned>(*it));
        }
        if (serial==state.submitted) plan.linear_passes=std::move(passes);
        state.accepted=serial;
        state.accepted_camera=expected;
        const auto index=std::size_t(found-feeds_.begin());
        if (inflight_==index && state.submitted==serial) inflight_.reset();
        if (video_profile()) std::fprintf(stderr,"[camera-profile] accepted feed=%d serial=%llu sample=%s visible=%zu/%zu\n",
            int(index)-1,static_cast<unsigned long long>(serial),sampled?"sampled":"frustum",
            std::size_t(std::ranges::count_if(plan.visible,[](double value) { return value!=0.; })),instances_);
        ++rendered_revision_;
    }

    void publish_status(const ToolRowPortAccess& p) {
        std::vector<double> status(camera_status::header);
        status[camera_status::request] = double(request_);
        status[camera_status::filter_revision] = double(primary().accepted);
        status[camera_status::rendered_revision] = double(rendered_revision_);
        status[camera_status::from_filter] = primary().plan.from_filter ? 1. : 0.;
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
        if(status!=status_sent_&&publish(p,14,status))status_sent_=status;
        // Native current optics are emitted even with no active display or
        // requested view. Only the internal Phong status gets this tail.
        const auto current=optics();const auto o=current.value_or(CameraOptics{});
        status.insert(status.end(),{lens_fov_,player_focal_mm_,double(player_projection_),
            double(player_lens_enabled_&&!looking()),double(bool(current)),
            o.focal_mm,o.focus_m,o.f_number,o.gate_width,o.gate_height,o.image_distance,o.pupil_radius,o.film_irradiance,camera_status::player_optics_tag});
        if(status!=render_status_sent_&&publish(p,17,status))render_status_sent_=std::move(status);
    }

    CameraRackSetup s_;
    std::size_t instances_{};
    std::array<bool,rack_link::count> seated_{};
    std::vector<std::int64_t> overrides_;
    std::vector<double> group_mask_, group_source_;
    std::uint64_t group_revision_{};
    std::array<std::int64_t,camera_controls> detents_{};
    std::vector<std::array<std::int64_t,4>> head_detents_;
    std::vector<std::vector<double>> head_poses_;
    std::optional<std::size_t> selected_;
    std::optional<Vec> finder_from_;                 // where the walker stood when they put their eye to that head's finder
    std::vector<double> head_pose_;
    double lens_fov_{};
    double player_focal_mm_=panorama::player_focal_mm;
    int player_projection_=int(panorama::Projection::equisolid);
    bool player_lens_enabled_=false;
    std::array<double,3> dial_turn_{};   // the part of a stop the wheel has turned the lens, focus and iris dials
    std::size_t lamps_{};
    bool buffered_{}, guidance_ = true, occlusion_ = true, sampled_on_{}, walk_seated_ = true, clear_override_{};
    std::int64_t detail_ = 1;
    CameraDisplay display_{};
    bool display_live_{}, frame_due_{}, redraw_pending_{true};
    std::uint64_t frame_sequence_{};
    FrameOrder pending_frame_{};
    std::optional<std::array<Vec,2>> walker_;
    PlayerPhotoPose photo_pose_{};
    bool live_view_pending_{}, last_frame_bake_{};
    std::vector<RackMat> base_poses_, walker_poses_, last_rendered_poses_,navigation_sent_;
    bool navigation_pending_{},navigation_source_seen_{};
    std::vector<PoseChange> inventory_poses_;
    std::array<FeedPlan,3> feeds_;
    std::optional<std::size_t> inflight_;
    std::size_t next_feed_{1};
    std::uint64_t phong_sequence_{}, request_{}, minimum_plan_{}, rendered_revision_{}, walker_pose_revision_{};
    std::uint64_t shadow_serial_{};
    std::map<int,Vec> pending_geometry_, current_geometry_, requested_geometry_;
    std::vector<double> pose_source_, view_source_, rendered_poses_source_;
    std::vector<double> plan_frame_, backup_, importance_phong_;
    std::deque<std::vector<double>> phong_views_, planned_views_;   // views planned, each feed's newest, for the wires
    std::vector<double> shadow_request_, shadow_reply_, light_request_, light_reply_, shadow_out_, light_out_;
    bool names_sent_{};
    std::vector<double> status_sent_,render_status_sent_;
    std::vector<Shot> shots_;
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
            solids_dirty_ = dirty_ = true;
            mesh_boxes_.clear();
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

    const RackMat* placement_pose(std::size_t i) const {
        if (!view_posed_ || !(int(placement_flags_[i])&rack_rigid_pose)) return nullptr;
        const auto id=layout_[18*i+4];
        if (!(id>0 && id<rendered_poses_.size() && id==std::floor(id))) return nullptr;
        const auto& m=rendered_poses_[std::size_t(id)];
        if (m[3]!=0 || m[7]!=0 || m[11]!=0 || m[15]!=1 ||
            !std::ranges::all_of(m,[](float x){return std::isfinite(x);})) return nullptr;
        return &m;
    }

    std::vector<double> view_boxes(const Vec& eye,std::span<const double> visible,std::span<const double> original) {
        if (placement_flags_.empty()) return {original.begin(),original.end()};
        if (solids_dirty_) {
            solids_.clear();
            if (!mesh_.empty()) for (std::size_t i=0;i<instances_;++i) {
                if (!(int(placement_flags_[i])&rack_solid_candidate)) continue;
                if (auto box=solid_box(mesh_,std::span(layout_).subspan(18*i,18),i)) solids_.push_back(*box);
            }
            // Broad faces usually terminate a light ray before small details.
            std::sort(solids_.begin(),solids_.end(),[](const Solid& a,const Solid& b) {
                const auto area=[](const Solid& box) {
                    const auto& v=box.axes;
                    const double x=dot(v[0],v[0]),y=dot(v[1],v[1]),z=dot(v[2],v[2]);
                    return x*y+y*z+x*z;
                };
                return area(a)>area(b);
            });
            solids_dirty_=false;
        }
        // Spend the original face budget first on the largest apparent blockers.
        // Dropping a blocker can only keep extra geometry. Never infer a solid from a sphere.
        struct Candidate { double score; Solid box; };
        std::vector<Candidate> candidates;
        for (auto box : solids_) {
            const auto i=box.source;
            if (!visible[i] || !allowed_groups_[i]) continue;
            if (layout_[18*i+4]) {
                const auto* m=placement_pose(i);
                if (!m) continue;
                box.center=transformed(*m,box.center,1.);
                for (auto& axis : box.axes) axis=transformed(*m,axis,0.);
            }
            const auto delta=box.center-eye;
            const auto& a=box.axes;
            if (!(dot(cross(a[0],a[1]),a[2])>0.)) continue;
            double area=0.;
            for (int k=0;k<3;++k) area+=std::abs(dot(delta,cross(a[k],a[(k+1)%3])));
            const double d2=dot(delta,delta);
            if (d2>0.) candidates.push_back({area/(d2*std::sqrt(d2)),box});
        }
        const auto count=std::min(candidates.size(),std::max<std::size_t>(1,original.size()/box_values));
        std::partial_sort(candidates.begin(),candidates.begin()+count,candidates.end(),
                          [](const auto& a,const auto& b){return a.score>b.score;});
        std::vector<double> boxes;
        boxes.reserve(count*box_values);
        for (std::size_t i=0;i<count;++i) {
            const auto& box=candidates[i].box;
            boxes.insert(boxes.end(),box.center.begin(),box.center.end());
            for (const auto& axis : box.axes) boxes.insert(boxes.end(),axis.begin(),axis.end());
        }
        return boxes;
    }

    // Large placements (notably whole cable runs) can wrap around the room.
    // Cache bounds for consecutive groups of complete triangles in mesh space.
    // A group is never clipped to fit a box. Any intersection keeps the whole draw.
    struct MeshBox { Vec center,half; };
    std::map<std::pair<std::size_t,std::size_t>,std::vector<MeshBox>> mesh_boxes_;
    const std::vector<MeshBox>& mesh_boxes(std::size_t first,std::size_t count) {
        auto [it,added]=mesh_boxes_.try_emplace({first,count});
        auto& boxes=it->second;
        if (!added) return boxes;
        constexpr std::size_t block=32*3;
        boxes.reserve((count+block-1)/block);
        for (std::size_t start=first;start<first+count;start+=block) {
            Vec lo{},hi{};
            for (std::size_t v=start;v<std::min(start+block,first+count);++v) for (int k=0;k<3;++k) {
                const double x=mesh_[6*v+k];
                if (!std::isfinite(x)) { boxes.clear(); return boxes; }
                if (v==start || x<lo[k]) lo[k]=x;
                if (v==start || x>hi[k]) hi[k]=x;
            }
            boxes.push_back({(lo+hi)*.5,(hi-lo)*.5});
        }
        return boxes;
    }

    std::size_t refine_closed_view(const std::vector<double>& pose,double depth,std::span<const double> current,
                                   std::vector<double>& visible) {
        if (!std::isfinite(depth) || placement_flags_.empty() || mesh_.empty()) return 0;
        const Vec eye{pose[0],pose[1],pose[2]}, f{pose[3],pose[4],pose[5]};
        const Vec right=unit(cross(f,{0,1,0})), up=cross(right,f);
        const double ty=std::tan(view_[0]*std::numbers::pi/360.),tx=ty*view_[1];
        // Inward normals. Test support points including a millimetre of slack
        // for the raster's float transforms. The last plane is the farthest
        // corner of the solid faces that together close the viewport.
        const std::array<Vec,6> normals{f,f*-1.,unit(f*tx+right),unit(f*tx-right),unit(f*ty+up),unit(f*ty-up)};
        const double offset[]{-near_plane,depth,0.,0.,0.,0.};
        std::size_t rejected=0;
        for (std::size_t i=0;i<instances_;++i) {
            if (!visible[i] || !allowed_groups_[i] || current[5*i+4]>0. || (int(placement_flags_[i])&rack_live_mesh)) continue;
            const auto row=std::span(layout_).subspan(18*i,18);
            Vec center{row[6],row[7],row[8]};
            Vec axes[]{{row[9],row[10],row[11]},{row[12],row[13],row[14]},{row[15],row[16],row[17]}};
            if (current[5*i+4]<0.) {
                if (auto at=translations_.find(int(-current[5*i+4]));at!=translations_.end()) center=center+at->second;
            } else if (row[4]!=0.) {
                const auto* matrix=placement_pose(i);
                if (!matrix) continue;
                center=transformed(*matrix,center,1.);
                for (auto& axis : axes) axis=transformed(*matrix,axis,0.);
            }
            struct Plane { Vec n,an; double d; };
            std::array<Plane,6> planes;
            for (int k=0;k<6;++k) {
                const auto& n=normals[k];
                const Vec local{dot(n,axes[0]),dot(n,axes[1]),dot(n,axes[2])};
                planes[k]={local,{std::abs(local[0]),std::abs(local[1]),std::abs(local[2])},dot(n,center-eye)+offset[k]};
            }
            const auto intersects=[&](double first,double count) {
                if (!(first>=0. && count>0. && first+count<=mesh_.size()/6 &&
                      first==std::floor(first) && count==std::floor(count))) return true;
                const auto& boxes=mesh_boxes(std::size_t(first),std::size_t(count));
                return boxes.empty() || std::ranges::any_of(boxes,[&](const MeshBox& box) {
                    for (const auto& plane : planes)
                        if (dot(plane.n,box.center)+dot(plane.an,box.half)+plane.d < -.001) return false;
                    return true;
                });
            };
            if (intersects(row[0],row[1]) || (row[3]!=0. && intersects(row[2],row[3]))) continue;
            visible[i]=0.;
            ++rejected;
        }
        return rejected;
    }

    struct Emitter {
        Vec position;
        std::vector<std::size_t> sources;
    };
    std::vector<Emitter> lamps_;

    void read_emitters(std::vector<double>& layout) {
        if (layout.size()<instances_*19+2) throw std::runtime_error("Short emissive layout");
        std::size_t at=instances_*19;
        const auto end=layout.size()-2;
        const auto index=[](double x,std::size_t limit) {
            if (!(x>=0 && x<=double(limit) && x==std::floor(x))) throw std::runtime_error("Invalid emissive layout index");
            return std::size_t(x);
        };
        const auto count=index(layout[end],max_sources);
        for (std::size_t n=0;n<count;++n) {
            if (end-at<4) throw std::runtime_error("Short emitter record");
            Emitter e{{layout[at],layout[at+1],layout[at+2]},{}};
            at+=3;
            const auto size=index(layout[at++],instances_);
            if (end-at<size) throw std::runtime_error("Short emitter membership");
            for (std::size_t j=0;j<size;++j) e.sources.push_back(index(layout[at++],instances_-1));
            lamps_.push_back(std::move(e));
        }
        if (at!=end) throw std::runtime_error("Trailing emitter data");
        layout.resize(instances_*19+1);
        layout.back()=indexed_layout_packet;
    }

    // The same finite slab test as the walker's interaction ray. Reciprocal
    // axes also cover rotated, scaled and sheared solid placements.
    struct Blocker {
        Vec center;
        std::array<Vec,3> reciprocal;
        bool visible;
        bool hit(Vec origin,Vec ray,double& reach) const {
            const Vec from=origin-center;
            double enter=0.,leave=reach;
            for (const auto& axis:reciprocal) {
                const double speed=dot(ray,axis), offset=dot(from,axis);
                if (std::abs(speed)<1.e-12) {
                    if (std::abs(offset)>1.) return false;
                } else {
                    const double a=(-1.-offset)/speed,b=(1.-offset)/speed;
                    enter=std::max(enter,std::min(a,b));
                    leave=std::min(leave,std::max(a,b));
                    if (leave<=enter) return false;
                }
            }
            reach=enter;
            return true;
        }
    };
    std::vector<Blocker> blockers_;
    void live_passes(const std::vector<double>& pose,std::vector<double>& data) {
        const auto count=std::size_t(view_[3]);
        const auto all=[&]{ for (std::size_t i=0;i<count;++i) data.push_back(double(i)); };
        if (!live_view_ || !view_occlusion_ || lamps_.empty() || count<=lamps_.size() || count-lamps_.size()>2) {
            all();
            return;
        }
        // Keep off-camera occluders: a wall outside the cone may be between
        // a hidden lamp and a surface the player can see.
        blockers_.clear();
        for (auto box:solids_) {
            if (!allowed_groups_[box.source]) continue;
            if (layout_[18*box.source+4]) {
                const auto* m=placement_pose(box.source);
                if (!m) continue;
                box.center=transformed(*m,box.center,1.);
                for (auto& axis:box.axes) axis=transformed(*m,axis,0.);
            }
            const auto& a=box.axes;
            const auto normal=cross(a[1],a[2]);
            const double volume=dot(normal,a[0]);
            if (!(volume>0.)) continue;
            const double inv=1./volume;
            blockers_.push_back({box.center,{normal*inv,cross(a[2],a[0])*inv,cross(a[0],a[1])*inv},data[box.source]!=0.});
        }
        const Vec eye{pose[0],pose[1],pose[2]},forward{pose[3],pose[4],pose[5]};
        const auto right=unit(cross(forward,{0.,1.,0.})),up=cross(right,forward);
        const double ty=std::tan(view_[0]*std::numbers::pi/360.),tx=ty*view_[1];
        // Take first hits across the actual view. Stop a fraction of a millimetre
        // short on the eye side so the receiving face can't self-occlude.
        std::vector<Vec> samples;
        for (int y=-1;y<=1;++y) for (int x=-2;x<=2;++x) {
            const Vec ray=forward+right*(x*.475*tx)+up*(y*.9*ty);
            double depth=std::numeric_limits<double>::infinity();
            for (const auto& b:blockers_) if (b.visible) b.hit(eye,ray,depth);
            if (std::isfinite(depth) && depth>near_plane) samples.push_back(eye+ray*(depth-.0001));
        }
        const auto reaches=[&](Vec light) {
            for (const auto& point:samples) {
                double far=1.;
                const Vec ray=light-point;
                if (std::ranges::none_of(blockers_,[&](const Blocker& b){return b.hit(point,ray,far);})) return true;
            }
            return false;
        };
        const std::size_t fixed=count-lamps_.size();
        for (std::size_t i=0;i<fixed;++i) data.push_back(double(i));
        std::size_t seen=0,spill=0,unknown=0;
        for (std::size_t i=0;i<lamps_.size();++i) {
            const auto& lamp=lamps_[i];
            if (lamp.sources.empty()) ++unknown; // no membership evidence in this package
            else if (std::ranges::any_of(lamp.sources,[&](auto j){return data[j] && allowed_groups_[j];})) ++seen;
            else if (std::ranges::any_of(lamp.sources,[&](auto j){return allowed_groups_[j]!=0.;}) &&
                     reaches(lamp.position)) ++spill;
            else continue;
            data.push_back(double(i+fixed));
        }
        if (video_profile()) std::fprintf(stderr,"[emitter profile] studio=%d sources=%zu visible=%zu spill=%zu unknown=%zu receivers=%zu blockers=%zu\n",
            int(view_studio_),lamps_.size(),seen,spill,unknown,samples.size(),blockers_.size());
    }

    void filter(const ToolRowPortAccess& ports) {
        std::vector<double> incoming;
        bool geometry = false, movement = false;
        if (receive(ports,0,incoming)) {
            if (incoming.back()==layout_packet || incoming.back()==indexed_layout_packet || incoming.back()==emissive_layout_packet) {
                lamps_.clear();
                if (incoming.back()==emissive_layout_packet) read_emitters(incoming);
                placement_flags_.clear();
                if (incoming.back()==indexed_layout_packet) {
                    if (incoming.size()!=instances_*19+1) throw std::runtime_error("Invalid Blueprint placement flags");
                    placement_flags_.assign(incoming.begin()+instances_*18,incoming.end()-1);
                    incoming.resize(instances_*18);
                } else incoming.pop_back();
                solids_dirty_ = dirty_ = true;
                if (incoming.size() != instances_*18) throw std::runtime_error("Invalid Blueprint mesh layout");
                layout_ = std::move(incoming);
            } else {
                bounds_ = std::move(incoming);
                geometry = true;
            }
        }
        while (receive(ports,1,incoming)) {
            if (incoming.back() == rendered_poses_packet) {
                if (incoming.size() < 2 || (incoming.size()-2)%16)
                    throw std::runtime_error("Invalid rendered poses on the Geometry Filter fiber");
                dirty_ = true;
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
                view_studio_ = flags & studio_view_flag;
                view_posed_ = flags & posed_view_flag;
                live_view_ = flags & live_view_flag;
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
            (!chip_folder_.empty() && layout_.empty()) ||
            (!placement_flags_.empty() && mesh_.empty() && ports.connected && ports.connected(ports.host,13)) ||
            (sampled && layout_.empty()) ||
            ((sampled || view_posed_) && rendered_poses_revision_ != std::uint64_t(view_.back()))) {
            if (!light_reply_.empty()) publish_view(ports,3,{},light_reply_);
            return;
        }
        const auto active_pose = mounted ? std::vector<double>(view_.begin()+4,view_.begin()+10) : pose_;
        const auto instance_bounds = std::span(bounds_).first(instance_values);
        std::vector<double> posed;
        std::size_t resolved=0;
        if (view_posed_ && !placement_flags_.empty()) {
            posed.assign(instance_bounds.begin(),instance_bounds.end());
            for (std::size_t i=0;i<instances_;++i) {
                if (posed[5*i+4]<=0.) continue;
                if (const auto* m=placement_pose(i)) {
                    const auto center=transformed(*m,{posed[5*i],posed[5*i+1],posed[5*i+2]},1.);
                    std::copy(center.begin(),center.end(),posed.begin()+5*i);
                    posed[5*i+3]*=radius_scale(*m);
                    posed[5*i+4]=0.;
                    ++resolved;
                }
            }
        }
        const std::span<const double> current=posed.empty()?std::span<const double>(instance_bounds):std::span<const double>(posed);
        auto data=visible_instances(current,active_pose,view_,translations_);
        const Vec eye{active_pose[0],active_pose[1],active_pose[2]};
        const auto boxes=view_occlusion_ ? view_boxes(eye,data,std::span(bounds_).subspan(instance_values)) : std::vector<double>{};
        double covered_depth{};
        const auto hidden=occluded_instances(current,boxes,active_pose,data,translations_,view_,covered_depth);
        auto walk_data=data;
        for (const auto index : hidden) data[index]=0.;
        const auto refined=refine_closed_view(active_pose,covered_depth,current,data);
        if (video_profile()) std::fprintf(stderr,
            "[filter profile] studio=%d eye=%.3f,%.3f,%.3f forward=%.3f,%.3f,%.3f posed=%zu solids=%zu blockers=%zu frustum=%zu hidden=%zu refined=%zu covered_depth=%.3f\n",
            int(view_studio_),eye[0],eye[1],eye[2],active_pose[3],active_pose[4],active_pose[5],resolved,solids_.size(),
            boxes.size()/box_values,std::size_t(std::ranges::count(walk_data,1.)),hidden.size(),refined,covered_depth);
        data.insert(data.end(),active_pose.begin(),active_pose.begin()+6);
        data.insert(data.end(), view_.begin(), view_.begin()+3);
        data.push_back(double(view_high_));
        data.push_back(double(hidden.size()+refined));
        data.push_back(0.);
        // Visibility and the associated light passes leave together on this view's serial.
        live_passes(active_pose,data);
        data.push_back(view_.back());
        walk_data.insert(walk_data.end(),data.begin()+instances_,data.end());
        for (std::size_t i=0; i<instances_; ++i)
            if (!allowed_groups_[i]) data[i] = 0.;
        if (!publish_view(ports,3,data,light_reply_)) return;
        // The camera's occlusion result does not remove solids from walking.
        if (mounted) std::fill_n(walk_data.begin(),instances_,1.);
        else {
            for (std::size_t i=0;i<instances_;++i) if (instance_bounds[5*i+4]>0.) walk_data[i]=1.;
        }
        if (!view_studio_) publish(ports,4,walk_data);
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
    bool live_view_{}, view_posed_{}, solids_dirty_ = true;
    std::vector<double> placement_flags_;
    std::vector<Solid> solids_;
    bool dirty_{}, view_guidance_{}, view_occlusion_{}, view_high_{}, view_studio_{};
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
    ~Head() override { clear_photo(); }
    const char* id_cstr() const noexcept override { return "camera_head"; }
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        if (!settings_.deserialize(in)) return false;
        clear_photo();
        return true;
    }
    const char* name_cstr() const noexcept override { return "Studio camera head"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override { clear_photo(); }
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 15; }
    ToolRowPort row_port(int32_t pin) const override {
        switch (pin) {
        case 0: return {ToolPortKind::Return,1.f,.5f,"pose",8};
        case 1: return {ToolPortKind::Argument,0.f,.2f,"photo order",8};
        case 2: return {ToolPortKind::Return,1.f,.2f,"shutter",8};
        case 3: return {ToolPortKind::Argument,0.f,.8f,"image",sizeof(PhotoTaken)};
        case 4: return {ToolPortKind::Return,1.f,.8f,"photo taken",sizeof(PhotoTaken)};
        case 5: return {ToolPortKind::Argument,0.f,.4f,"lamp levels",8};
        case 6: return {ToolPortKind::Return,1.f,.4f,"spectral shutter",8};
        case 8: return {ToolPortKind::Argument,0.f,.6f,"filament state",8};
        case 9: return {ToolPortKind::Return,1.f,.65f,"exposure started",8};
        case 10: return {ToolPortKind::Argument,0.f,.72f,"archive reference",sizeof(RecordedGeometryReference)};
        case 11: return {ToolPortKind::Argument,0.f,.75f,"direct MIS",sizeof(std::int32_t)};
        case 12: return {ToolPortKind::Argument,0.f,.78f,"manifold NEE",sizeof(std::int32_t)};
        case 13: return {ToolPortKind::Argument,0.f,.85f,"photo settings",8};   // photo_settings.h's lines
        case 14: return {ToolPortKind::Return,1.f,.95f,"dt sync",sizeof(double)};
        default: return {ToolPortKind::Argument,0.f,.9f,"spectral image",8};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports || !context.object) return;
        const auto& object = *context.object;
        uint64_t count{};
        const char* storage{};
        const auto* pose = static_cast<double*>(object.field(object.host,"pose",&count,&storage));
        if (!pose || count != 7) { context.succeeded = false; return; }
        std::vector<double> now(pose,pose+count);
        const auto& ports = *context.row_ports;
        if (now != sent_ && publish(ports,0,now)) sent_ = std::move(now);

        std::size_t used{};
        const bool spectral = ports.connected && ports.connected(ports.host, 6);
        const bool timed = spectral && ports.connected(ports.host, 9);
        for (int pin : {11, 12}) {
            for (std::int32_t press{}; ports.consume(ports.host, pin, &press, sizeof(press), &used);)
                if (spectral && used == sizeof(press) && press == 1) {
                    sampling_ ^= 1u << (pin - 11);
                    if (std::getenv("NODUS_HOUSE_PHOTO_TRACE"))
                        std::fprintf(stderr, "[camera controls] head %.0f pin %d sampling %u\n", pose[6], pin, sampling_);
                }
        }
        if (spectral) {
            read_text(ports, 5, lamp_levels_);
            read_text(ports, 13, photo_settings_);
        }
        if (timed) read_text(ports, 8, filament_state_);
        const bool archived = timed && settings_.archive_exposure;
        if (archived) {
            for (RecordedGeometryReference received{};
                 ports.consume(ports.host, 10, &received, sizeof(received), &used);) {
                if (used == sizeof(received) && received.source_stream && received.sequence >= received.source_stream)
                    geometry_ = received;
            }
        }
        if (!image_) {
            if (spectral && !phong_shutter_) receive_spectral(ports);
            else {
                PhotoTaken received{};
                if (ports.consume(ports.host, 3, &received, sizeof(received), &used) && used == sizeof(received)) {
                    if (ticket_ && received.ticket == *ticket_) image_ = received;
                    else if (received.image) nodus_tensor_destroy(received.image);
                }
            }
        }
        if (image_ && ports.can_publish(ports.host, 4, 1) &&
            ports.publish(ports.host, 4, &*image_, sizeof(PhotoTaken))) {
            image_.reset();
            ticket_.reset();
        }
        if (image_ || (ticket_ && !order_)) return;
        Tensor incoming;
        if (!order_ && ports.consume(ports.host, 1, &incoming.id, sizeof(incoming.id), &used) &&
            used == sizeof(incoming.id) && incoming.id) {
            std::array<double, 2> header{};
            if (nodus_tensor_read(incoming.id, 0, header.data(), sizeof(header)) != std::int64_t(sizeof(header)) ||
                header[0] != photo_order_mark || !std::isfinite(header[1]) ||
                header[1] < 0 || header[1] > 9e15 || std::floor(header[1]) != header[1]) {
                context.succeeded = false;
                return;
            }
            ticket_ = static_cast<std::uint64_t>(header[1]);
            if (std::getenv("NODUS_HOUSE_PHOTO_TRACE"))
                std::fprintf(stderr, "[camera shutter] order %llu\n", static_cast<unsigned long long>(*ticket_));
            NodusTensorDesc desc{};
            if (nodus_tensor_describe(incoming.id, &desc) == NODUS_OK &&
                desc.dtype == NODUS_DTYPE_F64 && desc.rank == 1 &&
                desc.shape[0] >= photo_head && desc.shape[0] <= photo_head + 2'000'000 + 170'000) {
                std::vector<double> words(desc.shape[0]);
                const auto decoded = nodus_tensor_read(incoming.id, 0, words.data(), desc.total_bytes) == std::int64_t(desc.total_bytes)
                    ? decode_photo_order(words) : std::nullopt;
                if (decoded) {
                    phong_shutter_ = decoded->studio_phong || !spectral;
                    if (std::getenv("NODUS_HOUSE_PHOTO_TRACE"))
                        std::fprintf(stderr, "[camera shutter] head %.0f %s %dx%d MIS %u\n", pose[6],
                            phong_shutter_ ? "Studio Phong" : "Spectral", decoded->width, decoded->height, sampling_);
                    if (decoded->studio_phong && ports.connected && !ports.connected(ports.host, 2)) {
                        image_ = PhotoTaken{*ticket_, 0};
                        return;
                    }
                    order_ = std::exchange(incoming.id, 0);
                    shutter_sampling_ = sampling_;
                    if (!phong_shutter_ && timed && words[2] > 0 && words[3] > 0) {
                        duration_ = shutter_duration();
                        elapsed_ = 0.;
                        slices_.clear();
                        archive_slices_.clear();
                        slice_tick_.reset();
                        if (archived) {
                            std::copy_n(words.begin() + 4, 3, shutter_pose_.eye.begin());
                            std::copy_n(words.begin() + 7, 3, shutter_pose_.direction.begin());
                        }
                    }
                }
            }
            if (!order_) image_ = PhotoTaken{*ticket_, 0};
        }
        if (!order_) return;
        if (!phong_shutter_ && timed && elapsed_ < duration_) {
            if (filament_state_.empty() || (archived && !geometry_.sequence) ||
                !std::isfinite(context.dt) || context.dt <= 0.) return;
            if (slice_tick_ != context.tick_id) {
                // A connected table gets exactly the interval the shutter accepts,
                // including a partial last tick. Never advance a graph from here.
                const double interval = std::min(context.dt, duration_ - elapsed_);
                if (ports.connected(ports.host, 14) &&
                    (!ports.can_publish(ports.host, 14, 1) ||
                     !ports.publish(ports.host, 14, &interval, sizeof(interval)))) return;
                if (slices_.empty() && ports.can_publish(ports.host, 9, 1))
                    ports.publish(ports.host, 9, &*ticket_, sizeof(*ticket_));
                if (slices_.empty() || slices_.back().second != filament_state_)
                    slices_.emplace_back(elapsed_, filament_state_);
                if (archived && (archive_slices_.empty() ||
                    archive_slices_.back().geometry.sequence != geometry_.sequence ||
                    archive_slices_.back().geometry.source_stream != geometry_.source_stream)) {
                    shutter_pose_.frame_order = context.tick_id;
                    archive_slices_.push_back({elapsed_, shutter_pose_, geometry_});
                }
                elapsed_ = std::min(duration_, elapsed_ + context.dt);
                slice_tick_ = context.tick_id;
            }
            if (elapsed_ < duration_) return;
        }
        if (!phong_shutter_) send_spectral(ports, static_cast<std::uint32_t>(pose[6]));
        else if (ports.can_publish(ports.host, 2, 1) && ports.publish(ports.host, 2, &order_, sizeof(order_))) order_ = 0;
    }
private:
    static double shutter_duration() {
        const char* raw = std::getenv("NODUS_HOUSE_SPECTRAL_SHUTTER_SECONDS");
        if (!raw) return .25;
        char* end{};
        const double duration = std::strtod(raw, &end);
        return end != raw && !*end && duration > 0. && duration <= 4. ? duration : .25;
    }
    static void read_text(const ToolRowPortAccess& ports, int pin, std::string& text) {
        std::size_t used{};
        for (Tensor levels; ports.consume(ports.host, pin, &levels.id, sizeof(levels.id), &used); levels.id = 0) {
            NodusTensorDesc desc{};
            if (used == sizeof(levels.id) && nodus_tensor_describe(levels.id, &desc) == NODUS_OK &&
                desc.dtype == NODUS_DTYPE_U8 && desc.rank == 1 && desc.total_bytes <= 65536) {
                if (desc.total_bytes > 0) {
                    text.resize(desc.total_bytes);
                    if (nodus_tensor_read(levels.id, 0, text.data(), desc.total_bytes) != std::int64_t(desc.total_bytes))
                        text.clear();
                }
            }
            if (levels.id) nodus_tensor_destroy(levels.id);
        }
    }
    void send_spectral(const ToolRowPortAccess& ports, std::uint32_t head) {
        if (lamp_levels_.empty() || !ports.can_publish(ports.host, 6, 1)) return;
        NodusTensorDesc desc{};
        if (nodus_tensor_describe(order_, &desc) != NODUS_OK) return;
        const std::array<std::uint32_t, 2> header{static_cast<std::uint32_t>(desc.shape[0]), head};
        std::string light = lamp_levels_ + photo_settings_;
        if (shutter_sampling_)
            light += "spectral_sampling " + std::to_string(shutter_sampling_) + "\n";
        if (std::getenv("NODUS_HOUSE_CAMERA_SHOE_FLASH"))
            light += "shoe_sync 0\n";
        if (!slices_.empty()) {
            std::ostringstream timing;
            timing << std::setprecision(17) << "fresnel_slices " << duration_ << '\n';
            for (const auto& [start, state] : slices_) timing << "slice " << start << '\n' << state;
            light += timing.str();
        }
        if (!archive_slices_.empty()) {
            std::ostringstream archive;
            archive << std::setprecision(17) << "archive_slices\n";
            for (const auto& slice : archive_slices_) {
                archive << slice.start << ' ' << slice.geometry.source_stream << ' ' << slice.geometry.sequence
                        << ' ' << slice.camera.frame_order;
                for (const auto v : slice.camera.eye) archive << ' ' << v;
                for (const auto v : slice.camera.direction) archive << ' ' << v;
                archive << '\n';
            }
            light += archive.str();
        }
        std::vector<std::uint8_t> bytes(sizeof(header) + desc.total_bytes + light.size());
        std::memcpy(bytes.data(), header.data(), sizeof(header));
        if (nodus_tensor_read(order_, 0, bytes.data() + sizeof(header), desc.total_bytes) != std::int64_t(desc.total_bytes)) return;
        std::memcpy(bytes.data() + sizeof(header) + desc.total_bytes, light.data(), light.size());
        const std::uint64_t size = bytes.size();
        Tensor request{nodus_tensor_create(NODUS_DTYPE_U8, 1, &size)};
        if (request.id && nodus_tensor_write(request.id, 0, bytes.data(), size) == std::int64_t(size) &&
            ports.publish(ports.host, 6, &request.id, sizeof(request.id))) {
            if (std::getenv("NODUS_HOUSE_PHOTO_TRACE"))
                std::fprintf(stderr, "[camera shutter] dispatched %llu\n", static_cast<unsigned long long>(*ticket_));
            request.id = 0;
            nodus_tensor_destroy(std::exchange(order_, 0));
            slices_.clear();
            archive_slices_.clear();
            duration_ = elapsed_ = 0.;
        }
    }
    void receive_spectral(const ToolRowPortAccess& ports) {
        Tensor reply;
        std::size_t used{};
        if (!ports.consume(ports.host, 7, &reply.id, sizeof(reply.id), &used) || !ticket_) return;
        struct Header { std::uint64_t ticket; std::uint32_t width, height; } result{};
        NodusTensorDesc desc{};
        if (used != sizeof(reply.id) || nodus_tensor_describe(reply.id, &desc) != NODUS_OK ||
            desc.dtype != NODUS_DTYPE_U8 || desc.rank != 1 ||
            nodus_tensor_read(reply.id, 0, &result, sizeof(result)) != std::int64_t(sizeof(result))) {
            image_ = PhotoTaken{*ticket_, 0};
            return;
        }
        if (result.ticket != *ticket_) return;
        if (std::getenv("NODUS_HOUSE_PHOTO_TRACE"))
            std::fprintf(stderr, "[camera shutter] return %llu %ux%u\n",
                         static_cast<unsigned long long>(result.ticket), result.width, result.height);
        image_ = PhotoTaken{*ticket_, 0};
        if (!result.width || !result.height || result.width > photo_largest || result.height > photo_largest) return;
        const std::uint64_t size = std::uint64_t(result.width) * result.height * 3;
        if (desc.total_bytes != sizeof(result) + size) return;
        std::vector<std::uint8_t> pixels(size);
        if (nodus_tensor_read(reply.id, sizeof(result), pixels.data(), size) != std::int64_t(size)) return;
        const std::uint64_t shape[]{result.height, result.width, 3};
        Tensor frame{nodus_tensor_create(NODUS_DTYPE_U8, 3, shape)};
        if (frame.id && nodus_tensor_write(frame.id, 0, pixels.data(), size) == std::int64_t(size))
            image_->image = std::exchange(frame.id, 0);
    }
    void clear_photo() {
        if (order_) nodus_tensor_destroy(std::exchange(order_, 0));
        if (image_ && image_->image) nodus_tensor_destroy(image_->image);
        image_.reset();
        ticket_.reset();
        lamp_levels_.clear();
        filament_state_.clear();
        photo_settings_.clear();
        slices_.clear();
        archive_slices_.clear();
        geometry_ = {};
        duration_ = elapsed_ = 0.;
        slice_tick_.reset();
    }
    std::vector<double> sent_;
    std::uint64_t order_{};
    std::optional<std::uint64_t> ticket_;
    std::optional<PhotoTaken> image_;
    std::string lamp_levels_;
    std::string filament_state_;
    std::string photo_settings_;
    std::vector<std::pair<double, std::string>> slices_;
    struct ArchiveSlice {
        double start{};
        RecordedCameraPose camera{};
        RecordedGeometryReference geometry{};
    };
    std::vector<ArchiveSlice> archive_slices_;
    CameraHeadSettings settings_{};
    RecordedGeometryReference geometry_{};
    RecordedCameraPose shutter_pose_{};
    double duration_{}, elapsed_{};
    std::optional<std::uint64_t> slice_tick_;
    bool phong_shutter_{};
    unsigned sampling_{}, shutter_sampling_{};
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
    packet.insert(packet.end(),{plan.player_focal_mm,double(plan.player_projection)});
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
    if(phong_view_has_player_lens(p)) {
        plan.player_focal_mm=p[p.size()-3];plan.player_projection=int(p[p.size()-2]);
    }
    for (auto it = mask+std::ptrdiff_t(visible); it != p.begin()+std::ptrdiff_t(phong_view_base_size(p)-1); ++it)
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

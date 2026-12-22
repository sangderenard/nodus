// The map console's display (house/house_map.h MapConsoleSettings): draws what the console monitor shows from the House Map's
// state: the people over the map, the roster, the crop and inset the shader reads, and the map player's pixel.
// The drawing is the old shell's (its colours, its marker spreading, its label placement), on a PixelCanvas.
// Machine code.
#include "house_map.h"

#include "pixel_canvas.h"
#include "pose_change.h"
#include "row_settings.h"
#include "tool_api.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>
#include <string>
#include <vector>

namespace studio::machines {
namespace {
using Point = std::array<double,2>;

struct Person {
    std::string name, room;
    int x{}, y{}, actual_x{}, actual_y{};
    std::int64_t flags{};
    bool selected{};
    bool operator==(const Person&) const = default;
};
struct Display {
    int floor{-1}, zoom{}, pan_x{}, pan_y{};
    bool follow{};
    bool operator==(const Display&) const = default;
};

class MapConsoleDisplay final : public ITool {
public:
    ~MapConsoleDisplay() override { for (auto& p : pending_) if (p) nodus_tensor_destroy(p); }
    const char* id_cstr() const noexcept override { return "map_console_display"; }
    const char* name_cstr() const noexcept override { return "Map console display"; }
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        MapConsoleSettings next;
        if (!next.deserialize(in)) return false;
        s_ = std::move(next);
        people_.clear();
        first_ = true;
        knob_first_ = true;
        return true;
    }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 6; }
    ToolRowPort row_port(int32_t pin) const override {
        static constexpr const char* names[]{"console state","overlay","roster","console view","map player","knob pose"};
        if (pin < 0 || pin > 5) return {};
        return {pin ? ToolPortKind::Return : ToolPortKind::Argument,pin ? 1.f : 0.f,.15f+.17f*float(pin),names[pin],8};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports || s_.width < 1 || s_.height < 1) return;
        const auto& port = *context.row_ports;
        std::size_t bytes{};
        bool fresh = false;
        for (std::uint64_t handle{}; port.consume(port.host,0,&handle,sizeof(handle),&bytes);) {
            if (bytes != sizeof(handle)) continue;
            if (const auto state = read(handle); !state.empty()) { state_ = state; fresh = true; }
        }
        if (fresh || first_) {
            first_ = false;
            if (!state_.empty()) draw();
        }
        for (int pin = 0; pin < 5; ++pin)
            if (pending_[std::size_t(pin)] && port.can_publish(port.host,pin+1,1) &&
                port.publish(port.host,pin+1,&pending_[std::size_t(pin)],sizeof(std::uint64_t)))
                pending_[std::size_t(pin)] = 0;
    }
private:
    static std::vector<double> read(std::uint64_t handle) {
        std::vector<double> values;
        NodusTensorDesc desc{};
        if (handle && nodus_tensor_describe(handle,&desc) == NODUS_OK && desc.dtype == NODUS_DTYPE_F64 &&
            desc.total_bytes && desc.total_bytes <= (std::uint64_t(1)<<24)) {
            values.resize(std::size_t(desc.total_bytes/sizeof(double)));
            if (nodus_tensor_read(handle,0,values.data(),values.size()*sizeof(double)) != std::int64_t(values.size()*sizeof(double)))
                values.clear();
        }
        if (handle) nodus_tensor_destroy(handle);
        return values;
    }
    static std::uint64_t doubles(const double* data, std::size_t count) {
        const std::uint64_t shape[1]{count};
        const auto id = nodus_tensor_create(NODUS_DTYPE_F64,1,shape);
        if (id && nodus_tensor_write(id,0,data,std::int64_t(count*sizeof(double))) != std::int64_t(count*sizeof(double))) {
            nodus_tensor_destroy(id);
            return 0;
        }
        return id;
    }
    // MapMonitor::pixel: the nearest level by height, then the level's scale and offset.
    Point pixel(const std::array<double,3>& feet) const {
        if (s_.levels.empty()) return {};
        const auto level = std::min_element(s_.levels.begin(),s_.levels.end(),[&](const auto& a, const auto& b) {
            return std::abs(a.height-feet[1]) < std::abs(b.height-feet[1]);
        });
        return {feet[0]*level->scale+level->x,feet[2]*level->scale+level->y};
    }
    // MapMonitor::view: the crop (pixels) and the inset (fractions) for the settings and the selected player.
    void view(const Display& settings, const std::optional<std::array<double,3>>& selected, double crop[4], double inset[2]) const {
        std::array<double,4> bounds{0.,0.,double(s_.width),double(s_.height)};
        int floor = settings.floor;
        if (settings.follow && selected && !s_.levels.empty()) {
            const auto closest = std::min_element(s_.levels.begin(),s_.levels.end(),[&](const auto& a, const auto& b) {
                return std::abs(a.height-(*selected)[1]) < std::abs(b.height-(*selected)[1]);
            });
            floor = int(closest-s_.levels.begin());
        }
        if (floor >= 0 && std::size_t(floor) < s_.levels.size() && s_.levels[std::size_t(floor)].tile[2] > 0)
            bounds = s_.levels[std::size_t(floor)].tile;
        Point aim{bounds[0]+bounds[2]/2,bounds[1]+bounds[3]/2};
        const double zoom = std::exp2(settings.zoom*.5);
        const bool follow = settings.follow && selected.has_value();
        if (follow) aim = pixel(*selected);
        double span_x = bounds[2]/zoom, span_y = bounds[3]/zoom;
        if (follow) {
            span_x *= .47;
            span_y = std::min(span_y*.47,span_x*s_.height/s_.width);
        } else {
            aim[0] += settings.pan_x*span_x/8;
            aim[1] += settings.pan_y*span_y/8;
        }
        const double x = std::clamp(aim[0]-span_x/2,bounds[0],bounds[0]+(bounds[2]-span_x));
        const double y = std::clamp(aim[1]-span_y/2,bounds[1],bounds[1]+(bounds[3]-span_y));
        const double aspect = (span_x/span_y)/(double(s_.width)/s_.height);
        crop[0] = x; crop[1] = y; crop[2] = span_x; crop[3] = span_y;
        inset[0] = std::min(1.,aspect); inset[1] = std::min(1.,1./aspect);
    }
    // MapMonitor::markers: each person's marker, moved out in rings when another is within 17 pixels.
    std::vector<Point> markers(const std::vector<std::array<double,3>>& feet) const {
        std::vector<Point> points;
        for (const auto& position : feet) {
            const auto origin = pixel(position);
            const auto free = [&](const Point& point) {
                return std::none_of(points.begin(),points.end(),[&](const Point& peer) {
                    return std::hypot(point[0]-peer[0],point[1]-peer[1]) < 17.;
                });
            };
            Point marker = origin;
            for (int ring = 1; !free(marker) && ring <= 6; ++ring)
                for (int i = 0; i < 8; ++i) {
                    const double phi = i*std::numbers::pi/4;
                    const Point candidate{origin[0]+18*ring*std::cos(phi),origin[1]+18*ring*std::sin(phi)};
                    if (free(candidate)) { marker = candidate; break; }
                }
            points.push_back(marker);
        }
        return points;
    }
    void replace(int pin, std::uint64_t handle) {
        if (pending_[std::size_t(pin)]) nodus_tensor_destroy(pending_[std::size_t(pin)]);
        pending_[std::size_t(pin)] = handle;
    }
    void draw() {
        namespace m = map_state;
        if (state_.size() < std::size_t(m::header)) return;
        const auto capacity = std::size_t(state_[m::capacity]), bytes = std::size_t(state_[m::identity_bytes]);
        const auto count = std::min(std::size_t(std::max(0.,state_[m::count])),capacity);
        const auto stride = std::size_t(m::slot_values)+bytes;
        if (!capacity || !bytes || state_.size() < std::size_t(m::header)+capacity*stride) return;
        const Display display{int(state_[m::floor]),int(state_[m::zoom]),int(state_[m::pan_x]),int(state_[m::pan_y]),state_[m::follow] != 0.};
        const auto selected_slot = std::int64_t(state_[m::selected]);
        struct Actor { std::string name, room; std::array<double,3> feet{}; std::int64_t flags{}; bool selected{}; };
        std::vector<Actor> actors;
        std::optional<std::array<double,3>> focus, local_feet;
        for (std::size_t slot = 0; slot < count; ++slot) {
            const double* at = state_.data()+std::size_t(m::header)+slot*stride;
            Actor actor;
            actor.flags = std::int64_t(at[0]);
            const auto room = std::int64_t(at[1]);
            actor.room = room >= 0 && std::size_t(room) < s_.places.size() ? s_.places[std::size_t(room)] : std::string{};
            actor.feet = {at[2],at[3],at[4]};
            for (std::size_t k = 0; k < bytes && at[5+k] != 0.; ++k) actor.name.push_back(char(int(at[5+k])));
            actor.selected = std::int64_t(slot) == selected_slot;
            if (std::int64_t(slot) == s_.local) local_feet = actor.feet;
            if (actor.flags & map_console::banned) continue;
            if (actor.selected) focus = actor.feet;
            actors.push_back(std::move(actor));
        }
        // The seek knob turns seek x 15 degrees about the monitor's normal (the old resolved_poses' monitor knob).
        if (s_.knob_pose > 0 && (std::int64_t(state_[m::seek]) != knob_seek_ || knob_first_)) {
            knob_first_ = false;
            knob_seek_ = std::int64_t(state_[m::seek]);
            replace(4,pose_changes_tensor({PoseChange{std::uint32_t(s_.knob_pose),pose_replace,
                pose_rigid(s_.knob_normal,double(knob_seek_)*std::numbers::pi/12,s_.knob_center,s_.knob_center)}}));
        }
        // The shader's uniforms and the map player's pixel, when they changed.
        double crop[4]{}, inset[2]{};
        view(display,focus,crop,inset);
        const double uniforms[6]{crop[0]/s_.width,crop[1]/s_.height,crop[2]/s_.width,crop[3]/s_.height,inset[0],inset[1]};
        if (!std::equal(std::begin(uniforms),std::end(uniforms),view_.begin()) || first_view_) {
            std::copy(std::begin(uniforms),std::end(uniforms),view_.begin());
            replace(2,doubles(uniforms,6));
        }
        const auto player = local_feet ? pixel(*local_feet) : Point{};
        if (player != player_ || first_view_) {
            player_ = player;
            replace(3,doubles(player.data(),2));
        }
        first_view_ = false;
        if (!s_.roster_width) return;
        std::vector<std::array<double,3>> feet;
        for (const auto& a : actors) feet.push_back(a.feet);
        const auto marks = markers(feet);
        std::vector<Person> people;
        for (std::size_t i = 0; i < actors.size(); ++i) {
            const auto actual = pixel(actors[i].feet);
            people.push_back({actors[i].name,actors[i].room,int(std::lround(marks[i][0])),int(std::lround(marks[i][1])),
                              int(std::lround(actual[0])),int(std::lround(actual[1])),actors[i].flags,actors[i].selected});
        }
        if (people == people_ && display == shown_) return;
        people_ = people;
        shown_ = display;
        draw_overlay(people);
        draw_roster(people,display);
    }
    void draw_overlay(const std::vector<Person>& people) {
        constexpr PixelColor palette[]{{66,218,255,255},{255,181,80,255},{122,229,146,255},{213,167,255,255},{255,129,159,255},{236,227,125,255}};
        PixelCanvas canvas(s_.width,s_.height);
        struct Box { float x, y, w, h; };
        std::vector<Box> used;
        const auto overlap = [](const Box& a, const Box& b) { return a.x < b.x+b.w && b.x < a.x+a.w && a.y < b.y+b.h && b.y < a.y+a.h; };
        for (const auto& p : people) used.push_back({float(p.x-8),float(p.y-8),17,17});
        for (std::size_t i = 0; i < people.size(); ++i) {
            const auto& actor = people[i];
            const auto pigment = palette[i%std::size(palette)];
            const float x = float(actor.x), y = float(actor.y), width = PixelCanvas::text_width(actor.name)*2.f+12.f;
            canvas.line(float(actor.actual_x),float(actor.actual_y),x,y,pigment);
            canvas.disc(x,y,actor.selected ? 9 : 7,{10,25,42,255});
            canvas.disc(x,y,6,pigment);
            const float limit = std::max(0.f,float(s_.width)-width);
            Box label{std::clamp(x+12,0.f,limit),std::max(0.f,y-13),width,24};
            for (int row = 0; row < 8; ++row) {
                const float offset = (row%2 == 0 ? 1.f : -1.f)*float(row/2)*26.f;
                const float yy = std::clamp(y-13+offset,0.f,float(s_.height)-24);
                const Box left{std::clamp(x-width-12,0.f,limit),yy,width,24};
                label.y = yy;
                const auto free = [&](const Box& candidate) {
                    return std::none_of(used.begin(),used.end(),[&](const Box& other) { return overlap(candidate,other); });
                };
                if (free(label)) break;
                if (free(left)) { label = left; break; }
            }
            used.push_back(label);
            canvas.box(label.x,label.y,label.w,label.h,{13,31,51,255});
            canvas.text(label.x+6,label.y+5,actor.name,2.f,pigment);
        }
        replace(0,canvas.frame());
    }
    void draw_roster(const std::vector<Person>& people, const Display& display) {
        constexpr PixelColor palette[]{{66,218,255,255},{255,181,80,255},{122,229,146,255},{213,167,255,255},{255,129,159,255},{236,227,125,255}};
        constexpr PixelColor white{229,244,255,255};
        PixelCanvas canvas(s_.roster_width,s_.roster_height);
        canvas.clear({22,43,58,255});
        canvas.box(0,0,480,36,{36,77,94,255});
        canvas.text(12,10,"HOUSE OCCUPANTS  "+std::to_string(people.size()),2.f,white);
        const auto selected = std::find_if(people.begin(),people.end(),[](const auto& actor) { return actor.selected; });
        const std::size_t index = std::size_t(selected-people.begin());
        constexpr std::size_t visible = 7;
        const std::size_t offset = people.size() <= visible ? 0 : std::min(index > 3 ? index-3 : 0,people.size()-visible);
        for (std::size_t i = offset; i < std::min(people.size(),offset+visible); ++i) {
            const auto& actor = people[i];
            const float y = 44+26.f*float(i-offset);
            if (actor.selected) canvas.box(6,y-3,468,25,{31,107,125,255});
            canvas.disc(20,y+9,5,palette[i%std::size(palette)]);
            const auto name = actor.name.size() > 16 ? actor.name.substr(0,13)+"..." : actor.name;
            canvas.text(36,y+2,name,2.f,white);
            std::string status;
            if (actor.flags & map_console::unconscious) status = "UNCONSCIOUS";
            else if (actor.flags & map_console::frozen) status = "FROZEN";
            if (actor.flags & map_console::muted) status += status.empty() ? "MUTED" : " + MUTED";
            if (status.empty()) status = actor.room;
            canvas.text(306,y+5,status.substr(0,20),1.f,{180,223,230,255});
        }
        const std::string label = display.follow ? "FOLLOW" : display.floor < 0 ? "ALL FLOORS" : "LEVEL "+std::to_string(display.floor+1);
        canvas.text(12,245,label+"   ZOOM "+std::to_string(display.zoom+1),1.5f,white);
        replace(1,canvas.frame());
    }

    MapConsoleSettings s_;
    std::vector<double> state_;
    std::vector<Person> people_;
    Display shown_{-2};
    std::array<double,6> view_{};
    Point player_{-1.,-1.};
    std::array<std::uint64_t,5> pending_{};   // overlay, roster, view, player, knob: waiting for their wires
    bool first_{true}, first_view_{true}, knob_first_{true};
    std::int64_t knob_seek_{};
};
} // namespace
ITool* make_map_console_display() { return new MapConsoleDisplay; }
} // namespace studio::machines

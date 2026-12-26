#pragma once
// The creature view's card: it looks through the eyes of a living thing on the map, or back at its face. A menu picks one; with
// nobody walking about it goes from one to another by chance, each for a time that is chance too.
//
// A living thing is anything whose body the walker poses (WalkEdit::pose): the walker's own cable carries every body's place, so
// the card needs no cable to the creature itself. Its settings say where the eyes are in the body as it was modelled.

#include "common/tensors/abstraction/tensor_abi.h"
#include "row_settings.h"
#include "tool_api.h"
#include "video_switch.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <vector>

namespace studio::machines {

struct LivingThing {
    std::string name;
    std::int32_t kind{};                     // which button of the menu finds it
    std::int32_t pose{};                     // the body's place among the walker's poses
    std::array<double,3> eye{}, forward{};   // in the modelled scene, before its pose
    double face_distance{};                  // how far off its face is looked at
};

// What the menu's cable carries: one of these, kind+k for the next living thing of the k-th kind, or choose+k for the k-th thing.
enum class CreatureMenu : std::int64_t { automatic = 0, eyes = 1, face = 2, next = 3, kind = 10, choose = 100 };
inline constexpr double creature_gone_y = 0.;   // a body whose eyes are under the ground is not alive now: a hen keeled over, or a small one put away

// One line of the "faces" tensor (f64 [living things, count]).
enum class FaceReading : int { chosen, eye_x, eye_y, eye_z, look_x, look_y, look_z, nod, speed, turning, rise, facing_view, count };

struct CreatureEyesSettings {
    double idle_s{}, stay_least_s{}, stay_most_s{};
    std::int32_t head{}, screen{};           // which head of the Player Camera its view is; which feed shows that head
    std::vector<LivingThing> living;

    bool valid() const {
        return !living.empty() && idle_s > 0. && stay_least_s > 0. && stay_most_s >= stay_least_s && head >= 0 && screen > 0 &&
            std::ranges::all_of(living,[](const auto& a) {
                const auto& f = a.forward;
                return a.kind >= 0 && a.pose > 0 && a.face_distance > 0. && std::abs(f[0]*f[0]+f[1]*f[1]+f[2]*f[2]-1.) < 1e-6;
            });
    }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w,house::magic("HCEY"),1)) return false;
        w(idle_s)(stay_least_s)(stay_most_s)(head)(screen)(std::uint64_t(living.size()));
        for (const auto& a : living) w(a.name)(a.kind)(a.pose)(a.eye)(a.forward)(a.face_distance);
        return w.ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint64_t n{};
        if (!house::open_settings(r,house::magic("HCEY"),1) ||
            !r(idle_s)(stay_least_s)(stay_most_s)(head)(screen)(n).ok || n > 4096) return false;
        living.resize(std::size_t(n));
        for (auto& a : living) r(a.name)(a.kind)(a.pose)(a.eye)(a.forward)(a.face_distance);
        return r.ok && valid();
    }
};

// Pins: 0 walker in (eye, heading, then 16 numbers a body), 1 menu in (CreatureMenu), 2 screens in (VideoSwitchStatus),
// 3 eyes out (a Player Camera head: eye, direction, index), 4 shell selector out (steps), 5 faces out (FaceReading).
class CreatureEyes final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "creature_eyes"; }
    const char* name_cstr() const noexcept override { return "Creature view"; }
    void initialize(const ToolInitContext&) override { chance_.seed(std::random_device{}()); }
    void shutdown() override {}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        if (!s_.deserialize(in)) return false;
        before_.assign(s_.living.size(),{});
        chosen_ = 0;
        return true;
    }
    int32_t row_port_count() const override { return 6; }
    ToolRowPort row_port(int32_t pin) const override {
        switch (pin) {
        case 0: return {ToolPortKind::Argument,0.f,.2f,"walker",8};
        case 1: return {ToolPortKind::Argument,0.f,.5f,"menu",sizeof(std::int64_t)};
        case 2: return {ToolPortKind::Argument,0.f,.8f,"screens",sizeof(VideoSwitchStatus)};
        case 3: return {ToolPortKind::Return,1.f,.2f,"eyes",8};
        case 4: return {ToolPortKind::Return,1.f,.5f,"shell selector",sizeof(std::int64_t)};
        default: return {ToolPortKind::Return,1.f,.8f,"faces",8};
        }
    }

    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports || s_.living.empty()) return;
        const auto& ports = *context.row_ports;
        const double dt = std::isfinite(context.dt) && context.dt > 0. ? context.dt : 0.;
        std::size_t size{};
        still_s_ += dt;
        clock_s_ += dt;
        for (std::int64_t press{}; ports.consume(ports.host,1,&press,sizeof(press),&size);)
            if (size == sizeof(press)) pressed(press);
        for (VideoSwitchStatus now{}; ports.consume(ports.host,2,&now,sizeof(now),&size);)
            if (size == sizeof(now)) { shown_ = now.selection[0]; stepping_ = false; }
        bool moved = false;
        for (std::uint64_t packet{}; ports.consume(ports.host,0,&packet,sizeof(packet),&size);) {
            if (size == sizeof(packet)) moved = read(packet) || moved;
            if (packet) nodus_tensor_destroy(packet);
        }
        // Somebody walking about sees through their own eyes; a creature they chose stays theirs until they step away.
        if (stepped_) { stepped_ = false; looking_ = false; still_s_ = 0.; }
        if (still_s_ >= s_.idle_s && !looking_) { looking_ = true; left_s_ = 0.; }
        if (looking_ && by_chance_ && (left_s_ -= dt) <= 0.) {
            // A kind by chance, then one of it, so forty small lives do not hide the hens.
            std::vector<std::vector<std::size_t>> kinds;
            for (std::size_t i = 0; i < s_.living.size(); ++i) {
                if (i == chosen_ || !alive(i)) continue;
                kinds.resize(std::max(kinds.size(),std::size_t(s_.living[i].kind)+1));
                kinds[s_.living[i].kind].push_back(i);
            }
            std::erase_if(kinds,[](const auto& k) { return k.empty(); });
            const auto draw = [&](std::size_t n) { return std::uniform_int_distribution<std::size_t>(0,n-1)(chance_); };
            if (!kinds.empty()) { const auto& kind = kinds[draw(kinds.size())]; chosen_ = kind[draw(kind.size())]; }
            left_s_ = std::uniform_real_distribution<double>(s_.stay_least_s,s_.stay_most_s)(chance_);
        }
        if (!seen_) return;
        if (!alive(chosen_)) choose_next(-1);   // it died while it was looked through
        // Every body's face, read from its pose.
        const auto n = s_.living.size();
        constexpr auto columns = std::size_t(FaceReading::count);
        if (moved) {
            faces_.assign(n*columns,0.);
            for (std::size_t i = 0; i < n; ++i) {
                const auto face = face_of(i);
                auto* line = faces_.data()+i*columns;
                const auto set = [&](FaceReading what,double value) { line[int(what)] = value; };
                const auto& [eye,look] = face;
                // A body is posed less often than the walker speaks: its rates stand from one of its poses to the next.
                auto& was = before_[i];
                const double apart = clock_s_-was.at;
                if (!was.known || (eye == was.face.eye && look == was.face.look ? apart > .3 : apart > 0.)) {
                    const auto& [e,l] = was.face;
                    if (was.known) was.rates = {std::hypot(eye[0]-e[0],eye[2]-e[2])/apart,
                        std::remainder(std::atan2(look[0],look[2])-std::atan2(l[0],l[2]),2*3.141592653589793)/apart,(eye[1]-e[1])/apart};
                    was.face = face;
                    was.at = clock_s_;
                    was.known = true;
                }
                for (int k = 0; k < 3; ++k) line[int(FaceReading::speed)+k] = was.rates[k];
                for (int k = 0; k < 3; ++k) { line[int(FaceReading::eye_x)+k] = eye[k]; line[int(FaceReading::look_x)+k] = look[k]; }
                set(FaceReading::nod,-std::asin(std::clamp(look[1],-1.,1.)));
            }
            fresh_ = true;
        }
        for (std::size_t i = 0; i < n && !faces_.empty(); ++i) {
            faces_[i*columns] = i == chosen_ ? 1. : 0.;
            faces_[i*columns+std::size_t(FaceReading::facing_view)] = i == chosen_ && facing_ ? 1. : 0.;
        }
        const auto [eye,look] = face_of(chosen_);
        std::array<double,7> head{eye[0],eye[1],eye[2],look[0],look[1],look[2],double(s_.head)};
        if (facing_) {
            const double away = s_.living[chosen_].face_distance;
            for (int k = 0; k < 3; ++k) { head[k] = eye[k]+away*look[k]; head[3+k] = -look[k]; }
        }
        // The camera takes no straight up or down look (it has no way up then).
        if (std::abs(head[4]) > .998) return;
        if (head != head_sent_ && publish(ports,3,head)) head_sent_ = head;
        if (fresh_ && (!ports.connected || ports.connected(ports.host,5)) && publish(ports,5,faces_,n)) fresh_ = false;
        // The screen follows: the head's feed while a creature is looked through, the player's own otherwise.
        const std::int64_t want = looking_ ? s_.screen : 0;
        if (shown_ && !stepping_ && *shown_ != want && (looking_ || *shown_ == s_.screen) && ports.can_publish(ports.host,4,1)) {
            const std::int64_t steps = want-*shown_;
            if (ports.publish(ports.host,4,&steps,sizeof(steps))) stepping_ = true;
        }
    }

private:
    using Vec = std::array<double,3>;
    struct Face { Vec eye, look; };
    struct Before { Face face{}; Vec rates{}; double at{}; bool known{}; };

    bool alive(std::size_t i) const { return seen_ && face_of(i).eye[1] > creature_gone_y; }
    // The next living thing after the chosen one, of one kind or (-1) of any.
    void choose_next(std::int32_t kind) {
        for (std::size_t n = 1; n <= s_.living.size(); ++n) {
            const auto i = (chosen_+n)%s_.living.size();
            if ((kind < 0 || s_.living[i].kind == kind) && alive(i)) { chosen_ = i; return; }
        }
    }
    void pressed(std::int64_t press) {
        const auto first = std::int64_t(CreatureMenu::choose);
        if (press >= first && press-first < std::int64_t(s_.living.size())) { chosen_ = std::size_t(press-first); by_chance_ = false; }
        else if (press == std::int64_t(CreatureMenu::automatic)) { by_chance_ = true; left_s_ = 0.; }
        else if (press == std::int64_t(CreatureMenu::eyes)) facing_ = false;
        else if (press == std::int64_t(CreatureMenu::face)) facing_ = true;
        else if (press == std::int64_t(CreatureMenu::next)) { choose_next(-1); by_chance_ = false; }
        else if (press >= std::int64_t(CreatureMenu::kind) && press < first) { choose_next(std::int32_t(press-std::int64_t(CreatureMenu::kind))); by_chance_ = false; }
        else return;
        looking_ = true;
    }
    // One packet of the walker's: true when it holds every body named here.
    bool read(std::uint64_t packet) {
        NodusTensorDesc d{};
        if (nodus_tensor_describe(packet,&d) != NODUS_OK || d.dtype != NODUS_DTYPE_F64 || d.rank != 1 || d.shape[0] < 6 ||
            (d.shape[0]-6)%16) return false;
        signal_.resize(std::size_t(d.shape[0]));
        const auto bytes = std::int64_t(signal_.size()*sizeof(double));
        if (nodus_tensor_read(packet,0,signal_.data(),bytes) != bytes) return false;
        const Vec eye{signal_[0],signal_[1],signal_[2]}, heading{signal_[3],signal_[4],signal_[5]};
        if (!stood_) stood_ = Face{eye,heading};
        if (std::hypot(eye[0]-stood_->eye[0],eye[2]-stood_->eye[2]) > .02) { stepped_ = true; stood_ = Face{eye,heading}; }
        const auto bodies = std::int32_t((signal_.size()-6)/16);
        seen_ = std::ranges::all_of(s_.living,[&](const auto& a) { return a.pose < bodies; });
        return seen_;
    }
    Face face_of(std::size_t i) const {
        const auto& a = s_.living[i];
        const double* m = signal_.data()+6+16*std::size_t(a.pose);
        Face f{};
        double length = 0.;
        for (int k = 0; k < 3; ++k) {
            f.eye[k] = m[k]*a.eye[0]+m[4+k]*a.eye[1]+m[8+k]*a.eye[2]+m[12+k];
            f.look[k] = m[k]*a.forward[0]+m[4+k]*a.forward[1]+m[8+k]*a.forward[2];
            length += f.look[k]*f.look[k];
        }
        length = std::sqrt(length);
        for (auto& x : f.look) x = length > 0. ? x/length : 0.;
        return f;
    }
    static bool publish(const ToolRowPortAccess& ports,int pin,std::span<const double> values,std::size_t lines = 0) {
        if (!ports.can_publish(ports.host,pin,1)) return false;
        const std::uint64_t shape[]{lines ? lines : values.size(),lines ? values.size()/lines : 1};
        auto packet = nodus_tensor_create(NODUS_DTYPE_F64,lines ? 2 : 1,shape);
        if (!packet) return false;
        const auto bytes = std::int64_t(values.size_bytes());
        if (nodus_tensor_write(packet,0,values.data(),bytes) == bytes && ports.publish(ports.host,pin,&packet,sizeof(packet))) return true;
        nodus_tensor_destroy(packet);
        return false;
    }

    CreatureEyesSettings s_;
    std::mt19937_64 chance_;
    std::vector<double> signal_, faces_;
    std::vector<Before> before_;
    std::array<double,7> head_sent_{};
    std::optional<Face> stood_;
    std::optional<std::int64_t> shown_;
    std::size_t chosen_{};
    double still_s_{}, left_s_{}, clock_s_{};
    bool by_chance_{true}, facing_{}, looking_{}, stepped_{}, seen_{}, fresh_{}, stepping_{};
};

}  // namespace studio::machines

// The head's graph view: F9 puts the running house's own graph on the head's display in place of the camera, and takes
// it away. It sits between the shell's ports and the house's: closed, everything passes straight through; open, the
// keys and mouse are this view's and the house is told that no key is held.
//
// What it shows and changes goes through the root canvas's hook port (canvas_hook.h) as records on this row's own
// request and answer wires: MeterEdges while it is open (the lease ends by itself when it is not), a TimingSnapshot with
// readings as often as the viewer chose, and SetGraphPolicy (graph_policy.h) for the present settings, a change on trial, keep and
// undo. One request is out at a time.
#include "graph_view_scene.h"
#include "graph_policy.h"
#include "nodus_shell_contract.h"
#include "row_settings.h"
#include "tool_api.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <set>

namespace studio::graph_view {
namespace {
namespace hook = nodus::canvas_hook;
namespace policy = nodus::graph_policy;
using Clock = std::chrono::steady_clock;

constexpr int key_f9 = 66, key_backspace = 42, key_right = 79, key_left = 80, key_down = 81, key_up = 82, key_shift = 225;
constexpr const char* window_name = "live page";   // the page's lease and this one are one lease (tools/house_graph.py)
constexpr int lease_ticks = 900, trial_ticks = 900;
constexpr float eye = 3.4f;                        // the shader's

std::string number(double v, const char* form) { char b[64]; std::snprintf(b, sizeof b, form, v); return b; }
std::string metric(double n) {
    if (n >= 1e9) return number(n / 1e9, "%.1fG");
    if (n >= 1e6) return number(n / 1e6, "%.1fM");
    if (n >= 1e3) return number(n / 1e3, "%.1fk");
    return number(n, n >= 100 || n == std::floor(n) ? "%.0f" : "%.1f");
}
std::string tail(const std::string& name, std::size_t most) { return name.substr(name.rfind('/') + 1).substr(0, most); }

struct Stop { float at, r, g, b; };
constexpr Stop traffic[]{{0, 92, 60, 170}, {.3f, 60, 110, 245}, {.6f, 30, 195, 225}, {.82f, 110, 235, 150}, {1, 255, 245, 140}};
constexpr Stop changed[]{{0, 60, 150, 255}, {.5f, 96, 96, 96}, {1, 255, 170, 50}};
template<std::size_t N> Color mix(float x, const Stop (&s)[N]) {
    x = std::clamp(x, 0.f, 1.f);
    for (std::size_t i = 1; i < N; ++i)
        if (x <= s[i].at) {
            const float f = (x - s[i - 1].at) / (s[i].at - s[i - 1].at);
            const auto part = [&](float a, float b) { return (a + (b - a) * f) / 255.f; };
            return {part(s[i - 1].r, s[i].r), part(s[i - 1].g, s[i].g), part(s[i - 1].b, s[i].b), 1.f};
        }
    return {s[N - 1].r / 255.f, s[N - 1].g / 255.f, s[N - 1].b / 255.f, 1.f};
}

class GraphView final : public ITool {
public:
    enum Pin { in_input, in_info, in_wheel, in_picture, in_pointer, in_answer, out_input, out_info, out_wheel, out_picture, out_pointer, out_request, pins };
    ~GraphView() override { if (waiting_) nodus_tensor_destroy(waiting_); }
    const char* id_cstr() const noexcept override { return "graph_view"; }
    const char* name_cstr() const noexcept override { return "Graph view"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return pins; }
    ToolRowPort row_port(int32_t pin) const override {
        static constexpr const char* names[pins]{"input", "display info", "wheel", "picture", "pointer", "house answer",
                                                 "input to house", "info to house", "wheel to house", "picture out", "pointer out", "house request"};
        static constexpr int sizes[out_input]{sizeof(NodusShellInputV2), sizeof(NodusShellDisplayInfo), 8, 8, sizeof(NodusShellPointer), 8};
        if (pin < 0 || pin >= pins) return {};
        const bool out = pin >= out_input;
        return {out ? ToolPortKind::Return : ToolPortKind::Argument, out ? 1.f : 0.f, .1f + .15f * float(pin % out_input), names[pin], std::uint32_t(sizes[pin % out_input])};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        port_ = context.row_ports;
        // What passes through waits in its own queue while the other side is full.
        NodusShellDisplayInfo info{};
        while (can(out_info) && take(in_info, info)) {
            if (int(info.width) != width_ || int(info.height) != height_) { width_ = int(info.width); height_ = int(info.height); }
            put(out_info, info);
        }
        NodusShellInputV2 input{};
        while (can(out_input) && take(in_input, input)) {
            if (held(input, key_f9) && !held(before_, key_f9)) set_open(!open_);
            else if (open_) hand(input);
            before_ = input;
            put(out_input, open_ ? NodusShellInputV2{} : input);
        }
        double turned = 0;
        while ((open_ || can(out_wheel)) && take(in_wheel, turned)) { if (open_) wheel(turned); else put(out_wheel, turned); }
        NodusShellPointer dot{};
        while (can(out_pointer) && take(in_pointer, dot)) put(out_pointer, open_ ? NodusShellPointer{} : dot);
        std::uint64_t handle = 0;
        while (take(in_answer, handle)) { answer(bytes_of(handle)); if (handle) nodus_tensor_destroy(handle); }
        while ((open_ || can(out_picture)) && take(in_picture, handle)) { if (open_) nodus_tensor_destroy(handle); else put(out_picture, handle); }
        if (!open_) return;
        ask();
        if (can(out_picture)) picture();
    }

private:
    // ---- wires -------------------------------------------------------------------------------------------------------
    const ToolRowPortAccess* port_{};
    template<class T> bool take(int pin, T& v) { std::size_t n = 0; return port_->consume(port_->host, pin, &v, sizeof(v), &n) && n == sizeof(v); }
    template<class T> bool put(int pin, const T& v) { return port_->publish(port_->host, pin, &v, sizeof(v)) != 0; }
    bool can(int pin) const { return port_->can_publish(port_->host, pin, 1) != 0; }
    static bool held(const NodusShellInputV2& i, int code) { return ((i.devices.keys[code >> 6] >> (code & 63)) & 1u) != 0; }
    static std::vector<std::uint8_t> bytes_of(std::uint64_t handle) {
        NodusTensorDesc d{};
        std::vector<std::uint8_t> b;
        if (!handle || nodus_tensor_describe(handle, &d) != NODUS_OK || d.dtype != NODUS_DTYPE_U8 || d.rank != 1) return b;
        b.resize(std::size_t(d.shape[0]));
        if (nodus_tensor_read(handle, 0, b.data(), b.size()) != std::int64_t(b.size())) b.clear();
        return b;
    }

    // ---- the house ---------------------------------------------------------------------------------------------------
    enum class Kind { meter, sample, peer, settings, built, apply, keep, undo };
    std::deque<std::pair<Kind, policy::Policy>> orders_;   // the viewer's, before the regular ones
    std::optional<Kind> out_;
    std::optional<Reading> gathering_;                     // a sample whose linked instances are still being asked for
    int next_{};
    std::uint64_t tag_{}, waiting_{};
    Clock::time_point sent_{}, metered_{}, sampled_{}, trial_end_{};
    static bool past(Clock::time_point t, double seconds) { return std::chrono::duration<double>(Clock::now() - t).count() >= seconds; }
    void order(Kind kind, policy::Policy change = {}) { orders_.emplace_back(kind, std::move(change)); }
    void ask() {
        // An answer lost with its connection is asked for again; a change is not: the settings are read back instead.
        if (out_ && past(sent_, 5.)) {
            if (int(*out_) >= int(Kind::apply)) { note_ = "The house did not answer"; order(Kind::settings); }
            out_.reset();
            metered_ = {};
        }
        if (trial_ && Clock::now() >= trial_end_) { trial_ = false; note_ = "Undone: nobody kept it"; order(Kind::settings); }
        if (waiting_) { if (put(out_request, waiting_)) waiting_ = 0; return; }
        if (out_) return;
        std::vector<std::uint8_t> bytes;
        Kind kind;
        tag_ = (tag_ + 1) & ~nodus::graph_peer::kLookLinkTopology;
        if (past(metered_, 5.)) {
            kind = Kind::meter;
            metered_ = Clock::now();
            bytes = hook::request(hook::Op::MeterEdges, tag_, -1, -1, lease_ticks, -1, window_name, nullptr, 0);
        } else if (gathering_) {
            kind = Kind::peer;
            tag_ |= nodus::graph_peer::kLookLinkTopology;
            bytes = hook::request(hook::Op::PeerGraph, tag_, -1, next_, -2, -1, "", nullptr, 0);
        } else if (!orders_.empty()) {
            auto next = std::move(orders_.front());
            orders_.pop_front();
            kind = next.first;
            auto& head = next.second.head;
            head.command = std::uint32_t(kind == Kind::settings ? policy::Command::current : kind == Kind::built ? policy::Command::built : kind == Kind::apply ? policy::Command::apply :
                                         kind == Kind::keep ? policy::Command::confirm : policy::Command::revert);
            head.topology = kind == Kind::settings || kind == Kind::built ? 0 : topology_;
            head.trial_ticks = kind == Kind::apply ? trial_ticks : 0;
            bytes = policy::request(tag_, next.second);
        } else if (past(sampled_, spacings[every_])) {
            kind = Kind::sample;
            sampled_ = Clock::now();
            tag_ |= nodus::graph_peer::kLookLinkTopology;
            bytes = hook::timing_request(tag_, true, true);
        } else return;
        const std::uint64_t shape[1]{bytes.size()};
        waiting_ = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
        if (!waiting_) return;
        nodus_tensor_write(waiting_, 0, bytes.data(), bytes.size());
        out_ = kind;
        sent_ = Clock::now();
        if (put(out_request, waiting_)) waiting_ = 0;
    }
    static const char* refusal(std::int32_t status) {
        switch (policy::Status(status)) {
            case policy::Status::stale: return "The graph has changed; look again";
            case policy::Status::out_of_range: return "Out of range";
            case policy::Status::conflict: return "Conflicts with another setting";
            case policy::Status::trial_open: return "Another change is on trial";
            case policy::Status::no_trial: return "Nothing is on trial any more";
            default: return "The house could not apply it";
        }
    }
    void answer(const std::vector<std::uint8_t>& b) {
        hook::Result result;
        if (b.size() < sizeof(result)) return;
        std::memcpy(&result, b.data(), sizeof(result));
        if (!out_ || result.tag != tag_) return;
        const Kind kind = *out_;
        out_.reset();
        if (kind == Kind::meter) return;
        if (kind == Kind::sample) {
            hook::TimingSnapshot s;
            if (!hook::decode_timing_snapshot(b.data(), b.size(), result, s) || s.edge_readings.size() != s.edges.size()) return;
            gathering_ = read(s);
            next_ = 0;
            return;
        }
        if (kind == Kind::peer) {   // one at a time until there are no more; a house that has none says so at once
            if (!gathering_) return;
            nodus::graph_peer::Peer peer;
            if (result.status == 1 && next_ < result.value && nodus::graph_peer::decode_peer(b.data(), b.size(), peer)) join(*gathering_, peer);
            if (result.status == 1 && ++next_ < result.value) return;
            auto now = std::move(*gathering_);
            gathering_.reset();
            connect_reported_links(now);
            // The samples an average may start from, about a fifteenth of its length apart: the newest one old enough is
            // the start, and until there is one, the average is over what there is. The page does the same.
            const double wide = widths[over_];
            if (!past_.empty() && (!past_.back().same_graph(now) || now.run <= past_.back().run || now.ticks < past_.back().ticks)) past_.clear();
            while (past_.size() > 1 && now.run - past_[1].run >= wide) past_.pop_front();
            if (!past_.empty()) {
                auto step = between(past_.front(), now);
                step.label = "Live";
                if (readings_.empty()) { readings_.push_back(std::move(step)); order(Kind::settings); }
                else readings_[0] = std::move(step);
                stale_ = true;
            }
            if (past_.size() > 1 && past_.back().run - past_[past_.size() - 2].run < wide / 15) past_.pop_back();
            past_.push_back(std::move(now));
            return;
        }
        policy::Receipt receipt;
        policy::Policy present;
        if (!policy::decode_answer(b.data(), b.size(), result, receipt, &present)) { note_ = "The house's answer made no sense"; return; }
        const bool done = receipt.status == std::int32_t(policy::Status::done);
        if (kind == Kind::settings) {
            if (done) { present_ = std::move(present); topology_ = receipt.topology; settle(); }
            return;
        }
        if (kind == Kind::built) {
            if (done) restore(present); else note_ = refusal(receipt.status);
            return;
        }
        if (kind == Kind::apply && done) {
            trial_ = true;
            trial_end_ = Clock::now() + std::chrono::milliseconds(trial_ticks * 1000 / 60);
            note_.clear();
        } else if (kind == Kind::apply) note_ = refusal(receipt.status);
        else { trial_ = false; note_ = !done ? refusal(receipt.status) : kind == Kind::keep ? "Kept" : "Undone"; }
        order(Kind::settings);
    }

    // ---- what is shown -----------------------------------------------------------------------------------------------
    enum View { edges_a, edges_b, change_b };
    bool open_{}, stale_{true}, trial_{}, hold_{};
    int width_{1280}, height_{720}, a_{}, b_{}, view_{edges_a}, sort_{}, scroll_{};
    static constexpr double spacings[]{2, 5, 10, 30, 60, 300}, widths[]{0, 10, 30, 60, 300, 900};
    int every_{}, over_{};                           // of those: seconds between readings, and an average's length
    std::deque<Reading> past_;                       // samples, oldest first
    std::optional<Reading> shaped_;                  // the graph the shape was made of
    std::vector<Reading> readings_;                  // the live one first, then those held
    std::unique_ptr<Shape> shape_;
    std::vector<Bud> buds_;                          // made again when the groups change; one that was there goes on
    std::string bud_key_;
    struct Shown {                                   // a bud as it is drawn now
        float shown{};
        Clock::time_point at{}, unit{}, flowed{}, changed[2]{};
        double moved[2]{};
        float rate[2]{}, phase[2]{};
    };
    std::map<std::string, Shown> bud_seen_;
    std::map<int, std::pair<std::size_t, V>> lifted_;   // a unit's tables: which bud, and where in it
    std::vector<float> lift_, rise_;                     // how far each bud's are up, and how much its stem has grown since
    V stood(std::size_t b) const { return b < rise_.size() ? buds_[b].over * (rise_[b] * buds_[b].base[3]) : V{}; }
    // Once a unit's bud stands its stem goes on growing, very slowly, till the ball stands up a little, in a minute.
    float bud_rise(const Bud& b) const {
        constexpr float most = .14f;
        if (b.lifted.empty()) return 0;
        const auto at = bud_seen_.find(b.key);
        if (at == bud_seen_.end()) return most;
        if (at->second.unit == Clock::time_point{}) return 0;
        const float u = std::clamp((std::chrono::duration<float>(Clock::now() - at->second.unit).count() - 2.5f) / 60, 0.f, 1.f);
        return most * u * u * (3 - 2 * u);
    }
    // What is asleep inside a unit's shell: 0 not, 2 already, 3 on its way in, 4 on its way out, by table; and since when.
    std::vector<char> deep_;
    std::set<std::string> asleep_;
    bool slept_before_{};
    Clock::time_point slept_{};
    float slept() const { const float u = std::clamp(std::chrono::duration<float>(Clock::now() - slept_).count() / 2.2f, 0.f, 1.f); return u * u * (3 - 2 * u); }
    std::array<float, 4> rest() const { const V c = shape_ ? shape_->balls[0].c : V{}; return {c[0], c[1], c[2], slept()}; }
    V placed(int t) const {                          // where a table is drawn now
        const auto& x = shape_->nodes[std::size_t(shape_->leaf[std::size_t(t)])];
        // A table of a unit goes up into its bud; one asleep in a shell is drawn in.
        if (const auto up = lifted_.find(t); up != lifted_.end() && up->second.first < lift_.size()) { const auto& [b, to] = up->second; return x.p + (to + stood(b) - x.p) * lift_[b]; }
        const int d = std::size_t(t) < deep_.size() ? deep_[std::size_t(t)] : 0;
        return d ? shape_->inward(x, d == 2 ? 1.f : d == 3 ? slept() : 1 - slept()) : x.p;
    }
    // How far a bud is drawn: as far as its kit has really got, a step there showing here as growth. A unit is whole, then
    // in two and a half seconds small.
    std::array<float, 2> bud_stage(const Bud& b) {
        const auto at = bud_seen_.find(b.key);
        if (at == bud_seen_.end()) return {b.want, b.unit && !b.shell ? 1.f : 0.f};
        auto& s = at->second;
        const auto now = Clock::now();
        const float dt = std::clamp(std::chrono::duration<float>(now - s.at).count(), 0.f, .25f);
        s.at = now;
        s.shown += std::clamp(b.want - s.shown, -dt * .4f, dt * .11f);
        if (b.unit && !b.shell && s.shown >= 1 && s.unit == Clock::time_point{}) s.unit = now;
        if (!b.unit || s.unit == Clock::time_point{}) return {s.shown, 0.f};
        const float u = std::clamp(std::chrono::duration<float>(now - s.unit).count() / 2.5f, 0.f, 1.f);
        return {s.shown, u * u * (3 - 2 * u)};
    }
    // What crosses a handed-over kit's roots runs along its bud, each way as fast as it really goes.
    std::array<float, 4> bud_flow(const Bud& b) {
        const auto at = bud_seen_.find(b.key);
        if (!b.handed || at == bud_seen_.end()) return {};
        auto& s = at->second;
        const auto now = Clock::now();
        const float dt = std::clamp(std::chrono::duration<float>(now - s.flowed).count(), 0.f, .1f);
        s.flowed = now;
        for (int i = 0; i < 2; ++i) {
            if (b.moved[i] != s.moved[i]) {
                const float since = std::chrono::duration<float>(now - s.changed[i]).count();
                if (s.changed[i] != Clock::time_point{} && since > 0 && b.moved[i] > s.moved[i]) s.rate[i] = float(b.moved[i] - s.moved[i]) / since;
                s.moved[i] = b.moved[i]; s.changed[i] = now;
            } else if (std::chrono::duration<float>(now - s.changed[i]).count() > 6) s.rate[i] = 0;
            if (s.rate[i] > 0) s.phase[i] = std::fmod(s.phase[i] + dt * std::min(2.4f, .3f + s.rate[i] * .03f), 1.f);
        }
        return {s.phase[0], s.phase[1], s.rate[0] > 0 ? 1.f : 0.f, s.rate[1] > 0 ? 1.f : 0.f};
    }
    bool bud_lit(const Bud& b) const {
        if (table_ >= 0) return b.unit_table == table_ || std::find(b.tables.begin(), b.tables.end(), table_) != b.tables.end();
        return path_ < 0 && find_.empty();
    }
    std::unique_ptr<Scene> scene_;
    std::string find_, note_, trial_text_;
    NodusShellInputV2 before_{};
    float mx_{640}, my_{360}, yaw_{}, pitch_{.62f}, zoom_{1}, px_{}, py_{};
    int table_{-1}, path_{-1};                       // what is looked at
    std::vector<Flow> flow_;                         // each path's, and each table's dot; `changed_` is when they began
    std::vector<std::array<float, 4>> dots_;
    Clock::time_point changed_{Clock::now()};
    std::uint64_t topology_{};
    policy::Policy present_;
    struct Hit { float x, y, w, h; std::function<void(int)> press; };
    std::vector<Hit> hits_;
    std::array<float, 9> turn_{};
    float cx_{}, cy_{}, radius_{}, list_x_{};

    const Reading* main() const { return readings_.empty() ? nullptr : &readings_[std::size_t(view_ == edges_a ? a_ : b_)]; }
    const Reading* peer() const {
        if (view_ != change_b || readings_.empty()) return nullptr;
        const auto& a = readings_[std::size_t(a_)];
        return a.same_graph(*main()) ? &a : nullptr;
    }
    bool live() const { return !readings_.empty() && main() == &readings_[0]; }

    void set_open(bool on) {
        open_ = on;
        orders_.clear();
        past_.clear();
        metered_ = sampled_ = {};
        if (on && hold_) order(Kind::settings);
    }
    void look(int table, int path, bool hold) {
        if (table == table_ && path == path_ && hold == hold_) return;
        if (table != table_ || path != path_) { inside_ = false; side_ = 2; }
        table_ = table; path_ = path; hold_ = hold; stale_ = true;
        if (hold) { note_.clear(); draft_.clear(); order(Kind::settings); }
    }
    void hand(const NodusShellInputV2& i) {
        const auto pressed = [&](int code) { return held(i, code) && !held(before_, code); };
        const float dx = float(i.devices.mouse_dx), dy = float(i.devices.mouse_dy);
        if (held(i, key_shift)) { yaw_ -= dx * .006f; pitch_ += dy * .006f; }
        else { mx_ = std::clamp(mx_ + dx, 0.f, float(std::max(1, width_) - 1)); my_ = std::clamp(my_ + dy, 0.f, float(std::max(1, height_) - 1)); }
        yaw_ += (held(i, key_right) ? .03f : 0.f) - (held(i, key_left) ? .03f : 0.f);
        pitch_ = std::clamp(pitch_ + (held(i, key_down) ? .03f : 0.f) - (held(i, key_up) ? .03f : 0.f), -3.1f, 3.1f);
        const auto was = find_;
        for (int k = 0; k < 26; ++k) if (pressed(4 + k)) find_ += char('a' + k);
        for (int k = 0; k < 10; ++k) if (pressed(30 + k)) find_ += "1234567890"[k];
        if (pressed(45)) find_ += held(i, key_shift) ? '_' : '-';
        if (pressed(55)) find_ += '.';
        if (pressed(56)) find_ += '/';
        if (pressed(key_backspace) && !find_.empty()) find_.pop_back();
        if (find_ != was) { scroll_ = 0; stale_ = true; }
        if (i.mouse_presses[0]) press(1);
        if (i.mouse_presses[2]) press(-1);
    }
    void press(int way) {
        for (auto it = hits_.rbegin(); it != hits_.rend(); ++it)
            if (mx_ >= it->x && my_ >= it->y && mx_ < it->x + it->w && my_ < it->y + it->h) { const auto act = it->press; act(way); return; }
        const auto [t, p] = pick();
        if (way < 0 || (t < 0 && p < 0)) look(-1, -1, false); else look(t, p, true);
    }
    void wheel(double y) {
        if (mx_ >= list_x_) { scroll_ = std::max(0, scroll_ - int(y * 3)); return; }
        const float next = std::clamp(zoom_ * std::exp(float(y) * .16f), .5f, 24.f), f = next / zoom_, ox = cx_ - px_, oy = cy_ - py_;
        px_ = mx_ - ox - (mx_ - ox - px_) * f;
        py_ = my_ - oy - (my_ - oy - py_) * f;
        zoom_ = next;
    }
    V seen(V q) const {
        const auto& m = turn_;
        const float x = m[0] * q[0] + m[3] * q[1] + m[6] * q[2], y = m[1] * q[0] + m[4] * q[1] + m[7] * q[2], z = m[2] * q[0] + m[5] * q[1] + m[8] * q[2];
        const float f = radius_ * eye / (eye - z);
        return {cx_ + x * f, cy_ + y * f, z};
    }
    std::pair<int, int> pick() const {
        std::pair<int, int> hit{-1, -1};
        if (!shape_ || !main() || mx_ >= list_x_) return hit;
        float best = 9;
        for (std::size_t t = 0; t < shape_->leaf.size(); ++t) {
            const V q = seen(placed(int(t)));
            if (const float d = std::hypot(q[0] - mx_, q[1] - my_) - q[2] * 2; d < best) { best = d; hit = {int(t), -1}; }
        }
        if (hit.first >= 0) return hit;
        best = 6;
        for (std::size_t i = 0; i < shape_->curves.size(); ++i) {
            if (hold_ && !in_focus(int(i))) continue;
            V a = seen(shape_->curves[i][0]);
            for (int s = 1; s <= steps; ++s) {
                const V b = seen(shape_->curves[i][std::size_t(s)]);
                const float vx = b[0] - a[0], vy = b[1] - a[1];
                const float u = std::clamp(((mx_ - a[0]) * vx + (my_ - a[1]) * vy) / std::max(1e-6f, vx * vx + vy * vy), 0.f, 1.f);
                if (const float d = std::hypot(a[0] + vx * u - mx_, a[1] + vy * u - my_); d < best) { best = d; hit = {-1, int(i)}; }
                a = b;
            }
        }
        return hit;
    }
    bool named_like(int t) const {
        auto n = main()->tables[std::size_t(t)].name;
        for (auto& c : n) if (c >= 'A' && c <= 'Z') c = char(c + 32);
        return n.find(find_) != std::string::npos;
    }
    bool found(const Path& p) const { return find_.empty() || named_like(p.a) || named_like(p.b); }
    bool in_focus(int i) const {
        const auto& p = main()->paths[std::size_t(i)];
        return path_ >= 0 ? path_ == i : table_ >= 0 ? p.a == table_ || p.b == table_ : found(p);
    }

    // ---- changing it -------------------------------------------------------------------------------------------------
    // A setting of the path held, or of a table: `part` 0 the path, else 1 + the place in ends_. For a table held, a
    // change goes to it alone or to every table inside it too, and to the paths that end at those (part 0), start there,
    // or both; part -1 chooses which.
    bool inside_{};
    int side_{2};
    static constexpr int leave = nodus::graph_policy::kLeave;
    std::vector<int> members() const {
        std::vector<int> of;
        const auto& g = readings_[0];
        if (path_ >= 0) { of = {g.paths[std::size_t(path_)].a}; if (const int b = g.paths[std::size_t(path_)].b; b != of[0]) of.push_back(b); return of; }
        std::set<int> within;   // canvases; one is always numbered after the canvas it is in
        for (int t = 0; t < int(g.tables.size()); ++t) {
            const auto& at = g.tables[std::size_t(t)];
            if (t != table_ && !within.count(at.canvas)) continue;
            of.push_back(t);
            if (inside_) within.insert(at.kids.begin(), at.kids.end());
        }
        return of;
    }
    std::vector<int> paths_of(const std::vector<int>& tables) const {
        const std::set<int> in(tables.begin(), tables.end());
        std::vector<int> of;
        for (int i = 0; i < int(readings_[0].paths.size()); ++i) {
            const auto& p = readings_[0].paths[std::size_t(i)];
            if ((side_ != 1 && in.count(p.b)) || (side_ != 0 && in.count(p.a))) of.push_back(i);
        }
        return of;
    }
    using Options = std::vector<std::pair<std::string, int>>;
    struct Setting { std::string name; Options options; int now{}, chosen{}, part{}, field{}; };
    std::vector<Setting> draft_;
    std::vector<int> ends_;
    static constexpr std::int32_t policy::Table::* table_fields[9]{&policy::Table::mode, &policy::Table::skip, &policy::Table::paused, &policy::Table::clock, &policy::Table::guard, &policy::Table::batch, &policy::Table::level, &policy::Table::budget, &policy::Table::workers};
    static constexpr std::int32_t policy::Path::* path_fields[5]{&policy::Path::keep, &policy::Path::on_change, &policy::Path::empty, &policy::Path::plugged, &policy::Path::length};
    static Options lengths() { Options o; for (int n : {1, 2, 4, 8, 16, 32, 64, 128, 256, 1024}) o.emplace_back(std::to_string(n), n); return o; }
    void offer(std::string name, Options options, int now, int part, int field) {
        if (std::none_of(options.begin(), options.end(), [&](const auto& o) { return o.second == now; })) options.emplace_back(std::to_string(now), now);
        draft_.push_back({std::move(name), std::move(options), now, now, part, field});
    }
    const policy::Table* setting(int t) const {
        const auto& at = readings_[0].tables[std::size_t(t)];
        for (const auto& x : present_.tables) if (x.canvas == at.canvas && x.module == at.module) return &x;
        return nullptr;
    }
    // The draft made afresh from the house's present settings.
    void settle() {
        draft_.clear();
        ends_.clear();
        if (!hold_ || readings_.empty()) return;
        const auto& g = readings_[0];
        if ((table_ >= 0 && table_ < int(g.tables.size()) && g.tables[std::size_t(table_)].inst) ||
            (path_ >= 0 && path_ < int(g.paths.size()) && g.paths[std::size_t(path_)].inst)) return;
        const Options runs{{"as the graph", -1}, {"Sequential", 0}, {"Pooled", 1}, {"Slip", 2}, {"Free", 3}};
        if (table_ >= 0 && table_ < int(g.tables.size())) {
            const auto* t = setting(table_);
            if (!t) return;
            ends_ = members();
            // Across several tables there is no one present setting, so each starts as "leave as is".
            const auto several = [&](Options o, int now) { if (inside_) o.insert(o.begin(), {"leave as is", leave}); return std::pair{std::move(o), inside_ ? leave : now}; };
            const auto each = [&](const char* name, Options o, int now, int field) { auto [options, value] = several(std::move(o), now); offer(name, std::move(options), value, 1, field); };
            if (!g.tables[std::size_t(table_)].kids.empty()) {
                inside_ = !inside_; const auto all = members().size(); inside_ = !inside_;
                offer("Change", {{"only this table", 0}, {"with all " + std::to_string((inside_ ? ends_.size() : all) - 1) + " inside", 1}}, inside_, -1, 0);
            }
            each("Run mode", runs, t->mode, 0);
            // Besides, the packets of its own cables, the ticks of the canvases it stands in, and of those beside it.
            Options clocks{{"as its ports allow", 0}, {"each tick of its canvas", 1}, {"every 10 ms", 10000}, {"every 100 ms", 100000}, {"every second", 1000000}};
            const auto last = [&](int table) { const auto& n = g.tables[std::size_t(table)].name; return n.substr(n.rfind('/') + 1).substr(0, 22); };
            if (!inside_) for (const auto& p : g.paths) if (!p.inst && !p.link && (p.a == table_ || p.b == table_)) clocks.emplace_back("each packet " + (p.b == table_ ? "from " + last(p.a) : "to " + last(p.b)) + " (" + metric(g.pps(p)) + "/s)", policy::follow_path(p.canvas, p.index));
            const int stands = g.tables[std::size_t(table_)].canvas;
            if (stands > 0) clocks.emplace_back("each tick of the house", policy::follow_tick(0));
            for (std::size_t h = 0; h < g.tables.size(); ++h) if (const auto& x = g.tables[h]; !x.inst && int(h) != table_ && (x.canvas == stands || x.canvas == 0))
                for (int k : x.kids) if (k != stands) clocks.emplace_back("each tick of " + last(int(h)), policy::follow_tick(k));
            if (policy::follows_tick(t->clock) || policy::follows_path(t->clock)) if (std::none_of(clocks.begin(), clocks.end(), [&](const auto& o) { return o.second == t->clock; })) {
                std::string name = policy::follows_path(t->clock) ? "each packet of a cable" : "each tick of a canvas";
                for (std::size_t h = 0; h < g.tables.size(); ++h) if (!g.tables[h].inst && policy::follows_tick(t->clock)) for (int k : g.tables[h].kids) if (k == policy::followed_canvas(t->clock)) name = "each tick of " + last(int(h));
                for (const auto& p : g.paths) if (!p.inst && policy::follows_path(t->clock) && p.canvas == policy::followed_canvas(t->clock) && p.index == policy::followed_index(t->clock)) name = "each packet " + last(p.a) + " to " + last(p.b);
                clocks.emplace_back(name, t->clock);
            }
            each("When Free", std::move(clocks), t->clock, 3);
            each("Runs", {{"every time", 0}, {"every 2nd time", 1}, {"every 4th time", 3}, {"every 8th time", 7}, {"every 60th time", 59}}, t->skip, 1);
            each("State", {{"running", 0}, {"paused", 1}}, t->paused, 2);
            each("Takes in one run", {{"as built", 0}, {"1", 1}, {"2", 2}, {"4", 4}, {"8", 8}, {"16", 16}, {"64", 64}, {"all that waits", 1 << 20}}, t->batch, 5);
            if (const auto& held = main()->tables[std::size_t(table_)]; !held.kids.empty() || held.rows.find("tensor.state.library") != std::string::npos) {   // what hands out jobs, or holds it
                each("Jobs stripped for speed", {{"not", 0}, {"one level", 1}, {"two levels", 2}, {"three levels", 3}}, t->level, 6);
                each("A job back within", {{"any time", 0}, {"2 ms", 2000}, {"4 ms", 4000}, {"8 ms", 8000}, {"16 ms", 16000}, {"33 ms", 33000}}, t->budget, 7);
            }
            if (!inside_ && !main()->tables[std::size_t(table_)].kids.empty())
                each("Threads that share its tick", {{"every processor", 0}, {"1", 1}, {"2", 2}, {"3", 3}, {"4", 4}, {"6", 6}, {"8", 8}, {"12", 12}, {"16", 16}}, t->workers, 8);
            each("If a row fails", {{"as it is", 0}, {"pause the table", 1}}, t->guard, 4);
            offer("Paths", {{"inputs", 0}, {"outputs", 1}, {"inputs and outputs", 2}}, side_, -1, 1);
            auto longer = lengths();
            longer.insert(longer.begin(), {"leave as is", leave});
            offer("  Queue length", std::move(longer), leave, 0, 4);
            offer("  Keep", {{"leave as is", leave}, {"all", 0}, {"latest 1", 1}, {"latest 2", 2}, {"latest 4", 4}}, leave, 0, 0);
            offer("  Send", {{"leave as is", leave}, {"every packet", 0}, {"only changes", 1}}, leave, 0, 1);
            offer("  When empty", {{"leave as is", leave}, {"as the table", 0}, {"zero", 1}, {"wait", 2}, {"skip", 4}, {"any", 5}}, leave, 0, 2);
        } else if (path_ >= 0 && path_ < int(g.paths.size())) {
            const auto& p = g.paths[std::size_t(path_)];
            for (const auto& x : present_.paths) {
                if (x.canvas != p.canvas || x.index != p.index) continue;
                if (p.r.slots) {
                    Options keep{{"all", 0}};
                    for (int n : {1, 2, 4, 8}) keep.emplace_back("latest " + std::to_string(n), n);
                    offer("Queue length", lengths(), x.length, 0, 4);
                    offer("Keeps", std::move(keep), x.keep, 0, 0);
                    offer("Sends", {{"every packet", 0}, {"only changes", 1}}, x.on_change, 0, 1);
                    offer("When empty", {{"as the table", 0}, {"zero", 1}, {"wait", 2}, {"hold", 3}, {"skip", 4}, {"any", 5}}, x.empty, 0, 2);
                }
                if (p.canvas < 0) offer("Wire", {{"plugged in", 1}, {"pulled out", 0}}, x.plugged, 0, 3);
                break;
            }
            ends_ = {p.a};
            if (p.b != p.a) ends_.push_back(p.b);
            for (std::size_t k = 0; k < ends_.size(); ++k)
                if (const auto* t = setting(ends_[k])) offer(tail(g.tables[std::size_t(ends_[k])].name, 28) + " runs", runs, t->mode, int(k) + 1, 0);
        }
    }
    void attempt() {
        policy::Policy change;
        policy::Path path;
        std::vector<policy::Table> tables(ends_.size());
        std::set<int> touched;
        const auto& g = readings_[0];
        std::string text;
        for (const auto& s : draft_) {
            if (s.part < 0 || s.chosen == s.now) continue;
            touched.insert(s.part);
            if (s.part) tables[std::size_t(s.part - 1)].*table_fields[s.field] = s.chosen; else path.*path_fields[s.field] = s.chosen;
            for (const auto& o : s.options) if (o.second == s.chosen) text += (text.empty() ? "" : ", ") + s.name + ": " + o.first;
        }
        if (touched.empty()) { note_ = "Nothing is different"; return; }
        trial_text_ = text;
        if (table_ >= 0) {
            if (touched.count(1)) for (const int t : ends_) {
                auto r = tables[0];
                r.canvas = g.tables[std::size_t(t)].canvas; r.module = g.tables[std::size_t(t)].module;
                change.tables.push_back(r);
            }
            if (touched.count(0)) for (const int i : paths_of(ends_)) {
                const auto& p = g.paths[std::size_t(i)];
                if (!p.r.slots || p.inst) continue;
                auto r = path;
                r.canvas = p.canvas; r.index = p.index;
                // One queue of many keeps no more than it is long.
                const auto length = r.length == leave ? std::int32_t(p.r.slots) : r.length;
                if (r.keep > length || (r.keep == leave && p.r.keep > length)) r.keep = length;
                change.paths.push_back(r);
            }
            if (change.tables.empty() && change.paths.empty()) { note_ = "It has no such paths"; return; }
            trial_text_ += "  (" + std::to_string(change.tables.size()) + " tables, " + std::to_string(change.paths.size()) + " paths)";
            order(Kind::apply, std::move(change));
            return;
        }
        if (touched.count(0)) {
            const auto& p = g.paths[std::size_t(path_)];
            path.canvas = p.canvas; path.index = p.index;
            change.paths.push_back(path);
        }
        for (std::size_t k = 0; k < tables.size(); ++k)
            if (touched.count(int(k) + 1)) {
                const auto& at = g.tables[std::size_t(ends_[k])];
                tables[k].canvas = at.canvas; tables[k].module = at.module;
                change.tables.push_back(tables[k]);
            }
        order(Kind::apply, std::move(change));
    }

    // Back to the settings the house was built with: of what is held, or of the whole graph. Tried first, like any change.
    bool whole_{};
    void defaults(bool whole) { whole_ = whole; order(Kind::settings); order(Kind::built); }
    void restore(const policy::Policy& built) {
        auto change = policy::differing(present_, built);
        if (!whole_) {
            if (!hold_ || readings_.empty()) return;
            const auto& g = readings_[0];
            std::set<std::pair<int, int>> tables, paths;
            for (const int t : ends_) tables.emplace(g.tables[std::size_t(t)].canvas, g.tables[std::size_t(t)].module);
            for (const int i : path_ >= 0 ? std::vector<int>{path_} : paths_of(ends_)) paths.emplace(g.paths[std::size_t(i)].canvas, g.paths[std::size_t(i)].index);
            std::erase_if(change.tables, [&](const auto& t) { return !tables.count({t.canvas, t.module}); });
            std::erase_if(change.paths, [&](const auto& p) { return !paths.count({p.canvas, p.index}); });
        }
        if (change.tables.empty() && change.paths.empty()) { note_ = "Already as the house was built"; return; }
        trial_text_ = "defaults for " + std::to_string(change.tables.size()) + " tables and " + std::to_string(change.paths.size()) + " paths";
        order(Kind::apply, std::move(change));
    }

    // ---- the picture -------------------------------------------------------------------------------------------------
    std::array<bool, 4> names_{true, true, true, true};   // which names are written: tables, canvases, instances and links, kits and units
    static constexpr Color white{1, 1, 1, 1}, soft{.78f, .78f, .82f, 1}, dim{.55f, .55f, .6f, 1}, green{.37f, .88f, .54f, 1}, amber{1, .77f, .42f, 1},
                           red{.92f, .22f, .24f, 1};
    float button(float x, float y, const std::string& text, Color ink, std::function<void(int)> act) {
        auto& s = *scene_;
        const float w = s.width(text) + 16;
        const bool over = mx_ >= x && mx_ < x + w && my_ >= y && my_ < y + 24;
        s.box(x, y, w, 24, over ? Color{.3f, .3f, .36f, 1} : Color{.16f, .16f, .19f, 1});
        s.text(x + 8, y + 2, text, ink);
        hits_.push_back({x, y, w, 24, std::move(act)});
        return x + w + 8;
    }
    std::string named(int i) const { return i ? readings_[std::size_t(i)].label : "LIVE now"; }
    static std::string told(const Reading& g, const Path& p) {
        static constexpr const char* empties[]{"as the table", "zero", "wait", "hold", "skip", "any"};
        const auto& r = p.r;
        const auto queue = r.unread ? std::string("   nobody reads it") : r.turns ? "   a run finds " + number(Reading::found(p), "%.1f") + ", takes " + number(Reading::taken(p), "%.1f") + " (most " + std::to_string(r.most) + "): " + Reading::habit(p) : std::string();
        return metric(g.pps(p)) + " packets/s   " + metric(g.bps(p)) + " B/s" + (r.writes ? " (" + metric(double(r.bytes) / double(r.writes)) + " B each)" : "") +
               "   waiting " + number(r.feeds ? double(r.occupancy_sum) / double(r.feeds) : 0., "%.1f") + " of " + std::to_string(r.slots) + ", full " +
               number(100 * Reading::full(p), "%.1f") + "%" + queue + "   refused " + std::to_string(r.refused) + "   overwritten unread " + std::to_string(r.dropped) + "   [" +
               (r.keep ? "latest " + std::to_string(r.keep) : std::string("keeps all")) + (r.on_change ? ", delta-only" : "") + ", empty: " +
               empties[std::clamp(int(r.empty), 0, 5)] + "]";
    }
    // A change eases in, as the page's does (nodus_graph_edges_page.h): how much of it is done, the seconds since it began,
    // and that share summed over them.
    std::array<float, 3> tween() const {
        constexpr float ease = 1.2f;
        const float s = std::chrono::duration<float>(Clock::now() - changed_).count(), k = std::min(1.f, s / ease);
        return {k * k * (3 - 2 * k), s, ease * (k * k * k - k * k * k * k / 2) + std::max(0.f, s - ease)};
    }
    static float rate(float x) { const float r = (30 + 22 * x) / (150 - 124 * std::clamp(x / 12, 0.f, 1.f)); return r / (1 + r / 8); }   // the shader's own
    // From where `o` is now to a new look, beat, moving and alert. A path that stops or starts fades at the one spacing.
    static Flow flow_to(const Flow& o, const std::array<float, 3>& at, const std::array<float, 4>& look, float x, float moving, float alert) {
        const auto m = [&](int a, int b) { return o[std::size_t(a)] + (o[std::size_t(b)] - o[std::size_t(a)]) * at[0]; };
        const float was = m(11, 12), x0 = was > 0 ? m(8, 9) : x, f = o[10] + rate(o[8]) * (at[1] - at[2]) + rate(o[9]) * at[2];
        return {m(0, 4), m(1, 5), m(2, 6), m(3, 7), look[0], look[1], look[2], look[3], x0, moving > 0 ? x : x0, f - std::floor(f), was, moving, m(13, 14), alert};
    }
    // How each path looks: its colour, width and comets, and whether it is lit.
    void dress(const Reading& g, const Reading* old) {
        double top = 1, wide = 1;
        for (const auto& p : g.paths) { top = std::max(top, g.pps(p)); wide = std::max(wide, g.bps(p)); }
        const auto log = [](double v, double m) { return float(std::log10(1 + v) / std::log10(1 + m)); };
        constexpr std::size_t per = (steps + 1) * 2;
        std::vector<float> look, lit;
        const auto at = tween();
        const bool fresh = flow_.size() != g.paths.size();
        bool same = !fresh;
        std::vector<Flow> next(g.paths.size());
        lit.reserve(g.paths.size() * per);
        for (std::size_t i = 0; i < g.paths.size(); ++i) {
            const auto& p = g.paths[i];
            const double pps = g.pps(p), bps = g.bps(p);
            Color c{78 / 255.f, 78 / 255.f, 88 / 255.f, 1};
            if (old) {
                const auto& q = old->paths[i];
                if (pps > 0 || old->pps(q) > 0) c = mix(.5f + float(std::log10((bps + 1) / (old->bps(q) + 1))) / 2, changed);
            } else if (pps > 0) c = mix(log(pps, top), traffic);
            const std::array<float, 4> to{c[0], c[1], c[2], bps > 0 ? .8f + 5.2f * std::pow(log(bps, wide), 1.6f) : .7f};
            const float x = float(std::log2(1 + pps)), moving = pps > 0 ? 1.f : 0.f, alert = Reading::alert(p) ? 1.f : 0.f;
            if (fresh) next[i] = {to[0], to[1], to[2], to[3], to[0], to[1], to[2], to[3], x, x, float(std::fmod(double(i) * .618, 1.)), moving, moving, alert, alert};
            else {
                const auto& o = flow_[i];
                next[i] = flow_to(o, at, to, x, moving, alert);
                same = same && std::equal(to.begin(), to.end(), o.begin() + 4) && (moving == 0 || o[9] == x) && o[12] == moving && o[14] == alert;
            }
            lit.insert(lit.end(), per, in_focus(int(i)) ? 1.f : .06f);
        }
        // A table's dot eases the same way: its cost's shade and its size, before and after.
        double own = 1e-9;
        for (const auto& t : g.tables) if (t.kids.empty()) own = std::max(own, t.seconds);
        std::vector<std::array<float, 4>> dots(g.tables.size());
        for (std::size_t i = 0; i < dots.size(); ++i) {
            const auto& t = g.tables[i];
            const std::array<float, 2> to{cost_shade(g.per_tick(t)), std::sqrt(float((t.kids.empty() ? t.seconds : 0) / own))};
            const auto from = [&](std::size_t k) { return fresh ? to[k] : dots_[i][k] + (dots_[i][k + 2] - dots_[i][k]) * at[0]; };
            dots[i] = {from(0), from(1), to[0], to[1]};
            same = same && dots_[i][2] == to[0] && dots_[i][3] == to[1];
        }
        // Looking at another path changes only what is lit, and leaves a change that is under way alone.
        if (!same) {
            look.reserve(next.size() * per * flow_size);
            for (const auto& one : next) for (std::size_t k = 0; k < per; ++k) look.insert(look.end(), one.begin(), one.end());
            scene_->carried(look);
            flow_ = std::move(next);
            dots_ = std::move(dots);
            changed_ = Clock::now();
        }
        scene_->lit(lit);
    }
    void picture() {
        try {
            if (!scene_) { auto made = std::make_unique<Scene>(); made->open(); scene_ = std::move(made); shape_.reset(); }
            else if (!scene_->current()) throw std::runtime_error("The graph view lost its context");
            const int w = std::clamp(width_, 640, 2560), h = std::clamp(height_, 400, 1440);
            compose(w, h);
            const float phase = float(std::fmod(std::chrono::duration<double>(Clock::now().time_since_epoch()).count(), 6.283185307));
            const auto made = scene_->draw(w, h, turn_, cx_, cy_, radius_, zoom_, tween(), rest(), phase);
            if (made && !put(out_picture, made)) nodus_tensor_destroy(made);
            scene_->leave();
        } catch (const std::exception& e) {
            std::fprintf(stderr, "graph view: %s\n", e.what());
            scene_.reset();
            open_ = false;   // the camera comes back
        }
    }
    void compose(int w, int h) {
        auto& s = *scene_;
        hits_.clear();
        const float side = w < 900 ? 0.f : std::min(420.f, float(w) * .32f);
        list_x_ = float(w) - side;
        const float a = std::cos(yaw_), b = std::sin(yaw_), c = std::cos(pitch_), d = std::sin(pitch_);
        turn_ = {a, b * c, b * d, -b, a * c, a * d, 0, -d, c};
        cx_ = list_x_ / 2 + px_;
        cy_ = float(h) / 2 + 40 + py_;
        const auto* g = main();
        radius_ = (std::min(list_x_, float(h) - 84) / 2 - 34) * zoom_ * (g && !g->groups.empty() ? .76f : .92f);   // room for what grows off the surface
        if (!g) {
            s.text(20, 20, "Asking the house for its readings...   F9 goes back", soft);
            s.text(20, 44, note_, amber);
            return;
        }
        if (!shape_ || !shaped_->same_graph(*g)) {
            shape_ = std::make_unique<Shape>(*g);
            shaped_ = *g;
            bud_key_ = "\x01";
            table_ = path_ = -1; hold_ = false; stale_ = true;
            flow_.clear(); dots_.clear();
            draft_.clear();
        }
        std::string buds_now;
        for (const auto& u : g->groups) buds_now += u.key() + (u.unit >= 0 ? "!" : "") + (u.forming ? std::to_string(u.forming) + ":" + std::to_string(u.tables.size()) + ":" + std::to_string(u.seconds) : "") + "\n";
        for (const auto& k : g->kits) {
            buds_now += "#" + k.name + char('0' + k.stage) + (k.handed ? "h" : "") + (k.lifted ? "l" : "");
            for (const auto& e : k.ends) buds_now += e.up ? '1' : '0';
            buds_now += "\n";
        }
        for (const auto& c : g->copies) buds_now += "@" + c.name + char('0' + c.stage) + std::to_string(c.done) + "\n";
        buds_now += "\nSSBO:";
        for (const auto& path : g->paths) buds_now += path.r.ssbo ? '1' : '0';
        if (buds_now != bud_key_) {
            bud_key_ = buds_now;
            buds_ = buds_of(*g, *shape_);
            lifted_.clear();
            for (std::size_t b = 0; b < buds_.size(); ++b)
                for (std::size_t k = 0; k < buds_[b].lifted.size(); ++k) lifted_[buds_[b].tables[k]] = {b, buds_[b].lifted[k]};
            const auto on = g->fusion_bands(), asleep = g->asleep();
            std::set<std::string> names;
            for (std::size_t t = 0; t < asleep.size(); ++t) if (asleep[t]) names.insert(g->tables[t].name);
            if (names != asleep_ || deep_.size() != asleep.size()) {
                deep_.assign(asleep.size(), 0);
                for (std::size_t t = 0; t < asleep.size(); ++t) {
                    const bool then = slept_before_ ? asleep_.count(g->tables[t].name) != 0 : asleep[t] != 0;
                    deep_[t] = asleep[t] ? (then ? 2 : 3) : then ? 4 : 0;
                }
                asleep_ = std::move(names); slept_ = Clock::now(); slept_before_ = true;
            }
            std::vector<int> owner(g->tables.size(), -1);
            for (const auto& group : g->groups)
                if (group.unit >= 0)
                    for (int table : group.tables) owner[std::size_t(table)] = group.unit;
            std::vector<char> bands;
            for (const auto& p : g->paths) {
                const auto from = std::size_t(p.a), to = std::size_t(p.b);
                const char a = deep_[from], b = deep_[to];
                const bool internal = a && b && !p.inst;
                const bool consumed = owner[from] >= 0 && owner[from] == owner[to];
                const char outer = on[from] == 1 || on[to] == 1 ? char(1) : std::max(on[from], on[to]);
                bands.push_back(char((internal ? std::max(a, b) : outer) + (consumed ? 6 : 0) + (p.r.ssbo ? 12 : 0)));
            }
            s.shape(*shape_, bands);
            s.buds(buds_);
            const auto now = Clock::now();
            decltype(bud_seen_) next;
            for (const auto& b : buds_) {
                const auto was = bud_seen_.find(b.key);
                Shown fresh;
                fresh.at = fresh.flowed = now;
                next[b.key] = was != bud_seen_.end() ? was->second : fresh;
            }
            bud_seen_ = std::move(next);
        }
        s.stages.clear();
        s.flows.clear();
        lift_.clear(); rise_.clear();
        for (const auto& b : buds_) { const auto at = bud_stage(b); s.stages.push_back({at[0], at[1], bud_lit(b) ? 1.f : .1f}); s.flows.push_back(bud_flow(b)); lift_.push_back(at[1]); rise_.push_back(bud_rise(b)); }
        s.rises = rise_;
        const auto* old = peer();
        if (!hold_) { const auto at = my_ > 84 && before_.devices.mouse_captured != 0. ? pick() : std::pair{-1, -1}; look(at.first, at.second, false); }
        if (stale_) { dress(*g, old); stale_ = false; }

        // The tree under the curves, the tables over them.
        for (const auto& n : shape_->nodes) {
            const V from = seen(n.p);
            const Color ink = n.canvas || n.holder >= 0 ? Color{.59f, .59f, .75f, .28f} : Color{.47f, .47f, .59f, .13f};
            for (int k : n.kids) if (k >= 0) { const V to = seen(shape_->nodes[std::size_t(k)].p); Scene::line(s.back, from[0], from[1], to[0], to[1], 1, ink); }
        }
        const bool focused = table_ >= 0 || path_ >= 0 || !find_.empty();
        const auto whole = g->whole();
        std::vector<std::pair<V, std::string>> totals;
        for (std::size_t i = 0; i < whole.size() && i < shape_->balls.size(); ++i) {
            const auto& o = whole[i];
            const auto unit = [](double v) { return float(std::clamp(v, 0., 1.)); };
            const V q = seen(shape_->balls[i].c);
            const float r = shape_->balls[i].r * (.06f + .18f * unit(std::sqrt(o.ms / 50))) * radius_ * 3.4f / (3.4f - q[2]);
            const auto shade = [](float v) { return (36 + 219 * v) / 255; };
            s.ball(q[0], q[1], r, {shade(unit(std::sqrt(o.full))), shade(unit(o.pace / 60)), shade(unit(std::log10(1 + o.bytes) / 9)),
                                   (.1f + .55f * float(o.awake) / float(std::max(1, o.tables))) * (focused ? .5f : 1.f)});
            // The tick's ring (the page's tickRing): once round is a 60th of a second, what is over goes round again outside.
            float rim = r;
            if (o.on_tick > 0) {
                const float ring = shape_->balls[i].r * .3f * radius_ * 3.4f / (3.4f - q[2]), wide = std::max(2.f, ring * .09f), turn = float(o.on_tick / Reading::tick_ms), alpha = focused ? .35f : 1.f;
                const float late = std::clamp((turn - .5f) / .5f, 0.f, 1.f), gap = .25f / std::max(1.f, ring);
                const auto warm = [&](float k) { return Color{k * std::min(1.f, .35f + 1.3f * late), k * std::min(1.f, 1.6f - 1.35f * late), k * .35f, alpha}; };
                s.arc(q[0], q[1], ring, wide, 0, 1, {.51f, .51f, .63f, .2f * alpha});
                float at = 0;
                for (std::size_t k = 0; k <= std::min<std::size_t>(12, o.stack.size()); ++k) {
                    const bool rest = k == std::min<std::size_t>(12, o.stack.size());
                    const float to = rest ? turn : at + float(o.stack[k].first / Reading::tick_ms);
                    s.arc(q[0], q[1], ring, wide, at, std::min(1.f, std::max(at, to - gap)), warm(rest ? .6f : k % 2 ? .8f : 1.f));
                    at = to;
                }
                if (turn > 1) s.arc(q[0], q[1], ring + wide * 1.5f, wide, 0, std::min(1.f, turn - 1), {1, .24f, .2f, alpha});
                rim = std::max(r, ring + wide * (turn > 1 ? 2.f : .5f));
            }
            totals.emplace_back(V{q[0], q[1] + rim, 0}, time_text(o.ms) + " a tick, " + number(o.pace, "%.0f ticks/s, ") + number(100 * o.full, o.full > 0 && o.full < .1 ? "%.1f" : "%.0f") + "% full, " +
                                metric(o.bytes) + "B/s, " + std::to_string(o.awake) + " of " + std::to_string(o.tables) + " tables awake");
            if (o.on_tick > 0) {
                std::string on = "on the tick " + time_text(o.on_tick) + " of " + time_text(Reading::tick_ms);
                for (std::size_t k = 0; k < std::min<std::size_t>(2, o.stack.size()); ++k) {
                    const auto& n = g->tables[std::size_t(o.stack[k].second)].name;
                    on += (k ? ", " : ": ") + n.substr(n.rfind('/') + 1).substr(0, 24) + " " + time_text(o.stack[k].first);
                }
                if (o.off_tick > .005) on += "; off it " + time_text(o.off_tick);
                totals.emplace_back(V{q[0], q[1] + rim + 19, 0}, std::move(on));
            }
        }
        std::set<int> near_to;
        if (focused) for (std::size_t i = 0; i < g->paths.size(); ++i) if (in_focus(int(i))) { near_to.insert(g->paths[i].a); near_to.insert(g->paths[i].b); }
        if (table_ >= 0) near_to.insert(table_);
        const float share = tween()[0];
        const float room = std::sqrt(4 * 3.1415927f * std::sin(band) / float(g->tables.size())) * radius_;
        std::vector<std::array<float, 3>> used;
        const auto label = [&](const std::string& text, float x, float y, Color ink, bool keep = false) {
            const float tw = s.width(text);
            x = std::clamp(x, 3.f, std::max(3.f, list_x_ - tw - 3));
            y -= 10;
            const auto taken = [&] { return std::any_of(used.begin(), used.end(), [&](const auto& u) { return std::fabs(u[1] - y) < 18 && x < u[0] + u[2] + 5 && u[0] < x + tw + 5; }); };
            if (keep) for (int up = 0; up < 32 && taken(); ++up) y -= 20;   // an instance's name moves aside rather than going missing
            if (taken()) return;
            used.push_back({x, y, tw});
            s.box(x - 3, y, tw + 6, 19, {.04f, .04f, .06f, .74f});
            s.text(x, y, text, ink);
        };
        std::vector<std::pair<V, int>> dots;
        for (std::size_t t = 0; t < g->tables.size(); ++t) dots.emplace_back(seen(placed(int(t))), int(t));
        std::vector<bool> ssbo_endpoint(g->tables.size());
        for (const auto& path : g->paths)
            if (path.plugged && path.r.ssbo)
                ssbo_endpoint[std::size_t(path.a)] = ssbo_endpoint[std::size_t(path.b)] = true;
        for (const auto& [q, t] : dots) {
            const auto& table = g->tables[std::size_t(t)];
            const float ink = table.paused ? .44f : 1.f;
            if (table.gpu_work || ssbo_endpoint[std::size_t(t)])
                s.glass_ball(q[0], q[1], 16.f, ink, true);
            if (table.python || table.python_callout)
                s.glass_ball(q[0], q[1], table.python_callout ? 13.f : 10.f, ink, false);
            const auto& node = shape_->nodes[std::size_t(shape_->leaf[std::size_t(t)])];
            if (node.core > 0) {
                const float r = node.core * radius_ * 3.4f / (3.4f - q[2]);
                s.disc(q[0], q[1], std::max(1.f, r), node.through ? Color{.38f, .59f, .92f, .93f}
                                                                  : Color{.78f, .78f, .85f, .93f});
                continue;
            }
            const auto& v = dots_[std::size_t(t)];
            s.disc(q[0], q[1], std::min(2.4f, .7f + room * .03f) + 5 * (v[1] + (v[3] - v[1]) * share),
                   cost_ink(v[0] + (v[2] - v[0]) * share, focused && !near_to.count(t) ? .14f : (deep_[std::size_t(t)] ? .5f : 1.f) * std::clamp(.62f + .5f * q[2], .22f, 1.f)));
        }
        if (!focused && names_[2] && radius_ > 150) for (const auto& [q, text] : totals) label(text, q[0] - s.width(text) / 2, q[1] + 20, white);
        // Mirrored tables, and each bud's own words.
        for (std::size_t i = 0; i < buds_.size(); ++i) {
            const auto& b = buds_[i];
            const float grown = s.stages[i][0], shrunk = s.stages[i][1];
            if (s.stages[i][2] < 1) continue;
            const Color ink{b.ink[0], b.ink[1], b.ink[2], 1};
            for (const auto& [p, born] : b.dots) if (born <= grown) { const V q = seen(p + (b.seat + stood(i) + (p - b.mid) * b.pack - p) * shrunk); s.disc(q[0], q[1], 2.4f - 1.2f * shrunk, ink); }
            if (names_[3] && (b.hint || grown >= .62f || b.key.starts_with("forming:")) && (b.unit || b.kit || b.copy || focused || buds_.size() <= 4)) { const V q = seen(b.unit ? b.seat + stood(i) : b.mid); label(b.name, q[0] - s.width(b.name) / 2, q[1] - 14, white); }
        }
        if (!focused) {
            std::vector<const Node*> heads;
            for (const auto& n : shape_->nodes) if (n.holder >= 0 || n.instance >= 0) heads.push_back(&n);
            std::stable_sort(heads.begin(), heads.end(), [](const Node* x, const Node* y) { return std::pair(x->instance >= 0, x->size) > std::pair(y->instance >= 0, y->size); });
            for (const auto* n : heads) if (n->instance >= 0 ? names_[2] : names_[1] && std::sqrt(float(n->size)) * room >= 70) {
                const V q = seen(n->p);
                const auto text = n->instance == 0 ? std::string("This instance") : n->instance > 0 ? g->joined[std::size_t(n->instance - 1)].name : tail(g->tables[std::size_t(n->holder)].name, 28);
                label(text, q[0] - s.width(text) / 2, q[1], white, n->instance >= 0);
            }
            // Each link once, by its own name, where it is half way.
            std::set<int> told;
            if (names_[2]) for (std::size_t i = 0; i < g->paths.size() && i < shape_->curves.size(); ++i) if (g->paths[i].link) {
                const int to = std::max(g->tables[std::size_t(g->paths[i].a)].inst, g->tables[std::size_t(g->paths[i].b)].inst);
                if (to <= 0 || !told.insert(to).second) continue;
                const V q = seen(shape_->curves[i][steps / 2]);
                const auto text = "link " + g->joined[std::size_t(to - 1)].link;
                label(text, q[0] - s.width(text) / 2, q[1] - 10, soft);
            }
        }
        std::stable_sort(dots.begin(), dots.end(), [](const auto& x, const auto& y) { return x.first[2] > y.first[2]; });
        if (names_[0]) for (const auto& [q, t] : dots)
            if ((near_to.count(t) && near_to.size() <= 80) || (!focused && room > 46 && q[2] > -.2f)) label(tail(g->tables[std::size_t(t)].name, 34), q[0] + 7, q[1], soft);
        bar(*g, old, w);
        if (side > 0) list(*g, w, h);
        if (hold_ || trial_ || live()) panel(h);
        if (before_.devices.mouse_captured == 0.) s.text(20, float(h) - 28, "Click the window to use the mouse", amber);
        // The mouse, which the shell holds.
        for (const auto& [wide, ink] : {std::pair{4.f, Color{0, 0, 0, .8f}}, std::pair{2.f, white}}) {
            Scene::line(s.front, mx_ - 9, my_, mx_ + 9, my_, wide, ink);
            Scene::line(s.front, mx_, my_ - 9, mx_, my_ + 9, wide, ink);
        }
    }
    // A table's time a game tick as a colour, by the page's own steps: 10 ms is the brightest.
    static float cost_shade(double ms) { return float(std::log10(1 + 100 * ms) / 3); }
    static Color cost_ink(float shade, float alpha) {
        static constexpr float at[4]{0, .35f, .7f, 1}, ink[4][3]{{96, 92, 96}, {176, 92, 52}, {255, 140, 40}, {255, 236, 190}};
        const float x = std::clamp(shade, 0.f, 1.f);
        int k = 1;
        while (k < 3 && x > at[k]) ++k;
        const float f = (x - at[k - 1]) / (at[k] - at[k - 1]);
        const auto mix = [&](int c) { return (ink[k - 1][c] + (ink[k][c] - ink[k - 1][c]) * f) / 255; };
        return {mix(0), mix(1), mix(2), alpha};
    }
    static std::string time_text(double ms) { return ms >= .0995 ? number(ms, ms >= 10 ? "%.1f ms" : "%.2f ms") : number(1e3 * ms, ms >= .00995 ? "%.0f us" : "%.1f us"); }
    static int cycle(int v, int way, int n) { return (v + way + n) % n; }
    void bar(const Reading& g, const Reading* old, int w) {
        auto& s = *scene_;
        s.box(0, 0, float(w), 84, {.09f, .09f, .11f, .92f});
        float x = 12;
        x = button(x, 6, "A: " + named(a_), a_ ? amber : green, [this](int way) { a_ = cycle(a_, way, int(readings_.size())); stale_ = true; });
        x = button(x, 6, "B: " + named(b_), b_ ? amber : green, [this](int way) { b_ = cycle(b_, way, int(readings_.size())); stale_ = true; });
        static constexpr const char* views[]{"Edges of A", "Edges of B", "Edges, B against A"};
        x = button(x, 6, std::string("View: ") + views[view_], white, [this](int way) { view_ = cycle(view_, way, 3); stale_ = true; });
        x = button(x, 6, "Hold this reading as A", white, [this](int) {
            auto kept = readings_[0];
            const auto now = std::time(nullptr);
            std::tm at{};
#ifdef _WIN32   // region: Windows
            localtime_s(&at, &now);
#else
            localtime_r(&now, &at);
#endif          // endregion
            char text[32];
            std::strftime(text, sizeof text, "Held %H:%M:%S", &at);
            kept.label = text;
            if (readings_.size() > 9) readings_.erase(readings_.begin() + 1);
            readings_.push_back(std::move(kept));
            a_ = int(readings_.size()) - 1; b_ = 0; view_ = change_b; stale_ = true;
        });
        const auto span = [](double v) { return v < 60 ? number(v, "%.0f s") : number(v / 60, "%.0f min"); };
        x = button(x, 6, "Every " + span(spacings[every_]), white, [this](int way) { every_ = cycle(every_, way, int(std::size(spacings))); });
        x = button(x, 6, "Average: " + (widths[over_] ? "last " + span(widths[over_]) : std::string("each update")), white,
                   [this](int way) { over_ = cycle(over_, way, int(std::size(widths))); });
        static constexpr const char* kinds[]{"leaves", "branches", "roots", "buds"};
        for (std::size_t k = 0; k < names_.size(); ++k) x = button(x, 6, kinds[k], names_[k] ? green : dim, [this, k](int) { names_[k] = !names_[k]; });
        s.text(x + 4, 8, s.fit("F9 back   Shift+mouse or arrows turn   wheel zooms   type to find", float(w) - x - 12), dim);
        std::string first, second;
        if (path_ >= 0) {
            const auto& p = g.paths[std::size_t(path_)];
            first = g.tables[std::size_t(p.a)].name + "  ->  " + g.tables[std::size_t(p.b)].name + (p.link ? "  (link between instances)" : p.canvas >= 0 ? "" : p.plugged ? "  (wire between canvases)" : "  (wire, pulled out)");
            second = told(g, p);
            if (old) { const auto& q = old->paths[std::size_t(path_)]; second = "A: " + metric(old->pps(q)) + " packets/s, " + metric(old->bps(q)) + " B/s     B: " + second; }
        } else if (table_ >= 0) {
            const auto& t = g.tables[std::size_t(table_)];
            static constexpr const char* modes[]{"as the graph", "Sequential", "Pooled", "Slip", "Free"};
            first = t.name + "   runs " + modes[std::clamp(t.mode, -1, 3) + 1] + "   " + time_text(g.per_tick(t)) + " a game tick   " +
                    number(g.runs_a_tick(t), "%.2f runs a game tick") + (t.runs ? number(1e6 * t.seconds / double(t.runs), ", %.1f us each") : std::string());
            const Path* worst = nullptr;
            double got = 0;
            for (const auto& p : g.paths) if (p.b == table_ && p.r.turns) { got += double(p.r.taken); if (!worst || Reading::passed(p) > Reading::passed(*worst)) worst = &p; }
            second = (t.runs ? number(got / double(t.runs), "takes %.2f packets a run of its own   ") : std::string()) +
                     (worst ? "worst queue: finds " + number(Reading::found(*worst), "%.1f") + ", takes " + number(Reading::taken(*worst), "%.1f") + ": " + Reading::habit(*worst) + "   " : std::string()) + "rows: " + t.rows;
        } else {
            double moving = 0, bytes = 0;
            for (const auto& p : g.paths) { moving += p.r.writes > 0; bytes += g.bps(p); }
            first = number(moving, "%.0f") + " of " + std::to_string(g.paths.size()) + " paths moving, " + metric(bytes) + " B/s over " + number(g.run, g.run < 10 ? "%.1f s.   " : "%.0f s.   ") +
                    (old ? "Colour: bytes/s, blue less than A, orange more." : "Colour: packets/s, violet few, yellow many.") + " Width: bytes/s. Red stripes: full or refusing. Dots: time a game tick.";
            second = view_ == change_b && !old ? "A was held from a graph that has since changed, so the two cannot be compared" :
                     "Measuring took " + number(g.ticks > 0 ? 1e6 * g.looking / g.ticks : 0, "%.0f") + " us a tick (" + number(g.run > 0 ? 100 * g.looking / g.run : 0, "%.2f") +
                     "% of the time), not counted in the tables";
        }
        s.text(12, 36, s.fit(first, float(w) - 24), white);
        s.text(12, 58, s.fit(second, float(w) - 24), soft);
    }
    void list(const Reading& g, int w, int h) {
        auto& s = *scene_;
        const float x = list_x_, wide = float(w) - x;
        s.box(x, 84, wide, float(h) - 84, {.08f, .08f, .1f, .94f});
        s.text(x + 10, 91, find_.empty() ? "Type to find a table" : s.fit("Find: " + find_, wide - 150), find_.empty() ? dim : white);
        static constexpr const char* sorts[]{"Bytes/s", "Packets/s", "Full", "Time cost", "Queue habits"};
        button(x + wide - 130, 89, std::string("By ") + sorts[sort_], white, [this](int way) { sort_ = cycle(sort_, way, 5); scroll_ = 0; });
        const auto value = [&](const Path& p) { return sort_ == 0 ? g.bps(p) : sort_ == 1 ? g.pps(p) : sort_ == 4 ? Reading::passed(p) : Reading::full(p); };
        std::vector<std::pair<double, int>> order;
        for (std::size_t i = 0; i < g.paths.size(); ++i) if (found(g.paths[i]) && (sort_ != 4 || g.paths[i].r.turns)) order.emplace_back(-value(g.paths[i]), int(i));
        std::sort(order.begin(), order.end());
        // Tables first: those the word finds, the shortest names first, or with no word the ones that hold the whole graph.
        std::vector<std::pair<std::size_t, int>> tables;
        for (std::size_t t = 0; t < g.tables.size(); ++t)
            if (find_.empty() ? g.tables[t].canvas == 0 && !g.tables[t].kids.empty() : named_like(int(t))) tables.emplace_back(g.tables[t].name.size(), int(t));
        std::sort(tables.begin(), tables.end());
        if (tables.size() > 6) tables.resize(6);
        float top = 120;
        for (const auto& [size, t] : tables) {
            if (t == table_ || (mx_ >= x && my_ >= top && my_ < top + 24)) s.box(x, top, wide, 24, {.2f, .2f, .25f, 1});
            const auto& of = g.tables[std::size_t(t)];
            const std::string kind = of.kids.empty() ? "table" : "canvas";
            s.text(x + 10, top + 2, s.fit(tail(of.name, 60), wide - s.width(kind) - 34), white);
            s.text(x + wide - s.width(kind) - 10, top + 2, kind, dim);
            hits_.push_back({x, top, wide, 24, [this, t](int way) { if (way > 0) look(t, -1, true); else look(-1, -1, false); }});
            top += 24;
        }
        const int rows = std::max(1, (h - int(top) - 4) / 24);
        if (sort_ == 3) {   // what the tables cost, the dearest first; a canvas's time is its tables' and is not listed again
            std::vector<std::pair<double, int>> dear;
            for (std::size_t t = 0; t < g.tables.size(); ++t)
                if (g.tables[t].kids.empty() && (find_.empty() || named_like(int(t)))) dear.emplace_back(-g.per_tick(g.tables[t]), int(t));
            std::sort(dear.begin(), dear.end());
            scroll_ = std::clamp(scroll_, 0, std::max(0, int(dear.size()) - rows));
            for (int k = 0; k < rows && k + scroll_ < int(dear.size()); ++k) {
                const int t = dear[std::size_t(k + scroll_)].second;
                const auto& of = g.tables[std::size_t(t)];
                const float y = top + float(k) * 24;
                if (t == table_ || (mx_ >= x && my_ >= y && my_ < y + 24)) s.box(x, y, wide, 24, {.2f, .2f, .25f, 1});
                s.box(x, y + 2, 3, 20, cost_ink(cost_shade(g.per_tick(of)), 1));
                const auto numbers = time_text(g.per_tick(of)) + "   " + number(g.runs_a_tick(of), "%.1f runs");
                s.text(x + 10, y + 2, s.fit(tail(of.name, 60) + (of.mode == 3 ? " (Free)" : ""), wide - s.width(numbers) - 34), soft);
                s.text(x + wide - s.width(numbers) - 10, y + 2, numbers, dim);
                hits_.push_back({x, y, wide, 24, [this, t](int way) { if (way > 0) look(t, -1, true); else look(-1, -1, false); }});
            }
            return;
        }
        scroll_ = std::clamp(scroll_, 0, std::max(0, int(order.size()) - rows));
        for (int k = 0; k < rows && k + scroll_ < int(order.size()); ++k) {
            const int i = order[std::size_t(k + scroll_)].second;
            const auto& p = g.paths[std::size_t(i)];
            const float y = top + float(k) * 24;
            if (i == path_ || (mx_ >= x && my_ >= y && my_ < y + 24)) s.box(x, y, wide, 24, {.2f, .2f, .25f, 1});
            const bool alert = sort_ == 4 ? Reading::serial(p) : Reading::alert(p);
            s.box(x, y + 2, 3, 20, p.r.writes ? Color{.25f, .45f, .95f, 1} : Color{.3f, .3f, .34f, 1});
            if (alert) s.box(x + 3, y + 2, 3, 20, red);
            const auto numbers = sort_ == 4 ? "finds " + number(Reading::found(p), "%.1f") + ", takes " + number(Reading::taken(p), "%.1f") : metric(g.bps(p)) + " B/s   " + metric(g.pps(p)) + "/s";
            s.text(x + 10, y + 2, s.fit(tail(g.tables[std::size_t(p.a)].name, 60) + " -> " + tail(g.tables[std::size_t(p.b)].name, 60), wide - s.width(numbers) - 34), alert ? amber : soft);
            s.text(x + wide - s.width(numbers) - 10, y + 2, numbers, dim);
            hits_.push_back({x, y, wide, 24, [this, i](int way) { if (way > 0) look(-1, i, true); else look(-1, -1, false); }});
        }
    }
    void panel(int h) {
        auto& s = *scene_;
        const bool may = live() && hold_ && !trial_;
        const float tall = 48 + 26 * float(may ? std::max<std::size_t>(1, draft_.size()) : 1), y0 = float(h) - tall - 40, wide = std::min(560.f, list_x_ - 24);
        s.box(12, y0, wide, tall, {.11f, .11f, .14f, .96f});
        hits_.push_back({12, y0, wide, tall, [](int) {}});
        const float foot = y0 + tall - 32;
        if (!hold_ && !trial_) {
            s.text(24, y0 + 10, "Select a table or path to change it.", soft);
            const float x = button(24, foot, "Load all defaults", white, [this](int) { note_.clear(); defaults(true); });
            s.text(x + 4, foot + 2, note_, amber);
            return;
        }
        if (trial_) {
            s.text(24, y0 + 10, s.fit("On trial: " + trial_text_, wide - 24), white);
            float x = button(24, foot, "Keep it", green, [this](int) { order(Kind::keep); });
            x = button(x, foot, "Undo now", white, [this](int) { order(Kind::undo); });
            s.text(x + 4, foot + 2, number(std::max(0., std::ceil(std::chrono::duration<double>(trial_end_ - Clock::now()).count())), "undone in %.0f s"), amber);
            return;
        }
        if (!may || draft_.empty()) {
            s.text(24, y0 + 10, may ? (table_ >= 0 ? readings_[0].tables[std::size_t(table_)].inst : readings_[0].paths[std::size_t(path_)].inst) ? "A linked instance: only looked at from here." : "Reading its settings..." : "A held reading cannot be changed. Show the live one to edit.", soft);
            s.text(24, foot + 2, note_, amber);
            return;
        }
        for (std::size_t k = 0; k < draft_.size(); ++k) {
            const auto& f = draft_[k];
            const float y = y0 + 8 + 26 * float(k);
            s.text(24, y + 2, s.fit(f.name, 235), soft);
            std::string now;
            for (const auto& o : f.options) if (o.second == f.chosen) now = o.first;
            button(270, y, "<  " + now + "  >", f.chosen == f.now ? white : amber, [this, k](int way) {
                if (k >= draft_.size()) return;
                auto& e = draft_[k];
                const int n = int(e.options.size());
                for (int i = 0; i < n; ++i) if (e.options[std::size_t(i)].second == e.chosen) { e.chosen = e.options[std::size_t(cycle(i, way, n))].second; break; }
                if (e.part >= 0) return;
                if (e.field) { side_ = e.now = e.chosen; return; }
                inside_ = e.chosen != 0;
                settle();
            });
        }
        float x = button(24, foot, "Try for 15 s", white, [this](int) { attempt(); });
        x = button(x, foot, "Load default", white, [this](int) { note_.clear(); defaults(false); });
        s.text(x + 4, foot + 2, note_, amber);
    }
};
}  // namespace
ITool* make_graph_view() { return new GraphView; }
}  // namespace studio::graph_view

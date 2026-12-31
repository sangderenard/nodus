// graph_light: what every cable of this graph carries, as a picture: light that runs along each of them, for whatever is drawn as
// one of its cables (portal_graph.py's tubes, whose skin shows a line of it: phong_raster panel_paint).
//
// A row of the picture is a cable, as the settings list them, from the end it starts at to the one it goes to. Its colour says how
// many packets a tick went over it lately, as the graph page's scale has it, and comets run along it the way they went, the closer
// the more there were; one that nothing goes over is dim. All of them run at one speed, in metres.
//
// It asks the canvas's hook port, as the graph views do (canvas_hook.h MeterEdges and a timing request), about every second, and
// changes nothing. While nobody takes its pictures it asks for nothing, and the meter's lease runs out.
#include "canvas_hook.h"
#include "canvas_timing_snapshot.h"
#include "row_settings.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "tool_registry.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace nodus::house {
namespace hook = canvas_hook;

class GraphLight final : public ITool {
    using Clock = std::chrono::steady_clock;
public:
    ~GraphLight() override { if (request_) nodus_tensor_destroy(request_); }
    const char* id_cstr() const noexcept override { return "graph_light"; }
    const char* name_cstr() const noexcept override { return "Graph light"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}

    // Saved as text: "nodus graph light 1", "width <points>", then a line a cable: "edge" or "wire", the canvas's place in a
    // timing snapshot (a wire has -1), its number there, and its length in metres. "still 0 0 1" is no cable: a line that goes from dark to
    // white and stays so, for what only shines.
    bool serialize(OutputArchive& out) const override {
        const std::uint64_t n = text_.size();
        return out.write(&n, sizeof(n)) && out.write(text_.data(), text_.size());
    }
    bool deserialize(InputArchive& in) override {
        std::uint64_t n = 0;
        if (!in.read(&n, sizeof(n)) || n > (8u << 20)) return false;
        std::string all(std::size_t(n), '\0');
        if (!in.read(all.data(), all.size())) return false;
        std::istringstream lines(all);
        std::string line, kind;
        int width = 0;
        if (!std::getline(lines, line) || line != "nodus graph light 1" || !(lines >> kind >> width) || kind != "width" || width < 16 || width > 4096) return false;
        std::vector<Cable> cables;
        for (Cable c; lines >> kind >> c.canvas >> c.number >> c.metres;) {
            if ((kind != "edge" && kind != "wire" && kind != "still") || c.number < 0 || !(c.metres > 0) || cables.size() == 4096) return false;
            c.wire = kind == "wire";
            c.still = kind == "still";
            cables.push_back(c);
        }
        if (cables.empty() || !lines.eof()) return false;
        text_ = std::move(all);
        cables_ = std::move(cables);
        width_ = width;
        return true;
    }
    std::int32_t row_port_count() const override { return 3; }
    ToolRowPort row_port(std::int32_t i) const override {
        if (i == 0) return {ToolPortKind::Argument, 0.f, .5f, "answers", 8};
        if (i == 1) return {ToolPortKind::Return, 1.f, .3f, "requests", 8};
        if (i == 2) return {ToolPortKind::Return, 1.f, .7f, "picture", 8};
        return {};
    }

    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports || cables_.empty()) return;
        const auto& port = *context.row_ports;
        std::uint64_t handle{};
        for (std::size_t n{}; port.consume(port.host, 0, &handle, sizeof(handle), &n);) {
            if (n != sizeof(handle) || !handle) continue;
            hear(handle);
            nodus_tensor_destroy(handle);
        }
        const auto now = Clock::now();
        if (seconds(shown_, now) >= 1. / 24 && port.can_publish(port.host, 2, 1)) {
            const auto picture = paint(seconds(began_, now));
            if (picture && !port.publish(port.host, 2, &picture, sizeof(picture))) nodus_tensor_destroy(picture);
            shown_ = now;
            taken_ = now;
        }
        if (seconds(taken_, now) < 5.) ask(port, now);
    }

private:
    struct Cable { bool wire{}, still{}; int canvas{}, number{}; double metres{}, rate{}, phase{}; std::uint64_t last{}; bool seen{}; };
    static double seconds(Clock::time_point from, Clock::time_point to) { return std::chrono::duration<double>(to - from).count(); }

    void ask(const ToolRowPortAccess& port, Clock::time_point now) {
        if (waits_ && seconds(sent_, now) > 5.) waits_ = false;          // lost with its connection
        if (!request_ && !waits_) {
            const bool meter = seconds(metered_, now) > 4.;
            if (!meter && seconds(read_, now) < 1.) return;
            (meter ? metered_ : read_) = now;
            tag_ += 2;
            const auto bytes = meter ? hook::request(hook::Op::MeterEdges, tag_, -1, -1, 900, -1, "", nullptr, 0) : hook::timing_request(tag_, false, true, true);
            const std::uint64_t shape[1]{bytes.size()};
            request_ = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
            if (!request_) return;
            nodus_tensor_write(request_, 0, bytes.data(), bytes.size());
        }
        if (request_ && port.publish(port.host, 1, &request_, sizeof(request_))) { request_ = 0; waits_ = true; sent_ = now; }
    }
    void hear(std::uint64_t handle) {
        NodusTensorDesc d{};
        if (nodus_tensor_describe(handle, &d) != NODUS_OK || d.dtype != NODUS_DTYPE_U8 || d.rank != 1) return;
        std::vector<std::uint8_t> bytes(std::size_t(d.shape[0]));
        if (nodus_tensor_read(handle, 0, bytes.data(), bytes.size()) != std::int64_t(bytes.size())) return;
        hook::Result result;
        if (bytes.size() < sizeof(result)) return;
        std::memcpy(&result, bytes.data(), sizeof(result));
        if (result.tag != tag_) return;
        waits_ = false;
        hook::TimingSnapshot s;
        if (!hook::decode_timing_snapshot(bytes.data(), bytes.size(), result, s) || s.edge_readings.size() != s.edges.size()) return;
        std::vector<std::size_t> first;                                   // of each canvas's cables
        for (std::size_t i = 0; i < s.edges.size(); ++i)
            while (int(first.size()) <= s.edges[i].canvas) first.push_back(i);
        const double run = double(s.header.monotonic_ns) * 1e-9, ticks = double(s.ticks);
        const double passed = ticks - ticks_;
        for (auto& c : cables_) {
            if (c.still) continue;
            std::size_t at = std::size_t(c.number);
            if (!c.wire) {
                if (c.canvas < 0 || std::size_t(c.canvas) >= first.size()) { c.rate = 0; continue; }
                at += first[std::size_t(c.canvas)];
                if (at >= s.edges.size() || s.edges[at].canvas != c.canvas) { c.rate = 0; continue; }
            } else if (at >= s.wire_readings.size()) { c.rate = 0; continue; }
            const auto writes = (c.wire ? s.wire_readings : s.edge_readings)[at].writes;
            const double rate = c.seen && writes >= c.last && passed > 0 && run > run_ ? double(writes - c.last) / passed : 0;
            c.rate += (rate - c.rate) * (c.seen ? .6 : 1.);
            c.last = writes;
            c.seen = true;
        }
        run_ = run;
        ticks_ = ticks;
    }
    std::uint64_t paint(double now) {
        // Packets a tick at which the colour changes, and the colours, from nothing to a great many (portal_graph.py PAINT).
        static constexpr std::array<double, 6> steps{0., .003, .03, .3, 1., 3.};
        static constexpr std::array<std::array<float, 3>, 7> colours{{{.10f, .30f, .62f}, {.04f, .20f, 1.f}, {0.f, .75f, .95f}, {.05f, .95f, .25f},
                                                                      {1.f, .75f, .05f}, {1.f, .30f, .03f}, {1.f, .04f, .05f}}};
        constexpr double speed = 5., tail = 2.2;                          // metres a second; and of a comet's light behind it
        const double dt = std::clamp(now - painted_, 0., .25);
        painted_ = now;
        const std::size_t width = std::size_t(width_);
        pixels_.resize(cables_.size() * width * 4);
        for (std::size_t k = 0; k < cables_.size(); ++k) {
            auto& c = cables_[k];
            const int step = c.rate > 1e-5 ? int(std::upper_bound(steps.begin(), steps.end(), c.rate) - steps.begin()) : 0;
            const auto& colour = colours[std::size_t(step)];
            const double apart = step ? 14. / step : 1.;                  // metres from comet to comet
            c.phase = std::fmod(c.phase + speed * dt, apart);
            auto* out = pixels_.data() + k * width * 4;
            for (std::size_t x = 0; x < width; ++x, out += 4) {
                double light = step ? .22 + .03 * step : .30;
                if (c.still) {
                    std::fill_n(out, 3, std::uint8_t(std::lround(255. * (double(x) + .5) / double(width))));
                    out[3] = 255;
                    continue;
                }
                if (step) {
                    const double behind = std::fmod(c.phase - (double(x) + .5) / double(width) * c.metres + 4096. * apart, apart);
                    light += 1.2 * std::exp(-behind * 3. / std::min(tail, apart));
                }
                for (int i = 0; i < 3; ++i) out[i] = std::uint8_t(std::lround(255. * std::pow(std::clamp(double(colour[std::size_t(i)]) * light, 0., 1.), 1 / 2.2)));
                out[3] = 255;
            }
        }
        const std::uint64_t shape[3]{cables_.size(), width, 4};
        const auto made = nodus_tensor_create(NODUS_DTYPE_U8, 3, shape);
        if (made && nodus_tensor_write(made, 0, pixels_.data(), pixels_.size()) == std::int64_t(pixels_.size())) return made;
        if (made) nodus_tensor_destroy(made);
        return 0;
    }

    std::string text_;
    std::vector<Cable> cables_;
    int width_ = 0;
    std::vector<std::uint8_t> pixels_;
    std::uint64_t request_{}, tag_{1};
    bool waits_{};
    double run_{}, ticks_{}, painted_{};
    Clock::time_point began_{Clock::now()}, sent_{}, metered_{}, read_{}, shown_{}, taken_{began_};
};
ITool* make_graph_light() { return new GraphLight; }
}  // namespace nodus::house

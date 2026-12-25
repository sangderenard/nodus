// The dyno desk's readout. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "dyno_readout.h"

#include "pixel_canvas.h"
#include "row_settings.h"
#include "tool_api.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace studio::machines {
namespace {

constexpr int kReadings = int(DynoReading::count);
constexpr int kWidth = 928, kHeight = 576;   // the readout's glass, 0.58 x 0.36 m (dyno_desk.readout)

std::string number(double value, int places = 0) {
    char text[48]{};
    std::snprintf(text, sizeof(text), "%.*f", places, value);
    return text;
}

class DynoReadout final : public ITool {
public:
    ~DynoReadout() override { drop(); }
    const char* id_cstr() const noexcept override { return "dyno_readout"; }
    const char* name_cstr() const noexcept override { return "Dyno readout"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override { drop(); }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // No settings (magic 'HDYR', version 1).
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HDYR"), 1);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        return house::open_settings(r, house::magic("HDYR"), 1);
    }
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t) const override { return {ToolPortKind::Return, 1.f, .5f, "screen", 8}; }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        context.flow_taken = false;
        if (!context.row_ports || !context.object) return;
        const auto& ports = *context.row_ports;
        if ((ports.connected && !ports.connected(ports.host, 0)) || !ports.can_publish(ports.host, 0, 1)) return;
        const auto& table = *context.object;
        std::uint64_t count{};
        const char* storage{};
        const auto* values = static_cast<const double*>(table.field(table.host, "readings", &count, &storage));
        if (!values || count != std::uint64_t(kReadings) || !storage || std::string_view(storage) != "float64") return;
        std::array<double, kReadings> now{};
        std::copy_n(values, kReadings, now.begin());
        if (!pending_ && (!drawn_ || now != shown_)) {
            pending_ = draw(now);
            if (!pending_) return;
            shown_ = now;
            drawn_ = true;
        }
        if (pending_ && ports.publish(ports.host, 0, &pending_, sizeof(pending_))) pending_ = 0;
    }

private:
    static constexpr PixelColor back{8, 14, 18}, rule{40, 70, 80}, dim{120, 150, 160}, bright{225, 245, 240},
        lit{90, 230, 140}, warm{255, 190, 70};

    void drop() {
        if (pending_) nodus_tensor_destroy(pending_);
        pending_ = 0;
    }

    static std::uint64_t draw(const std::array<double, kReadings>& r) {
        const auto v = [&](DynoReading k) { return r[std::size_t(int(k))]; };
        using R = DynoReading;
        PixelCanvas c(kWidth, kHeight);
        c.clear(back);
        const auto cell = [&](float x, float y, const char* label, const std::string& value, float scale, PixelColor color) {
            c.text(x, y, label, 2.f, dim);
            c.text(x, y + 24.f, value, scale, color);
        };
        const bool running = v(R::running) > .5;
        const int gear = int(std::lround(v(R::gear)));
        cell(28, 20, "ENGINE RPM", number(v(R::rpm)), 7.f, running ? bright : dim);
        cell(300, 20, "GEAR", gear ? number(gear) : "N", 7.f, bright);
        cell(420, 20, "THROTTLE %", number(100. * v(R::throttle)), 7.f, bright);
        cell(640, 20, "DRUM N m", number(v(R::torque_nm)), 7.f, bright);
        c.box(20, 118, kWidth - 40, 2, rule);

        // the two axles, a column each
        const auto axle = [&](float x, const char* name, R rpm, R torque, R kw, R brake, R temperature) {
            c.text(x, 134, name, 3.f, warm);
            cell(x, 172, "RPM", number(v(rpm)), 4.f, bright);
            cell(x + 150, 172, "N m", number(v(torque)), 4.f, bright);
            cell(x + 290, 172, "kW", number(v(kw), 1), 4.f, bright);
            cell(x, 244, "BRAKE N m", number(v(brake)), 4.f, lit);
            cell(x + 150, 244, "ABSORBER C", number(v(temperature) - 273.15), 4.f, v(temperature) > 573.15 ? warm : lit);
        };
        axle(28, "REAR", R::rear_rpm, R::rear_torque_nm, R::rear_kw, R::rear_brake_nm, R::rear_temperature_k);
        axle(484, "FRONT", R::front_rpm, R::front_torque_nm, R::front_kw, R::front_brake_nm, R::front_temperature_k);
        c.box(462, 134, 2, 170, rule);
        c.box(20, 322, kWidth - 40, 2, rule);

        const auto held = [&](R k) { return v(k) > 0. ? number(v(k)) : std::string("OFF"); };
        cell(28, 338, "HOLD RPM", held(R::hold_rpm), 4.f, lit);
        cell(220, 338, "THROTTLE RPM", held(R::throttle_rpm), 4.f, lit);
        cell(440, 338, "4WD SYNC", v(R::sync) > .5 ? "GEARED" : "APART", 4.f, lit);
        cell(690, 338, "ABSORBED kW", number(v(R::absorbed_kw), 1), 4.f, bright);
        c.box(20, 414, kWidth - 40, 2, rule);

        static constexpr const char* steps[]{"READY", "SETTLE", "SHIFT", "PULLING"};
        const int step = std::clamp(int(std::lround(v(R::pull))), 0, 3);
        cell(28, 430, "PULL", steps[step], 5.f, step ? warm : dim);
        cell(300, 430, "PEAK N m", number(v(R::peak_torque_nm)) + " @ " + number(v(R::peak_torque_rpm)), 5.f, bright);
        cell(640, 430, "PEAK kW", number(v(R::peak_kw), 1) + " @ " + number(v(R::peak_kw_rpm)), 5.f, bright);
        c.text(28, 530, running ? "RUNNING" : "ENGINE STOPPED", 3.f, running ? lit : dim);
        return c.frame();
    }

    std::array<double, kReadings> shown_{};
    std::uint64_t pending_{};
    bool drawn_{};
};

} // namespace

ITool* make_dyno_readout() { return new DynoReadout(); }

} // namespace studio::machines

// The HAL source panel and its NN input board. Machine code: compiled with STUDIO_MACHINE_ROW.
#include "hal_panel.h"
#include "row_settings.h"

#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace studio::machines {
namespace {
constexpr const char* source_names[]{"hal_video","hal_control","hal_geometry","hal_ethernet","hal_fiber"};
bool finite(const auto& values) { return std::ranges::all_of(values,[](double v) { return std::isfinite(v); }); }

class Mux final : public ITool {
public:
    Mux() { lamps_.fill(-1); status_.revision = 1; }
    const char* id_cstr() const noexcept override { return "hal_mux"; }
    // Settings: each lamp's encoding (-1 none, 0 RGB, 1 HSL) and its initial pins (magic 'HHMX', version 1).
    bool serialize(OutputArchive& out) const override {
        return HalMuxSettings{lamps_,status_.pins}.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        HalLampModes lamps{};
        std::array<std::array<double,3>,7> pins{};
        if (!house::open_settings(r,house::magic("HHMX"),1) || !r(lamps)(pins).ok) return false;
        for (const auto mode : lamps) if (mode < -1 || mode > 1) return false;
        for (const auto& pin : pins) if (!finite(pin)) return false;
        lamps_ = lamps;
        status_.pins = pins;
        return true;
    }
    const char* name_cstr() const noexcept override { return "Frame multiplexer"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 11; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 10) return {ToolPortKind::Return,10.f,.8f,"key lamps",8};
        if (pin == 0) return {ToolPortKind::Argument,0.f,.5f,"Keys",sizeof(std::int64_t)};
        if (pin <= 5) return {ToolPortKind::Argument,float(pin),.5f,source_names[pin-1],sizeof(HalSource)};
        if (pin == 6) return {ToolPortKind::Return,6.f,.5f,"DB25",sizeof(HalPacket)};
        if (pin == 7) return {ToolPortKind::Argument,7.f,.5f,"LED pins",sizeof(HalLampPins)};
        if (pin == 8) return {ToolPortKind::Argument,8.f,.5f,"supply",sizeof(HalSupply)};
        return {ToolPortKind::Return,9.f,.5f,"status",sizeof(HalStatus)};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        if (!ctx.row_ports) return;
        const auto& ports = *ctx.row_ports;
        std::size_t got{};
        for (HalSupply supply{}; ports.consume(ports.host,8,&supply,sizeof(supply),&got);)
            if (got == sizeof(supply)) supply_ = supply;
        const bool powered = supply_.powered, live = powered && supply_.connected && supply_.socket;
        if (!(supply_ == applied_)) {
            if (supply_.connected != applied_.connected) { ++status_.revision; dirty_ = true; }
            applied_ = supply_;
        }
        if (!live && status_.enabled) { ++status_.revision; status_.enabled = 0; }
        if (!powered) { latest_ = {}; order_.clear(); }
        for (HalLampPins lamp{}; ports.consume(ports.host,7,&lamp,sizeof(lamp),&got);) {
            if (!powered || got != sizeof(lamp) || lamp.key < 0 || lamp.key >= 7 || !finite(lamp.values)) continue;
            const auto mode = lamps_[std::size_t(lamp.key)];
            if (mode < 0) continue;
            for (int i = 0; i < 3; ++i) lamp.values[i] = std::clamp(lamp.values[i],0.,i == 0 && mode == 1 ? 360. : 1.);
            status_.pins[std::size_t(lamp.key)] = lamp.values;
        }
        for (std::int64_t key{}; ports.consume(ports.host,0,&key,sizeof(key),&got);) {
            if (!powered || got != sizeof(key) || key < 0 || key > 6) continue;
            if (key == 6) status_.enabled = !status_.enabled && supply_.connected;
            else if (key == 5) { order_.clear(); latest_ = {}; status_.enabled = 0; }
            else if (std::erase(order_,int(key)) == 0) order_.push_back(int(key));
            ++status_.revision;
            dirty_ = true;
        }
        for (int i = 0; i < 5; ++i)
            for (HalSource frame{}; ports.consume(ports.host,1+i,&frame,sizeof(frame),&got);) {
                if (got != sizeof(frame) || !powered || !frame.sequence || !finite(frame.values)) continue;
                frame.channel = i;
                latest_[std::size_t(i)] = frame;
                if (std::ranges::find(order_,i) != order_.end()) dirty_ = true;
            }
        if (dirty_ && supply_.connected && powered && !order_.empty() && ports.can_publish(ports.host,6,1)) {
            HalPacket packet{status_.revision};
            bool complete = true;
            for (const auto i : order_) {
                if (!latest_[std::size_t(i)].sequence) { complete = false; break; }
                packet.frames[std::size_t(packet.count++)] = latest_[std::size_t(i)];
            }
            if (complete && ports.publish(ports.host,6,&packet,sizeof(packet))) dirty_ = false;
        }
        status_.count = int(order_.size());
        status_.order = {};
        std::copy(order_.begin(),order_.end(),status_.order.begin());
        for (std::size_t i = 0; i < 5; ++i) status_.sequence[i] = latest_[i].sequence;
        if (!(status_ == sent_) && ports.can_publish(ports.host,9,1) &&
            ports.publish(ports.host,9,&status_,sizeof(status_))) sent_ = status_;
        // The key lamps for the panel's indicators in the scene, as the Phong raster row reads them (its port 26).
        if (const auto lamps = lamp_text(powered); lamps != lamps_sent_ && ports.can_publish(ports.host,10,1)) {
            const std::uint64_t shape[1]{lamps.size()};
            const auto tensor = nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
            if (tensor && nodus_tensor_write(tensor,0,lamps.data(),std::int64_t(lamps.size())) == std::int64_t(lamps.size()) &&
                ports.publish(ports.host,10,&tensor,sizeof(tensor))) lamps_sent_ = lamps;
            else if (tensor) nodus_tensor_destroy(tensor);
        }
    }
private:
    // Lines of "key" active r g b for the seven keys: a key is active when it is selected (the mode key when NN is on) and the
    // panel is powered; its colour is its lamp's pins, an HSL lamp's converted, black when the key has no lamp.
    std::string lamp_text(bool powered) const {
        static constexpr const char* keys[7]{"video","control","geometry","ethernet","fiber","clear","mode"};
        std::ostringstream text;
        text << std::setprecision(9);
        for (int key = 0; key < 7; ++key) {
            const bool active = powered && (key == 6 ? status_.enabled != 0 : std::ranges::find(order_,key) != order_.end());
            std::array<double,3> rgb{};
            const auto mode = lamps_[std::size_t(key)];
            if (active && mode == 0) rgb = status_.pins[std::size_t(key)];
            else if (active && mode == 1) {
                const auto [h,s,l] = status_.pins[std::size_t(key)];
                const auto component = [&](int n) {
                    const double k = std::fmod(n+h/30.,12.);
                    return l-s*std::min(l,1.-l)*std::clamp(std::min(k-3.,9.-k),-1.,1.);
                };
                rgb = {component(0),component(8),component(4)};
            }
            text << std::quoted(keys[key]) << ' ' << (active ? 1 : 0) << ' ' << rgb[0] << ' ' << rgb[1] << ' ' << rgb[2] << '\n';
        }
        return text.str();
    }
    std::string lamps_sent_;
    HalLampModes lamps_;
    HalSupply supply_{}, applied_{0,1,0,0};
    HalStatus status_{}, sent_{};
    std::vector<int> order_;
    std::array<HalSource,5> latest_{};
    bool dirty_{};
};

class Receiver final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "hal_receiver"; }
    // No settings (magic 'HHRC', version 1): the row is its ports.
    bool serialize(OutputArchive& out) const override { house::Writer w{out}; return house::open_settings(w,house::magic("HHRC"),1); }
    bool deserialize(InputArchive& in) override { house::Reader r{in}; return house::open_settings(r,house::magic("HHRC"),1); }
    const char* name_cstr() const noexcept override { return "HAL NN input"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 3; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 1) return {ToolPortKind::Argument,0.f,.8f,"supply",sizeof(HalSupply)};
        return {pin ? ToolPortKind::Return : ToolPortKind::Argument,float(pin),.5f,pin ? "NN input" : "DB25",
                sizeof(HalPacket)};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        if (!ctx.row_ports) return;
        const auto& ports = *ctx.row_ports;
        std::size_t got{};
        for (HalSupply supply{}; ports.consume(ports.host,1,&supply,sizeof(supply),&got);)
            if (got == sizeof(supply)) supply_ = supply;
        for (HalPacket packet{}; ports.consume(ports.host,0,&packet,sizeof(packet),&got);)
            if (supply_.powered && supply_.connected && got == sizeof(packet)) pending_ = packet;
        if (pending_.revision && ports.can_publish(ports.host,2,1) &&
            ports.publish(ports.host,2,&pending_,sizeof(pending_))) pending_ = {};
    }
private:
    HalSupply supply_{};
    HalPacket pending_{};
};
} // namespace

ITool* make_hal_mux() { return new Mux; }
ITool* make_hal_receiver() { return new Receiver; }
} // namespace studio::machines

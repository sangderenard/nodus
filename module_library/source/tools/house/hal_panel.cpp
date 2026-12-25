// The HAL source panel and its NN input board. Machine code: compiled with STUDIO_MACHINE_ROW.
#include "hal_panel.h"
#include "pixel_frame.h"
#include "row_settings.h"
#include "still_spool.h"

#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <optional>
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
    ~Mux() override { for (auto h : {video_,still_}) if (h) nodus_tensor_destroy(h); }
    const char* id_cstr() const noexcept override { return "hal_mux"; }
    // Settings: lamp encodings and pins, and optional model supply output (HHMX v1/v2).
    bool serialize(OutputArchive& out) const override {
        return HalMuxSettings{lamps_,status_.pins,model_supply_}.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        HalLampModes lamps{};
        std::array<std::array<double,3>,7> pins{};
        std::uint32_t tag{},version{};
        std::uint8_t model_supply{};
        if (!r(tag)(version).ok || tag!=house::magic("HHMX") || (version!=1 && version!=2) ||
            !r(lamps)(pins).ok || (version==2 && (!r(model_supply).ok || model_supply>1))) return false;
        for (const auto mode : lamps) if (mode < -1 || mode > 1) return false;
        for (const auto& pin : pins) if (!finite(pin)) return false;
        lamps_ = lamps;
        status_.pins = pins;
        model_supply_=model_supply!=0;
        supply_sent_=false;
        supply_pending_.reset();
        connection_sent_.reset();
        return true;
    }
    const char* name_cstr() const noexcept override { return "Frame multiplexer"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 16; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 1) return {ToolPortKind::Argument,1.f,.5f,source_names[0],8};
        if (pin == 11) return {ToolPortKind::Return,11.f,.5f,"still order",sizeof(StillOrder)};
        if (pin == 12) return {ToolPortKind::Argument,12.f,.5f,"still result",sizeof(StillResult)};
        if (pin == 13) return {ToolPortKind::Argument,13.f,.5f,"still",8};
        if (pin == 15) return {ToolPortKind::Return,15.f,.5f,"DB25 seated",sizeof(std::int32_t)};
        if (pin == 14) return {ToolPortKind::Return,14.f,.5f,"model supply",sizeof(HalSupply)};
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
        if(ports.connected && ports.connected(ports.host,15)) {
            const std::int32_t connected=ports.connected(ports.host,6)!=0;
            if((!connection_sent_ || *connection_sent_!=connected) && ports.can_publish(ports.host,15,1) &&
               ports.publish(ports.host,15,&connected,sizeof(connected)))connection_sent_=connected;
        }
        std::size_t got{};
        // The HAL model service receives this same supply stream. Preserve
        // each power transition, even if its FIFO is temporarily full.
        // A panel without that service keeps its existing supply behavior.
        const bool model_connected=model_supply_ && ports.connected && ports.connected(ports.host,14);
        if (model_connected) {
            if (!supply_sent_ && !supply_pending_) supply_pending_=supply_;
            if (supply_pending_ && ports.can_publish(ports.host,14,1) &&
                ports.publish(ports.host,14,&*supply_pending_,sizeof(HalSupply))) {
                supply_sent_=true;
                supply_pending_.reset();
            }
        } else {
            supply_sent_=false;
            supply_pending_.reset();
        }
        for (HalSupply supply{}; (!model_connected || (!supply_pending_ && ports.can_publish(ports.host,14,1))) &&
             ports.consume(ports.host,8,&supply,sizeof(supply),&got);) {
            if (got!=sizeof(supply)) continue;
            supply_=supply;
            if (model_connected && !ports.publish(ports.host,14,&supply_,sizeof(HalSupply)))
                supply_pending_=supply_;
        }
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
            // Keys 7 to 10: a still of the Video Mixer's feed 0 to 3 (0 the Resident's camera), spooled to the Phong
            // renderer over HAL's RJ45; its result (pin 12) and the still itself (pin 13) come back the same way.
            if (powered && got == sizeof(key) && key >= 7 && key <= 10) {
                const StillOrder order{++still_serial_,key-7};
                if (!ports.publish(ports.host,11,&order,sizeof(order))) --still_serial_;
                continue;
            }
            if (!powered || got != sizeof(key) || key < 0 || key > 6) continue;
            if (key == 6) status_.enabled = !status_.enabled && supply_.connected;
            else if (key == 5) { order_.clear(); latest_ = {}; status_.enabled = 0; }
            else if (std::erase(order_,int(key)) == 0) order_.push_back(int(key));
            ++status_.revision;
            dirty_ = true;
        }
        // The video source is the Resident's camera itself: pixel frames from the Video Mixer, the newest kept. Its frame
        // reaches the NN when the video key is on.
        for (std::uint64_t frame{}; ports.consume(ports.host,1,&frame,sizeof(frame),&got);) {
            if (got != sizeof(frame)) continue;
            if (!powered || !pixel_frame_valid(frame)) { if (frame) nodus_tensor_destroy(frame); continue; }
            if (video_) nodus_tensor_destroy(video_);
            video_ = frame;
            NodusTensorDesc d{};
            nodus_tensor_describe(frame,&d);
            latest_[0] = HalSource{++video_sequence_,0,{},std::uint32_t(d.shape[1]),std::uint32_t(d.shape[0]),0};
            if (std::ranges::find(order_,0) != order_.end()) dirty_ = true;
        }
        for (StillResult result{}; ports.consume(ports.host,12,&result,sizeof(result),&got);)
            if (got == sizeof(result)) last_still_ = result;
        for (std::uint64_t still{}; ports.consume(ports.host,13,&still,sizeof(still),&got);) {
            if (got != sizeof(still) || !still) continue;
            if (still_) nodus_tensor_destroy(still_);
            still_ = still;   // the newest still HAL holds (a BMP file's bytes)
        }
        for (int i = 1; i < 5; ++i)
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
    std::optional<std::int32_t> connection_sent_;
    std::optional<HalSupply> supply_pending_;
    bool model_supply_{}, supply_sent_{};
    HalStatus status_{}, sent_{};
    std::vector<int> order_;
    std::array<HalSource,5> latest_{};
    std::uint64_t video_{}, video_sequence_{}, still_serial_{}, still_{};
    StillResult last_still_{};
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

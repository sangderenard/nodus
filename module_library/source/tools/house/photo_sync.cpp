// The Bright Studio's photo rack (photo_sync.h). Machine code: compiled with STUDIO_MACHINE_ROW.
#include "photo_sync.h"

#include "common/tensors/abstraction/tensor_abi.h"
#include "tool_api.h"

#include <deque>
#include <iomanip>
#include <sstream>

namespace studio::machines {
namespace {

class PhotoSync final : public ITool {
public:
    ~PhotoSync() override { drop(); }
    const char* id_cstr() const noexcept override { return "photo_sync"; }
    const char* name_cstr() const noexcept override { return "Photo sync"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override { drop(); }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // The switches and toggles are kept where they were put.
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        if (!s_.deserialize(in)) return false;
        drop();
        sent_.clear();
        return true;
    }
    int32_t row_port_count() const override { return 6; }
    ToolRowPort row_port(int32_t pin) const override {
        switch (pin) {
        case 0: return {ToolPortKind::Argument, 0.f, .15f, "photo order", 8};
        case 1: return {ToolPortKind::Return, 1.f, .2f, "shutter", 8};
        case 2: return {ToolPortKind::Argument, 0.f, .5f, "photo", sizeof(PhotoTaken)};
        case 3: return {ToolPortKind::Return, 1.f, .5f, "photo taken", sizeof(PhotoTaken)};
        case 4: return {ToolPortKind::Argument, 0.f, .85f, "controls", sizeof(PhotoRackPress)};
        default: return {ToolPortKind::Return, 1.f, .8f, "lamp levels", 8};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        for (PhotoRackPress p{}; ports.consume(ports.host, 4, &p, sizeof(p), &used);)
            if (used == sizeof(p)) press(p);
        for (PhotoTaken t{}; ports.consume(ports.host, 2, &t, sizeof(t), &used);)
            if (used == sizeof(t)) { taken_.push_back(t); if (away_) --away_; }
        for (std::uint64_t order{}; ports.consume(ports.host, 0, &order, sizeof(order), &used);)
            if (used == sizeof(order) && order) orders_.push_back(order);

        if (left_ > 0) --left_;
        if (!orders_.empty() && !firing_) { firing_ = true; left_ = s_.settle; }
        else if (firing_ && !left_ && !orders_.empty() && ports.can_publish(ports.host, 1, 1) &&
                 ports.publish(ports.host, 1, &orders_.front(), sizeof(std::uint64_t))) { orders_.pop_front(); ++away_; }
        else if (firing_ && !left_ && orders_.empty() && !away_) firing_ = false;

        while (!taken_.empty() && ports.can_publish(ports.host, 3, 1) && ports.publish(ports.host, 3, &taken_.front(), sizeof(PhotoTaken)))
            taken_.pop_front();
        if (const auto now = levels(); now != sent_ && ports.can_publish(ports.host, 5, 1) && send(ports, now)) sent_ = now;
    }

private:
    void drop() {
        for (const auto order : orders_) nodus_tensor_destroy(order);
        for (const auto& t : taken_) if (t.image) nodus_tensor_destroy(t.image);
        orders_.clear();
        taken_.clear();
        firing_ = false;
        left_ = away_ = 0;
    }
    void press(const PhotoRackPress& p) {
        const auto i = std::size_t(p.index);
        if (p.kind == PhotoRackPress::lamp && p.index >= 0 && i < s_.lamps.size()) s_.lamps[i].on = !s_.lamps[i].on;
        else if (p.kind == PhotoRackPress::output && p.index >= 0 && i < s_.outputs.size()) s_.outputs[i] = !s_.outputs[i];
        else if (p.kind == PhotoRackPress::test && !firing_) { firing_ = true; left_ = s_.settle; }
    }
    std::string levels() const {
        std::ostringstream lines;
        lines << std::setprecision(9);
        for (const auto& l : s_.lamps) {
            const bool flash = l.output > 0, fires = flash && firing_ && std::size_t(l.output) <= s_.outputs.size() && s_.outputs[std::size_t(l.output) - 1];
            lines << std::quoted(l.group) << ' ' << (!l.on ? 0. : flash && !fires ? s_.rest : 1.) << '\n';
        }
        return lines.str();
    }
    static bool send(const ToolRowPortAccess& ports, const std::string& text) {
        const std::uint64_t shape = text.size();
        const auto tensor = shape ? nodus_tensor_create(NODUS_DTYPE_U8, 1, &shape) : 0;
        if (!tensor) return false;
        if (nodus_tensor_write(tensor, 0, text.data(), text.size()) == std::int64_t(text.size()) && ports.publish(ports.host, 5, &tensor, sizeof(tensor)))
            return true;
        nodus_tensor_destroy(tensor);
        return false;
    }

    PhotoSyncSettings s_;
    std::deque<std::uint64_t> orders_;     // waiting for the flash
    std::deque<PhotoTaken> taken_;         // on their way back to the desk
    int away_{};                           // orders the renderer has
    int left_{};                           // runs until the flash's light is there
    bool firing_{};
    std::string sent_;
};

}  // namespace

ITool* make_photo_sync() { return new PhotoSync(); }

}  // namespace studio::machines

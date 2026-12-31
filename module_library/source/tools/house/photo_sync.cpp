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
    int32_t row_port_count() const override { return 6 + 4 * (s_.cameras - 1); }
    ToolRowPort row_port(int32_t pin) const override {
        switch (pin) {
        case 0: return {ToolPortKind::Argument, 0.f, .15f, "photo order", 8};
        case 1: return {ToolPortKind::Return, 1.f, .2f, "shutter", 8};
        case 2: return {ToolPortKind::Argument, 0.f, .5f, "photo", sizeof(PhotoTaken)};
        case 3: return {ToolPortKind::Return, 1.f, .5f, "photo taken", sizeof(PhotoTaken)};
        case 4: return {ToolPortKind::Argument, 0.f, .85f, "controls", sizeof(PhotoRackPress)};
        case 5: return {ToolPortKind::Return, 1.f, .8f, "lamp levels", 8};
        }
        static const char* names[4][7]{
            {"photo order 1", "photo order 2", "photo order 3", "photo order 4", "photo order 5", "photo order 6", "photo order 7"},
            {"shutter 1", "shutter 2", "shutter 3", "shutter 4", "shutter 5", "shutter 6", "shutter 7"},
            {"photo 1", "photo 2", "photo 3", "photo 4", "photo 5", "photo 6", "photo 7"},
            {"photo taken 1", "photo taken 2", "photo taken 3", "photo taken 4", "photo taken 5", "photo taken 6", "photo taken 7"}};
        const int kind = (pin - 6) % 4, camera = (pin - 6) / 4;
        const float at = float(pin) / float(row_port_count());
        const auto way = kind % 2 ? ToolPortKind::Return : ToolPortKind::Argument;
        return {way, kind % 2 ? 1.f : 0.f, at, names[kind][camera], std::uint32_t(kind < 2 ? 8 : sizeof(PhotoTaken))};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        for (PhotoRackPress p{}; ports.consume(ports.host, 4, &p, sizeof(p), &used);)
            if (used == sizeof(p)) press(p);
        for (int k = 0; k < s_.cameras; ++k) {
            for (PhotoTaken t{}; ports.consume(ports.host, first(k) + 2, &t, sizeof(t), &used);)
                if (used == sizeof(t)) { taken_.emplace_back(k, t); if (away_) --away_; }
            for (std::uint64_t order{}; ports.consume(ports.host, first(k), &order, sizeof(order), &used);)
                if (used == sizeof(order) && order) orders_.emplace_back(k, order);
        }

        if (left_ > 0) --left_;
        if (!orders_.empty() && !firing_) { firing_ = true; left_ = s_.settle; }
        else if (firing_ && !left_ && !orders_.empty()) {
            // The first order whose camera can take it: one that is busy does not hold up the others.
            for (auto at = orders_.begin(); at != orders_.end(); ++at) {
                const int shutter = first(at->first) + 1;
                if (!ports.can_publish(ports.host, shutter, 1) ||
                    !ports.publish(ports.host, shutter, &at->second, sizeof(at->second))) continue;
                orders_.erase(at);
                ++away_;
                break;
            }
        }
        else if (firing_ && !left_ && orders_.empty() && !away_) firing_ = false;

        for (auto at = taken_.begin(); at != taken_.end();) {
            const int back = first(at->first) + 3;
            if (ports.can_publish(ports.host, back, 1) && ports.publish(ports.host, back, &at->second, sizeof(PhotoTaken)))
                at = taken_.erase(at);
            else ++at;
        }
        if (const auto now = levels(); now != sent_ && ports.can_publish(ports.host, 5, 1) && send(ports, now)) sent_ = now;
    }

private:
    // The first of a camera's four pins: order, shutter, photo, photo taken.
    static int first(int camera) { return camera ? 6 + 4 * (camera - 1) : 0; }
    void drop() {
        for (const auto& [camera, order] : orders_) nodus_tensor_destroy(order);
        for (const auto& [camera, t] : taken_) if (t.image) nodus_tensor_destroy(t.image);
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
    std::deque<std::pair<int, std::uint64_t>> orders_;   // each camera's, waiting for the flash
    std::deque<std::pair<int, PhotoTaken>> taken_;       // on their way back
    int away_{};                           // orders the cameras have
    int left_{};                           // runs until the flash's light is there
    bool firing_{};
    std::string sent_;
};

}  // namespace

ITool* make_photo_sync() { return new PhotoSync(); }

}  // namespace studio::machines

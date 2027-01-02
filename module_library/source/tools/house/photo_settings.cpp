// The photo rack's control units (photo_settings.h). Machine code: compiled with STUDIO_MACHINE_ROW.
#include "photo_settings.h"
#include <cstdio>
#include <cstdlib>

#include "common/tensors/abstraction/tensor_abi.h"
#include "tool_api.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <optional>
#include <sstream>
#include <string_view>

namespace studio::machines {
namespace {

double* number(const ToolStackContext& context, const std::string& field) {
    std::uint64_t count{};
    const char* storage{};
    auto* value = context.object ? context.object->field(context.object->host, field.c_str(), &count, &storage) : nullptr;
    return value && count == 1 && storage && std::string_view(storage) == "float64" ? static_cast<double*>(value) : nullptr;
}
bool send_text(const ToolRowPortAccess& ports, int pin, const std::string& text) {
    if (!ports.can_publish(ports.host, pin, 1)) return false;
    const std::uint64_t size = text.size();
    const auto tensor = nodus_tensor_create(NODUS_DTYPE_U8, 1, &size);
    if (tensor && nodus_tensor_write(tensor, 0, text.data(), size) == std::int64_t(size) &&
        ports.publish(ports.host, pin, &tensor, sizeof(tensor))) return true;
    if (tensor) nodus_tensor_destroy(tensor);
    return false;
}

template <class Settings> class SettingsRow : public ITool {
public:
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }

protected:
    Settings s_;
};

class PhotoSettings final : public SettingsRow<PhotoSettingsSettings> {
public:
    const char* id_cstr() const noexcept override { return "photo_settings"; }
    const char* name_cstr() const noexcept override { return "Photo settings"; }
    bool deserialize(InputArchive& in) override { sent_.clear(); return s_.deserialize(in); }
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t) const override { return {ToolPortKind::Return, 1.f, .5f, "settings", 8}; }
    void execute_stack(ToolStackContext& context) override {
        std::ostringstream lines;
        lines << std::setprecision(17);
        for (const auto& c : s_.controls) {
            auto* value = number(context, c.field);
            if (value && std::isfinite(*value)) *value = std::clamp(*value, c.stops[0], c.stops[1]);
            const double at = value ? c.whole || !c.positions.empty() ? std::round(*value) : *value : 0.;
            if (!value || !std::isfinite(at) || (!c.positions.empty() && (at < 0. || at >= double(c.positions.size())))) {
                context.succeeded = false;
                return;
            }
            lines << "photo_setting " << c.name << ' ';
            if (at == c.start) lines << "null";
            else if (!c.positions.empty()) lines << c.positions[std::size_t(at)];
            else if (c.whole) lines << std::int64_t(at);
            else lines << at;
            lines << '\n';
        }
        context.succeeded = true;
        if (const auto text = lines.str(); context.row_ports && text != sent_ && send_text(*context.row_ports, 0, text)) {
            if (!sent_.empty() && std::getenv("NODUS_HOUSE_PHOTO_TRACE"))
                std::fprintf(stderr, "[photo settings] %s", text.c_str());
            sent_ = text;
        }
    }

private:
    std::string sent_;
};

class PhotoSettingsRoute final : public SettingsRow<PhotoSettingsRouteSettings> {
public:
    PhotoSettingsRoute() { settle(); }
    const char* id_cstr() const noexcept override { return "photo_settings_route"; }
    const char* name_cstr() const noexcept override { return "Photo settings route"; }
    bool deserialize(InputArchive& in) override {
        if (!s_.deserialize(in)) return false;
        settle();
        return true;
    }
    int32_t row_port_count() const override { return s_.units + s_.cameras; }
    ToolRowPort row_port(int32_t pin) const override {
        static const char* units[]{"lines_0", "lines_1", "lines_2", "lines_3", "lines_4", "lines_5", "lines_6", "lines_7"};
        static const char* cameras[]{"camera_0", "camera_1", "camera_2", "camera_3", "camera_4", "camera_5", "camera_6", "camera_7"};
        const float at = (float(pin) + .5f) / float(row_port_count());
        if (pin < s_.units) return {ToolPortKind::Argument, 0.f, at, units[pin], 8};
        return {ToolPortKind::Return, 1.f, at, cameras[pin - s_.units], 8};
    }
    void execute_stack(ToolStackContext& context) override {
        const auto* selected = number(context, s_.field);
        const double at = selected ? std::round(*selected) : -1.;
        context.succeeded = at >= 0. && at < double(s_.cameras);
        if (!context.succeeded || !context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        for (int unit = 0; unit < s_.units; ++unit)
            for (std::uint64_t tensor{}; ports.consume(ports.host, unit, &tensor, sizeof(tensor), &used);) {
                if (used != sizeof(tensor) || !tensor) continue;
                NodusTensorDesc d{};
                if (nodus_tensor_describe(tensor, &d) == NODUS_OK && d.dtype == NODUS_DTYPE_U8 && d.rank == 1 && d.total_bytes <= 65536) {
                    std::string text(std::size_t(d.total_bytes), ' ');
                    if (nodus_tensor_read(tensor, 0, text.data(), text.size()) == std::int64_t(text.size())) lines_[unit] = std::move(text);
                }
                nodus_tensor_destroy(tensor);
            }
        std::string all;
        for (const auto& lines : lines_) {
            if (lines.empty()) return;          // a unit has not spoken yet
            all += lines;
        }
        const auto camera = std::size_t(at);
        if (all != sent_[camera] && send_text(ports, s_.units + int(camera), all)) sent_[camera] = std::move(all);
    }

private:
    void settle() {
        lines_.assign(std::size_t(s_.units), {});
        sent_.assign(std::size_t(s_.cameras), {});
    }
    std::vector<std::string> lines_, sent_;    // each unit's last lines, and what each camera was last sent
};

}  // namespace

ITool* make_photo_settings() { return new PhotoSettings(); }
ITool* make_photo_settings_route() { return new PhotoSettingsRoute(); }

}  // namespace studio::machines

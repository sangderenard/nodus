// The Slime Core's law port. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "slime_law_port.h"

#include <cstring>
#include <string_view>

namespace studio::machines {
namespace {
class SlimeLawPortRow final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "slime_law_port"; }
    const char* name_cstr() const noexcept override { return "Slime law port"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::uint8_t take{};
        std::uint64_t count{};
        if (!house::open_settings(r, house::magic("HSLP"), 1) || !r(take)(count).ok || count > house::Reader::kMaxCount)
            return false;
        SlimeLawPortSettings read;
        read.take = take != 0;
        read.links.resize(std::size_t(count));
        for (auto& l : read.links) r(l.bytes)(l.row)(l.column);
        if (!r.ok) return false;
        settings_ = std::move(read);
        return true;
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = false;
        if (!context.object || !context.object->field) return;
        const auto& table = *context.object;
        std::uint64_t count{};
        const char* storage{};
        const auto* lane_field = static_cast<const std::int64_t*>(table.field(table.host, "lanes", &count, &storage));
        if (!lane_field || count < 1 || !storage || std::string_view(storage) != "int64" || *lane_field < 1) return;
        const auto lanes = std::uint64_t(*lane_field);
        for (const auto& l : settings_.links) {
            std::uint64_t bytes_count{}, column_count{};
            const char *bytes_storage{}, *column_storage{};
            auto* bytes = static_cast<std::uint8_t*>(table.field(table.host, l.bytes.c_str(), &bytes_count, &bytes_storage));
            auto* column = static_cast<double*>(table.field(table.host, l.column.c_str(), &column_count, &column_storage));
            const auto offset = std::uint64_t(l.row) * lanes * sizeof(double);
            if (!bytes || !column || !bytes_storage || !column_storage || std::string_view(bytes_storage) != "uint8" ||
                std::string_view(column_storage) != "float64" || column_count < lanes ||
                bytes_count < offset + lanes * sizeof(double))
                return;
            if (settings_.take) std::memcpy(bytes + offset, column, lanes * sizeof(double));
            else std::memcpy(column, bytes + offset, lanes * sizeof(double));
        }
        context.succeeded = true;
    }
private:
    SlimeLawPortSettings settings_;
};
}  // namespace

ITool* make_slime_law_port() { return new SlimeLawPortRow(); }
}  // namespace studio::machines

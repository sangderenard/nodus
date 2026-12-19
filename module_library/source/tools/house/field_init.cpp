// A table's field initializer. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "field_init.h"

#include "tool_api.h"

#include <string_view>

namespace studio::machines {
namespace {
std::uint64_t element_bytes(std::string_view storage) {
    if (storage == "float64" || storage == "int64" || storage == "uint64") return 8;
    if (storage == "float32" || storage == "int32" || storage == "uint32") return 4;
    if (storage == "int16" || storage == "uint16" || storage == "float16") return 2;
    if (storage == "uint8" || storage == "int8" || storage == "bool") return 1;
    return 0;
}

class FieldInit final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "field_init"; }
    const char* name_cstr() const noexcept override { return "Field initializer"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: the entries (magic 'HFIN', version 1; FieldInitSettings::serialize).
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::uint64_t count{};
        if (!house::open_settings(r, house::magic("HFIN"), 1) || !r(count).ok || count > house::Reader::kMaxCount) return false;
        FieldInitSettings next;
        next.entries.resize(std::size_t(count));
        for (auto& e : next.entries) {
            std::uint8_t zero{};
            r(e.field)(e.offset)(zero)(e.bytes);
            e.zero_rest = zero != 0;
        }
        if (!r.ok) return false;
        settings_ = std::move(next);
        return true;
    }
    int32_t row_port_count() const override { return 0; }
    ToolRowPort row_port(int32_t) const override { return {}; }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (settings_.entries.empty()) return;
        if (!context.object || !context.object->field) { context.succeeded = false; return; }
        const auto& object = *context.object;
        for (const auto& e : settings_.entries) {
            std::uint64_t count{};
            const char* storage{};
            auto* data = static_cast<char*>(object.field(object.host, e.field.c_str(), &count, &storage));
            const auto size = data && storage ? count * element_bytes(storage) : 0;
            if (!data || e.offset > size || e.bytes.size() > size - e.offset) { context.succeeded = false; continue; }
            if (e.zero_rest) std::memset(data, 0, std::size_t(size));
            if (!e.bytes.empty()) std::memcpy(data + e.offset, e.bytes.data(), e.bytes.size());
        }
    }

private:
    FieldInitSettings settings_;
};
} // namespace

ITool* make_field_init() { return new FieldInit; }
} // namespace studio::machines

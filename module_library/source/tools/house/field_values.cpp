// A table's starting values. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "field_values.h"

#include <algorithm>
#include <string_view>

namespace studio::machines {
namespace {
class FieldValuesRow final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "field_values"; }
    const char* name_cstr() const noexcept override { return "Starting values"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::uint64_t count{};
        if (!house::open_settings(r, house::magic("HFVL"), 1) || !r(count).ok || count > house::Reader::kMaxCount)
            return false;
        FieldValuesSettings read;
        read.fields.resize(std::size_t(count));
        for (auto& f : read.fields) {
            std::uint8_t every{};
            r(f.field)(f.values)(every);
            f.every = every != 0;
        }
        if (!r.ok) return false;
        settings_ = std::move(read);
        return true;
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (done_ || !context.object || !context.object->field) return;
        done_ = true;
        for (const auto& f : settings_.fields) {
            std::uint64_t count{};
            const char* storage{};
            auto* data = static_cast<double*>(context.object->field(context.object->host, f.field.c_str(), &count, &storage));
            if (!data || !storage || std::string_view(storage) != "float64" || f.values.empty()) continue;
            if (f.every) std::fill(data, data + count, f.values.front());
            else std::copy_n(f.values.begin(), std::min<std::uint64_t>(count, f.values.size()), data);
        }
    }
private:
    FieldValuesSettings settings_;
    bool done_{};
};
}  // namespace

ITool* make_field_values() { return new FieldValuesRow(); }
}  // namespace studio::machines

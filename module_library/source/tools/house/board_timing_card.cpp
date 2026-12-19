// A board's timing card. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "board_timing_card.h"

#include "tool_api.h"

#include <algorithm>
#include <string_view>

namespace studio::machines {
namespace {
class BoardTimingCard final : public ITool {
public:
    BoardTimingCard(std::string id, TimingCardLayout layout, std::string step_field)
        : id_(std::move(id)), step_field_(std::move(step_field)), layout_(std::move(layout)), fields_(layout_.initial) {
        buffers_.reserve(layout_.buffer_slot.size());
        for (const int slot : layout_.buffer_slot) buffers_.push_back(&fields_.at(static_cast<std::size_t>(slot)));
    }
    const char* id_cstr() const noexcept override { return id_.c_str(); }
    const char* name_cstr() const noexcept override { return "Board timing card"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // A Break row: a turn it declines skips the rest of the board's table.
    ToolFlow flow_role() const override { return ToolFlow::Break; }
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t) const override {
        return {ToolPortKind::Argument, 0.f, .5f, "room clock", static_cast<std::uint32_t>(sizeof(ClockSample))};
    }
    void execute_stack(ToolStackContext& context) override {
        context.flow_taken = true;
        context.succeeded = true;
        if (!context.row_ports || !layout_.law) return;
        const auto& ports = *context.row_ports;
        double step{};
        bool granted{};
        std::size_t used{};
        for (ClockSample sample{}; ports.consume(ports.host, 0, &sample, sizeof(sample), &used);) {
            if (used != sizeof(sample)) continue;
            field(layout_.clock) = sample.seconds;
            field(layout_.opportunity) = sample.opportunity;
            const int32_t scalar_extent{};
            layout_.law(buffers_.data(), &scalar_extent);
            for (const auto& [state, next] : layout_.retained) field(state) = field(next);
            if (field(layout_.run) != 0.) {
                granted = true;
                step += field(layout_.elapsed);
            }
        }
        if (!granted || !context.object) return;
        const auto& table = *context.object;
        std::uint64_t count{};
        const char* storage{};
        auto* dt = static_cast<double*>(table.field(table.host, step_field_.c_str(), &count, &storage));
        if (!dt || !storage || std::string_view(storage) != "float64") return;
        std::fill(dt, dt + count, step);
        context.flow_taken = false;
    }
private:
    double& field(int slot) { return fields_.at(static_cast<std::size_t>(slot)); }
    std::string id_, step_field_;
    TimingCardLayout layout_;
    std::vector<double> fields_;
    std::vector<void*> buffers_;
};
}  // namespace

ITool* make_board_timing_card(std::string id, TimingCardLayout layout, std::string step_field) {
    return new BoardTimingCard(std::move(id), std::move(layout), std::move(step_field));
}
}

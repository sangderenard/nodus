// Firmware of the fitted Go To PCB. Its four wires are the board's contacts.
#include "house/pather_signals.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "house/row_settings.h"
#include <optional>
#include <stdexcept>

namespace {
using namespace studio::navigation;
class GoTo final : public ITool {
    std::uint64_t active_{};
    std::optional<JourneyResult> receipt_;
public:
    const char* id_cstr() const noexcept override { return "go_to"; }
    const char* name_cstr() const noexcept override { return "Go To"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override { active_=0; receipt_.reset(); }
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w,house::magic("GOTO"),1);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        shutdown();
        return house::open_settings(r,house::magic("GOTO"),1);
    }
    int32_t row_port_count() const override { return 8; }
    ToolRowPort row_port(int32_t pin) const override {
        switch (pin) {
        case 0: return {ToolPortKind::Argument,0.f,.25f,"select",sizeof(FpsDestination)};
        case 1: return {ToolPortKind::Return,1.f,.25f,"order",sizeof(FpsDestination)};
        case 2: return {ToolPortKind::Argument,0.f,.75f,"arrival",sizeof(JourneyResult)};
        case 3: return {ToolPortKind::Return,1.f,.75f,"status",sizeof(JourneyResult)};
        case 4: return {ToolPortKind::Argument,0.f,.4f,"position",sizeof(Position)};
        case 5: return {ToolPortKind::Return,1.f,.4f,"observation",sizeof(Position)};
        case 6: return {ToolPortKind::Argument,0.f,.55f,"plan",sizeof(std::uint64_t)};
        case 7: return {ToolPortKind::Return,1.f,.55f,"route",sizeof(std::uint64_t)};
        default: return {};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if (!context.row_ports) return;
        const auto& p=*context.row_ports;
        std::size_t bytes{};
        Position position{};
        if (p.can_publish(p.host,5,1) && p.consume(p.host,4,&position,sizeof(position),&bytes) &&
            bytes==sizeof(position) && !p.publish(p.host,5,&position,sizeof(position)))
            throw std::runtime_error("Cannot relay Go To position");
        std::uint64_t plan{};
        if (p.can_publish(p.host,7,1) && p.consume(p.host,6,&plan,sizeof(plan),&bytes) &&
            bytes==sizeof(plan) && !p.publish(p.host,7,&plan,sizeof(plan))) {
            if (plan) nodus_tensor_destroy(plan);
            throw std::runtime_error("Cannot relay Go To route");
        }
        for (JourneyResult arrived{}; !receipt_ && p.consume(p.host,2,&arrived,sizeof(arrived),&bytes);)
            if (bytes==sizeof(arrived) && active_ && arrived.ticket==active_) receipt_=arrived;
        if (receipt_ && p.can_publish(p.host,3,1) && p.publish(p.host,3,&*receipt_,sizeof(*receipt_))) {
            receipt_.reset();
            active_=0;
        }
        FpsDestination chosen{};
        if (!active_ && p.can_publish(p.host,1,1) && p.consume(p.host,0,&chosen,sizeof(chosen),&bytes) &&
            bytes==sizeof(chosen) && chosen.ticket && chosen.room>=0 && chosen.object>=-1) {
            if (!p.publish(p.host,1,&chosen,sizeof(chosen))) throw std::runtime_error("Cannot send Go To order");
            active_=chosen.ticket;
        }
    }
};
}
HOUSE_ROW_PLUGIN(new GoTo)

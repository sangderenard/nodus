#include "house/game_platformer.h"
#include <algorithm>
#include <cmath>
#include <optional>
#include <random>

namespace studio::machines {

// The Game I/O console owns actor order and the provisional energy ledger.
// The memory card's managed-state owner must confirm each checkpoint,
// restoration or commitment before the corresponding ledger transition.
class GamePlatformer final : public ITool {
    struct Entry { std::uint64_t ticket; double seconds; };
    struct Pending { TurnMemoryOrder memory; TurnOrder action; bool sent{}; };
    TurnSpan span_{};
    std::vector<int> order_;
    std::size_t next_{};
    std::vector<Entry> provisional_;
    std::optional<Pending> pending_;
    std::optional<TurnPermit> permit_;
    std::optional<HouseClockOrder> clock_;
    double remaining_{}, reference_{}, span_reference_{};
    bool status_dirty_=true, ready_=true;

    int actor() const {return next_<order_.size()?order_[next_]:-1;}
    double spent() const {return span_.energy_seconds-remaining_;}
    void begin(TurnSpan span) {
        span_=span;order_.clear();next_=0;remaining_=span.energy_seconds;provisional_.clear();
        span_reference_=reference_;ready_=true;
        if (span.turn_based) {
            for (int i=0;i<platformer_players;++i) if (span.participants&(1u<<i)) order_.push_back(i);
            std::mt19937_64 random(span.seed);
            std::shuffle(order_.begin(),order_.end(),random);
            clock_=HouseClockOrder{HouseClockOrder::reference,-1,reference_};
            if (actor()>=0) {
                ready_=false;
                pending_=Pending{{span.ticket,span.ticket,span.ticket,std::uint32_t(actor()),
                    TurnMemoryAction::begin_span,actor(),0,span.energy_seconds},{}};
            }
        } else clock_=HouseClockOrder{HouseClockOrder::release_reference,-1,0.};
        status_dirty_=true;
    }
    void request(int who,TurnOrder order) {
        if (!span_.turn_based) {
            permit_=TurnPermit{order.ticket,who,order.action==TurnAction::spend&&std::isfinite(order.energy_seconds)&&order.energy_seconds>=0.?1u:0u,order.energy_seconds};
            return;
        }
        if (order.action==TurnAction::spend && std::isfinite(order.energy_seconds) &&
            order.energy_seconds>0. && order.energy_seconds<=remaining_) {
            pending_=Pending{{order.ticket,order.ticket,span_.ticket,std::uint32_t(who),TurnMemoryAction::checkpoint,
                who,0,span_.energy_seconds},order};
        } else if (order.action==TurnAction::undo && !provisional_.empty()) {
            pending_=Pending{{order.ticket,provisional_.back().ticket,span_.ticket,std::uint32_t(who),TurnMemoryAction::restore,
                who,0,span_.energy_seconds},order};
        } else if (order.action==TurnAction::accept) {
            const int following=next_+1<order_.size()?order_[next_+1]:-1;
            pending_=Pending{{order.ticket,span_.ticket,span_.ticket,std::uint32_t(who),TurnMemoryAction::commit,
                following,0,span_.energy_seconds},order};
        } else permit_=TurnPermit{order.ticket,who,0,0.};
    }
    void settle(TurnMemoryReceipt receipt) {
        if (!pending_ || !pending_->sent || receipt.ticket!=pending_->memory.ticket) return;
        const auto request=*pending_;
        pending_.reset();
        const auto who=int(request.memory.actor);
        double energy=0.;
        if (receipt.accepted) {
            switch (request.memory.action) {
            case TurnMemoryAction::begin_span:
                ready_=true;
                break;
            case TurnMemoryAction::checkpoint:
                energy=request.action.energy_seconds;
                provisional_.push_back({request.action.ticket,energy});
                remaining_-=energy;reference_+=energy;
                clock_=HouseClockOrder{HouseClockOrder::reference,-1,reference_};
                break;
            case TurnMemoryAction::restore:
                // The memory owner has already restored the world and clock.
                energy=provisional_.back().seconds;provisional_.pop_back();
                remaining_+=energy;reference_-=energy;
                clock_=HouseClockOrder{HouseClockOrder::reference,-1,reference_};
                break;
            case TurnMemoryAction::commit:
                provisional_.clear();++next_;remaining_=span_.energy_seconds;
                // The memory card has committed the complete time-indexed actor
                // track and restored the next actor's span base, or finalized
                // the world at the end of the last actor's span.
                reference_=actor()>=0?span_reference_:span_reference_+span_.energy_seconds;
                clock_=HouseClockOrder{HouseClockOrder::reference,-1,reference_};
                break;
            }
            status_dirty_=true;
        }
        if (request.memory.action!=TurnMemoryAction::begin_span)
            permit_=TurnPermit{receipt.ticket,who,receipt.accepted?1u:0u,energy};
    }
public:
    const char* id_cstr() const noexcept override {return "game_platformer";}
    const char* name_cstr() const noexcept override {return "Game platformer";}
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override {return platformer_status_pin+1;}
    ToolRowPort row_port(int32_t pin) const override {
        if (pin==0) return {ToolPortKind::Argument,0.f,.08f,"span",sizeof(TurnSpan)};
        static constexpr const char* sockets[]{"controller 1","controller 2","controller 3","controller 4",
            "bot 1","bot 2","bot 3","bot 4","bot 5","bot 6","bot 7","bot 8"};
        if (pin<=platformer_players) return {ToolPortKind::Argument,0.f,.1f+.055f*pin,sockets[pin-1],sizeof(TurnOrder)};
        if (pin==platformer_memory_receipt_pin) return {ToolPortKind::Argument,0.f,.9f,"memory receipt",sizeof(TurnMemoryReceipt)};
        if (pin==platformer_permit_pin) return {ToolPortKind::Return,1.f,.2f,"actor permit",sizeof(TurnPermit)};
        if (pin==platformer_memory_order_pin) return {ToolPortKind::Return,1.f,.4f,"memory order",sizeof(TurnMemoryOrder)};
        if (pin==platformer_clock_pin) return {ToolPortKind::Return,1.f,.65f,"world time",sizeof(HouseClockOrder)};
        return {ToolPortKind::Return,1.f,.9f,"turn state",sizeof(TurnStatus)};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded=true;
        if (!ctx.row_ports) return;
        const auto& p=*ctx.row_ports;
        std::size_t size{};
        // The two existing native connections carry time and permission.
        if (clock_ && p.can_publish(p.host,platformer_clock_pin,1) &&
            p.publish(p.host,platformer_clock_pin,&*clock_,sizeof(*clock_))) clock_.reset();
        if (!clock_ && permit_ && p.can_publish(p.host,platformer_permit_pin,1) &&
            p.publish(p.host,platformer_permit_pin,&*permit_,sizeof(*permit_))) permit_.reset();
        if (status_dirty_) {
            const TurnStatus status{span_.ticket,actor(),span_.turn_based,remaining_,spent(),reference_-span_reference_};
            if (p.can_publish(p.host,platformer_status_pin,1) &&
                p.publish(p.host,platformer_status_pin,&status,sizeof(status))) status_dirty_=false;
        }
        if (clock_ || permit_) return;
        if (pending_) {
            if (!pending_->sent) {
                pending_->sent=p.can_publish(p.host,platformer_memory_order_pin,1) &&
                    p.publish(p.host,platformer_memory_order_pin,&pending_->memory,sizeof(TurnMemoryOrder));
            } else {
                TurnMemoryReceipt receipt{};
                if (p.consume(p.host,platformer_memory_receipt_pin,&receipt,sizeof(receipt),&size) && size==sizeof(receipt)) settle(receipt);
            }
            return;
        }
        TurnSpan next{};
        if ((!span_.turn_based || actor()<0 || !ready_) && p.consume(p.host,0,&next,sizeof(next),&size) &&
            size==sizeof(next) && next.turn_based<=1 && std::isfinite(next.energy_seconds) && next.energy_seconds>=0.) {
            begin(next);return;
        }
        if (!ready_) return;
        // A blocked actor's FIFO is left alone. Human and bot ports have the same
        // packet and the same policy; there is no alternate direct control path.
        for (int who=0;who<platformer_players;++who) {
            if (span_.turn_based && who!=actor()) continue;
            TurnOrder order{};
            if (p.consume(p.host,who+1,&order,sizeof(order),&size) && size==sizeof(order)) {
                request(who,order);break;
            }
        }
    }
};
}
HOUSE_ROW_PLUGIN(new studio::machines::GamePlatformer())

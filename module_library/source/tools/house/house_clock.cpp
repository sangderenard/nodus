// The House Clock. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "house_clock.h"

#include "common/tensors/abstraction/tensor_abi.h"
#include "tool_api.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <limits>
#include <optional>

namespace studio::machines {
namespace {
std::uint64_t f64_tensor(const std::vector<double>& values) {
    const std::uint64_t shape[1]{values.size()};
    const auto h = nodus_tensor_create(NODUS_DTYPE_F64,1,shape);
    if (h && nodus_tensor_write(h,0,values.data(),values.size()*sizeof(double)) != std::int64_t(values.size()*sizeof(double))) {
        nodus_tensor_destroy(h);
        return 0;
    }
    return h;
}

class HouseClock final : public ITool {
public:
    HouseClock(const char* id, HouseClockConfig config)
        : id_(id), config_(std::move(config)), seconds_(config_.neighbors.size()), rates_(config_.neighbors.size(),1.),
          distances_(config_.neighbors.size(),-1) {}
    const char* id_cstr() const noexcept override { return id_; }
    const char* name_cstr() const noexcept override { return id_; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return house_clock_board_pin+int32_t(config_.board_rooms.size()); }
    ToolRowPort row_port(int32_t pin) const override {
        const auto at = .1f+.8f*float(pin)/float(row_port_count());
        constexpr auto sample = std::uint32_t(sizeof(ClockSample));
        switch (pin) {
        case 0: return {ToolPortKind::Argument,0.f,at,"player_place",sizeof(std::int64_t)};
        case 1: return {ToolPortKind::Return,1.f,at,"room_realtime",sample};
        case 2: return {ToolPortKind::Return,1.f,at,"room_proximity",sizeof(std::uint64_t)};
        case 3: return {ToolPortKind::Return,1.f,at,"structural_clock",sample};
        case 4: return {ToolPortKind::Return,1.f,at,"breakage_clock",sample};
        case 5: return {ToolPortKind::Argument,0.f,at,"orders",sizeof(HouseClockOrder)};
        case 6: return {ToolPortKind::Return,1.f,at,"status",sizeof(std::uint64_t)};
        default: {
            const auto board = std::size_t(pin - house_clock_board_pin);
            return {ToolPortKind::Return,1.f,at,
                    board < config_.board_names.size() ? config_.board_names[board].c_str() : "board_clock",sample};
        }
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::size_t bytes{};
        for (std::int64_t at{}; ports.consume(ports.host,0,&at,sizeof(at),&bytes);) select_player(at);
        double moved_game{};
        std::vector<double> moved(seconds_.size());
        for (HouseClockOrder order; ports.consume(ports.host,5,&order,sizeof(order),&bytes);) {
            if (bytes != sizeof(order)) continue;
            const bool placed = order.room >= 0 && std::size_t(order.room) < seconds_.size();
            switch (order.kind) {
            case HouseClockOrder::rate:
                if (placed) rates_[order.room] = std::clamp(std::ldexp(rates_[order.room],int(order.value)),1./64.,16.);
                break;
            case HouseClockOrder::priority: priority_ = !priority_; break;
            case HouseClockOrder::advance:
                if (order.room < 0) moved_game += order.value;
                else if (placed) moved[order.room] += order.value;
                break;
            case HouseClockOrder::reference: fixture_ = order.value; break;
            case HouseClockOrder::release_reference: fixture_.reset(); last_reference_.reset(); break;
            case HouseClockOrder::set_seconds: if (placed) seconds_[order.room] = order.value; break;
            }
            dirty_ = true;
        }
        // Game time advances by the tick the clock is given. A verification fixture replaces it.
        double elapsed = std::max(0.,context.dt);
        if (fixture_) {
            elapsed = last_reference_ ? std::max(0.,*fixture_-*last_reference_) : 0.;
            last_reference_ = fixture_;
        }
        game_seconds_ += elapsed+moved_game;
        for (std::size_t room = 0; room < seconds_.size(); ++room) seconds_[room] += elapsed*rate(room)+moved[room];
        const auto opportunity = double(context.tick_id);
        const auto send = [&](int pin, double seconds) {
            if (!ports.can_publish(ports.host,pin,1)) return;
            const ClockSample sample{seconds,opportunity};
            ports.publish(ports.host,pin,&sample,sizeof(sample));
        };
        if (config_.destination >= 0) send(1,seconds_[config_.destination]);
        if (config_.desk_room >= 0) for (int pin : {3,4}) send(pin,seconds_[config_.desk_room]);
        for (std::size_t board = 0; board < config_.board_rooms.size(); ++board) {
            const auto room = config_.board_rooms[board];
            send(house_clock_board_pin+int(board),room >= 0 ? seconds_[std::size_t(room)] : game_seconds_);
        }
        if (proximity_dirty_ && ports.can_publish(ports.host,2,1)) {
            const auto h = f64_tensor(std::vector<double>(distances_.begin(),distances_.end()));
            if (h && ports.publish(ports.host,2,&h,sizeof(h))) proximity_dirty_ = false;
            else if (h) nodus_tensor_destroy(h);
        }
        // Status: every tick the clocks move, so it is sent each tick the wire has room.
        if (ports.can_publish(ports.host,6,1)) {
            std::vector<double> status{game_seconds_,priority_ ? 1. : 0.,double(player_),
                                       last_reference_ ? *last_reference_ : std::numeric_limits<double>::quiet_NaN()};
            for (std::size_t room = 0; room < seconds_.size(); ++room) {
                status.push_back(seconds_[room]);
                status.push_back(rates_[room]);
                status.push_back(double(distances_[room]));
            }
            const auto h = f64_tensor(status);
            if (h && !ports.publish(ports.host,6,&h,sizeof(h))) nodus_tensor_destroy(h);
        }
        dirty_ = false;
    }
private:
    double rate(std::size_t room) const {
        return priority_ && distances_[room] >= 0 ? std::ldexp(rates_[room],-int(distances_[room])) : rates_[room];
    }
    void select_player(std::int64_t place) {
        if (place < 0 || std::size_t(place) >= config_.neighbors.size() || place == player_) return;
        player_ = place;
        proximity_dirty_ = true;
        std::ranges::fill(distances_,-1);
        distances_[place] = 0;
        std::deque<std::size_t> queue{std::size_t(place)};
        while (!queue.empty()) {
            const auto at = queue.front();
            queue.pop_front();
            for (const auto next : config_.neighbors[at]) {
                if (distances_[next] >= 0) continue;
                distances_[next] = distances_[at]+1;
                queue.push_back(next);
            }
        }
    }
    const char* id_;
    HouseClockConfig config_;
    std::vector<double> seconds_, rates_;
    std::vector<std::int64_t> distances_;
    double game_seconds_{};
    std::int64_t player_{-1};
    bool priority_{}, proximity_dirty_{}, dirty_{true};
    std::optional<double> fixture_, last_reference_;
};
class ClockLocation final : public ITool {
public:
    explicit ClockLocation(const char* id) : id_(id) {}
    const char* id_cstr() const noexcept override { return id_; }
    const char* name_cstr() const noexcept override { return id_; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t) const override {
        return {ToolPortKind::Return,1.f,.5f,"player_place",sizeof(std::int64_t)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports || !context.object) return;
        const auto& fields = *context.object;
        std::uint64_t count{};
        const char* storage{};
        const auto* at = static_cast<const std::int64_t*>(fields.field(fields.host,"at",&count,&storage));
        if (!at || count != 1 || *at == previous_) return;
        const auto& ports = *context.row_ports;
        if (ports.can_publish(ports.host,0,1) && ports.publish(ports.host,0,at,sizeof(*at))) previous_ = *at;
    }
private:
    const char* id_;
    std::int64_t previous_{-1};
};
} // namespace

ITool* make_clock_location(const char* id) { return new ClockLocation(id); }
ITool* make_house_clock(const char* id, HouseClockConfig config) { return new HouseClock(id,std::move(config)); }
} // namespace studio::machines

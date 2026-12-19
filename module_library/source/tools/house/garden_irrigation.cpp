// The garden's irrigation. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "garden_irrigation.h"
#include "board_timing_card.h"
#include "heavens_ephemeris.h"

#include "row_settings.h"

#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <utility>

namespace studio::machines {

const IrrigationModel::Profile& IrrigationModel::profile(int region) const {
    const auto card=std::ranges::find(soil_cards,region,&SoilCard::region);
    if (card==soil_cards.end()) return profiles.at("loam");
    if (card->board.empty()) return profiles.at(card->profile);
    return card->programmed ? *card->programmed : profiles.at("loam");
}

namespace {

class GardenIrrigation final : public ITool {
public:
    GardenIrrigation() { cable(); }
    const char* id_cstr() const noexcept override { return "garden_irrigation"; }
    const char* name_cstr() const noexcept override { return "Garden irrigation"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: the whole irrigation model, field by field (magic 'HGIR', version 1).
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("HGIR"), 1)) return false;
        w(m_.slots)(m_.regulated)(m_.minimum)(m_.rating)(m_.coefficient)(m_.clock)(m_.remainder)(m_.flow)(m_.pressure)
            (m_.total)(m_.rain_mm_h)(m_.waiting)(m_.open);
        w(std::uint64_t(m_.soil_cards.size()));
        for (const auto& card : m_.soil_cards)
            w(card.region)(card.profile)(card.board)(card.programmed.has_value())(card.programmed.value_or(IrrigationModel::Profile{}));
        w(std::uint64_t(m_.profiles.size()));
        for (const auto& [name, p] : m_.profiles) w(name)(p);
        w(std::uint64_t(m_.regions.size()));
        for (const auto& [number, r] : m_.regions) w(number)(r);
        w(std::uint64_t(m_.rim.size()));
        for (const auto& [number, litres] : m_.rim) w(number)(litres);
        return w.ok;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        IrrigationModel m;
        if (!house::open_settings(r, house::magic("HGIR"), 1) ||
            !r(m.slots)(m.regulated)(m.minimum)(m.rating)(m.coefficient)(m.clock)(m.remainder)(m.flow)(m.pressure)
                (m.total)(m.rain_mm_h)(m.waiting)(m.open).ok)
            return false;
        std::uint64_t n{};
        if (!r(n).ok || n > house::Reader::kMaxCount) return false;
        for (std::uint64_t i = 0; i < n; ++i) {
            IrrigationModel::SoilCard card;
            bool has{};
            IrrigationModel::Profile p;
            if (!r(card.region)(card.profile)(card.board)(has)(p).ok) return false;
            if (has) card.programmed = p;
            m.soil_cards.push_back(std::move(card));
        }
        if (!r(n).ok || n > house::Reader::kMaxCount) return false;
        for (std::uint64_t i = 0; i < n; ++i) {
            std::string name;
            IrrigationModel::Profile p;
            if (!r(name)(p).ok) return false;
            m.profiles[name] = p;
        }
        if (!r(n).ok || n > house::Reader::kMaxCount) return false;
        for (std::uint64_t i = 0; i < n; ++i) {
            int number{};
            IrrigationModel::Region region;
            if (!r(number)(region).ok) return false;
            m.regions[number] = region;
        }
        if (!r(n).ok || n > house::Reader::kMaxCount) return false;
        for (std::uint64_t i = 0; i < n; ++i) {
            int number{};
            double litres{};
            if (!r(number)(litres).ok) return false;
            m.rim[number] = litres;
        }
        if (!valid(m)) return false;
        m_ = std::move(m);
        m_.save_due = false;
        cable();
        have_clock_ = started_ = false;
        outbox_.reset();
        return true;
    }
    int32_t row_port_count() const override { return 4 + 4 * int32_t(cabled_.size()); }
    ToolRowPort row_port(int32_t pin) const override {
        const float rows = float(row_port_count());
        const float y = (float(pin) + .5f) / rows;
        switch (pin) {
        case 0: return {ToolPortKind::Argument, 0.f, y, "room clock", std::uint32_t(sizeof(ClockSample))};
        case 1: return {ToolPortKind::Argument, 0.f, y, "orders", std::uint32_t(sizeof(IrrigationOrder))};
        case 2: return {ToolPortKind::Argument, 0.f, y, "weather", std::uint32_t(sizeof(SkyWeather))};
        case 3: return {ToolPortKind::Return, 1.f, y, "state", std::uint32_t(sizeof(IrrigationModel*))};
        default: break;
        }
        constexpr const char* names[]{"soil selector", "capacity", "infiltration", "drain"};
        const int which = (pin - 4) % 4;
        return {which ? ToolPortKind::Argument : ToolPortKind::Return, which ? 0.f : 1.f, y, names[which],
                std::uint32_t(sizeof(std::uint64_t))};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        bool changed = false;
        std::size_t used{};
        for (IrrigationOrder order{}; ports.consume(ports.host, 1, &order, sizeof(order), &used);)
            if (used == sizeof(order)) {
                if (obey(order)) m_.save_due = true;
                m_.answered = std::max(m_.answered, order.ticket);
                changed = true;
            }
        for (SkyWeather weather{}; ports.consume(ports.host, 2, &weather, sizeof(weather), &used);)
            if (used == sizeof(weather) && std::isfinite(weather.rain_mm_h)) m_.rain_mm_h = std::max(0., weather.rain_mm_h);
        // The soil cards' answers: a card's profile once all three of its outputs have come back.
        for (std::size_t c = 0; c < cabled_.size(); ++c) {
            auto& card = cabled_[c];
            for (int k = 0; k < 3; ++k)
                for (std::uint64_t packet{}; ports.consume(ports.host, 5 + 4 * int(c) + k, &packet, sizeof(packet), &used);) {
                    if (used != sizeof(packet) || !packet) continue;
                    double value{};
                    const bool read = nodus_tensor_read(packet, 0, &value, sizeof(value)) == int64_t(sizeof(value));
                    nodus_tensor_destroy(packet);
                    if (!read) continue;
                    card.answer[std::size_t(k)] = value;
                    card.heard |= 1 << k;
                }
            if (card.heard == 7) {
                card.heard = 0;
                const IrrigationModel::Profile profile{card.answer[0], card.answer[1], card.answer[2]};
                auto& soil = m_.soil_cards[card.index];
                if (profile.capacity > 0. && profile.infiltration >= 0. && profile.drain >= 0.) soil.programmed = profile;
                else soil.programmed.reset();
                changed = true;
            }
        }
        for (ClockSample sample{}; ports.consume(ports.host, 0, &sample, sizeof(sample), &used);) {
            if (used != sizeof(sample) || !std::isfinite(sample.seconds)) continue;
            if (have_clock_) m_.remainder += std::clamp(sample.seconds - last_clock_, 0., 1.);
            last_clock_ = sample.seconds;
            have_clock_ = true;
        }
        constexpr double dt = .25;
        while (m_.remainder + 1e-9 >= dt) {
            m_.remainder -= dt;
            step(dt);
            ask_ = changed = true;
        }
        if (!started_) started_ = ask_ = changed = true;
        // Each step asks every soil card for its bed's profile, by the bed's soil selector.
        if (ask_) {
            bool all = true;
            for (std::size_t c = 0; c < cabled_.size(); ++c) {
                const auto& soil = m_.soil_cards[cabled_[c].index];
                const double selector = soil.profile == "sand" ? 1. : soil.profile == "clay" ? 2. : 0.;
                const int pin = 4 + 4 * int(c);
                if (!soil.region) continue;
                if (!ports.can_publish(ports.host, pin, 1)) { all = false; continue; }
                const std::uint64_t shape[1]{1};
                const auto packet = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
                if (!packet || nodus_tensor_write(packet, 0, &selector, sizeof(selector)) != int64_t(sizeof(selector)) ||
                    !ports.publish(ports.host, pin, &packet, sizeof(packet))) {
                    if (packet) nodus_tensor_destroy(packet);
                    all = false;
                }
            }
            ask_ = !all;
        }
        if (changed) {
            outbox_ = std::make_unique<IrrigationModel>(m_);
            m_.save_due = false;
        }
        if (outbox_ && ports.can_publish(ports.host, 3, 1)) {
            auto* state = outbox_.release();
            if (!ports.publish(ports.host, 3, &state, sizeof(state))) delete state;
        }
    }
private:
    static bool valid(const IrrigationModel& m) {
        const auto finite = [](const IrrigationModel::Profile& p) {
            return std::isfinite(p.capacity) && std::isfinite(p.infiltration) && std::isfinite(p.drain);
        };
        if (!std::isfinite(m.regulated + m.minimum + m.rating + m.coefficient + m.clock + m.remainder + m.flow +
                           m.pressure + m.total + m.rain_mm_h) || m.remainder < 0. || m.rain_mm_h < 0.)
            return false;
        for (const auto& [name, p] : m.profiles)
            if (!finite(p) || p.capacity <= 0. || p.infiltration < 0. || p.drain < 0.) return false;
        for (const auto& [number, region] : m.regions)
            if (!std::isfinite(region.nozzle + region.area + region.phase + region.soil + region.surface +
                               region.applied + region.runoff + region.flow + region.pressure) || region.nozzle < 0. ||
                region.area < 0.)
                return false;
        for (const auto& [number, litres] : m.rim)
            if (!std::isfinite(litres) || litres < 0.) return false;
        for (const auto& slot : m.slots)
            if (slot.region && !m.regions.contains(slot.region)) return false;
        if (!m.regions.empty()) {
            if (m.coefficient <= 0. || m.rating <= 0. || !m.profiles.contains("loam")) return false;
        }
        for (const auto& card : m.soil_cards) {
            if (card.programmed && !finite(*card.programmed)) return false;
            if (!m.regions.empty() && card.board.empty() && !m.profiles.contains(card.profile)) return false;
        }
        return true;
    }
    void cable() {
        cabled_.clear();
        for (std::size_t i = 0; i < m_.soil_cards.size(); ++i)
            if (!m_.soil_cards[i].board.empty()) cabled_.push_back({i});
    }
    struct Cabled {
        std::size_t index{};
        std::array<double,3> answer{};
        int heard{};
    };
    // The game's hands. Returns whether the settings changed (and so want saving).
    bool obey(const IrrigationOrder& order) {
        auto& water = m_;
        const auto slot = std::size_t(std::max(0, order.slot));
        const int region = order.region;
        switch (order.kind) {
        case IrrigationOrder::open:
            water.open = order.value != 0.;
            return true;
        case IrrigationOrder::exchange: {
            if (slot >= water.slots.size() || (region && !water.regions.contains(region))) return false;
            auto& selected = water.slots[slot];
            if (selected.region == region) return false;
            const auto other = std::ranges::find(water.slots, region, &IrrigationModel::Slot::region);
            if (region && other != water.slots.end()) std::swap(selected.region, other->region);
            else {
                selected.region = region;
                if (region) water.regions.at(region).phase = water.clock;
            }
            return true;
        }
        case IrrigationOrder::run:
            if (slot < water.slots.size() && water.slots[slot].region)
                water.regions.at(water.slots[slot].region).phase = water.clock;
            return true;
        case IrrigationOrder::soil: {
            const std::string profile(order.profile, strnlen(order.profile, sizeof(order.profile)));
            if (slot >= water.soil_cards.size() || (region && !water.regions.contains(region)) ||
                !water.profiles.contains(profile)) return false;
            const auto other = std::ranges::find(water.soil_cards, region, &IrrigationModel::SoilCard::region);
            if (region && other != water.soil_cards.end() && other != water.soil_cards.begin() + std::ptrdiff_t(slot))
                return false;
            auto& card = water.soil_cards[slot];
            card.region = region;
            card.profile = profile;
            card.programmed.reset();
            for (auto& cabled : cabled_) if (cabled.index == slot) cabled.heard = 0;
            ask_ = true;
            return true;
        }
        case IrrigationOrder::rim:
            if (std::isfinite(order.value) && order.value >= 0.) water.rim[region] = order.value;
            return false;
        default:
            return false;
        }
    }
    // A quarter second of the sprinklers, the meter and the beds: the shell's step, moved here unchanged.
    void step(double dt) {
        auto& water = m_;
        water.clock += dt;
        water.flow = water.pressure = 0.;
        water.waiting = 0;
        std::vector<int> requests, admitted;
        for (const auto& slot : water.slots)
            if (slot.region && std::fmod(water.clock - water.regions.at(slot.region).phase, 90.) < 40.)
                requests.push_back(slot.region);
        std::ranges::sort(requests);
        const auto pressure = [&](double demand) {
            return std::min(water.regulated / (1. + std::pow(demand / water.coefficient, 2)),
                            std::pow(water.rating / demand, 2));
        };
        double demand = 0.;
        if (water.open && !requests.empty()) {
            const auto first = static_cast<std::size_t>(std::fmod(std::floor(water.clock / 4.), requests.size()));
            for (std::size_t i = 0; i < requests.size(); ++i) {
                const auto number = requests[(first + i) % requests.size()];
                const auto next = demand + water.regions.at(number).nozzle / 10.;
                if (pressure(next) < water.minimum) { ++water.waiting; continue; }
                admitted.push_back(number);
                demand = next;
            }
            if (demand > 0.) water.pressure = pressure(demand);
        }
        for (auto& [number, region] : water.regions) {
            const bool supplied = std::ranges::find(admitted, number) != admitted.end();
            region.waiting = water.open && !supplied && std::ranges::binary_search(requests, number);
            region.pressure = supplied ? water.pressure : 0.;
            region.flow = region.nozzle * std::sqrt(region.pressure / 100.);
            water.flow += region.flow;
            const auto delivered = region.flow * dt;
            region.applied += delivered;
            region.surface += delivered + region.area * water.rain_mm_h * (dt / 3600.);
            const auto& profile = water.profile(number);
            const auto absorbed = std::min({region.surface, region.area * profile.infiltration * dt,
                                            std::max(0., region.area * profile.capacity - region.soil)});
            region.soil = (region.soil + absorbed) * (1. - std::min(1., profile.drain * dt / profile.capacity));
            region.surface -= absorbed;
            const auto found = water.rim.find(number);
            const auto overflow = std::max(0., region.surface - (found == water.rim.end() ? 0. : found->second));
            region.surface -= overflow;
            region.runoff += overflow;
        }
        water.total += water.flow * dt;
        if (std::fmod(water.clock, 10.) == 0.) water.save_due = true;
    }

    IrrigationModel m_;
    std::vector<Cabled> cabled_;
    std::unique_ptr<IrrigationModel> outbox_;
    double last_clock_{};
    bool have_clock_{}, started_{}, ask_{};
};

}

ITool* make_garden_irrigation() { return new GardenIrrigation(); }

}

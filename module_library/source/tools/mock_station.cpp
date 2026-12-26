// mock_station: a source, a work station or a sink whose work, unevenness and traffic are set, and which counts what it
// took, sent and was refused itself. Networks of them are the test graphs whose true numbers are known
// (tests/mock_network_test.cpp); no machine of the house has one.
#include "mock_station.h"

#include <chrono>
#include <cmath>
#include <mutex>

namespace {
using Clock = std::chrono::steady_clock;
std::uint64_t now_us() { return std::uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count()); }

class MockStation final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "mock_station"; }
    const char* name_cstr() const noexcept override { return "Mock station"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return mock::kIns + mock::kOuts; }
    ToolRowPort row_port(int32_t pin) const override {
        static constexpr const char* names[]{"in 1", "in 2", "in 3", "out 1", "out 2"};
        if (pin < 0 || pin >= row_port_count()) return {};
        const bool in = pin < mock::kIns;
        return {in ? ToolPortKind::Argument : ToolPortKind::Return, in ? 0.f : 1.f, .2f + .25f * float(in ? pin : pin - mock::kIns), names[pin], 8};
    }
    // Read while it runs as well: a run is short, and the numbers of one are whole.
    bool serialize(OutputArchive& out) const override { std::lock_guard lock(mutex_); return s_.write(out); }
    bool deserialize(InputArchive& in) override {
        std::lock_guard lock(mutex_);
        if (!s_.read(in)) return false;
        woke_us_ = now_us();            // what was sent before says nothing about the time from here on
        due_us_ = 0;
        since_ = 0;
        return true;
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        const auto* ports = context.row_ports;
        if (!ports || !ports->publish || !ports->consume) return;
        std::lock_guard lock(mutex_);
        ++s_.counts.runs;
        if (s_.settings.role == mock::source) return emit(*ports);
        for (std::uint32_t k = 0; k < s_.settings.takes && job(*ports); ++k) {}
    }

private:
    mutable std::mutex mutex_;
    mock::State s_;
    std::uint64_t woke_us_ = now_us(), due_us_ = 0, since_ = 0;      // since_: jobs since it was loaded

    double chance() {
        s_.random = mock::spin(1, s_.random ? s_.random : s_.settings.seed | 1);
        return double(s_.random >> 11) * 0x1p-53;
    }
    void toil() {
        const auto& set = s_.settings;
        const double us = set.mean_us * (1 - set.spread + (set.spread > 0 ? set.spread * -std::log1p(-chance()) : 0));
        if (!(us > 0)) return;
        const auto a = Clock::now();
        volatile std::uint64_t keep = mock::spin(std::uint64_t(us * set.loops_us), s_.random | 1);
        (void)keep;
        s_.counts.spun_ns += std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - a).count());
    }
    static bool joined(const ToolRowPortAccess& ports, int out) { return !ports.connected || ports.connected(ports.host, mock::kIns + out); }
    void send(const ToolRowPortAccess& ports, std::uint64_t born) {
        for (int o = 0; o < mock::kOuts; ++o) {
            if (!joined(ports, o)) continue;
            const std::uint64_t p = mock::packet(born, s_.counts.sent[std::size_t(o)]);
            ++(ports.publish(ports.host, mock::kIns + o, &p, sizeof(p)) ? s_.counts.sent : s_.counts.refused)[std::size_t(o)];
        }
    }
    bool room(const ToolRowPortAccess& ports) const {
        if (s_.settings.insists || !ports.can_publish) return true;
        for (int o = 0; o < mock::kOuts; ++o) if (joined(ports, o) && !ports.can_publish(ports.host, mock::kIns + o, 1)) return false;
        return true;
    }
    void emit(const ToolRowPortAccess& ports) {
        const auto& set = s_.settings;
        const auto now = now_us();
        if (set.period_us > 0) {
            if (!due_us_) due_us_ = now;
            if (now < due_us_) return;
            // Behind by more than a few, those are left out: a graph that stood still is not handed all it missed.
            const auto period = std::uint64_t(set.period_us);
            due_us_ = std::max(due_us_ + period, now > 4 * period ? now - 4 * period : 0);
        }
        for (std::uint32_t k = 0; k < set.burst; ++k) {
            if (set.limit && s_.counts.jobs >= set.limit) return;
            if (!room(ports)) { ++s_.counts.blocked; return; }
            ++s_.counts.jobs;
            toil();
            send(ports, now_us());
        }
    }
    bool take(const ToolRowPortAccess& ports, std::size_t i) {
        if (s_.has[i]) return true;
        std::uint64_t p = 0;
        std::size_t got = 0;
        if (!ports.consume(ports.host, std::int32_t(i), &p, sizeof(p), &got) || got != sizeof(p)) return false;
        ++s_.counts.taken[i];
        s_.counts.missed[i] += (p - s_.next[i]) & 0xffff;
        s_.next[i] = (p + 1) & 0xffff;
        s_.held[i] = p >> 16;
        s_.has[i] = 1;
        return true;
    }
    bool job(const ToolRowPortAccess& ports) {
        const auto& set = s_.settings;
        std::uint64_t born = ~0ull;
        bool all = true, some = false;
        const bool seeded = (set.reseeds ? since_ : s_.counts.jobs) < set.seeds;
        for (std::size_t i = 0; i < set.inputs; ++i) {
            if (seeded && i + 1 == set.inputs) continue;
            if (set.any && some) break;
            const bool has = take(ports, i);
            all = all && has;
            some = some || has;
            if (has && (set.any || !i)) born = s_.held[i];      // a joined job's age is its first input's: what comes round a loop is older each time
        }
        if (set.any ? !some : !all) return false;
        if (!room(ports)) { ++s_.counts.blocked; return false; }
        s_.has = {};
        ++s_.counts.jobs;
        ++since_;
        toil();
        if (set.role == mock::sink) {
            const auto now = now_us();
            if (born != ~0ull && born >= (woke_us_ & 0xffffffffffffull) && now >= born) {
                ++s_.counts.ages; s_.counts.age_us += now - born;
                s_.counts.oldest_us = std::max(s_.counts.oldest_us, now - born);
            }
        } else send(ports, born == ~0ull ? now_us() : born);
        return true;
    }
};
}  // namespace

HOUSE_ROW_PLUGIN(new MockStation())

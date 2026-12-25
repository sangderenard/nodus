#pragma once
// What a mock station is told to do and what it did (mock_station.cpp): a network of them has traffic whose true numbers
// are known without the edge meter, because every station counts its own.
#include "house/row_settings.h"

#include <array>
#include <cstdint>

namespace mock {
enum Role : std::uint32_t { source = 0, work = 1, sink = 2 };
constexpr int kIns = 3, kOuts = 2;

struct Settings {
    std::uint32_t role = work;
    std::uint32_t inputs = 1;          // pins 0.. it reads
    std::uint32_t any = 0;             // 0: a job takes one packet from every input; 1: from whichever has one
    std::uint32_t takes = 1;           // the most jobs in one run
    std::uint32_t insists = 0;         // 1: it sends whether there is room or not; 0: a job waits for room
    std::uint32_t seeds = 0;           // the jobs that begin without their last input, so that a loop starts
    std::uint32_t reseeds = 0;         // 1: so many again each time it is loaded. A saved canvas has nothing of its cables'
                                       // packets: a loop that was running stands still in a copy unless somebody does this
    std::uint32_t burst = 1;           // a source: packets each time
    float mean_us = 0, spread = 0;     // the work of a job; spread 0 always that, 1 as uneven as chance arrivals
    float period_us = 0;               // a source: between times; 0 each run
    float loops_us = 1;                // rounds of the work's own loop that make a microsecond here, measured once
    std::uint64_t limit = 0;           // a source: packets in all; 0 no end
    std::uint64_t seed = 1;
};

struct Counts {
    std::uint64_t runs = 0, jobs = 0, blocked = 0, spun_ns = 0;
    std::array<std::uint64_t, kIns> taken{}, missed{};      // missed: gaps in the numbers a path's packets carry
    std::array<std::uint64_t, kOuts> sent{}, refused{};
    std::uint64_t ages = 0, age_us = 0, oldest_us = 0;      // a sink: how long after its first packet a thing arrived
};

// A packet: when what it carries began, and its number on its own path.
constexpr std::uint64_t packet(std::uint64_t born_us, std::uint64_t number) { return born_us << 16 | (number & 0xffff); }

struct State {
    Settings settings;
    Counts counts;
    std::uint64_t random = 1;
    std::array<std::uint64_t, kIns> next{}, held{};
    std::array<std::uint8_t, 8> has{};
    bool write(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("MOCK"), 1) && w(settings)(counts)(random)(next)(held)(has).ok;
    }
    bool read(InputArchive& in) {
        house::Reader r{in};
        State s;
        if (!house::open_settings(r, house::magic("MOCK"), 1) || !r(s.settings)(s.counts)(s.random)(s.next)(s.held)(s.has).ok || s.settings.role > sink || s.settings.inputs > kIns ||
            !s.settings.takes || !(s.settings.loops_us > 0)) return false;
        *this = s;
        return true;
    }
};

// The work itself: a fixed number of rounds, so a core shared with another really does take longer.
inline std::uint64_t spin(std::uint64_t rounds, std::uint64_t x) {
    for (std::uint64_t k = 0; k < rounds; ++k) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; }
    return x;
}
}  // namespace mock

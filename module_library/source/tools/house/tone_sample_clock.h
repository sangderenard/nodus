#pragma once
// A tone generator's sample clock: the crystal that paces its audio blocks. Built in the machine target: it reads only
// its pins (its room's clock and the silent blocks the tensor mint lends it) and writes only its wires. It keeps the
// room clock's seconds since it last ran, and for every block period that has passed sends one block on each of its
// block wires to the tone generator's inputs. A full wire holds the block, and any wire not yet served, until the
// next turn.
#include "row_settings.h"

#include <cstdint>
#include <string>

struct ITool;

namespace studio::machines {
// Row "tone_sample_clock": settings (magic 'HTSC'): block_period_s, the period of one audio block, and outputs, how
// many block wires it drives. Pin 0 is its room's clock, pins 1..outputs its block wires, pins outputs+1.. one "blank"
// port per wire, wired from a tensor mint row's blank ports: the silent block each wire sends comes from there.
// The settings of the row "tone_sample_clock" (magic 'HTSC', version 1), in its own format: the row saves and reads
// through `write`, and the house build lays the row with `serialize`.
struct ToneSampleClockSettings {
    double block_period_s{1.};
    std::int32_t outputs{1};
    house::Writer& write(house::Writer& w) const { return w(block_period_s)(outputs); }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HTSC"),1) && write(w).ok;
    }
};
ITool* make_tone_sample_clock();
}

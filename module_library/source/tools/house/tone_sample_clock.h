#pragma once
// A tone generator's sample clock: the crystal that paces its audio blocks. Built in the machine target: it reads only
// its pin (its room's clock) and writes only its wires. It keeps the room clock's seconds since it last ran, and for
// every block period that has passed sends one block on each of its block wires to the tone generator's inputs. A
// full wire holds the block, and any wire not yet served, until the next turn.
#include <cstdint>
#include <string>

struct ITool;

namespace studio::machines {
// block: the handle of the silent block each input receives; outputs: how many block wires the clock drives.
ITool* make_tone_sample_clock(std::string id, double block_period_s, std::uint64_t block, int outputs);
}

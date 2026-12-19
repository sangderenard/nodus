#pragma once
// A board's timing card: the first row of the board's table, ahead of its chip. Built in the machine target: it reads
// only its pin (its room's clock) and its own table (the board's time step field), and runs its compiled card law on
// its own fields. On a turn its gate grants, it writes the clock's seconds since the board last ran into the step
// field ("dt" on a socketed board, "period_s" on a panel card) and lets the chip run; any other turn skips the board.
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

struct ITool;

namespace studio::machines {
// The card's compiled law and where its columns live in the card's own fields.
struct TimingCardLayout {
    using Law = void (*)(void**, const int32_t*);
    Law law{};
    std::vector<int> buffer_slot;               // law buffer -> field slot
    std::vector<double> initial;                // each slot's value when the card is fitted
    std::vector<std::pair<int,int>> retained;   // (state slot, its next slot): carried after each decision
    int clock{-1}, opportunity{-1}, run{-1}, elapsed{-1};
    int frequency{-1}, divisor{-1}, due{-1}, give_back{-1};   // a gate card's knobs and its turn's verdicts
};
// A clock reading on the card's pin: the seconds of the board's room clock, and the turn it was offered on.
struct ClockSample { double seconds{}, opportunity{}; };
ITool* make_board_timing_card(std::string id, TimingCardLayout layout, std::string step_field = "dt");
}

// A card asker: the desk a cabled card is asked from. A question arrives on its ask pin as one record; it sends each
// value on the cable to the card's input contact, collects one result from each output contact's cable, and sends
// the answer back as one record with the question's ticket. Machine code: compiled with STUDIO_MACHINE_ROW.
#pragma once

#include "row_settings.h"

#include <array>
#include <cstdint>
#include <string>

struct ITool;

namespace studio::machines {

struct CardAsk {
    static constexpr std::size_t capacity = 24;
    std::uint64_t ticket{};
    std::array<double,capacity> values{};   // in the card's input contact order
};

struct CardAnswer {
    std::uint64_t ticket{};
    std::array<double,CardAsk::capacity> values{};   // in the card's output contact order
};

// Pins: 0 asks in (CardAsk), 1 answers out (CardAnswer), then the card's inputs out and its results in
// (one-value f64 tensors). One question is on the card at a time; the others wait in order.
// Last the card's power good line (int32, optional): while it is 0 nothing is asked, and the question the card had is put again.
// The row "card_asker", made with no arguments; its settings are the card's input and output counts (default 1, 1),
// in the row's own format (magic 'HCAK', version 1) for whoever lays the row.
struct CardAskerSettings {
    int inputs{1}, outputs{1};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HCAK"), 1) && w(inputs)(outputs).ok;
    }
};
ITool* make_card_asker();

} // namespace studio::machines

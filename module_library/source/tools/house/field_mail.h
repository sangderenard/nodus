// A table's mail slot: a row in a machine's own table that takes mail on a wire and writes it into the table's
// fields (appends a line to a text mailbox, or sets a text, an int64 or a float64), and drains named reply
// mailboxes back out on its other wire. Machine code: compiled with STUDIO_MACHINE_ROW.
#pragma once

#include "row_settings.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {

struct FieldMail {
    // write_bytes: the text's bytes at byte offset i of a byte field; zero: clears a byte field; set_i32: i.
    enum Op : std::int32_t { append_text, set_text, set_i64, set_f64, write_bytes, zero, set_i32 };
    std::array<char,32> field{};
    std::int32_t op{};
    std::uint32_t length{};
    std::uint64_t tag{};                 // returned with a refusal
    std::int64_t i{};
    double d{};
    std::array<char,2048> text{};
};

struct FieldReport {
    enum Kind : std::int32_t { drained, refused };
    std::array<char,32> field{};
    std::int32_t kind{};
    std::uint32_t length{};
    std::uint64_t tag{};
    std::array<char,2048> text{};        // a drained mailbox, in pieces when it is longer
};

// A watched value: element `index` of a float64 field (or of the doubles a byte field holds), sent when it changes
// as mail setting `target` (a float64) in another table's mail slot.
struct FieldWatch { std::string source; std::size_t index{}; std::string target; };

// The settings of the row "field_mail": its saved bytes (magic 'HFML' v1): the drained mailbox names, then each
// watch's source, index and target.
struct FieldMailSettings {
    std::vector<std::string> drained;
    std::vector<FieldWatch> watches;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("HFML"), 1) || !w(drained)(std::uint64_t(watches.size())).ok) return false;
        for (const auto& watch : watches) w(watch.source)(std::uint64_t(watch.index))(watch.target);
        return w.ok;
    }
};

// Pins: 0 mail in (FieldMail), 1 reports out (FieldReport), 2 watched values out (FieldMail), 3 another table's
// watched values in (FieldMail).
// The row "field_mail", made with no arguments; its settings are the drained mailboxes and the watched values.
ITool* make_field_mail();

} // namespace studio::machines

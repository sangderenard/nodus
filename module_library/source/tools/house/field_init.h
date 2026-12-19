// A table's field initializer: the row that puts a machine's starting data into its table's fields. A machine's start
// prep (what its old boot poked into its fields once) is a row of its BIOS procedure (power_latch's flow_if(boot) ..
// flow_end), run each time the machine comes on. One duty: write what its settings hold into the table's own fields.
// Machine code: compiled with STUDIO_MACHINE_ROW.
#pragma once

#include "row_settings.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {

// Each entry names a field of the table and gives the bytes to put at byte `offset` in it (the field's own memory, so
// a float64 field takes the bytes of doubles, an int32 field the bytes of ints). `zero_rest` first clears the whole
// field, so a text field holds a text and its terminator. An entry that does not fit its field, or whose field the
// table's class does not declare, is refused (the row reports failure for that run and writes nothing of it).
struct FieldInitSettings {
    struct Entry {
        std::string field;
        std::uint64_t offset{};
        bool zero_rest{};
        std::string bytes;
    };
    std::vector<Entry> entries;

    FieldInitSettings& set_bytes(std::string field, std::string bytes, std::uint64_t offset = 0, bool zero_rest = false) {
        entries.push_back({std::move(field), offset, zero_rest, std::move(bytes)});
        return *this;
    }
    template <class T> FieldInitSettings& set(std::string field, const std::vector<T>& values, bool zero_rest = false) {
        std::string bytes(values.size() * sizeof(T), '\0');
        if (!values.empty()) std::memcpy(bytes.data(), values.data(), bytes.size());
        return set_bytes(std::move(field), std::move(bytes), 0, zero_rest);
    }
    template <class T> FieldInitSettings& set_one(std::string field, T value) { return set(std::move(field), std::vector<T>{value}); }
    // The magic 'HFIN', version 1: the entry count, then each entry's field, offset, zero_rest and bytes.
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("HFIN"), 1) || !w(std::uint64_t(entries.size())).ok) return false;
        for (const auto& e : entries) w(e.field)(e.offset)(std::uint8_t(e.zero_rest ? 1 : 0))(e.bytes);
        return w.ok;
    }
};

// The row "field_init", made with no arguments; its settings are a FieldInitSettings. No pins.
ITool* make_field_init();

} // namespace studio::machines

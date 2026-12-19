#pragma once
// The house's book of units (engine_toy/manufacture.py): every manufactured or purchased part's accounting: its make,
// model and version (the device), its lot, batch and serial (the production), when it was made, by which machine, on
// which order. The serial is the part's id and is issued once, house-wide, never again.
//
// The row "unit_register", made with no arguments. A fabricator that makes a part (a printer, a cutter, an etcher, a
// programmer, a winder, the woodshop, the engine shop, the office's purchase) puts a UnitOrder on pin 0 and takes the
// UnitReceipt off pin 1: the register issues the next serial, keeps the record, and answers on the same turn it reads
// the order (the receipt leaves in the same execute_stack that consumed the order). Orders are read only while the
// receipt wire has room, so a full wire stops the orders, not the book.
//  pin 0 unit orders in (UnitOrder), 1 unit receipts out (UnitReceipt).
// Its settings are its book: the next serial and every record (magic 'UNIT', version 1). The house builder lays the
// as-installed records from the export's map_unit lines; the row appends to the book as it issues, and saves the book.
#include "row_settings.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {
// The fields of a unit code are tokens: letters, digits, '_', '+' and '-' only; no field is empty. The code is
//   <make>:<model>:<version>:L<lot>:B<batch>:SN<serial>
// and a part's object path carries it in its last segment, after '@' (engine_toy/manufacture.py is its other end).
struct UnitRecord {
    std::string object, make, model, version, lot, batch, made_by, order;
    std::uint64_t serial{};
    double made{};
};
struct UnitOrder {
    std::int64_t ticket{};
    double made{};                      // game time it is made
    char object[128]{};                 // the object's path, without its unit segment
    char make[24]{}, model[32]{}, version[16]{}, lot[24]{}, batch[24]{};
    char made_by[64]{};                 // the machine that makes it (its identity in the house)
    char order[32]{};                   // the order that asked
};
struct UnitReceipt {
    std::int64_t ticket{}, result{};    // result: 0 issued, 1 refused (a field is empty or not a token), 2 book full
    std::uint64_t serial{};             // 0 unless issued
    char code[112]{};                   // the unit code, to be put after '@' in the object's last segment
};
inline constexpr std::uint64_t unit_book_capacity = 1u << 20;

// Whether a field is a token, and the code of a record; used by the row and by whoever lays the book.
inline bool unit_token(const std::string& field) {
    if (field.empty()) return false;
    return std::all_of(field.begin(), field.end(), [](unsigned char c) {
        return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '+' || c == '-';
    });
}
inline std::string unit_code(const UnitRecord& u) {
    return u.make + ":" + u.model + ":" + u.version + ":L" + u.lot + ":B" + u.batch + ":SN" + std::to_string(u.serial);
}

struct UnitRegisterSettings {
    std::uint64_t next_serial{1};
    std::vector<UnitRecord> records;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("UNIT"), 1)) return false;
        w(next_serial)(std::uint64_t(records.size()));
        for (const auto& r : records)
            w(r.object)(r.make)(r.model)(r.version)(r.lot)(r.batch)(r.made_by)(r.order)(r.serial)(r.made);
        return w.ok;
    }
};
ITool* make_unit_register_row();
} // namespace studio::machines

// A table's starting values: the first row of a table whose fields start from authored numbers (a timing card's
// enabled switch, a board's rated constants). On the first turn the table runs, it writes each value into its field of
// the table's object, once; every later turn it does nothing, so the table's own state is never written over. A canvas
// carries a table's fields' layout and never their values, so a run starts from these.
// Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#pragma once
#include "row_settings.h"
#include "tool_api.h"

#include <cstdint>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {
// One field's start: `every` writes values[0] into every element of the float64 field; otherwise the values are
// written one by one from the field's first element (a shorter list leaves the rest as they are).
struct FieldValue {
    std::string field;
    std::vector<double> values;
    bool every = true;
};
// The settings of the row "field_values": its saved bytes (magic 'HFVL' v1).
struct FieldValuesSettings {
    std::vector<FieldValue> fields;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("HFVL"), 1) || !w(std::uint64_t(fields.size())).ok) return false;
        for (const auto& f : fields) w(f.field)(f.values)(std::uint8_t(f.every ? 1 : 0));
        return w.ok;
    }
};
ITool* make_field_values();   // row "field_values": settings = FieldValuesSettings
}  // namespace studio::machines

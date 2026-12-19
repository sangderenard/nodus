#pragma once
// The Slime Core's law port: one duty, copying the integrator chip's stage buffers into the law's columns (feed) or the
// law's columns back into a stage buffer (take). The chip row works on byte fields (a Python row's ports are scalars or
// whole byte fields); the law rows work on float64 columns, so something has to carry a stage's lanes across, and that
// is this row, the one that knows the law's bound fields. Machine code: compiled with STUDIO_MACHINE_ROW.
//
// A link names a byte field, a row of it and a float64 column. The byte field holds `rows` rows of `lanes` doubles,
// row-major and packed to the ACTIVE lane count (the int64 field "lanes"); a column is the first `lanes` values of the
// law's field, whatever the field's own width (25 or 65536 lanes). A feed writes each link's column from its row; a
// take writes each link's row from its column. A link whose field is absent from the table is a refusal.
//   slime_core table, one stage of the step (see slime_core.cpp):
//     slime_stage | [feed] | law row | [take]      feed: rk_x -> the law's state inputs, controls -> its control inputs
//                                                  take: the law's derivative outputs -> rk_d
#include "row_settings.h"
#include "tool_api.h"

#include <cstdint>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {
struct SlimeLawLink {
    std::string bytes;          // the byte field (uint8)
    std::uint32_t row{};        // its row
    std::string column;         // the float64 column (a table field)
};
// The settings of the row "slime_law_port" (magic 'HSLP', version 1): take (0 feed, 1 take) and the links.
struct SlimeLawPortSettings {
    bool take{};
    std::vector<SlimeLawLink> links;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("HSLP"), 1)) return false;
        w(std::uint8_t(take ? 1 : 0))(std::uint64_t(links.size()));
        for (const auto& l : links) w(l.bytes)(l.row)(l.column);
        return w.ok;
    }
};
ITool* make_slime_law_port();   // row "slime_law_port": settings = SlimeLawPortSettings
}  // namespace studio::machines

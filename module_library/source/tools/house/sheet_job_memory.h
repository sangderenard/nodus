#pragma once
// The sheet motion board's job memory chip. It holds the prepared programs for the board's authored selector
// slots. When the machine is idle and the selector changes, it loads that slot's tapes and the head's origin
// into the existing motion chip's fields. PCB job memory and motion chip share this powered board.
#include "row_settings.h"

#include <string>
#include <vector>

struct ITool;

namespace studio::machines {
struct SheetJobProgram {
    std::string tape, next_tape;
    std::vector<double> origin;
    bool external{};   // a custom job needs a program from the Fabricator, and is not a prepared preset
};
struct SheetJobMemorySettings {
    std::vector<SheetJobProgram> jobs;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w,house::magic("SHJM"),1) || !w(std::uint64_t(jobs.size())).ok) return false;
        for (const auto& job : jobs) w(job.tape)(job.next_tape)(job.origin)(std::uint8_t(job.external));
        return w.ok;
    }
};
ITool* make_sheet_job_memory();
}

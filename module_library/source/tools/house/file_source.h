// A file as a source: the row whose one duty is to put a file's bytes on its pin as one u8 tensor, each time it runs.
// Placed in a machine's BIOS (power_latch's flow_if(boot) .. flow_end) it sends the file once each time the machine comes
// on; the row reads the file when it runs, as a file source's purpose is. Machine code: compiled with STUDIO_MACHINE_ROW.
#pragma once

#include "row_settings.h"

#include <string>

struct ITool;

namespace studio::machines {

// The file's path (UTF-8). The magic 'HFSR', version 1.
struct FileSourceSettings {
    std::string path;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HFSR"), 1) && w(path).ok;
    }
};

// The row "file_source", made with no arguments; its settings are a FileSourceSettings. Pin 0: the file out (a u8 tensor
// handle; one is sent each run it can, and a file that cannot be read sends nothing and the run fails).
ITool* make_file_source();

} // namespace studio::machines

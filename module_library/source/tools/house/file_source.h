// Deliver a file once per renderer session or power-up, retrying on backpressure.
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

// Pin 0 transfers one U8 tensor handle. Optional pin 1 reports the accepted write.
ITool* make_file_source();

} // namespace studio::machines

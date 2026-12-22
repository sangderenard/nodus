#pragma once
#include "row_settings.h"

namespace studio::machines {
// Saved catalogue adapter for the native session's actual zero-port job.
// Its existing GPU work row owns the manager thread and the ordinary ticket.
struct ArchiveJobBinding {
    std::string bound_id;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return !bound_id.empty() && house::open_settings(w,house::magic("ARJB"),1) && w(bound_id).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        return house::open_settings(r,house::magic("ARJB"),1) && r(bound_id).ok && !bound_id.empty();
    }
};
}

#pragma once
#include "row_settings.h"

namespace studio::machines {
// Saved catalogue adapter for the native session's actual zero-port job.
// Its existing GPU work row owns the manager thread and the ordinary ticket.
struct ArchiveJobBinding {
    std::string bound_id;
    bool browser_live{};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return !bound_id.empty() && house::open_settings(w,house::magic("ARJB"),browser_live?2:1) && w(bound_id).ok && (!browser_live||w(browser_live).ok);
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t magic{},version{};browser_live=false;
        return r(magic)(version).ok&&magic==house::magic("ARJB")&&(version==1||version==2)&&r(bound_id).ok&&!bound_id.empty()&&(version==1||r(browser_live).ok);
    }
};
}

#pragma once
#include "pather_signals.h"
#include "row_settings.h"

namespace studio::machines {
struct GoToViewSettings {
    std::vector<std::string> names;
    std::vector<std::array<std::int32_t,2>> addresses;  // room, object (-1 for a room)
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("GTVW"),1) && w(names)(addresses).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        return house::open_settings(r,house::magic("GTVW"),1) && r(names)(addresses).ok && names.size()==addresses.size();
    }
};
}

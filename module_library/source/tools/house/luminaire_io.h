#pragma once
#include "house/row_settings.h"
#include <string>
#include <utility>
#include <vector>

namespace studio::machines {
struct LuminaireSettings {
    std::string group, profile;
    std::vector<std::pair<std::string,double>> parameters;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w,house::magic("LUMI"),1)) return false;
        w(group)(profile)(std::uint64_t(parameters.size()));
        for (const auto& [name,value] : parameters) w(name)(value);
        return w.ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint64_t count{};
        if (!house::open_settings(r,house::magic("LUMI"),1) || !r(group)(profile)(count).ok || count>128) return false;
        parameters.resize(std::size_t(count));
        for (auto& [name,value] : parameters) r(name)(value);
        return r.ok && !group.empty() && !profile.empty();
    }
};
}

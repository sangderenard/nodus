#pragma once
#include "house/hal_panel.h"
#include "house/pather_signals.h"
#include "house/row_settings.h"

namespace studio::machines {
struct HalNavigationOrder {
    std::uint64_t ticket{};
    std::array<char,192> command{};
};
enum class HalNavigationStatus : std::uint32_t { refused, observed, arrived, blocked };
struct HalNavigationReply {
    std::uint64_t ticket{};
    HalNavigationStatus status{};
    std::int32_t room{-1},portal{-1};
    std::uint32_t reserved{};
    std::array<double,3> eye{};
    std::array<char,512> text{};
};
static_assert(sizeof(HalNavigationOrder)==200 && sizeof(HalNavigationReply)==560);
struct HalSupplySettings {
    std::uint64_t socket{};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};return house::open_settings(w,house::magic("HSUP"),1)&&w(socket).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};return house::open_settings(r,house::magic("HSUP"),1)&&r(socket).ok;
    }
};
ITool* make_hal_navigation();
ITool* make_hal_supply();
}

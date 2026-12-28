#pragma once

#include "text_adventure.h"
#include <house/house_map.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <span>

namespace nodus::oop {
using studio::navigation::PlayerJourneySeat;
struct PlayerTextOrder { PlayerJourneySeat seat{}; TextAdventureOrder order{}; };
struct PlayerTextReply { PlayerJourneySeat seat{}; TextAdventureReply reply{}; };
static_assert(sizeof(PlayerTextOrder) == 336 && sizeof(PlayerTextReply) == 16464);

// The fitted graph owns each control's target. Only HouseMap can supply the
// caller's role. Unknown controls are never a grant to a public seat.
enum class ControlPermission : std::uint8_t { unclassified, walk, object, rack };
inline constexpr std::string_view rack_refusal = "Guest seats cannot operate rack machines.";
struct PlayerTextSlot {
    std::size_t index;
    std::uint32_t room;
    bool guest;
    bool allows(ControlPermission permission) const {
        return !guest || permission == ControlPermission::walk || permission == ControlPermission::object;
    }
};

// Only HouseMap's active seat trailer authorizes a turn. Its occupant table
// also contains disconnected players whose saved positions must stay private.
inline std::optional<PlayerTextSlot> admitted_text_slot(std::span<const double> state,
        std::size_t capacity, std::size_t rooms, const PlayerJourneySeat& seat) {
    namespace s = studio::machines::map_state;
    namespace m = studio::machines::map_console;
    const auto whole = [](double n, std::size_t max) {
        return n >= 0 && n <= double(max) && std::floor(n) == n;
    };
    if (!seat.session || !seat.identity.front() || seat.identity.back() || !capacity || capacity > 4096 ||
        state.size() < s::header || state[s::capacity] != double(capacity) ||
        !whole(state[s::identity_bytes], 4096) || state[s::identity_bytes] < 2 ||
        !whole(state[s::count], capacity)) return {};
    const auto width = std::size_t(state[s::identity_bytes]);
    const auto stride = s::slot_values + width;
    const auto trailer = s::header + capacity * stride;
    if (state.size() < trailer + s::network_seat_header ||
        state[trailer] != s::network_camera_magic || state[trailer + 1] != 3 ||
        !whole(state[trailer + 2], capacity) || !whole(state[trailer + 5], capacity)) return {};
    const auto players = std::size_t(state[trailer + 5]);
    const auto start = trailer + s::network_seat_header;
    if (state.size() != start + players * s::network_seat_values +
            std::size_t(state[trailer + 2]) * s::network_camera_values) return {};
    for (std::size_t i = 0; i < players; ++i) {
        const auto at = start + i * s::network_seat_values;
        if (state[at + 1] != double(std::uint32_t(seat.session)) ||
            state[at + 2] != double(std::uint32_t(seat.session >> 32))) continue;
        if (!whole(state[at], capacity - 1) || state[at] >= state[s::count]) return {};
        const auto slot = std::size_t(state[at]);
        const auto entry = s::header + slot * stride;
        const auto id = state.subspan(entry + s::slot_values, width);
        const auto end = std::find(seat.identity.begin(), seat.identity.end(), '\0');
        const auto length = std::size_t(end - seat.identity.begin());
        if (length >= width || !std::equal(seat.identity.begin(), end, id.begin()) ||
            !std::all_of(end, seat.identity.end(), [](char c){return c == 0;}) ||
            !std::all_of(id.begin() + length, id.end(), [](double c){return c == 0;})) continue;
        if (!whole(state[entry], UINT32_MAX) ||
            (std::uint32_t(state[entry]) & (m::banned | m::frozen | m::unconscious)) ||
            !rooms || !whole(state[entry + 1], rooms - 1)) return {};
        return PlayerTextSlot{slot, std::uint32_t(state[entry + 1]),
                              bool(std::uint32_t(state[entry]) & m::guest)};
    }
    return {};
}
} // namespace nodus::oop

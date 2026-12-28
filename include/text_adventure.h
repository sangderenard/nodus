#pragma once

#include "generic_object.h"

#include <array>

namespace nodus::oop {

inline constexpr std::size_t text_adventure_choices = 8;
inline constexpr std::size_t text_adventure_label_bytes = 96;
inline constexpr std::size_t text_adventure_facts_per_choice = 3;
inline constexpr std::size_t text_adventure_scene_facts = text_adventure_choices;
inline constexpr std::size_t text_adventure_places = text_adventure_choices + 1;
inline constexpr std::size_t text_adventure_objects_per_place = 32;
inline constexpr std::size_t text_adventure_command_bytes = 256;
inline constexpr std::size_t text_adventure_paragraph_bytes = 16384;

struct TextAdventureOrder {
    std::uint64_t ticket{};
    std::array<char, text_adventure_command_bytes> command{};
};

inline constexpr std::size_t text_adventure_state_bytes = 16384;
inline constexpr std::size_t text_adventure_object_details_bytes = 65536;
inline constexpr std::size_t text_adventure_room_capacity = 64;
inline constexpr std::uint64_t text_adventure_progress = std::uint64_t{1} << 63;

struct TextAdventureRoom {
    std::array<char, text_adventure_label_bytes> label{};
    std::array<char, text_adventure_label_bytes> dimensions{};
    std::array<char, text_adventure_label_bytes> ground{};
    std::array<std::uint32_t, text_adventure_choices> adjacent{};
    std::uint32_t adjacent_count{};
    std::array<char, text_adventure_objects_per_place * text_adventure_label_bytes> objects{};
    std::uint32_t object_count{};
};


struct TextAdventureNarration {
    std::uint64_t ticket{};
    std::array<char, text_adventure_command_bytes> command{};
    std::array<char, text_adventure_paragraph_bytes> draft{};
    std::array<char, text_adventure_state_bytes> scene{};
};

struct TextAdventureReply {
    std::uint64_t ticket{};
    std::array<char, text_adventure_paragraph_bytes> paragraph{};
};

static_assert(sizeof(TextAdventureNarration) == 33032);
static_assert(sizeof(TextAdventureOrder) == 264 && sizeof(TextAdventureReply) == text_adventure_paragraph_bytes + 8);

// The faculty's class binding. It can own an object or view a table's
// existing TableObject using GenericObject's shared-storage constructor.
const ClassBinding& text_adventure_binding(bool object_details = true);

} // namespace nodus::oop

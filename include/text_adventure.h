#pragma once

#include "generic_object.h"

#include <array>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace nodus::oop {

inline constexpr std::size_t text_adventure_choices = 8;
inline constexpr std::size_t text_adventure_label_bytes = 96;
inline constexpr std::size_t text_adventure_facts_per_choice = 3;
inline constexpr std::size_t text_adventure_scene_facts = text_adventure_choices;
inline constexpr std::size_t text_adventure_places = text_adventure_choices + 1;
inline constexpr std::size_t text_adventure_objects_per_place = 32;
inline constexpr std::size_t text_adventure_command_bytes = 256;
inline constexpr std::size_t text_adventure_paragraph_bytes = 16384;

inline constexpr int text_adventure_service_pose(std::string_view operation) {
    if (operation=="remove" || operation=="service_remove_words") return 1;
    if (operation=="install" || operation=="service_install_words") return 2;
    return 0;
}

// The narrator's intrinsic script. It supplies language and examples only.
// Places, object headings, contents, actions and permissions belong to the
// objects on the map and the machines connected to this narrator.
namespace narrator_script {
inline constexpr char look[] = "look", help[] = "help", where[] = "where", exits[] = "exits",
    objects[] = "objects", inventory[] = "inventory", examine[] = "examine", go[] = "go", take[] = "take",
    vocabulary[] = "vocabulary";
inline constexpr std::string_view look_words[]{look, "l", "look around", "look here", "describe the room",
    "what do i see", "what can i see", "observe", "survey the room"};
inline constexpr std::string_view help_words[]{help, "?", "commands", "what can i do", "how do i play", "how to play"};
inline constexpr std::string_view where_words[]{where, "where am i", "location", "my location", "current location"};
inline constexpr std::string_view exit_words[]{exits, "directions", "where can i go", "destinations", "list exits",
    "ways out", "what exits are here"};
inline constexpr std::string_view object_words[]{objects, "list objects", "what is here", "what's here", "nearby", "targets",
    "what is nearby", "what's nearby", "show objects", "list nearby objects"};
inline constexpr std::string_view inventory_words[]{inventory, "i", "inv", "items", "what am i carrying", "what do i have",
    "show inventory", "check inventory", "list inventory", "belongings"};
inline constexpr std::string_view examine_words[]{"look at", "look inside", "look in", "what is inside", "what's inside",
    "what is in", "what's in", "what is on", "what's on", "what is", "what's", examine, "inspect", "describe",
    "search", "x", "look over", "check out", "look closely at", "take a look at", "tell me about"};
inline constexpr std::string_view travel_words[]{go, "walk", "move", "head", "travel", "approach", "go over to",
    "step toward", "walk up to", "make for"};
inline constexpr std::string_view take_words[]{"pick up", take, "get", "grab", "collect"};
inline constexpr std::string_view vocabulary_words[]{vocabulary, "vocab", "words", "list vocabulary", "list commands",
    "dictionary", "lexicon", "show vocabulary", "what words can i use", "help with commands"};
struct Phrase { std::string_view action; std::span<const std::string_view> words; };
inline constexpr Phrase questions[]{{look, look_words}, {help, help_words}, {where, where_words},
    {exits, exit_words}, {objects, object_words}, {inventory, inventory_words}, {vocabulary, vocabulary_words}};
inline constexpr Phrase requests[]{{examine, examine_words}, {go, travel_words}, {take, take_words},
    {vocabulary, vocabulary_words}};
inline constexpr std::pair<std::string_view, std::string_view> compass[]{
    {"n", "north"}, {"ne", "northeast"}, {"e", "east"}, {"se", "southeast"},
    {"s", "south"}, {"sw", "southwest"}, {"w", "west"}, {"nw", "northwest"},
    {"u", "up"}, {"d", "down"}};
inline constexpr std::string_view travel_connectors[]{"to", "toward", "towards"};
inline constexpr std::string_view article = "the";
inline constexpr std::string_view choice_prefixes[]{"choose ", "examine "};

inline constexpr char orientation[] = "Try look, where, objects, exits or examine followed by a name. Type vocabulary to list the words and phrases I understand.";
inline constexpr char seat_help[] = "Type menu for the actions available to your seat.";
inline constexpr char choice_help[] = "Type look to see the choices. Choose by number or name.";
inline constexpr char inventory_help[] = "Use inventory to check what you carry.";
inline constexpr char more_help[] = "Type help for more commands. Type vocabulary to list the words and phrases I understand.";
inline constexpr char exits_heading[] = "Room exits", unexplored[] = "unexplored exit";
inline constexpr char here_heading[] = "Destinations here", inventory_heading[] = "Inventory items";
inline constexpr char objects_heading[] = "Objects here", fitted_heading[] = "Fitted objects";
inline constexpr char no_exits[] = "There are no room exits here.", no_objects[] = "There are no objects here.";
inline constexpr char no_exit_number[] = "There is no exit with that number here.";
inline constexpr char unknown[] = "I don't recognize that here. Try look, objects, menu or help. Type vocabulary for the command dictionary.";
inline constexpr char incomplete_command[] = "That sentence does not match a command. Try look at <name>, go to <destination>, or vocabulary grammar.";
inline constexpr char ambiguous[] = "Which one do you mean? Use objects to see the full names.";
inline constexpr char spans[] = "spans", has[] = "has", here[] = " in ", pronoun[] = " It";
inline constexpr char only_connection[] = "only connects to", more_connections[] = "also connects to";
inline constexpr char choices[] = "Choices", choose_place[] = "Choose a place to inspect, or type go to followed by a House place.";
inline constexpr char choose_option[] = "Choose an option by number or name, or type look.";
inline constexpr char explore[] = "\nUse go followed by an exit number to explore.";
inline constexpr char unseen[] = "I haven't seen ", matches[] = "Several House places match:";
inline constexpr char already_there[] = "You are already there.", walking_to[] = "Walking to ";
inline constexpr char location[] = "You are in ", visited[] = "You have visited ";
inline constexpr char notice_none[] = "\n\nYou notice there are no objects in ", notice[] = "\n\nYou notice ";
inline constexpr char detail[] = "\n\nYou notice the ", labeled[] = " labeled ";
inline constexpr char scene_location[] = "Player location: ", scene_focus[] = "\nInspected place: ";
inline constexpr char scene_place[] = "\nPlace: ", scene_objects[] = "\nAll direct objects in the inspected place";
inline constexpr char scene_none[] = ": none";
inline constexpr char legacy_front_control[] = "front control";
inline constexpr const char* conjunction(std::size_t index, std::size_t count) {
    return index + 1 == count ? (count == 2 ? " and " : ", and ") : ", ";
}
inline std::string route(std::size_t number, std::string_view name) {
    return std::string(go) + " " + std::to_string(number) + " - " + std::string(name);
}
inline std::string missing_destination(std::string_view name) {
    return "There is no known destination named " + std::string(name) + " here.";
}
inline std::string inspect_hint(const std::string& name, bool reachable) {
    return "Try examine " + name + (reachable ? " or go to " + name : "") + ".";
}
inline std::string take_hint(const std::string& name, bool follow_up) {
    return "Try take " + name + (follow_up ? ", then inventory." : ".");
}
inline std::string inspection(std::string_view name, std::string_view room = {}) {
    return "You examine " + std::string(name) + (room.empty() ? "" : " in " + std::string(room)) + ".";
}
inline constexpr char mounted[] = "That is fixed in place. You can examine it or walk to it.";
inline constexpr char no_route[] = "You can examine that object, but it has no walking route.";
inline constexpr char no_item[] = "No such inventory item. Type objects to see what is here.";
inline constexpr char choices_hint[] = "Type objects for names, or menu for available actions.";
inline constexpr char controls_hint[] = "Type menu for connected controls, or examine followed by the object's name.";
inline constexpr char in_place[] = "In place", removed[] = "Removed", awaiting[] = "Awaiting pose information";
inline constexpr char menu_player[] = "Player", walk_to[] = "Walk to", pick[] = "Take", inspect_tool[] = "Inspect a tool",
    carry[] = "What I carry", panels[] = "Fitted machines", inspect[] = "Examine", centre[] = "Starting place";
inline constexpr char registry_missing[] = "The object library is unavailable.";
inline constexpr char no_receipt[] = "Inventory has not confirmed the action.";
inline constexpr char player_busy[] = "The player controls were busy.";
inline constexpr char wrong_pose[] = "That action does not match the current position of the part.";
inline constexpr char no_match[] = "That control is unavailable.";
inline std::string service_result(std::int64_t result, const std::string& label) {
    switch (result) {
    case 1: return label + " removed.";
    case 2: return label + " installed.";
    case -1: return "Equip the matching tool first.";
    case -2: return "Release the fasteners first.";
    case -4: return "Fit the cover first.";
    case -8: return "Select the matching cover first.";
    default: return no_match;
    }
}
} // namespace narrator_script

struct TextAdventureOrder {
    std::uint64_t ticket{};
    std::array<char, text_adventure_command_bytes> command{};
    bool wait_for_gemma() const { return command.back() == 1 && command[command.size() - 2] == 0; }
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

// Each occupied map slot has its own visited places in the narrator's
// ordinary saved table. The controller owns the identity, position and lease.
ClassBinding player_text_adventure_binding(std::uint64_t capacity, std::uint64_t items, bool landmarks = false,
                                           std::size_t interface_bytes = 0);

// Shared by the narrator and the seated row. Only world verbs are rewritten.
std::string text_adventure_command(std::string_view input);
struct TextAdventureParse { std::string command; bool malformed{}; };
TextAdventureParse text_adventure_parse(std::string_view input);
std::string text_adventure_vocabulary(std::string_view command, bool seated);
// Returns the zero-based item or current-room object index, -1 for absent,
// -2 for ambiguous. Only a positive object_targets entry is a walk target.
int text_adventure_target(const GenericObject& self, std::string_view name, bool landmark = false);

} // namespace nodus::oop

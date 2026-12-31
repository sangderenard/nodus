#include "text_adventure.h"

#include <cstring>
#include <iostream>
#include <string_view>

using namespace nodus;
using namespace nodus::oop;

int main() {
    const auto& binding = text_adventure_binding();
    auto table = std::make_shared<TableObject>(binding.table_class());
    GenericObject adventure(binding, table);
    const auto write = [](void* destination, const char* text) {
        std::memcpy(destination, text, std::strlen(text) + 1);
    };
    write(table->field("title"), "Service case");
    write(table->field("choice_relation"), "contains");
    *static_cast<std::uint32_t*>(table->field("choice_count")) = 2;
    auto* labels = static_cast<char*>(table->field("choice_labels"));
    write(labels, "Map Server");
    write(labels + text_adventure_label_bytes, "Worker");
    auto* names = static_cast<char*>(table->field("fact_names"));
    auto* values = static_cast<char*>(table->field("fact_values"));
    write(names, "handles");
    write(values, "Map");
    write(names + text_adventure_facts_per_choice * text_adventure_label_bytes, "handles");
    write(values + text_adventure_facts_per_choice * text_adventure_label_bytes, "Compute");

    auto* command = static_cast<char*>(table->field("command"));
    const auto* paragraph = static_cast<const char*>(table->field("paragraph"));
    const auto* selection = static_cast<const std::uint32_t*>(table->field("selection"));
    std::string error;
    const auto ask = [&](const char* input, std::uint32_t expected, std::string_view text) {
        write(command, input);
        return adventure.call("respond", {}, nullptr, &error) && *selection == expected && paragraph == text;
    };
    if (adventure.object() != table || adventure.owns_storage() ||
        !ask("look", 0, "Service case contains Map Server and Worker.\n\nMap Server handles Map.\n\nWorker handles Compute.\n\nChoices\n1. Map Server\n2. Worker") ||
        !ask("2", 2, "Worker handles Compute.") ||
        !ask("look at Map Server", 1, "Map Server handles Map.") ||
        !ask("Choose something else", 0, "Choose an option by number or name, or type look.")) {
        std::cerr << "Text adventure failed on '" << command << "': " << paragraph << ' ' << error << '\n';
        return 1;
    }
    write(values, "Navigation");
    if (!ask("choose Map Server", 1, "Map Server handles Navigation.") ||
        !ask("look", 0, "Service case contains Map Server and Worker.\n\nMap Server handles Navigation.\n\nWorker handles Compute.\n\nChoices\n1. Map Server\n2. Worker")) {
        std::cerr << "Text adventure did not use the updated table fact\n";
        return 1;
    }
    auto& seed = *static_cast<std::uint32_t*>(table->field("notice_seed"));
    auto* counts = static_cast<std::uint32_t*>(table->field("notice_counts"));
    auto* objects = static_cast<char*>(table->field("notice_labels"));
    counts[0] = 3;
    write(objects, "Lamp");
    write(objects + text_adventure_label_bytes, "Bench");
    write(objects + 2 * text_adventure_label_bytes, "Tray");

    seed = 1;
    if (!ask("1", 1, "Map Server handles Navigation.\n\nYou notice Lamp in Map Server.\n\nYou notice Bench in Map Server.")) {
        std::cerr << "Object notice rolls failed: " << paragraph << '\n';
        return 1;
    }
    counts[0] = 1;
    seed = 182605794;
    if (!ask("1", 1, "Map Server handles Navigation.")) {
        std::cerr << "A missed object was reported or mistaken for emptiness: " << paragraph << '\n';
        return 1;
    }
    seed = 1;
    if (!ask("2", 2, "Worker handles Compute.\n\nYou notice there are no objects in Worker.")) {
        std::cerr << "Empty place notice failed: " << paragraph << '\n';
        return 1;
    }
    seed = 182605794;
    if (!ask("2", 2, "Worker handles Compute.")) {
        std::cerr << "Empty place notice appeared on a missed roll: " << paragraph << '\n';
        return 1;
    }
    std::array<TextAdventureRoom, 3> rooms{};
    write(rooms[0].label.data(), "Rear Path");
    write(rooms[1].label.data(), "West Courtyard");
    write(rooms[2].label.data(), "East Courtyard");
    write(rooms[0].objects.data(), "Lamp");
    rooms[0].object_count = 1;
    rooms[0].adjacent[0] = 1;
    rooms[0].adjacent_count = 1;
    rooms[1].adjacent[0] = 0;
    rooms[1].adjacent_count = 1;
    std::memcpy(table->field("rooms"), rooms.data(), sizeof(rooms));
    *static_cast<std::uint32_t*>(table->field("room_count")) = 3;
    const auto* destination = static_cast<const std::int32_t*>(table->field("destination"));
    if (!ask("go to EAST courtyard", 0, "I haven't seen EAST courtyard.") || *destination != -1 ||
        !ask("west courtyard", 0, "I haven't seen west courtyard.") ||
        !ask("go to nowhere", 0, "I haven't seen nowhere.") ||
        !ask("go 1", 0, "Walking to West Courtyard.") || *destination != 1 ||
        !ask("where", 0, "You are in Rear Path.")) {
        std::cerr << "Visited-place travel knowledge failed: " << paragraph << '\\n';
        return 1;
    }
    auto* visited = static_cast<std::uint8_t*>(table->field("visited_rooms"));
    visited[1] = 1;
    if (!ask("west", 0, "There is no known destination named west here.\nRoom exits\ngo 1 - West Courtyard") ||
        *destination != -1) return 1;
    write(rooms[1].label.data(), "West");
    std::memcpy(table->field("rooms"), rooms.data(), sizeof(rooms));
    if (!ask("go W", 0, "Walking to West.") || *destination != 1) return 1;
    write(rooms[1].label.data(), "West Courtyard");
    std::memcpy(table->field("rooms"), rooms.data(), sizeof(rooms));
    if (!ask("go to West Courtyard", 0, "Walking to West Courtyard.") || *destination != 1) {
        std::cerr << "Previously visited room was not available by name: " << paragraph << '\\n';
        return 1;
    }
    auto& map_carried = *static_cast<std::uint32_t*>(table->field("map_carried"));
    map_carried = 1;
    if (!ask("go to East Courtyard", 0, "Walking to East Courtyard.") || *destination != 2 ||
        !ask("go to courtyard", 0, "Several House places match: West Courtyard. East Courtyard.") ||
        !ask("go to nowhere", 0, "I haven't seen nowhere.")) {
        std::cerr << "Carried map knowledge failed: " << paragraph << '\\n';
        return 1;
    }
    map_carried = 0;
    if (!ask("go to East Courtyard", 0, "I haven't seen East Courtyard.") || *destination != -1) {
        std::cerr << "An unvisited destination remained unlocked after removing the map: " << paragraph << '\\n';
        return 1;
    }
    write(table->field("object_details"),
          "Rear Path\tLamp\tfront control\tswitch\n"
          "Rear Path\tLamp\trear connector\tcord socket\n"
          "West Courtyard\tLamp\tfront control\tother switch\n");
    seed = 1;
    if (!ask("LOOK AT Lamp", 0, "You examine Lamp in Rear Path.\n\nYou notice the front control labeled switch.\n\nYou notice the rear connector labeled cord socket.")) {
        std::cerr << "Object detail roll failed: " << paragraph << '\n';
        return 1;
    }
    seed = 182605794;
    if (!ask("examine Lamp", 0, "You examine Lamp in Rear Path.") ||
        !ask("examine unknown device", 0, "I haven't seen unknown device.")) {
        std::cerr << "Object examination leaked details: " << paragraph << '\n';
        return 1;
    }
    auto player = player_text_adventure_binding(32, 2);
    auto player_table = std::make_shared<TableObject>(player.table_class());
    GenericObject terminal(player, player_table);
    TextAdventureRoom plane{};
    write(plane.label.data(), "Plane");
    std::memcpy(player_table->field("rooms"), &plane, sizeof(plane));
    *static_cast<std::uint32_t*>(player_table->field("room_count")) = 1;
    for (const auto* request : {"go 1", "go Plane"}) {
        write(player_table->field("command"), request);
        if (!terminal.call("respond", {}, nullptr, &error) ||
            *static_cast<const std::int32_t*>(player_table->field("destination")) != 0 ||
            std::string_view(static_cast<const char*>(player_table->field("paragraph"))) != "Walking to Plane.") {
            std::cerr << "The single-plane terminal lost the floor node for " << request << '\n';
            return 1;
        }
    }
    write(player_table->field("command"), "go 2");
    if (!terminal.call("respond", {}, nullptr, &error) ||
        *static_cast<const std::int32_t*>(player_table->field("destination")) != -1) return 1;
    if (terminal.data("object_targets") || text_adventure_target(terminal, "cabinet", true) != -1)
        return 1;

    // The seated narrator still uses the same binding and room projection.
    // Labels and PATHER addresses are authored separately from possession.
    auto fitted = player_text_adventure_binding(32, 2, true);
    GenericObject seated(fitted);
    const auto place = [&](std::size_t i, const char* label) {
        write(plane.objects.data() + i * text_adventure_label_bytes, label);
        plane.object_count = static_cast<std::uint32_t>(i + 1);
    };
    place(0, "Service cabinet");
    place(1, "Safe");
    place(2, "Power supply");
    place(3, "Power controller");
    place(4, "Safe controller");
    std::memcpy(seated.data("rooms"), &plane, sizeof(plane));
    *static_cast<std::uint32_t*>(seated.data("room_count")) = 1;
    auto* targets = static_cast<std::int32_t*>(seated.data("object_targets"));
    targets[0] = 79;
    auto* equipment = static_cast<char*>(seated.data("item_labels"));
    write(equipment, "Room editor");
    write(equipment + text_adventure_label_bytes, "Placement tool");
    std::memset(seated.data("item_access"), 2, 2);
    write(seated.data("object_details"),
          "Plane\tService cabinet\tFitted machines\tSafe\n"
          "Plane\tService cabinet\tPortable tools\tRoom editor\n"
          "Plane\tService cabinet\tFitted machines\tPower supply\n"
          "Plane\tService cabinet\tPortable tools\tPlacement tool\n"
          "Plane\tSafe\tMounted in\tService cabinet\n"
          "Plane\tSafe\tFront panel\tSafe (1U)\n"
          "Plane\tSafe\tStack leads to\tPower controller\n"
          "Plane\tSafe\tWorkshop stamp\tInspected by quality control\n"
          "Elsewhere\tService cabinet\tFitted machines\tSecret assembly\n");
    if (text_adventure_target(seated, "editor") != 0 || text_adventure_target(seated, "2") != 0 ||
        text_adventure_target(seated, "placement_TOOL") != 1 || text_adventure_target(seated, "3") != 1 ||
        text_adventure_target(seated, "cabinet") != -1 || text_adventure_target(seated, "4") != -1 ||
        text_adventure_target(seated, "cabinet", true) != 0 || text_adventure_target(seated, "4", true) != 0 ||
        text_adventure_target(seated, "5", true) != -1 || text_adventure_target(seated, "saf", true) != -1 ||
        text_adventure_target(seated, "SAFE", true) != 1 || text_adventure_target(seated, "power", true) != -2 ||
        text_adventure_target(seated, "controller", true) != -2 || text_adventure_target(seated, "1", true) != -1) {
        std::cerr << "The seated narrator confused a fitted object, floor node or inventory target\n";
        return 1;
    }
    if (text_adventure_command("  WALK to the Room editor ") != "go Room editor" ||
        text_adventure_command("pick   UP the Placement tool") != "take Placement tool" ||
        text_adventure_command("get editor") != "take editor" || text_adventure_command("i") != "inventory" ||
        text_adventure_command("Please, look closely at the Service cabinet!") != "examine Service cabinet" ||
        text_adventure_command("CAN YOU walk_up_to the Service cabinet?") != "go Service cabinet" ||
        text_adventure_command("head towards NE.") != "go northeast" ||
        text_adventure_command("walk up") != "go up" ||
        text_adventure_command("inspect the Salt and Pepper cabinet") != "examine Salt and Pepper cabinet" ||
        text_adventure_command("collect the Room editor") != "take Room editor" ||
        text_adventure_command("list commands") != "vocabulary" || text_adventure_command("dictionary travel") != "vocabulary travel" ||
        text_adventure_command("choose 2") != "choose 2" || text_adventure_command("buy 3 M4") != "buy 3 M4" ||
        text_adventure_command("Safe balance") != "Safe balance" || text_adventure_command("3") != "3") return 1;
    for (const std::string_view malformed : {"look banana", "look closely cabinet", "look around cabinet",
            "look at the", "where can you go", "show inventory later", "go to", "walk up to",
            "walk up to toward the cabinet", "inspect cabinet and take wrench", "go north then east"}) {
        const auto parsed=text_adventure_parse(malformed);
        if (!parsed.malformed || parsed.command!=malformed) {
            std::cerr << "Accepted malformed grammar: " << malformed << '\n';
            return 1;
        }
    }
    const auto tells = [&](const char* input, std::initializer_list<std::string_view> expected) {
        write(seated.data("command"), input);
        if (!seated.call("respond", {}, nullptr, &error) ||
            *static_cast<const std::int32_t*>(seated.data("destination")) != -1) return false;
        const std::string_view answer(static_cast<const char*>(seated.data("paragraph")));
        for (const auto text : expected) if (answer.find(text) == std::string_view::npos) {
            std::cerr << "Missing '" << text << "' for '" << input << "' in " << answer << '\n';
            return false;
        }
        return answer.find("Secret assembly") == std::string_view::npos;
    };
    if (!tells("l", {"Plane", "Room editor", "Placement tool", "Service cabinet", "Safe", "Type help"}) ||
        !tells("look around", {"no room exits", "Inventory items\n2. Room editor", "Fitted objects\n4. Service cabinet",
                               "Power supply", "examine Service cabinet"}) ||
        !tells("what can I do?", {"examine Service cabinet", "take Room editor", "inventory", "menu"}) ||
        !tells("vocab", {"Vocabulary", "what do i see", "look closely at", "pick up", "northwest", "your seat"}) ||
        !tells("dictionary travel", {"go <name or number>", "walk up to", "northeast"}) ||
        !tells("go to", {"does not match a command"}) || !tells("look around Safe", {"does not match a command"}) ||
        !tells("vocabulary look", {"look —", "look around"}) || !tells("words xyzzy", {"Unknown vocabulary topic"}) ||
        !tells("north", {"no known destination named north", "go 1 - Plane", "go 4 - Service cabinet"}) ||
        !tells("go north", {"no room exits", "go 3 - Placement tool"}) ||
        !tells("?", {"go to Service cabinet"}) || !tells("where am I?", {"You are in Plane."}) ||
        !tells("what is here?", {"Room editor", "Placement tool", "Service cabinet"}) ||
        !tells("where can I go?", {"go 1 - Plane", "go 2 - Room editor", "go 3 - Placement tool", "go 4 - Service cabinet"}) ||
        !tells("X cabinet", {"You examine Service cabinet", "Fitted machines\n- Safe\n- Power supply",
                              "Portable tools\n- Room editor\n- Placement tool"}) ||
        !tells("inspect the SERVICE cabinet", {"Fitted machines\n- Safe"}) ||
        !tells("what's inside the cabinet?", {"Fitted machines", "Safe"}) ||
        !tells("cabinet", {"You examine Service cabinet"}) ||
        !tells("nonsense verb", {"look, objects, menu or help"}) ||
        !tells("look at 4", {"Fitted machines\n- Safe"}) || !tells("x power", {"Which one"}) ||
        !tells("examine editor", {"You examine Room editor.", "take Room editor"}) ||
        !tells("inspect safe", {"You examine Safe in Plane.\nMounted in Service cabinet\nFront panel Safe (1U)\nStack leads to Power controller\nWorkshop stamp Inspected by quality control"})) return 1;
    write(equipment, "Folding ruler");
    if (!tells("help", {"take Folding ruler"}) || text_adventure_target(seated, "editor") != -1) return 1;
    std::cout << "Text adventure dispatched through the object bound to the table's shared fields\n";
}

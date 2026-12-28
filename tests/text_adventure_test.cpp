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
    std::cout << "Text adventure dispatched through the object bound to the table's shared fields\n";
}

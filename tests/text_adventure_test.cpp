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
    write(table->field("description"), "The default rack stands here.");
    *static_cast<std::uint32_t*>(table->field("choice_count")) = 2;
    auto* labels = static_cast<char*>(table->field("choice_labels"));
    write(labels, "Read the label");
    write(labels + text_adventure_label_bytes, "Look outside");
    auto* details = static_cast<char*>(table->field("choice_details"));
    write(details, "The label reads Map Server.");
    write(details + text_adventure_detail_bytes, "The plane stretches beyond the rack.");

    auto* command = static_cast<char*>(table->field("command"));
    const auto* paragraph = static_cast<const char*>(table->field("paragraph"));
    const auto* selection = static_cast<const std::uint32_t*>(table->field("selection"));
    std::string error;
    const auto ask = [&](const char* input, std::uint32_t expected, std::string_view text) {
        write(command, input);
        return adventure.call("respond", {}, nullptr, &error) && *selection == expected && paragraph == text;
    };
    if (adventure.object() != table || adventure.owns_storage() ||
        !ask("look", 0, "Service case\n\nThe default rack stands here.\n\nYou can choose:\n"
                         "1. Read the label\n2. Look outside") ||
        !ask("2", 2, "The plane stretches beyond the rack.") ||
        !ask("choose Read the label", 1, "The label reads Map Server.") ||
        !ask("Choose something else", 0, "Choose an option by number or name, or type look.")) {
        std::cerr << "Text adventure failed on '" << command << "': " << paragraph << ' ' << error << '\n';
        return 1;
    }
    std::cout << "Text adventure dispatched through the object bound to the table's shared fields\n";
}

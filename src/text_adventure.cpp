#include "text_adventure.h"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <random>
#include <string_view>

namespace nodus::oop {
namespace {

std::string_view read_text(const char* data, std::size_t capacity) {
    return {data, static_cast<std::size_t>(std::find(data, data + capacity, '\0') - data)};
}

std::string_view trim(std::string_view text) {
    constexpr std::string_view space = " \t\r\n";
    const auto first = text.find_first_not_of(space);
    if (first == std::string_view::npos) return {};
    return text.substr(first, text.find_last_not_of(space) - first + 1);
}

bool append_notices(GenericObject& self, std::size_t place, std::string_view room,
                    std::string& paragraph, std::string* error) {
    auto& seed = *static_cast<std::uint32_t*>(self.data("notice_seed"));
    if (seed == 0) return true;

    const auto* counts = static_cast<const std::uint32_t*>(self.data("notice_counts"));
    const auto count = counts[place];
    if (count > text_adventure_objects_per_place) {
        if (error) *error = "Object count exceeds the text adventure's place layout";
        return false;
    }
    std::minstd_rand dice(seed);
    const auto notice = [&] {
        seed = static_cast<std::uint32_t>(dice());
        return seed <= dice.max() / 2;
    };
    if (!count) {
        if (notice()) {
            paragraph += "\n\nYou notice there are no objects in ";
            paragraph += room;
            paragraph += ".";
        }
        return true;
    }

    const auto* labels = static_cast<const char*>(self.data("notice_labels"));
    for (std::size_t object = 0; object < count; ++object) {
        if (!notice()) continue;
        const auto index = place * text_adventure_objects_per_place + object;
        paragraph += "\n\nYou notice ";
        paragraph += read_text(labels + index * text_adventure_label_bytes, text_adventure_label_bytes);
        paragraph += " in ";
        paragraph += room;
        paragraph += ".";
    }
    return true;
}

// Record the same place and object data the native turn used, including
// unobserved objects. The narrator gets this only as descriptive context.
bool capture_scene(GenericObject& self, std::size_t focus, std::uint32_t count, std::string* error) {
    const auto* title = static_cast<const char*>(self.data("title"));
    const auto* labels = static_cast<const char*>(self.data("choice_labels"));
    const auto* names = static_cast<const char*>(self.data("fact_names"));
    const auto* values = static_cast<const char*>(self.data("fact_values"));
    const auto* objects = static_cast<const char*>(self.data("notice_labels"));
    const auto* counts = static_cast<const std::uint32_t*>(self.data("notice_counts"));
    const auto label = [&](std::size_t place) {
        return read_text(place == text_adventure_scene_facts ? title :
                         labels + place * text_adventure_label_bytes, text_adventure_label_bytes);
    };
    std::string scene = "Player location: ";
    scene += label(text_adventure_scene_facts);
    scene += "\nInspected place: ";
    scene += label(focus);
    scene += "\n";
    const auto append_place = [&](std::size_t place) {
        scene += "\nPlace: ";
        scene += label(place);
        for (std::size_t fact = 0; fact < text_adventure_facts_per_choice; ++fact) {
            const auto offset = (place * text_adventure_facts_per_choice + fact) * text_adventure_label_bytes;
            const auto predicate = read_text(names + offset, text_adventure_label_bytes);
            if (predicate.empty()) continue;
            scene += "\n";
            scene += predicate;
            scene += " ";
            scene += read_text(values + offset, text_adventure_label_bytes);
        }
        scene += "\n";
    };
    append_place(text_adventure_scene_facts);
    for (std::uint32_t place = 0; place < count; ++place) append_place(place);
    scene += "\nAll direct objects in the inspected place";
    if (!counts[focus]) scene += ": none";
    for (std::uint32_t object = 0; object < counts[focus]; ++object) {
        const auto offset = (focus * text_adventure_objects_per_place + object) * text_adventure_label_bytes;
        scene += "\n- ";
        scene += read_text(objects + offset, text_adventure_label_bytes);
    }
    auto* target = static_cast<char*>(self.data("narrator_scene"));
    if (scene.size() >= text_adventure_state_bytes) {
        if (error) *error = "Room state exceeds the narrator request capacity";
        return false;
    }
    std::memset(target, 0, text_adventure_state_bytes);
    std::memcpy(target, scene.data(), scene.size());
    return true;
}

bool respond(GenericObject& self, const std::vector<SlotValue>&, SlotValue*, std::string* error) {
    const TableClassField* command_field{};
    const auto* command = static_cast<const char*>(self.data("command", &command_field));
    const auto input = trim(read_text(command, command_field->count));
    const auto count = *static_cast<const std::uint32_t*>(self.data("choice_count"));
    if (count > text_adventure_choices) {
        if (error) *error = "Choice count exceeds the object's layout";
        return false;
    }
    const auto* labels = static_cast<const char*>(self.data("choice_labels"));
    const auto label = [&](std::size_t index) {
        return read_text(labels + index * text_adventure_label_bytes, text_adventure_label_bytes);
    };
    const auto* names = static_cast<const char*>(self.data("fact_names"));
    const auto* values = static_cast<const char*>(self.data("fact_values"));
    const auto describe = [&](std::size_t index, std::string_view subject) {
        std::string prose;
        for (std::size_t fact = 0; fact < text_adventure_facts_per_choice; ++fact) {
            const auto offset = (index * text_adventure_facts_per_choice + fact) * text_adventure_label_bytes;
            const auto predicate = read_text(names + offset, text_adventure_label_bytes);
            const auto value = read_text(values + offset, text_adventure_label_bytes);
            if (predicate.empty() || value.empty()) continue;
            if (prose.empty()) prose += subject;
            else prose += " It";
            prose += " ";
            prose += predicate;
            prose += " ";
            prose += value;
            prose += ".";
        }
        return prose;
    };
    auto* scene_output = static_cast<char*>(self.data("narrator_scene"));
    scene_output[0] = 0;
    std::uint32_t selection{};
    std::string paragraph;
    if (input.empty() || input == "look") {
        const auto* title = static_cast<const char*>(self.data("title"));
        const auto* relation = static_cast<const char*>(self.data("choice_relation"));
        const auto scene = read_text(title, text_adventure_label_bytes);
        paragraph = describe(text_adventure_scene_facts, scene);
        if (paragraph.empty()) paragraph = scene;
        else if (count) paragraph += " It";
        std::string menu;
        if (count) {
            menu = "\n\nChoices";
            paragraph += " ";
            paragraph += read_text(relation, text_adventure_label_bytes);
            paragraph += " ";
            for (std::uint32_t index = 0; index < count; ++index) {
                if (index) paragraph += index + 1 == count ? (count == 2 ? " and " : ", and ") : ", ";
                paragraph += label(index);
                menu += "\n" + std::to_string(index + 1) + ". ";
                menu += label(index);
            }
        }
        if (count || paragraph == scene) paragraph += ".";
        // Reserve space for every numbered option and keep each description intact.
        for (std::uint32_t index = 0; index < count; ++index) {
            const auto detail = describe(index, label(index));
            if (!detail.empty() && paragraph.size() + detail.size() + menu.size() + 2 < text_adventure_paragraph_bytes)
                paragraph += "\n\n" + detail;
        }
        if (!append_notices(self, text_adventure_scene_facts, scene, paragraph, error)) return false;
        paragraph += menu;
        if (*static_cast<const std::uint32_t*>(self.data("narrator_enabled")) &&
            !capture_scene(self, text_adventure_scene_facts, count, error)) return false;
    } else {
        auto choice = input;
        for (const std::string_view verb : {"choose ", "look at ", "examine "}) {
            if (!input.starts_with(verb)) continue;
            choice = trim(input.substr(verb.size()));
            break;
        }
        if (choice.empty()) choice = input;
        const auto parsed = std::from_chars(choice.data(), choice.data() + choice.size(), selection);
        if (parsed.ec != std::errc{} || parsed.ptr != choice.data() + choice.size()) {
            selection = 0;
            for (std::uint32_t index = 0; index < count; ++index) {
                if (label(index) != choice) continue;
                if (selection) {
                    selection = 0;
                    break;
                }
                selection = index + 1;
            }
        }
        if (selection > count) selection = 0;
        if (selection) {
            paragraph = describe(selection - 1, label(selection - 1));
            if (paragraph.empty()) paragraph = label(selection - 1);
            if (!append_notices(self, selection - 1, label(selection - 1), paragraph, error)) return false;
            if (*static_cast<const std::uint32_t*>(self.data("narrator_enabled")) &&
                !capture_scene(self, selection - 1, count, error)) return false;
        } else {
            paragraph = "Choose an option by number or name, or type look.";
        }
    }
    TableClassField const* reply_field{};
    auto* reply = static_cast<char*>(self.data("paragraph", &reply_field));
    std::memset(reply, 0, reply_field->count);
    std::memcpy(reply, paragraph.data(), std::min(paragraph.size(), static_cast<std::size_t>(reply_field->count - 1)));
    *static_cast<std::uint32_t*>(self.data("selection")) = selection;
    return true;
}

} // namespace

const ClassBinding& text_adventure_binding() {
    static const ClassBinding binding = [] {
        ClassSchema schema;
        schema.identity = "text_adventure";
        schema.origin_language = "c++";
        schema.fields = {
            {"title", "uint8", -1, text_adventure_label_bytes},
            {"choice_relation", "uint8", -1, text_adventure_label_bytes},
            {"choice_count", "uint32"},
            {"choice_labels", "uint8", -1, text_adventure_choices * text_adventure_label_bytes},
            {"fact_names", "uint8", -1, text_adventure_places * text_adventure_facts_per_choice * text_adventure_label_bytes},
            {"fact_values", "uint8", -1, text_adventure_places * text_adventure_facts_per_choice * text_adventure_label_bytes},
            {"notice_seed", "uint32"},
            {"notice_counts", "uint32", -1, text_adventure_places},
            {"notice_labels", "uint8", -1, text_adventure_places * text_adventure_objects_per_place * text_adventure_label_bytes},
            {"narrator_enabled", "uint32"},
            {"narrator_scene", "uint8", -1, text_adventure_state_bytes},
            {"command", "uint8", -1, text_adventure_command_bytes},
            {"paragraph", "uint8", -1, text_adventure_paragraph_bytes},
            {"selection", "uint32"},
        };
        schema.methods = {{"respond", "nodus.text_adventure.respond", 0, false}};
        ClassBinding result(std::move(schema));
        result.bind("respond", respond);
        return result;
    }();
    return binding;
}

} // namespace nodus::oop

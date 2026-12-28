#include "text_adventure.h"

#include <algorithm>
#include <cctype>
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

TextAdventureRoom read_room(GenericObject& self, std::uint32_t room) {
    TextAdventureRoom result;
    const auto* rooms = static_cast<const char*>(self.data("rooms"));
    std::memcpy(&result, rooms + room * sizeof(result), sizeof(result));
    return result;
}

std::string normalized(std::string_view input) {
    std::string result;
    for (const unsigned char character : trim(input)) {
        if (std::isspace(character) || character == '_') {
            if (!result.empty() && result.back() != ' ') result += ' ';
        } else {
            result += static_cast<char>(std::tolower(character));
        }
    }
    if (!result.empty() && result.back() == ' ') result.pop_back();
    return result;
}

bool project_room(GenericObject& self, std::uint32_t count) {
    const auto current = *static_cast<const std::uint32_t*>(self.data("current_room"));
    if (current >= count || count > text_adventure_room_capacity) return false;
    const auto room = read_room(self, current);
    if (room.adjacent_count > text_adventure_choices) return false;
    std::memcpy(self.data("title"), room.label.data(), room.label.size());
    *static_cast<std::uint32_t*>(self.data("choice_count")) = room.adjacent_count;
    auto* labels = static_cast<char*>(self.data("choice_labels"));
    auto* predicates = static_cast<char*>(self.data("fact_names"));
    auto* values = static_cast<char*>(self.data("fact_values"));
    auto* objects = static_cast<char*>(self.data("notice_labels"));
    auto* object_counts = static_cast<std::uint32_t*>(self.data("notice_counts"));
    const auto place_facts = [&](std::size_t index, const TextAdventureRoom& place) {
        const auto length = text_adventure_label_bytes;
        const auto offset = index * text_adventure_facts_per_choice * length;
        std::memset(predicates + offset, 0, text_adventure_facts_per_choice * length);
        std::memset(values + offset, 0, text_adventure_facts_per_choice * length);
        std::memcpy(predicates + offset, "spans", sizeof("spans"));
        std::memcpy(predicates + offset + length, "has", sizeof("has"));
        std::memcpy(values + offset, place.dimensions.data(), length);
        std::memcpy(values + offset + length, place.ground.data(), length);
        std::memcpy(objects + index * place.objects.size(), place.objects.data(), place.objects.size());
        object_counts[index] = place.object_count;
    };
    place_facts(text_adventure_scene_facts, room);
    for (std::uint32_t i = 0; i < room.adjacent_count; ++i) {
        if (room.adjacent[i] >= count) return false;
        const auto next = read_room(self, room.adjacent[i]);
        if (next.adjacent_count > text_adventure_choices) return false;
        place_facts(i, next);
        std::memcpy(labels + i * text_adventure_label_bytes, next.label.data(), next.label.size());
        std::vector<std::string> names;
        for (std::uint32_t connection = 0; connection < next.adjacent_count; ++connection) {
            const auto id = next.adjacent[connection];
            if (id >= count) return false;
            if (id != current) names.emplace_back(read_room(self, id).label.data());
        }
        std::string destinations;
        for (std::size_t n = 0; n < names.size(); ++n) {
            if (n) destinations += n + 1 == names.size() ? (n == 1 ? " and " : ", and ") : ", ";
            destinations += names[n];
        }
        if (names.empty()) destinations = room.label.data();
        if (destinations.size() >= text_adventure_label_bytes) continue;
        const auto offset = (i * text_adventure_facts_per_choice + 2) * text_adventure_label_bytes;
        const char* relation = names.empty() ? "only connects to" : "also connects to";
        std::memcpy(predicates + offset, relation, std::strlen(relation));
        std::memcpy(values + offset, destinations.data(), destinations.size());
    }
    return true;
}

bool roll_notice(std::uint32_t& seed, std::uint32_t odds = 2) {
    std::minstd_rand dice(seed);
    seed = static_cast<std::uint32_t>(dice());
    return seed <= dice.max() / odds;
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
    const auto notice = [&] { return roll_notice(seed); };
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

bool inspect_object(GenericObject& self, std::uint32_t place, std::string_view target, std::string& reply) {
    const auto room = read_room(self, place);
    const auto room_name = read_text(room.label.data(), room.label.size());
    const auto count = std::min<std::size_t>(room.object_count, text_adventure_objects_per_place);
    for (std::size_t item = 0; item < count; ++item) {
        const auto name = read_text(room.objects.data() + item * text_adventure_label_bytes, text_adventure_label_bytes);
        if (normalized(name) != target) continue;
        reply = "You examine " + std::string(name) + " in " + std::string(room_name) + ".";
        auto& seed = *static_cast<std::uint32_t*>(self.data("notice_seed"));
        if (!seed) return true;
        const auto* details = static_cast<const char*>(self.data("object_details"));
        if (!details) return true;
        auto lines = read_text(details, text_adventure_object_details_bytes);
        const auto key = std::string(room_name) + "\t" + std::string(name) + "\t";
        while (!lines.empty()) {
            const auto end = lines.find('\n');
            auto line = lines.substr(0, end);
            lines.remove_prefix(end == std::string_view::npos ? lines.size() : end + 1);
            if (!line.starts_with(key)) continue;
            line.remove_prefix(key.size());
            const auto separator = line.find('\t');
            if (separator == std::string_view::npos) continue;
            const auto kind = line.substr(0, separator);
            const auto label = line.substr(separator + 1);
            if (kind.empty() || label.empty() || !roll_notice(seed, kind == "front control" ? 2 : 4))
                continue;
            if (reply.size() + kind.size() + label.size() + 28 >= text_adventure_paragraph_bytes)
                break;
            reply += "\n\nYou notice the ";
            reply += kind;
            reply += " labeled ";
            reply += label;
            reply += ".";
        }
        return true;
    }
    return false;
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
    if (focus == text_adventure_scene_facts) {
        for (std::uint32_t place = 0; place < count; ++place) append_place(place);
    } else {
        append_place(focus);
    }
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
    const auto room_count = *static_cast<const std::uint32_t*>(self.data("room_count"));
    if (room_count && !project_room(self, room_count)) {
        if (error) *error = "The House map projection is invalid";
        return false;
    }
    auto& destination = *static_cast<std::int32_t*>(self.data("destination"));
    destination = -1;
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
    const auto verb = normalized(input);
    const auto examination = verb.starts_with("examine ") ? std::string_view(verb).substr(8) :
                             verb.starts_with("look at ") ? std::string_view(verb).substr(8) : std::string_view{};
    const auto* visited = static_cast<const std::uint8_t*>(self.data("visited_rooms"));
    const auto current = *static_cast<const std::uint32_t*>(self.data("current_room"));
    const bool carrying_map = *static_cast<const std::uint32_t*>(self.data("map_carried")) != 0;
    const auto unseen = [](std::string_view name) {
        return "I haven't seen " + std::string(name) + ".";
    };
    if (room_count && (verb == "go" || verb.starts_with("go "))) {
        auto target = trim(input.substr(2));
        if (normalized(target) == "to" || normalized(target).starts_with("to ")) target = trim(target.substr(2));
        const auto name = normalized(target);
        const auto room = read_room(self, current);
        std::uint32_t exit{};
        const auto parsed = std::from_chars(name.data(), name.data() + name.size(), exit);
        if (name.empty()) {
            paragraph = "Name a place or use go followed by an exit number.";
        } else if (parsed.ec == std::errc{} && parsed.ptr == name.data() + name.size()) {
            if (!exit || exit > room.adjacent_count) paragraph = "There is no exit with that number here.";
            else destination = static_cast<std::int32_t>(room.adjacent[exit - 1]);
        } else {
            std::vector<std::uint32_t> partial;
            bool exact = false;
            for (std::uint32_t candidate = 0; candidate < room_count; ++candidate) {
                const auto place = read_room(self, candidate);
                const auto place_name = normalized(place.label.data());
                const bool known = carrying_map || candidate == current || visited[candidate];
                if (place_name == name) {
                    exact = true;
                    if (known) destination = static_cast<std::int32_t>(candidate);
                    break;
                }
                if (known && place_name.find(name) != std::string::npos) partial.push_back(candidate);
            }
            if (!exact && partial.size() == 1) destination = static_cast<std::int32_t>(partial.front());
            if (!exact && partial.size() > 1) {
                paragraph = "Several House places match:";
                for (const auto candidate : partial) {
                    paragraph += " ";
                    paragraph += read_room(self, candidate).label.data();
                    paragraph += ".";
                }
            } else if (destination < 0) {
                paragraph = unseen(target);
            }
        }
        if (destination >= 0 && static_cast<std::uint32_t>(destination) == current) {
            destination = -1;
            paragraph = "You are already there.";
        } else if (destination >= 0) {
            paragraph = "Walking to ";
            paragraph += read_room(self, static_cast<std::uint32_t>(destination)).label.data();
            paragraph += ".";
        }
    } else if (room_count && !examination.empty() && inspect_object(self, current, examination, paragraph)) {
        // Object examinations roll their own authored details on this turn.
    } else if (verb == "where") {
        paragraph = "You are in ";
        paragraph += static_cast<const char*>(self.data("title"));
        paragraph += ".";
    } else if (verb.empty() || verb == "look") {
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
        if (room_count && count && !carrying_map) menu += "\\nUse go followed by an exit number to explore.";
        paragraph += menu;
        if (*static_cast<const std::uint32_t*>(self.data("narrator_enabled")) &&
            !capture_scene(self, text_adventure_scene_facts, count, error)) return false;
    } else {
        auto choice = input;
        for (const std::string_view prefix : {"choose ", "look at ", "examine "}) {
            if (!input.starts_with(prefix)) continue;
            choice = trim(input.substr(prefix.size()));
            break;
        }
        if (choice.empty()) choice = input;
        const auto parsed = std::from_chars(choice.data(), choice.data() + choice.size(), selection);
        if (parsed.ec != std::errc{} || parsed.ptr != choice.data() + choice.size()) {
            selection = 0;
            for (std::uint32_t index = 0; index < count; ++index) {
                if (normalized(label(index)) != normalized(choice)) continue;
                if (selection) {
                    selection = 0;
                    break;
                }
                selection = index + 1;
            }
        }
        if (selection > count) selection = 0;
        const bool by_number = parsed.ec == std::errc{} && parsed.ptr == choice.data() + choice.size();
        if (room_count && !by_number) {
            const auto room = read_room(self, current);
            if (selection && !visited[room.adjacent[selection - 1]]) selection = 0;
            if (!selection) {
                const auto name = normalized(choice);
                for (std::uint32_t candidate = 0; candidate < room_count; ++candidate) {
                    const auto place = read_room(self, candidate);
                    if (normalized(place.label.data()) != name) continue;
                    if (visited[candidate] || candidate == current) {
                        paragraph = "You have visited ";
                        paragraph += place.label.data();
                        paragraph += ".";
                    }
                    break;
                }
                if (paragraph.empty()) paragraph = unseen(choice);
            }
        }
        if (selection) {
            paragraph = describe(selection - 1, label(selection - 1));
            if (paragraph.empty()) paragraph = label(selection - 1);
            if (!append_notices(self, selection - 1, label(selection - 1), paragraph, error)) return false;
            if (*static_cast<const std::uint32_t*>(self.data("narrator_enabled")) &&
                !capture_scene(self, selection - 1, count, error)) return false;
        } else if (paragraph.empty()) {
            paragraph = room_count ? "Choose a place to inspect, or type go to followed by a House place."
                                   : "Choose an option by number or name, or type look.";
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

const ClassBinding& text_adventure_binding(bool object_details) {
    const auto make_binding = [](bool include_details) {
        ClassSchema schema;
        schema.identity = "text_adventure";
        schema.origin_language = "c++";
        schema.fields = {
            {"rooms", "uint8", -1, text_adventure_room_capacity * sizeof(TextAdventureRoom)},
            {"room_count", "uint32"},
            {"current_room", "uint32"},
            {"visited_rooms", "uint8", -1, text_adventure_room_capacity},
            {"map_actor", "uint32"},
            {"map_item", "uint32"},
            {"map_carried", "uint32"},
            {"destination", "int32"},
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
        if (include_details)
            schema.fields.push_back({"object_details", "uint8", -1, text_adventure_object_details_bytes});
        schema.methods = {{"respond", "nodus.text_adventure.respond", 0, false}};
        ClassBinding result(std::move(schema));
        result.bind("respond", respond);
        return result;
    };
    static const auto full = make_binding(true);
    static const auto previous = make_binding(false);
    return object_details ? full : previous;
}

} // namespace nodus::oop

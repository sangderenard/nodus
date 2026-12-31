#include "text_adventure.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstring>
#include <map>
#include <random>
#include <string_view>

namespace nodus::oop {
namespace script = narrator_script;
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

TextAdventureRoom read_room(const GenericObject& self, std::uint32_t room) {
    TextAdventureRoom result;
    const auto* rooms = static_cast<const char*>(self.object()->field("rooms"));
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

// Read the same indexed labels and PATHER destinations the seated row uses.
// Nothing here grants possession, walks an actor, or guesses an object's position.
struct Targets {
    explicit Targets(const GenericObject& self) {
        auto& object = *self.object();
        const TableClassField* labels{};
        items = static_cast<const char*>(object.field("item_labels", &labels));
        if (items) item_count = labels->count / text_adventure_label_bytes;
        access = static_cast<const std::uint8_t*>(object.field("item_access"));
        destinations = static_cast<const std::int32_t*>(object.field("object_targets"));
        rooms = *static_cast<const std::uint32_t*>(object.field("room_count"));
        const auto current = *static_cast<const std::uint32_t*>(object.field("current_room"));
        if (current < rooms && rooms <= text_adventure_room_capacity) room = read_room(self, current);
        room.object_count = std::min<std::size_t>(room.object_count, text_adventure_objects_per_place);
    }
    std::string_view label(std::size_t index, bool landmark) const {
        const auto* data = landmark ? room.objects.data() : items;
        return read_text(data + index * text_adventure_label_bytes, text_adventure_label_bytes);
    }
    TextAdventureRoom room{};
    const char* items{};
    const std::uint8_t* access{};
    const std::int32_t* destinations{};
    std::size_t rooms{}, item_count{};
};

// A compass word can name an authored destination. It does not imply an
// edge to the first place or object containing that word.
std::string_view direction(std::string_view word) {
    for (auto [abbreviation, name] : script::compass)
        if (word == abbreviation || word == name) return name;
    return {};
}

bool starts_with_word(std::string_view line, std::string_view word) {
    return line.size() > word.size() && line.starts_with(word) && line[word.size()] == ' ';
}

constexpr std::string_view word_breaks=" \r\n\t_";

std::string_view take_word(std::string_view& input) {
    const auto first=input.find_first_not_of(word_breaks);
    if (first==input.npos) { input={}; return {}; }
    input.remove_prefix(first);
    const auto end=input.find_first_of(word_breaks);
    const auto word=input.substr(0,end);
    input=end==input.npos ? std::string_view{} : trim(input.substr(end+1));
    return word;
}

enum class Operand { none, object, destination, topic };
struct CommandRule {
    std::string_view action;
    Operand operand{};
    bool allow_empty{}, allow_connector{};
};
struct GrammarNode {
    std::map<std::string_view,std::size_t,std::less<>> next;
    CommandRule rule;
};

bool travel_connector(std::string_view word) {
    return std::ranges::find(script::travel_connectors,word)!=std::end(script::travel_connectors);
}

const std::vector<GrammarNode>& command_grammar() {
    static const auto tree=[] {
        std::vector<GrammarNode> nodes(1);
        const auto add=[&](std::string_view phrase,CommandRule rule) {
            std::size_t at{};
            while (!phrase.empty()) {
                const auto word=take_word(phrase);
                const auto [edge,added]=nodes[at].next.try_emplace(word,nodes.size());
                at=edge->second;
                if (added) nodes.emplace_back();
            }
            nodes[at].rule=rule;
        };
        for (const auto& group : script::questions)
            for (const auto phrase : group.words) add(phrase,{group.action,Operand::none,true});
        for (const auto& group : script::requests) {
            const auto operand=group.action==script::go ? Operand::destination :
                group.action==script::vocabulary ? Operand::topic : Operand::object;
            for (const auto phrase : group.words) {
                const auto last=phrase.substr(phrase.find_last_of(' ')+1);
                add(phrase,{group.action,operand,phrase==group.action || operand==Operand::topic,
                    operand==Operand::destination && !travel_connector(last)});
            }
        }
        add("walk up",{"go up",Operand::none,true});
        return nodes;
    }();
    return tree;
}

} // namespace

TextAdventureParse text_adventure_parse(std::string_view input) {
    input = trim(input);
    const auto original=input;
    while (input.size()>1 && (input.ends_with('?') || input.ends_with('!') || input.ends_with('.')))
        input=trim(input.substr(0,input.size()-1));
    const auto refused=[&] { return TextAdventureParse{std::string(original),true}; };
    auto after=input;
    const auto first=normalized(take_word(after));
    if (first=="please" || first=="please,") input=after;
    else if ((first=="could" || first=="can") && normalized(take_word(after))=="you") input=after;
    if (input.empty()) return {std::string(original),!original.empty()};
    if (const auto heading=direction(normalized(input));!heading.empty())
        return {std::string(script::go)+" "+std::string(heading)};

    // An edge commits to that branch. Only a node with an operand rule may consume a target.
    const auto& tree=command_grammar();
    std::size_t at{};
    auto rest=input;
    for (auto remaining=rest;!remaining.empty();remaining=rest) {
        const auto next=tree[at].next.find(normalized(take_word(remaining)));
        if (next==tree[at].next.end()) break;
        at=next->second;
        rest=remaining;
    }
    if (!at) return {std::string(original)};  // Other fitted commands and bare names have their own resolver.
    const auto rule=tree[at].rule;
    if (rule.action.empty()) return refused();
    if (rest.empty()) return rule.allow_empty ? TextAdventureParse{std::string(rule.action)} : refused();
    if (rule.operand==Operand::none) return refused();
    if (rule.operand!=Operand::topic) {
        auto remainder=rest;
        auto word=normalized(take_word(remainder));
        if (rule.operand==Operand::destination && travel_connector(word)) {
            if (!rule.allow_connector) return refused();
            rest=remainder;
            word=normalized(take_word(remainder));
            if (travel_connector(word)) return refused();
        }
        if (word==script::article) rest=remainder;
        if (rest.empty()) return refused();
        for (auto words=rest;!words.empty();) {
            const auto token=normalized(take_word(words));
            auto following=words;
            if ((token=="then" || token=="and") &&
                (token=="then" || tree.front().next.contains(normalized(take_word(following))))) return refused();
        }
    }
    if (rule.operand==Operand::destination) {
        if (const auto heading=direction(normalized(rest));!heading.empty()) rest=heading;
    }
    return {std::string(rule.action).append(" ").append(rest)};
}

std::string text_adventure_command(std::string_view input) { return text_adventure_parse(input).command; }

std::string text_adventure_vocabulary(std::string_view command,bool seated) {
    const auto find_topic=[&]() -> std::string_view {
        const auto tail=trim(command.substr(std::min(command.size(),sizeof(script::vocabulary)-1)));
        if (tail=="directions") return tail;
        for (const auto& phrase : script::questions)
            if (std::ranges::find(phrase.words,tail)!=phrase.words.end()) return phrase.action;
        for (const auto& phrase : script::requests)
            if (std::ranges::find(phrase.words,tail)!=phrase.words.end()) return phrase.action;
        return tail;
    };
    const auto topic=find_topic();
    std::string result;
    const auto line=[&](std::string_view text) {
        if (!result.empty()) result+='\n';
        result+=text;
    };
    const auto list=[&](std::string_view heading,std::span<const std::string_view> words) {
        line(heading);
        result+=" — ";
        for (std::size_t i=0;i<words.size();++i) {
            if (i) result+=", ";
            result+=words[i];
        }
    };
    if (topic.empty()) line(seated
        ? "Vocabulary. Type vocabulary look, vocabulary go, vocabulary take, vocabulary menu, or vocabulary grammar to focus the list."
        : "Vocabulary. Type vocabulary look, vocabulary go, vocabulary take, or vocabulary grammar to focus the list.");
    for (const auto& phrase : script::questions)
        if (topic.empty() || topic==phrase.action) list(phrase.action,phrase.words);
    for (const auto& phrase : script::requests) {
        if (phrase.action==script::vocabulary) continue;
        if (!topic.empty() && topic!=phrase.action) continue;
        list(std::string(phrase.action)+" <name or number>",phrase.words);
    }
    if (topic.empty() || topic==script::go || topic=="directions") {
        line("Compass words are destination names. A direction works when the map has a matching route.");
        for (const auto& [short_name,name] : script::compass) {
            result+=' ';
            result+=name;
            result+=" (";
            result+=short_name;
            result+=')';
        }
        line("Try go to the cabinet or walk to 2. A bare number can choose a listed option.");
    }
    if (seated && (topic.empty() || topic=="menu")) {
        line("menu lists the controls offered to your seat. Choose by number, dotted path or label. Type back or exit to leave the menu.");
        line("Use use <name> or open <name> to ask how to operate a fitted object. The menu lists its available actions.");
    }
    if (topic.empty() || topic=="grammar") {
        line("Use objects, exits or inventory for names. Inspecting a name reports what is there. Use go to travel and take to request pickup.");
        line("Look around is a complete sentence. Look at, look inside and inspect each need a name after them. Use go north for a direction or go to the cabinet for a named destination.");
        line("Please and could you can introduce a command. Try please look at the cabinet or could you walk up to the cabinet?");
        line("Use the full name when several things share a word. Enter one action per turn.");
    }
    if (result.empty()) line("Unknown vocabulary topic. Type vocabulary for the full list.");
    return result;
}

int text_adventure_target(const GenericObject& self, std::string_view name, bool landmark) {
    const auto target = normalized(name);
    if (target.empty()) return -1;
    const Targets list(self);
    std::size_t number{};
    const auto parsed = std::from_chars(target.data(), target.data() + target.size(), number);
    const bool numeric = parsed.ec == std::errc{} && parsed.ptr == target.data() + target.size();
    auto ordinal = list.rooms + (landmark ? list.item_count : 0);
    int exact = -1, partial = -1;
    const auto count = landmark ? list.room.object_count : list.item_count;
    for (std::size_t i = 0; i < count; ++i) {
        const auto label = normalized(list.label(i, landmark));
        if (numeric) {
            if ((!landmark || (list.destinations && list.destinations[i] > 0)) && ++ordinal == number)
                return label.empty() ? -1 : int(i);
        } else if (label == target) {
            exact = exact == -1 ? int(i) : -2;
        } else if ((" " + label + " ").find(" " + target + " ") != std::string::npos) {
            partial = partial == -1 ? int(i) : -2;
        }
    }
    return exact == -1 && direction(target).empty() ? partial : exact;
}

namespace {

bool project_room(GenericObject& self, std::uint32_t count) {
    const auto current = *static_cast<const std::uint32_t*>(self.data("current_room"));
    if (current >= count || count > text_adventure_room_capacity) return false;
    const auto room = read_room(self, current);
    if (room.adjacent_count > text_adventure_choices || room.object_count > text_adventure_objects_per_place) return false;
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
        std::memcpy(predicates + offset, script::spans, sizeof(script::spans));
        std::memcpy(predicates + offset + length, script::has, sizeof(script::has));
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
            if (n) destinations += script::conjunction(n, names.size());
            destinations += names[n];
        }
        if (names.empty()) destinations = room.label.data();
        if (destinations.size() >= text_adventure_label_bytes) continue;
        const auto offset = (i * text_adventure_facts_per_choice + 2) * text_adventure_label_bytes;
        const char* relation = names.empty() ? script::only_connection : script::more_connections;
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
            paragraph += script::notice_none;
            paragraph += room;
            paragraph += ".";
        }
        return true;
    }

    const auto* labels = static_cast<const char*>(self.data("notice_labels"));
    for (std::size_t object = 0; object < count; ++object) {
        if (!notice()) continue;
        const auto index = place * text_adventure_objects_per_place + object;
        paragraph += script::notice;
        paragraph += read_text(labels + index * text_adventure_label_bytes, text_adventure_label_bytes);
        paragraph += script::here;
        paragraph += room;
        paragraph += ".";
    }
    return true;
}

std::string discover(GenericObject& self, std::string_view intent) {
    const Targets list(self);
    std::string result;
    const bool help = intent == script::help, routes = intent == script::exits;
    const auto line = [&](std::string text) {
        if (result.size() + text.size() + 2 >= text_adventure_paragraph_bytes) return;
        if (!result.empty()) result += "\n";
        result += text;
    };
    if (help) line(script::orientation);
    if (help && list.items) line(script::seat_help);
    if (routes || help) {
        if (list.room.adjacent_count) {
            line(script::exits_heading);
            const auto* known = static_cast<const std::uint8_t*>(self.data("visited_rooms"));
            const bool mapped = *static_cast<const std::uint32_t*>(self.data("map_carried")) != 0;
            for (std::size_t i = 0; i < list.room.adjacent_count; ++i) {
                const auto at = list.room.adjacent[i];
                const auto place = read_room(self, at);
                line(script::route(i + 1, known[at] || mapped ? place.label.data() : script::unexplored));
            }
        } else line(script::no_exits);
        if (list.rooms == 1 && !list.room.adjacent_count) {
            line(script::here_heading);
            line(script::route(1, list.room.label.data()));
        }
    }
    std::string first_item, first_place;
    bool items_shown = false, objects_shown = false;
    auto ordinal = list.rooms;
    const auto* item_targets=static_cast<const std::int32_t*>(self.data("item_targets"));
    for (std::size_t i = 0; i < list.item_count; ++i) {
        ++ordinal;
        if (item_targets && item_targets[i]<0 && (!list.access || !list.access[i])) continue;
        const auto label = std::string(list.label(i, false));
        if (label.empty()) continue;
        if (first_item.empty() && list.access && list.access[i] == 2) first_item = label;
        if (!help && !items_shown) {
            line(script::inventory_heading);
            items_shown = true;
        }
        if (routes) line(script::route(ordinal, label));
        else if (!help) line(std::to_string(ordinal) + ". " + label);
    }
    for (std::size_t i = 0; i < list.room.object_count; ++i) {
        const bool reachable = list.destinations && list.destinations[i] > 0;
        if (reachable) ++ordinal;
        const auto label = std::string(list.label(i, true));
        if (label.empty()) continue;
        if (reachable && first_place.empty()) first_place = label;
        if (!help && !objects_shown && (!routes || reachable)) {
            line(list.destinations ? script::fitted_heading : script::objects_heading);
            objects_shown = true;
        }
        if (routes && reachable) line(script::route(ordinal, label));
        else if (!help && !routes) line(reachable ? std::to_string(ordinal) + ". " + label : label);
    }
    if (intent == script::objects && result.empty()) line(script::no_objects);
    if (!routes) {
        if (!first_place.empty()) line(script::inspect_hint(first_place, true));
        else if (list.room.object_count) line(script::inspect_hint(std::string(list.label(0, true)), false));
        if (!first_item.empty()) line(script::take_hint(first_item, true));
        else if (help && list.items) line(script::inventory_help);
        if (intent == script::look) line(script::more_help);
    }
    return result;
}

bool inspect_object(GenericObject& self, std::uint32_t place, std::string_view target, std::string& reply) {
    const auto room = read_room(self, place);
    const auto room_name = read_text(room.label.data(), room.label.size());
    const int item = text_adventure_target(self, target, true);
    const int tool = text_adventure_target(self, target);
    if (item == -2 || tool == -2 || (item >= 0 && tool >= 0)) {
        reply = script::ambiguous;
        return true;
    }
    if (tool >= 0) {
        const Targets list(self);
        const auto name = std::string(list.label(tool, false));
        reply = script::inspection(name);
        if (const auto* present = static_cast<const std::uint8_t*>(self.data("item_present"))) {
            const auto* words = static_cast<const char*>(self.data("service_words"));
            if (words && words[tool*text_adventure_command_bytes]) {
                reply += "\n";
                reply += present[tool] == 1 ? script::in_place : present[tool] == 2 ? script::removed : script::awaiting;
                auto rows = read_text(words + tool*text_adventure_command_bytes,text_adventure_command_bytes);
                while (!rows.empty()) {
                    auto end = rows.find('\n');
                    auto row = rows.substr(0,end);
                    auto separator = row.find('\t');
                    if (separator != row.npos) {
                        const auto pose = text_adventure_service_pose(row.substr(0,separator));
                        if (pose && present[tool]==pose)
                            reply += "\n" + std::string(row.substr(separator+1)) + " " + name;
                    }
                    rows.remove_prefix(end == rows.npos ? rows.size() : end+1);
                }
            }
        }
        if (list.access && list.access[tool] == 2) reply += " " + script::take_hint(name, false);
        return true;
    }
    if (item >= 0) {
        const auto name = read_text(room.objects.data() + item * text_adventure_label_bytes, text_adventure_label_bytes);
        reply = script::inspection(name, room_name);
        auto& seed = *static_cast<std::uint32_t*>(self.data("notice_seed"));
        const bool fitted = self.data("object_targets") != nullptr;
        if (!seed && !fitted) return true;
        const auto* details = static_cast<const char*>(self.data("object_details"));
        if (!details) return true;
        auto lines = read_text(details, text_adventure_object_details_bytes);
        const auto key = std::string(room_name) + "\t" + std::string(name) + "\t";
        struct Group { std::string_view kind; std::vector<std::string_view> labels; };
        std::vector<Group> groups;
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
            if (kind.empty() || label.empty() || (!fitted && !roll_notice(seed, kind == script::legacy_front_control ? 2 : 4)))
                continue;
            if (fitted) {
                const auto found = std::find_if(groups.begin(), groups.end(),
                    [kind](const Group& group) { return group.kind == kind; });
                if (found == groups.end()) groups.push_back({kind, {label}});
                else found->labels.push_back(label);
                continue;
            }
            if (reply.size() + kind.size() + label.size() + 28 >= text_adventure_paragraph_bytes)
                break;
            reply += script::detail;
            reply += kind;
            reply += script::labeled;
            reply += label;
            reply += ".";
        }
        for (const auto& [heading, labels] : groups) {
            const bool compact = labels.size() == 1;
            for (std::size_t i = 0; i < labels.size(); ++i) {
                std::string entry;
                if (!i) entry = "\n" + std::string(heading);
                entry += compact ? " " : "\n- ";
                entry += labels[i];
                if (reply.size() + entry.size() >= text_adventure_paragraph_bytes) return true;
                reply += entry;
            }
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
    std::string scene = script::scene_location;
    scene += label(text_adventure_scene_facts);
    scene += script::scene_focus;
    scene += label(focus);
    scene += "\n";
    const auto append_place = [&](std::size_t place) {
        scene += script::scene_place;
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
    scene += script::scene_objects;
    if (!counts[focus]) scene += script::scene_none;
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
    const auto parsed_command = text_adventure_parse(read_text(command, command_field->count));
    const std::string_view input = parsed_command.command;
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
            else prose += script::pronoun;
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
    const auto examination = starts_with_word(verb, script::examine)
        ? std::string_view(verb).substr(sizeof(script::examine)) : std::string_view{};
    const auto* visited = static_cast<const std::uint8_t*>(self.data("visited_rooms"));
    const auto current = *static_cast<const std::uint32_t*>(self.data("current_room"));
    const bool carrying_map = *static_cast<const std::uint32_t*>(self.data("map_carried")) != 0;
    const auto unseen = [](std::string_view name) {
        return script::unseen + std::string(name) + ".";
    };
    if (parsed_command.malformed) {
        paragraph=script::incomplete_command;
    } else if (verb==script::vocabulary || starts_with_word(verb,script::vocabulary)) {
        paragraph=text_adventure_vocabulary(verb,self.data("item_labels")!=nullptr);
    } else if (room_count && (verb == script::help || verb == script::objects || verb == script::exits || verb == script::examine || verb == script::take)) {
        paragraph = discover(self, verb == script::examine || verb == script::take ? script::objects : verb);
    } else if (!room_count && verb == script::help) {
        paragraph = script::choice_help;
    } else if (room_count && (verb == script::go || starts_with_word(verb, script::go))) {
        const auto target = trim(input.substr(sizeof(script::go) - 1));
        const auto name = normalized(target);
        const auto room = read_room(self, current);
        std::uint32_t exit{};
        const auto parsed = std::from_chars(name.data(), name.data() + name.size(), exit);
        if (name.empty()) {
            paragraph = discover(self, script::exits);
        } else if (parsed.ec == std::errc{} && parsed.ptr == name.data() + name.size()) {
            // A one-place walk board has no exits. Its sole numbered destination
            // is the floor node that FPS PATHER already resolves for that place.
            if (room_count == 1 && exit == 1 && !room.adjacent_count) destination = std::int32_t(current);
            else if (!exit || exit > room.adjacent_count) paragraph = script::no_exit_number;
            else destination = static_cast<std::int32_t>(room.adjacent[exit - 1]);
        } else {
            const bool compass = !direction(name).empty();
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
                if (!compass && known && place_name.find(name) != std::string::npos) partial.push_back(candidate);
            }
            if (!exact && partial.size() == 1) destination = static_cast<std::int32_t>(partial.front());
            if (!exact && partial.size() > 1) {
                paragraph = script::matches;
                for (const auto candidate : partial) {
                    paragraph += " ";
                    paragraph += read_room(self, candidate).label.data();
                    paragraph += ".";
                }
            } else if (destination < 0) {
                paragraph = compass ? script::missing_destination(name) + "\n" + discover(self, script::exits)
                                    : unseen(target);
            }
        }
        if (room_count > 1 && destination >= 0 && static_cast<std::uint32_t>(destination) == current) {
            destination = -1;
            paragraph = script::already_there;
        } else if (destination >= 0) {
            paragraph = script::walking_to;
            paragraph += read_room(self, static_cast<std::uint32_t>(destination)).label.data();
            paragraph += ".";
        }
    } else if (room_count && !examination.empty() && inspect_object(self, current, examination, paragraph)) {
        // Object examinations roll their own authored details on this turn.
    } else if (verb == script::where) {
        paragraph = script::location;
        paragraph += static_cast<const char*>(self.data("title"));
        paragraph += ".";
    } else if (verb.empty() || verb == script::look) {
        const auto* title = static_cast<const char*>(self.data("title"));
        const auto* relation = static_cast<const char*>(self.data("choice_relation"));
        const auto scene = read_text(title, text_adventure_label_bytes);
        paragraph = describe(text_adventure_scene_facts, scene);
        if (paragraph.empty()) paragraph = scene;
        else if (count) paragraph += script::pronoun;
        std::string menu;
        if (count) {
            menu = "\n\n";
            menu += room_count && self.data("item_labels") ? script::exits_heading : script::choices;
            paragraph += " ";
            paragraph += read_text(relation, text_adventure_label_bytes);
            paragraph += " ";
            for (std::uint32_t index = 0; index < count; ++index) {
                if (index) paragraph += script::conjunction(index, count);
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
        if (room_count && count && !carrying_map) menu += script::explore;
        paragraph += menu;
        if (room_count && self.data("item_labels")) {
            if (!count) paragraph.append("\n").append(script::no_exits);
            paragraph += "\n\n" + discover(self, script::look);
        }
        if (*static_cast<const std::uint32_t*>(self.data("narrator_enabled")) &&
            !capture_scene(self, text_adventure_scene_facts, count, error)) return false;
    } else {
        auto choice = input;
        for (const std::string_view prefix : script::choice_prefixes) {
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
                        paragraph = script::visited;
                        paragraph += place.label.data();
                        paragraph += ".";
                    }
                    break;
                }
                if (paragraph.empty() && self.data("object_targets")) {
                    // A bare local noun asks for its description. It cannot
                    // move a seat, pick an item up or operate a control.
                    if (!inspect_object(self, current, name, paragraph))
                        paragraph = script::unknown;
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
            paragraph = room_count ? script::choose_place : script::choose_option;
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

ClassBinding player_text_adventure_binding(std::uint64_t capacity, std::uint64_t items, bool landmarks, std::size_t interface_bytes) {
    auto schema = text_adventure_binding().schema();
    schema.fields.push_back({"player_visits", "uint8", -1, capacity * text_adventure_room_capacity});
    schema.fields.push_back({"player_identity", "uint8", -1, capacity * 64});
    schema.fields.push_back({"item_labels", "uint8", -1, items * text_adventure_label_bytes});
    schema.fields.push_back({"item_targets", "int32", -1, items});
    schema.fields.push_back({"item_access", "uint8", -1, items});
    if (landmarks) schema.fields.push_back({"object_targets", "int32", -1, text_adventure_objects_per_place});
    if (interface_bytes) {
        schema.fields.push_back({"machine_interfaces", "uint8", -1, interface_bytes});
        schema.fields.push_back({"instance_count", "uint32", -1, 1});
        schema.fields.push_back({"item_instance", "int32", -1, items});
        schema.fields.push_back({"item_pose", "int32", -1, items});
        schema.fields.push_back({"service_words", "uint8", -1, items * text_adventure_command_bytes});
        schema.fields.push_back({"item_present", "uint8", -1, items});
        schema.fields.push_back({"item_identities", "uint8", -1, items * 128});
    }
    ClassBinding result(std::move(schema));
    result.bind("respond", respond);
    return result;
}

} // namespace nodus::oop

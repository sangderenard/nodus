#include "text_adventure.h"

#include <algorithm>
#include <charconv>
#include <cstring>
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
    std::uint32_t selection{};
    std::string paragraph;
    if (input.empty() || input == "look") {
        const auto* title = static_cast<const char*>(self.data("title"));
        const auto* description = static_cast<const char*>(self.data("description"));
        paragraph = read_text(title, text_adventure_label_bytes);
        const auto detail = read_text(description, text_adventure_detail_bytes);
        if (!detail.empty()) {
            if (!paragraph.empty()) paragraph += "\n\n";
            paragraph += detail;
        }
        if (count) paragraph += "\n\nYou can choose:";
        for (std::uint32_t index = 0; index < count; ++index) {
            paragraph += "\n" + std::to_string(index + 1) + ". ";
            paragraph += label(index);
        }
    } else {
        const auto choice = input.starts_with("choose ") ? trim(input.substr(7)) : input;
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
            const auto* details = static_cast<const char*>(self.data("choice_details"));
            paragraph = read_text(details + (selection - 1) * text_adventure_detail_bytes,
                                  text_adventure_detail_bytes);
        } else {
            paragraph = "Choose an option by number or name, or type look.";
        }
    }
    TableClassField const* reply_field{};
    auto* reply = static_cast<char*>(self.data("paragraph", &reply_field));
    std::memset(reply, 0, reply_field->count);
    std::memcpy(reply, paragraph.data(), paragraph.size());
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
            {"description", "uint8", -1, text_adventure_detail_bytes},
            {"choice_count", "uint32"},
            {"choice_labels", "uint8", -1, text_adventure_choices * text_adventure_label_bytes},
            {"choice_details", "uint8", -1, text_adventure_choices * text_adventure_detail_bytes},
            {"command", "uint8", -1, 256},
            {"paragraph", "uint8", -1, 2048},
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

#pragma once

#include "../tools/native_console.h"
#include "text_adventure_player.h"

#include <charconv>
#include <map>
#include <set>

namespace nodus::oop {
// Object owners submit a UTF-8 JSON tree on the narrator's menu input.
// The outgoing order is the player's original text and a *separate* leaf
// selected from that tree. Only the owner can interpret its action.
using MenuId = std::array<char, text_adventure_label_bytes>;
struct TextMenuAction {
    PlayerTextOrder original{};
    MenuId object{}, action{};
};
struct TextMenuReceipt {
    PlayerTextReply response{};
    MenuId object{}, action{};
    bool matches(const TextMenuAction& request) const {
        return response.seat == request.original.seat &&
            response.reply.ticket == request.original.order.ticket &&
            object == request.object && action == request.action &&
            response.reply.paragraph.back() == 0;
    }
};

class TextMenus {
    struct Node {
        std::string id, label, action;
        std::vector<Node> children;
        ControlPermission permission{ControlPermission::unclassified};
        bool operator==(const Node&) const = default;
    };
    struct Cursor {
        PlayerJourneySeat owner{};
        bool open{}, safe{};
        std::vector<std::size_t> path;
    };
    std::vector<Node> roots_;
    std::map<std::size_t, Cursor> cursors_;
    static std::string lower(std::string s) {
        for (auto& c : s) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        return s;
    }
    static bool identifier(const std::string& value) {
        return !value.empty() && value.size() < text_adventure_label_bytes &&
            value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.:-") == std::string::npos;
    }
    static bool decode(const nodus::console::Json& json, Node& node, std::size_t depth,
            std::set<std::string>& ids, std::set<std::string>& actions) {
        using J = nodus::console::Json;
        if (depth > 8 || json.t != J::T::Obj || ids.size() + actions.size() >= 128) return false;
        const auto* label = json.get("label");
        if (!label || label->t != J::T::Str || label->s.empty() || label->s.size() >= text_adventure_label_bytes ||
            label->s.front() == ' ' || label->s.back() == ' ' ||
            std::any_of(label->s.begin(), label->s.end(), [](unsigned char c) { return c < 32 || c == 127; })) return false;
        node.label = label->s;
        if (const auto* action = json.get("action")) {
            // Only the object's wired menu input carries this contract.
            // A player's text selects a leaf and cannot change its access.
            const auto* permission = json.get("permission");
            if (permission) {
                if (permission->t != J::T::Str) return false;
                if (permission->s == "object") node.permission = ControlPermission::object;
                else if (permission->s == "rack") node.permission = ControlPermission::rack;
                else return false;
            }
            if (!depth || json.o.size() != (permission ? 3 : 2) || action->t != J::T::Str || !identifier(action->s) ||
                !actions.insert(action->s).second) return false;
            node.action = action->s;
            return true;
        }
        const auto* id = json.get("id");
        const auto* choices = json.get("children");
        if (json.o.size() != 3 || !id || id->t != J::T::Str || !identifier(id->s) ||
            !ids.insert(id->s).second || !choices || choices->t != J::T::Arr ||
            choices->a.empty() || choices->a.size() > 32) return false;
        node.id = id->s;
        std::set<std::string> labels;
        for (const auto& child : choices->a) {
            auto& next = node.children.emplace_back();
            if (!decode(child, next, depth + 1, ids, actions) || !labels.insert(lower(next.label)).second) return false;
        }
        return true;
    }
    Cursor& cursor(std::size_t slot, const PlayerJourneySeat& seat) {
        auto& state = cursors_[slot];
        if (state.owner != seat) state = Cursor{seat};
        return state;
    }
    static bool world(const std::string& command) {
        const auto verb = command.substr(0, command.find(' '));
        return verb == "look" || verb == "where" || verb == "examine" || verb == "inspect" ||
            verb == "inventory" || verb == "items" || verb == "go" || verb == "take" ||
            verb == "help" || verb == "objects" || verb == "exits" || verb == "use" || verb == "open";
    }
    static bool safe_command(const std::string& command) {
        const auto verb = command.substr(0, command.find(' '));
        if (verb == "choose" && command.size() > 7)
            return command.find_first_not_of("0123456789.", 7) != std::string::npos;
        return command == "menu safe" || verb == "safe" || verb == "balance" || verb == "stock" ||
            verb == "accounts" || verb == "quote" || verb == "order" || verb == "buy" ||
            verb == "market" || verb == "btc" || verb == "deposit" || verb == "withdraw";
    }
    const std::vector<Node>& choices(const std::vector<std::size_t>& path) const {
        auto* nodes = &roots_;
        for (auto index : path) nodes = &nodes->at(index).children;
        return *nodes;
    }
    std::string show(const Cursor& state, bool safe_available, bool guest) const {
        std::string text = "Menu";
        const auto* rows = &roots_;
        for (auto i : state.path) {
            text += " / " + (*rows)[i].label;
            rows = &(*rows)[i].children;
        }
        for (std::size_t i = 0; i < rows->size(); ++i)
            text += "\n" + std::to_string(i + 1) + ". " + (*rows)[i].label;
        if (state.path.empty() && safe_available) text += "\nType menu safe for the Safe.";
        if (guest && !state.path.empty() && roots_[state.path.front()].id == "nodus.assembly")
            text += "\nGuests can inspect the machines. Their controls require a reserved seat.";
        text += "\nChoose a number or label, use a path such as 1.2, or type back or exit.";
        return text;
    }
public:
    static constexpr std::size_t max_bytes = 65536;
    enum class Kind { world, display, safe, player, object };
    struct Turn {
        Kind kind{Kind::world};
        std::string text;
        TextMenuAction event{};
    };
    // These are the fitted player's own destinations, read from the existing
    // inventory. The menu cannot create equipment or authorize a Safe action.
    void fit_player(const std::vector<std::string>& labels,
                    const std::vector<std::string>& landmarks = {}) {
        if (!roots_.empty() || labels.empty() || labels.size() > 32) return;
        namespace script = narrator_script;
        Node player{"nodus.player", script::menu_player};
        Node walk{"walk", script::walk_to}, take{"take", script::pick};
        walk.children.push_back({{}, script::centre, "go 1"});
        for (std::size_t i = 0; i < labels.size(); ++i) {
            if (labels[i].empty()) continue;
            const auto index = std::to_string(i + 2);
            walk.children.push_back({{}, labels[i], "go " + index});
            take.children.push_back({{}, labels[i], "take " + index});
        }
        Node examine{"examine", script::inspect_tool};
        for (const auto& label : labels)
            if (!label.empty()) examine.children.push_back({{},label,"examine " + label});
        for (const auto& label : landmarks)
            walk.children.push_back({{},label,"go " + label});
        player.children.push_back(std::move(walk));
        player.children.push_back(std::move(take));
        player.children.push_back({{}, script::carry, "inventory"});
        player.children.push_back(std::move(examine));
        roots_.push_back(std::move(player));
        if (!landmarks.empty()) {
            // The fitted assembly and its panels are destinations, never items.
            const auto& name = landmarks.front();
            Node assembly{"nodus.assembly", name};
            assembly.children.push_back({{}, std::string(script::walk_to) + " " + name, "go " + name});
            assembly.children.push_back({{}, std::string(script::inspect) + " " + name, "examine " + name});
            Node panels{"panels", script::panels};
            for (std::size_t i=1; i<landmarks.size(); ++i)
                panels.children.push_back({{},landmarks[i],"examine " + landmarks[i]});
            if (!panels.children.empty()) assembly.children.push_back(std::move(panels));
            roots_.push_back(std::move(assembly));
        }
    }
    bool submit(const std::string& bytes) {
        if (bytes.empty() || bytes.size() > max_bytes) return false;
        nodus::console::Json json;
        Node tree;
        std::set<std::string> ids, actions;
        if (!nodus::console::Parser(bytes).parse(json) || !decode(json, tree, 0, ids, actions) ||
            lower(tree.id) == "nodus.player" || lower(tree.id) == "nodus.assembly" || lower(tree.id) == "safe" ||
            lower(tree.label) == "player" || lower(tree.label) == "safe") return false;
        for (const auto& root : roots_)
            if (root.id != tree.id && lower(root.label) == lower(tree.label)) return false;
        for (std::size_t index = 0; index < roots_.size(); ++index) {
            if (roots_[index].id != tree.id) continue;
            if (roots_[index] == tree) return true;
            roots_[index] = std::move(tree);
            // A saved ordinal must never silently name a different action.
            for (auto& [slot, state] : cursors_)
                if (!state.path.empty() && state.path.front() == index) state = Cursor{state.owner};
            return true;
        }
        if (roots_.size() >= 32) return false;
        roots_.push_back(std::move(tree));
        return true;
    }
    // Safe reserves the final padding byte for a continuation. Clear it
    // before the paragraph leaves the narrator, including malformed replies.
    bool safe_reply(std::size_t slot, const PlayerJourneySeat& seat, TextAdventureReply& response) {
        auto& state = cursor(slot, seat);
        const auto focus = std::exchange(response.paragraph.back(), char{});
        state = Cursor{seat};
        if ((focus != 0 && focus != 1) || response.paragraph[response.paragraph.size()-2]) return false;
        state.safe = focus == 1;
        return true;
    }
    Turn navigate(const PlayerTextSlot& actor, const PlayerTextOrder& input, std::string command, bool safe_connected) {
        const auto slot = actor.index;
        const bool safe_available = safe_connected;
        const auto& seat = input.seat;
        if (!seat.session || !seat.identity.front() || seat.identity.back() || slot >= 4096 ||
            command.size() >= text_adventure_command_bytes) return {Kind::display, "Invalid player menu request."};
        auto& state = cursor(slot, seat);
        command = lower(std::move(command));
        if (command == "exit" && (state.safe || state.open)) {
            state = Cursor{seat};
            return {Kind::display, "Menu closed."};
        }
        const auto safe = [&]() -> Turn {
            if (actor.allows(ControlPermission::rack)) return {Kind::safe};
            if (actor.guest && (command == "safe" || command == "menu safe" ||
                command == "balance" || command == "accounts" || command == "safe balance" ||
                command.starts_with("deposit ") || command.starts_with("withdraw ")))
                return {Kind::safe};
            state = Cursor{seat};
            return {Kind::display, std::string(rack_refusal)};
        };
        // A label offered in the open list has precedence over a world
        // verb (e.g. Walk to, Take), or a machine name such as Safe.
        // Only the fitted tree gets this precedence, never a submitted tree.
        bool fitted_choice = false;
        if (state.open && !state.path.empty()) {
            const auto& root = roots_[state.path.front()];
            if (root.id == "nodus.player" || root.id == "nodus.assembly") {
                const auto& list = choices(state.path);
                fitted_choice = std::any_of(list.begin(), list.end(),
                    [&](const auto& node){ return lower(node.label) == command; });
            }
        }
        if (!fitted_choice && safe_command(command) && !(state.open && command.starts_with("choose "))) return safe();
        const bool absolute = command == "menu" || command.starts_with("menu ");
        if (absolute) {
            state = Cursor{seat, true};
            if (command == "menu") return {Kind::display, show(state, safe_available, actor.guest)};
            command.erase(0, 5);
            for (const auto& root : roots_)
                if (root.id == "nodus.assembly" && !command.empty() &&
                    lower(root.label).ends_with(" " + command)) command = lower(root.label);
        } else {
            const auto parsed = text_adventure_parse(command);
            if (!fitted_choice && !parsed.malformed && world(parsed.command)) { state = Cursor{seat}; return {}; }
            if (state.safe) return safe();
            if (!state.open) return {};
            if (command == "back") {
                if (state.path.empty()) { state = Cursor{seat}; return {Kind::display, "Menu closed."}; }
                state.path.pop_back();
                return {Kind::display, show(state, safe_available, actor.guest)};
            }
        }
        if (command.starts_with("choose ")) command.erase(0, 7);
        auto path = state.path;
        const bool dotted = command.find_first_not_of("0123456789.") == std::string::npos;
        std::string_view rest(command);
        for (;;) {
            const auto& rows = choices(path);
            const auto dot = dotted ? rest.find('.') : std::string_view::npos;
            const auto part = rest.substr(0, dot);
            std::size_t number{};
            if (dotted && !part.empty()) {
                const auto result = std::from_chars(part.data(), part.data()+part.size(), number);
                if (result.ec != std::errc{} || result.ptr != part.data()+part.size()) number = 0;
            } else {
                for (std::size_t i=0; i<rows.size(); ++i) if (lower(rows[i].label) == part) number = i+1;
            }
            if (!number || number > rows.size()) break;
            const auto& node = rows[number-1];
            if (!node.action.empty()) {
                if (dot != std::string_view::npos) break;
                state.path = path;
                const auto& owner = roots_[path.front()];
                if (owner.id == "nodus.player" || owner.id == "nodus.assembly") return {Kind::player, node.action};
                if (!actor.allows(node.permission)) return {Kind::display, std::string(rack_refusal)};
                Turn turn{Kind::object};
                turn.event.original = input;
                std::copy(owner.id.begin(), owner.id.end(), turn.event.object.begin());
                std::copy(node.action.begin(), node.action.end(), turn.event.action.begin());
                return turn;
            }
            path.push_back(number-1);
            if (dot == std::string_view::npos) {
                state.path = std::move(path);
                return {Kind::display, show(state, safe_available, actor.guest)};
            }
            rest.remove_prefix(dot + 1);
        }
        return {Kind::display, "No such menu choice.\n" + show(state, safe_available, actor.guest)};
    }
};
} // namespace nodus::oop

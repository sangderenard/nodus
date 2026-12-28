#include "text_adventure.h"
#include "tool_api.h"
#include "true_blank.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <optional>
#include <string>

namespace {
using namespace nodus::oop;
using namespace nodus::true_blank;

std::string money(unsigned cents) {
    char result[32];
    std::snprintf(result, sizeof(result), "$%u.%02u", cents / 100, cents % 100);
    return result;
}

std::string_view command(const TextAdventureOrder& order) {
    const auto end = std::find(order.command.begin(), order.command.end(), '\0');
    std::string_view line(order.command.data(), end - order.command.begin());
    const auto first = line.find_first_not_of(" \t\r\n");
    if (first == line.npos) return {};
    return line.substr(first, line.find_last_not_of(" \t\r\n") - first + 1);
}

std::string_view verb(std::string_view line) { return line.substr(0, line.find(' ')); }

TextAdventureReply reply(std::uint64_t ticket, std::string_view text) {
    TextAdventureReply result{};
    result.ticket = ticket;
    std::copy_n(text.data(), std::min(text.size(), result.paragraph.size() - 1), result.paragraph.data());
    return result;
}

std::string_view narrate(std::string_view line) {
    if (line == "look")
        return "A plane stretches out around you. On it stand a service cabinet, an ordering terminal, and a safe.\n"
               "The screen is awake. Type catalogue to see what you can order.";
    if (line == "help")
        return "look, examine <object>, catalogue, balance, order <item> [quantity], deliveries";
    if (line == "examine plane") return "A flat plane. Your starting point.";
    if (line == "examine cabinet" || line == "examine service cabinet")
        return "The service cabinet has a delivery shelf and an opaque, bolted cover. "
               "Behind it sit the narrator, player state and map state.";
    if (line == "examine cover" || line == "examine bolts")
        return "The cover is bolted shut. Its guide rails run upward. Remove the bolts, slide the cover up, "
               "lift it clear, then stow it in inventory. You have no tool to undo the bolts yet.";
    if (line == "examine ordering terminal" || line == "examine terminal")
        return "The terminal lists materials and submits orders. Try catalogue.";
    if (line == "examine safe") return "The safe holds your game funds. Type balance to read its ledger.";
    if (line == "examine narrator") return "The narrator speaks from inside the cabinet.";
    if (line.starts_with("open ") || line.starts_with("remove "))
        return "The cabinet cover is secured by bolts. You have no tool to undo them yet.";
    return "Try look, examine, or help.";
}

class TrueBlankBoard final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "true_blank_board"; }
    const char* name_cstr() const noexcept override { return "True Blank board"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 6; }

    ToolRowPort row_port(int32_t pin) const override {
        switch (pin) {
        case 0: return {ToolPortKind::Argument, 0.f, .2f, "command", sizeof(TextAdventureOrder)};
        case 1: return {ToolPortKind::Return, 1.f, .2f, "response", sizeof(TextAdventureReply)};
        case 2: return {ToolPortKind::Return, 1.f, .5f, "narration command", sizeof(TextAdventureOrder)};
        case 3: return {ToolPortKind::Argument, 0.f, .5f, "board response", sizeof(TextAdventureReply)};
        case 4: return {ToolPortKind::Return, 1.f, .8f, "purchase command", sizeof(TextAdventureOrder)};
        case 5: return {ToolPortKind::Argument, 0.f, .8f, "safe response", sizeof(TextAdventureReply)};
        default: return {};
        }
    }

    bool serialize(OutputArchive& out) const override {
        return out.write(&board_, sizeof(board_)) && out.write(&balance_, sizeof(balance_)) &&
               out.write(&deliveries_, sizeof(deliveries_)) && out.write(&stock_, sizeof(stock_));
    }

    bool deserialize(InputArchive& in) override {
        return in.read(&board_, sizeof(board_)) && board_ >= Board::terminal && board_ <= Board::cabinet &&
               in.read(&balance_, sizeof(balance_)) && in.read(&deliveries_, sizeof(deliveries_)) &&
               in.read(&stock_, sizeof(stock_));
    }

    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        if (response_ && !send(ports, 1, response_)) return;
        if (forward_) {
            send(ports, forward_pin_, forward_);
            return;
        }
        TextAdventureReply response{};
        if (receive(ports, 3, response) || receive(ports, 5, response)) {
            if (board_ == Board::safe && pending_ticket_) {
                response.ticket = pending_ticket_;
                pending_ticket_ = 0;
            }
            response_ = response;
            send(ports, 1, response_);
            return;
        }
        if (pending_ticket_) return;

        TextAdventureOrder order{};
        if (!receive(ports, 0, order) || !order.ticket) return;
        const auto line = command(order);
        if (board_ == Board::terminal) {
            const auto action = verb(line);
            forward_to(ports, action == "order" || action == "catalogue" || action == "balance" ||
                              action == "deliveries" ? 4 : 2, order);
        } else if (board_ == Board::narrator) {
            respond(ports, order.ticket, narrate(line));
        } else if (board_ == Board::safe) {
            purchase(ports, order, line);
        } else {
            receive_delivery(ports, order, line);
        }
    }

private:
    template<class Ports, class Packet>
    static bool receive(const Ports& ports, int pin, Packet& packet) {
        std::size_t size{};
        return ports.consume(ports.host, pin, &packet, sizeof(packet), &size) && size == sizeof(packet);
    }

    template<class Ports, class Packet>
    static bool send(const Ports& ports, int pin, std::optional<Packet>& packet) {
        if (!ports.publish(ports.host, pin, &*packet, sizeof(Packet))) return false;
        packet.reset();
        return true;
    }

    template<class Ports>
    void respond(const Ports& ports, std::uint64_t ticket, std::string_view text) {
        response_ = reply(ticket, text);
        send(ports, 1, response_);
    }

    template<class Ports>
    void forward_to(const Ports& ports, int pin, const TextAdventureOrder& order) {
        forward_pin_ = pin;
        forward_ = order;
        send(ports, pin, forward_);
    }

    template<class Ports>
    void purchase(const Ports& ports, const TextAdventureOrder& order, std::string_view line) {
        if (line == "catalogue") {
            respond(ports, order.ticket, std::string(stock_key) + "  " + money(stock_cents) + " per stud\n"
                    "Use order " + std::string(stock_key) + " [quantity].");
            return;
        }
        if (line == "balance") {
            respond(ports, order.ticket, "Safe balance " + money(balance_) + ".");
            return;
        }
        if (line == "deliveries") {
            pending_ticket_ = order.ticket;
            forward_to(ports, 2, order);
            return;
        }

        std::uint32_t quantity = 1;
        const auto first_space = line.find(' ');
        const auto item_start = first_space == line.npos ? line.npos : line.find_first_not_of(' ', first_space);
        const auto item = item_start == line.npos ? std::string_view{} : line.substr(item_start);
        const auto item_end = item.find(' ');
        if (item.substr(0, item_end) != stock_key) {
            respond(ports, order.ticket, "Choose an item from catalogue before ordering.");
            return;
        }
        if (item_end != item.npos) {
            auto count = item.substr(item_end);
            count.remove_prefix(count.find_first_not_of(' '));
            const auto parsed = std::from_chars(count.data(), count.data() + count.size(), quantity);
            if (parsed.ec != std::errc{} || parsed.ptr != count.data() + count.size() || !quantity) {
                respond(ports, order.ticket, "Use a positive whole quantity.");
                return;
            }
        }
        if (quantity > balance_ / stock_cents) {
            respond(ports, order.ticket, "The safe cannot cover that order. Balance " + money(balance_) + ".");
            return;
        }

        // The safe issues one paid order. The terminal only receives its result after the cabinet stores it.
        balance_ -= quantity * stock_cents;
        TextAdventureOrder delivery{};
        delivery.ticket = ++deliveries_;
        std::snprintf(delivery.command.data(), delivery.command.size(), "%u", quantity);
        pending_ticket_ = order.ticket;
        forward_to(ports, 2, delivery);
    }

    template<class Ports>
    void receive_delivery(const Ports& ports, const TextAdventureOrder& order, std::string_view line) {
        if (line == "deliveries") {
            respond(ports, order.ticket, stock_ ? "Delivery shelf holds " + std::to_string(stock_) + " x " +
                    std::string(stock_key) + " from " + std::to_string(deliveries_) + " order(s)." :
                    "The delivery shelf is empty.");
            return;
        }
        std::uint32_t quantity{};
        const auto parsed = std::from_chars(line.data(), line.data() + line.size(), quantity);
        if (parsed.ec != std::errc{} || parsed.ptr != line.data() + line.size() || !quantity || order.ticket != deliveries_ + 1)
            return;
        ++deliveries_;
        stock_ += quantity;
        respond(ports, order.ticket, "Order " + std::to_string(deliveries_) + " paid " + money(quantity * stock_cents) +
                ". Delivered " + std::to_string(quantity) + " x " + std::string(stock_key) +
                " to the service cabinet shelf.");
    }

    Board board_{Board::terminal};
    std::uint32_t balance_{starting_cents};
    std::uint32_t deliveries_{};
    std::uint32_t stock_{};
    std::optional<TextAdventureOrder> forward_;
    int forward_pin_{};
    std::optional<TextAdventureReply> response_;
    std::uint64_t pending_ticket_{};
};
}

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new TrueBlankBoard(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* tool) { delete tool; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }

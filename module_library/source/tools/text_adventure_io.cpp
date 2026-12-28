#include "text_adventure.h"
#include "house/pather_signals.h"
#include "house/house_map.h"
#include "house/inventory.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "tool_api.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <optional>
#include <vector>

namespace {
using namespace nodus::oop;
using studio::navigation::FpsDestination;
using studio::navigation::JourneyResult;

bool inventory_has_map(std::uint64_t tensor, std::uint32_t actor, std::uint32_t map) {
    if (!tensor || !actor || !map) return false;
    NodusTensorDesc shape{};
    if (nodus_tensor_describe(tensor, &shape) != NODUS_OK || shape.dtype != NODUS_DTYPE_I64 ||
        shape.rank != 1 || shape.shape[0] < 3 || shape.shape[0] > 1'000'000) return false;
    std::vector<std::int64_t> values(shape.shape[0]);
    const auto bytes = values.size() * sizeof(values.front());
    if (nodus_tensor_read(tensor, 0, values.data(), bytes) != static_cast<std::int64_t>(bytes)) return false;
    const auto actors = values[0], width = values[1], carried = values[2];
    if (actors < 1 || actors > 1'000'000 || width < 0 || width > 1'000'000 ||
        carried < 0 || carried > 1'000'000 || actor > actors) return false;
    const auto start = 3 + actors * (1 + width);
    if (start + 3 * carried != static_cast<std::int64_t>(values.size())) return false;
    for (auto offset = start; offset < static_cast<std::int64_t>(values.size()); offset += 3)
        if (values[offset] == actor && values[offset + 1] > 0 && values[offset + 2] == map) return true;
    return false;
}

// Transport adapter. The table's GenericObject owns the command behavior.
class TextAdventureIO final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "text_adventure_io"; }
    const char* name_cstr() const noexcept override { return "Text adventure I/O"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 9; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument, 0.f, .5f, "text order", sizeof(TextAdventureOrder)};
        if (pin == 1) return {ToolPortKind::Return, 1.f, .5f, "text reply", sizeof(TextAdventureReply)};
        if (pin == 2) return {ToolPortKind::Return, 1.f, .75f, "narration request", sizeof(TextAdventureNarration)};
        if (pin == 3) return {ToolPortKind::Argument, 0.f, .75f, "narration result", sizeof(TextAdventureReply)};
        if (pin == 4) return {ToolPortKind::Return, 1.f, .9f, "FPS destination", sizeof(FpsDestination)};
        if (pin == 5) return {ToolPortKind::Argument, 0.f, .9f, "FPS result", sizeof(JourneyResult)};
        if (pin == 6) return {ToolPortKind::Argument, 0.f, .98f, "local move", sizeof(studio::machines::MapOrder)};
        if (pin == 7) return {ToolPortKind::Argument, 0.f, .99f, "belongings", sizeof(std::uint64_t)};
        if (pin == 8) return {ToolPortKind::Argument, 0.f, .99f, "narrator connected", sizeof(std::int32_t)};
        return {};
    }

    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        if (pending_) {
            if (!ports.publish(ports.host, 1, &*pending_, sizeof(TextAdventureReply))) return;
            pending_.reset();
        }
        TextAdventureReply narration;
        std::size_t received{};
        for (std::int32_t connected{}; ports.consume(ports.host, 8, &connected, sizeof(connected), &received);)
            if (received == sizeof(connected)) narrator_connected_ = connected != 0;
        const bool heard = ports.consume(ports.host, 3, &narration, sizeof(narration), &received) &&
                           received == sizeof(narration);
        if (waiting_) {
            if (heard && narration.ticket == request_id_) {
                if (!narration.paragraph.front()) narration = *waiting_;
                narration.ticket = waiting_->ticket;
                pending_ = narration;
            } else if (!narrator_connected_ || std::chrono::steady_clock::now() >= deadline_) {
                pending_ = *waiting_;
            } else {
                return;
            }
            waiting_.reset();
            if (!ports.publish(ports.host, 1, &*pending_, sizeof(TextAdventureReply))) return;
            pending_.reset();
        }
        TextAdventureOrder order;
        TextAdventureReply reply;
        std::size_t size{};
        // The native object accessors identify a TableObject. Borrow it only
        // for this turn, so the adapter neither replaces nor owns table state.
        const auto access = nodus::table_object_access(nullptr);
        auto* table = context.object && context.object->host && context.object->field == access.field &&
                      context.object->identity == access.identity
            ? static_cast<nodus::TableObject*>(context.object->host) : nullptr;
        const auto& binding = text_adventure_binding(table && table->field("object_details"));
        if (table && table->table_class().same_layout(binding.table_class())) {
            GenericObject adventure(binding, std::shared_ptr<nodus::TableObject>(
                std::shared_ptr<nodus::TableObject>{}, table));
            const auto room_count = *static_cast<const std::uint32_t*>(adventure.data("room_count"));
            auto& current_room = *static_cast<std::uint32_t*>(adventure.data("current_room"));
            auto* visited = static_cast<std::uint8_t*>(adventure.data("visited_rooms"));
            studio::machines::MapOrder move{};
            while (ports.consume(ports.host, 6, &move, sizeof(move), &size)) {
                if (size != sizeof(move) || move.kind != studio::machines::MapOrder::occupant ||
                    move.a < 0 || move.a >= room_count) continue;
                current_room = static_cast<std::uint32_t>(move.a);
                visited[current_room] = 1;
            }
            const auto map_actor = *static_cast<const std::uint32_t*>(adventure.data("map_actor"));
            const auto map_item = *static_cast<const std::uint32_t*>(adventure.data("map_item"));
            auto& map_carried = *static_cast<std::uint32_t*>(adventure.data("map_carried"));
            for (std::uint64_t tensor{}; ports.consume(ports.host, 7, &tensor, sizeof(tensor), &size);) {
                if (size != sizeof(tensor)) continue;
                map_carried = inventory_has_map(tensor, map_actor, map_item);
                if (tensor) nodus_tensor_destroy(tensor);
            }
            std::string arrival;
            JourneyResult result{};
            const bool arrived = ports.consume(ports.host, 5, &result, sizeof(result), &size) &&
                                 size == sizeof(result) && result.ticket == request_id_;
            if (moving_) {
                if (arrived) {
                    if (result.arrival_room >= 0 && static_cast<std::uint32_t>(result.arrival_room) < room_count) {
                        current_room = static_cast<std::uint32_t>(result.arrival_room);
                        visited[current_room] = 1;
                    }
                    arrival = result.status ? "Walk / Collide confirmed arrival. " : "Walk / Collide reported a blocked route. ";
                } else if (std::chrono::steady_clock::now() >= deadline_) {
                    arrival = "No arrival receipt from Walk / Collide. Last observed location follows. ";
                } else {
                    return;
                }
                order.ticket = *moving_;
                moving_.reset();
                std::memcpy(order.command.data(), "where", sizeof("where"));
            } else if (!ports.consume(ports.host, 0, &order, sizeof(order), &size) ||
                       size != sizeof(order) || !order.ticket || (order.ticket & text_adventure_progress)) {
                return;
            }
            reply.ticket = order.ticket;
            std::memcpy(adventure.data("command"), order.command.data(), order.command.size());
            std::string error;
            if (adventure.call("respond", {}, nullptr, &error)) {
                std::memcpy(reply.paragraph.data(), adventure.data("paragraph"), reply.paragraph.size());
                const auto destination = *static_cast<const std::int32_t*>(adventure.data("destination"));
                if (destination >= 0) {
                    const FpsDestination request{++request_id_, destination, -1};
                    if (ports.publish(ports.host, 4, &request, sizeof(request))) {
                        moving_ = order.ticket;
                        deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(150);
                        reply.ticket |= text_adventure_progress;
                        if (!ports.publish(ports.host, 1, &reply, sizeof(reply))) pending_ = reply;
                        return;
                    }
                    constexpr char unavailable[] = "PATHER did not accept the destination.";
                    std::memcpy(reply.paragraph.data(), unavailable, sizeof(unavailable));
                }
                if (!arrival.empty()) {
                    arrival += reply.paragraph.data();
                    std::memcpy(reply.paragraph.data(), arrival.c_str(), arrival.size() + 1);
                }
                const auto* scene = static_cast<const char*>(adventure.data("narrator_scene"));
                if (*scene && narrator_connected_) {
                    TextAdventureNarration request;
                    request.ticket = ++request_id_;
                    request.command = order.command;
                    request.draft = reply.paragraph;
                    std::memcpy(request.scene.data(), scene, request.scene.size());
                    if (ports.publish(ports.host, 2, &request, sizeof(request))) {
                        waiting_ = reply;
                        // Give the relay time to report its 720-second launcher deadline.
                        deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(730);
                        TextAdventureReply progress;
                        progress.ticket = order.ticket | text_adventure_progress;
                        constexpr char message[] = "Waiting for narration.";
                        std::memcpy(progress.paragraph.data(), message, sizeof(message));
                        if (!ports.publish(ports.host, 1, &progress, sizeof(progress))) pending_ = progress;
                        return;
                    }
                }
            } else
                std::memcpy(reply.paragraph.data(), error.data(), std::min(error.size(), reply.paragraph.size() - 1));
        } else {
            if (!ports.consume(ports.host, 0, &order, sizeof(order), &size) ||
                size != sizeof(order) || !order.ticket) return;
            reply.ticket = order.ticket;
            constexpr char message[] = "This table has no bound text adventure object.";
            std::memcpy(reply.paragraph.data(), message, sizeof(message));
        }
        if (!ports.publish(ports.host, 1, &reply, sizeof(reply))) pending_ = reply;
    }

private:
    std::optional<TextAdventureReply> pending_;
    std::optional<TextAdventureReply> waiting_;
    std::optional<std::uint64_t> moving_;
    std::chrono::steady_clock::time_point deadline_{};
    std::uint64_t request_id_{};
    bool narrator_connected_{};
};
} // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new TextAdventureIO(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* tool) { delete tool; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }

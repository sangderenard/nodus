#include "text_adventure_menu.h"
#include <house/inventory.h>
#include <house/pose_change.h>
#include <house/object_store.h>
#include "common/tensors/abstraction/tensor_abi.h"
#include "tool_api.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstring>
#include <optional>
#include <vector>

namespace {
using namespace nodus::oop;
namespace script = nodus::oop::narrator_script;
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
    ~TextAdventureIO() override { shutdown(); }
    void shutdown() override {
        if (belongings_) nodus_tensor_destroy(belongings_);
        belongings_ = 0;
        requested_belongings_ = false;
        query_.reset();
        service_.reset();
        interface_bytes_ = 0;
        have_poses_ = false;
        menus_ = {};
        menus_fitted_ = false;
        player_binding_.reset();
        action_.reset();
        object_reply_.reset();
        network_.clear();
    }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 28; }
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
        if (pin == 9) return {ToolPortKind::Argument, 0.f, .15f, "player text order", sizeof(PlayerTextOrder)};
        if (pin == 10) return {ToolPortKind::Return, 1.f, .15f, "player text reply", sizeof(PlayerTextReply)};
        if (pin == 11) return {ToolPortKind::Argument, 0.f, .25f, "player network state", sizeof(std::uint64_t)};
        if (pin == 12) return {ToolPortKind::Return, 1.f, .35f, "player destination", sizeof(studio::machines::MapPlayerJourney)};
        if (pin == 13) return {ToolPortKind::Argument, 0.f, .35f, "player journey result", sizeof(studio::navigation::PlayerJourneyResult)};
        if (pin == 14) return {ToolPortKind::Argument, 0.f, .45f, "player movement", sizeof(studio::machines::MapActorMovement)};
        if (pin == 15) return {ToolPortKind::Return, 1.f, .55f, "Safe order", sizeof(PlayerTextOrder)};
        if (pin == 16) return {ToolPortKind::Argument, 0.f, .55f, "Safe reply", sizeof(PlayerTextReply)};
        if (pin == 17) return {ToolPortKind::Argument, 0.f, .6f, "Safe connected", sizeof(std::int32_t)};
        if (pin == 18) return {ToolPortKind::Argument, 0.f, .65f, "player controls", sizeof(studio::machines::MapPlaybackEvent)};
        if (pin == 19) return {ToolPortKind::Return, 1.f, .65f, "player influence", sizeof(studio::machines::MapPlaybackEvent)};
        if (pin == 20) return {ToolPortKind::Return, 1.f, .7f, "request belongings", sizeof(studio::machines::InventoryOrder)};
        if (pin == 21) return {ToolPortKind::Argument, 0.f, .72f, "object menu", sizeof(std::uint64_t)};
        if (pin == 22) return {ToolPortKind::Return, 1.f, .72f, "object action", sizeof(TextMenuAction)};
        if (pin == 23) return {ToolPortKind::Argument, 0.f, .76f, "object reply", sizeof(TextMenuReceipt)};
        if (pin == 24) return {ToolPortKind::Argument, 0.f, .8f, "inventory poses", 8};
        if (pin == 25) return {ToolPortKind::Argument, 0.f, .84f, "service receipt", sizeof(studio::machines::InventoryReceipt)};
        if (pin == 26) return {ToolPortKind::Return, 1.f, .88f, "instance query", sizeof(studio::machines::ObjectInstanceQuery)};
        if (pin == 27) return {ToolPortKind::Argument, 0.f, .92f, "instance reply", 8};
        return {};
    }

    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        const auto field = [&](const char* name, std::uint64_t* count = nullptr) -> void* {
            const auto* object = context.object;
            return object && object->host && object->field ? object->field(object->host, name, count, nullptr) : nullptr;
        };
        std::uint64_t visits{};
        const bool keyed = field("player_visits", &visits) != nullptr;
        if (keyed) {
            if (!player_binding_) {
                if (!visits || visits % text_adventure_room_capacity || visits / text_adventure_room_capacity > 4096) return;
                capacity_ = visits / text_adventure_room_capacity;
                std::uint64_t bytes{};
                if (!field("item_labels", &bytes) || bytes % text_adventure_label_bytes) return;
                items_ = bytes / text_adventure_label_bytes;
                if (!field("machine_interfaces",&interface_bytes_)) interface_bytes_ = 0;
                player_binding_.emplace(player_text_adventure_binding(capacity_, items_, field("object_targets") != nullptr,interface_bytes_));
            }
        }
        const auto& binding = keyed ? *player_binding_ : text_adventure_binding(field("object_details") != nullptr);
        auto table = nodus::TableObject::borrow(binding.table_class(), context.object);
        if (keyed) {
            if (!table) return;
            if (!menus_fitted_) {
                const auto* names = static_cast<const char*>(table->field("item_labels"));
                std::vector<std::string> equipment;
                for (std::size_t i = 0; i < items_ && i < 32; ++i) {
                    if (interface_bytes_ && static_cast<const std::uint8_t*>(table->field("item_access"))[i]!=std::uint8_t(ControlPermission::object)) {
                        equipment.emplace_back();
                        continue;
                    }
                    auto* start = names + i * text_adventure_label_bytes;
                    equipment.emplace_back(start, std::find(start, start + text_adventure_label_bytes, '\0'));
                }
                std::vector<std::string> landmarks;
                const auto* targets = static_cast<const std::int32_t*>(table->field("object_targets"));
                if (targets && *static_cast<const std::uint32_t*>(table->field("room_count")) == 1) {
                    TextAdventureRoom room{};
                    std::memcpy(&room, table->field("rooms"), sizeof(room));
                    for (std::size_t i=0; i<room.object_count && i<text_adventure_objects_per_place; ++i) {
                        if (targets[i] <= 0) continue;
                        const auto* start = room.objects.data() + i * text_adventure_label_bytes;
                        landmarks.emplace_back(start, std::find(start, start + text_adventure_label_bytes, '\0'));
                    }
                }
                menus_.fit_player(equipment, landmarks);
                menus_fitted_ = true;
            }
            read_player_state(ports);
        }
        const auto send_reply = [&](const TextAdventureReply& reply) {
            if (!keyed) return ports.publish(ports.host, 1, &reply, sizeof(reply)) != 0;
            const PlayerTextReply packet{seat_, reply};
            return ports.publish(ports.host, 10, &packet, sizeof(packet)) != 0;
        };
        if (pending_) {
            if (!send_reply(*pending_)) return;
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
            } else if (!narrator_connected_ || (!waiting_gemma_ && std::chrono::steady_clock::now() >= deadline_)) {
                pending_ = *waiting_;
            } else {
                return;
            }
            waiting_.reset();
            if (!send_reply(*pending_)) return;
            pending_.reset();
        }
        TextAdventureOrder order;
        TextAdventureReply reply;
        std::size_t size{};
        if (table) {
            GenericObject adventure(binding, std::move(table));
            const auto room_count = *static_cast<const std::uint32_t*>(adventure.data("room_count"));
            auto& current_room = *static_cast<std::uint32_t*>(adventure.data("current_room"));
            auto* visited = static_cast<std::uint8_t*>(adventure.data("visited_rooms"));
            bool pickup_authorized = false;
            if (keyed) {
                // Remember visits made by the independent physical controls too.
                // This observation already carries the slot assigned by HouseMap.
                studio::machines::MapActorMovement move{};
                while (ports.consume(ports.host, 14, &move, sizeof(move), &size)) {
                    if (size != sizeof(move) || !move.keyed || move.actor_slot >= capacity_ ||
                        move.order.a < 0 || move.order.a >= room_count ||
                        move.order.a >= text_adventure_room_capacity) continue;
                    visit_page(adventure, std::size_t(move.actor_slot), move.order.identity)[move.order.a] = 1;
                }
                if (interface_bytes_) receive_poses(adventure,ports);
                if (!moving_ && !safe_ticket_ && !take_ticket_ && !action_ && !service_) {
                    if (!query_) {
                        PlayerTextOrder packet;
                        if (!ports.consume(ports.host, 9, &packet, sizeof(packet), &size) ||
                            size != sizeof(packet) || !packet.order.ticket || (packet.order.ticket & text_adventure_progress)) return;
                        seat_ = packet.seat;
                        order = packet.order;
                        if (interface_bytes_) {
                            query_ = order;
                            query_ticket_ = ++request_id_;
                            deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(4);
                            const studio::machines::ObjectInstanceQuery query{query_ticket_};
                            if (library_connected(ports) && ports.publish(ports.host,26,&query,sizeof(query))) return;
                            deadline_ = std::chrono::steady_clock::now();
                        }
                    }
                    if (query_) {
                        order = *query_;
                        const auto ready = library_reply(ports,adventure);
                        if (!ready && library_connected(ports) && std::chrono::steady_clock::now() < deadline_) return;
                        query_.reset();
                        if (!ready.value_or(false) || !library_connected(ports)) {
                            reply.ticket = order.ticket;
                            std::memcpy(reply.paragraph.data(),script::registry_missing,sizeof(script::registry_missing));
                            if (!send_reply(reply)) pending_ = reply;
                            return;
                        }
                    }
                }
                const auto state = admitted_text_slot(network_, capacity_, room_count, seat_);
                if (!state || room_count > text_adventure_room_capacity) {
                    reply.ticket = service_ ? service_->order : action_ ? action_->original.order.ticket :
                        moving_.value_or(safe_ticket_.value_or(take_ticket_.value_or(order.ticket)));
                    service_.reset();
                    action_.reset();
                    object_reply_.reset();
                    moving_.reset();
                    safe_ticket_.reset();
                    take_ticket_.reset();
                    pickup_on_arrival_ = false;
                    constexpr char refused[] = "The player machine has no active seat for this session.";
                    std::memcpy(reply.paragraph.data(), refused, sizeof(refused));
                    if (!send_reply(reply)) pending_ = reply;
                    return;
                }
                auto* page = visit_page(adventure, state->index, seat_.identity);
                current_room = state->room;
                page[current_room] = 1;
                std::copy_n(page, text_adventure_room_capacity, visited);
                *static_cast<std::uint32_t*>(adventure.data("map_actor")) = std::uint32_t(state->index + 1);
                const auto may_take = [&](std::size_t item) {
                    const auto* access = static_cast<const std::uint8_t*>(adventure.data("item_access"));
                    if (!access || item >= items_) return false;
                    const auto grant = ControlPermission(access[item]);
                    // A route to the grip never grants pickup on arrival.
                    return state->allows(grant) && ((!state->guest && !interface_bytes_) || grant == ControlPermission::object);
                };
                if (moving_ && pickup_on_arrival_) pickup_authorized = may_take(take_item_);
                if (!moving_) {
                    const auto answer = [&](std::uint64_t ticket, std::string_view message) {
                        reply.ticket = ticket;
                        message.copy(reply.paragraph.data(), reply.paragraph.size()-1);
                        if (!send_reply(reply)) pending_ = reply;
                    };
                    const auto label = [&](std::size_t item) {
                        const auto* p = static_cast<const char*>(adventure.data("item_labels")) + item * text_adventure_label_bytes;
                        return std::string(p, std::find(p, p + text_adventure_label_bytes, '\0'));
                    };
                    const auto now = std::chrono::steady_clock::now();
                    if (service_) {
                        studio::machines::InventoryReceipt receipt{};
                        while (ports.consume(ports.host,25,&receipt,sizeof(receipt),&size)) {
                            if (size!=sizeof(receipt) || receipt.ticket!=service_->ticket) continue;
                            answer(service_->order,script::service_result(receipt.result,label(service_->item)));
                            service_.reset();
                            return;
                        }
                        if (now >= deadline_) {
                            answer(service_->order,script::no_receipt);
                            service_.reset();
                        }
                        return;
                    }
                    if (action_) {
                        if (object_reply_) {
                            if (!send_reply(*object_reply_)) pending_ = *object_reply_;
                            object_reply_.reset();
                        } else if (now >= deadline_) {
                            answer(action_->original.order.ticket, "The object did not return a receipt.");
                        } else return;
                        action_.reset();
                        return;
                    }
                    if (safe_ticket_) {
                        if (safe_result_) {
                            if (!menus_.safe_reply(state->index, seat_, *safe_result_))
                                answer(*safe_ticket_, "The Safe returned an invalid menu reply.");
                            else if (!send_reply(*safe_result_)) pending_ = *safe_result_;
                            safe_result_.reset();
                        } else if (!safe_connected_ || now >= deadline_) {
                            answer(*safe_ticket_, "No Safe receipt. Check the balance before retrying.");
                        } else return;
                        safe_ticket_.reset();
                        return;
                    }
                    if (take_ticket_) {
                        const auto owned = carried_items(state->index);
                        if (owned && std::find(owned->begin(), owned->end(), take_item_) != owned->end()) {
                            answer(*take_ticket_, "Taken: " + label(take_item_) + ".");
                        } else if (now >= deadline_) {
                            answer(*take_ticket_, "The inventory board did not confirm that pickup.");
                        } else return;
                        take_ticket_.reset();
                        return;
                    }
                    auto command = normalized(std::string(order.command.begin(),
                        std::find(order.command.begin(), order.command.end(), '\0')));
                    const auto parsed=text_adventure_parse(command);
                    auto canonical=normalized(parsed.command);
                    if (!parsed.malformed && (canonical==script::vocabulary || canonical.starts_with("vocabulary "))) {
                        answer(order.ticket,text_adventure_vocabulary(canonical,true));
                        return;
                    }
                    if (interface_bytes_) {
                        const auto* words = static_cast<const char*>(adventure.data("service_words"));
                        const auto* present = static_cast<const std::uint8_t*>(adventure.data("item_present"));
                        for (std::size_t i=0; i<items_; ++i) {
                            auto* start = words + i*text_adventure_command_bytes;
                            std::string_view phrases(start,std::find(start,start+text_adventure_command_bytes,'\0')-start);
                            while (!phrases.empty()) {
                                const auto end = phrases.find('\n');
                                auto line = phrases.substr(0,end);
                                phrases.remove_prefix(end==phrases.npos ? phrases.size() : end+1);
                                const auto tab = line.find('\t');
                                if (tab==line.npos) continue;
                                const auto pose = text_adventure_service_pose(line.substr(0,tab));
                                if (!pose) continue;
                                const auto verb = normalized(std::string(line.substr(tab+1)));
                                if (verb.empty() || !command.starts_with(verb + " ")) continue;
                                auto target = command.substr(verb.size()+1);
                                if (target.starts_with("the ")) target.erase(0,4);
                                const int resolved = text_adventure_target(adventure,target);
                                if (resolved==-2) { answer(order.ticket,script::ambiguous); return; }
                                if (resolved!=int(i)) continue;
                                if (!state->allows(ControlPermission::rack)) { answer(order.ticket,rack_refusal); return; }
                                if (!have_poses_ || !present[i]) { answer(order.ticket,script::awaiting); return; }
                                if (present[i]!=pose) {
                                    answer(order.ticket,script::wrong_pose); return;
                                }
                                const auto ticket = std::int64_t(++request_id_);
                                const auto event = studio::machines::map_service_event({seat_,ticket,std::int64_t(i)});
                                if (!ports.publish(ports.host,19,&event,sizeof(event))) {
                                    answer(order.ticket,script::player_busy); return;
                                }
                                service_ = Service{order.ticket,ticket,i};
                                deadline_ = now + std::chrono::seconds(4);
                                return;
                            }
                        }
                    }
                    const PlayerTextOrder request{seat_, order};
                    const auto menu = menus_.navigate(*state, request, command, safe_connected_);
                    if (menu.kind == TextMenus::Kind::display) {
                        answer(order.ticket, menu.text);
                        return;
                    }
                    if (menu.kind == TextMenus::Kind::object) {
                        if (!ports.connected || !ports.connected(ports.host, 22) ||
                            !ports.publish(ports.host, 22, &menu.event, sizeof(menu.event))) {
                            answer(order.ticket, "That object is unavailable.");
                        } else {
                            action_ = menu.event;
                            deadline_ = now + std::chrono::seconds(15);
                        }
                        return;
                    }
                    if (menu.kind == TextMenus::Kind::safe) {
                        if (!safe_connected_ || !ports.publish(ports.host, 15, &request, sizeof(request))) {
                            answer(order.ticket, "The Safe is unavailable.");
                        } else {
                            safe_result_.reset();
                            safe_ticket_ = order.ticket;
                            deadline_ = now + std::chrono::seconds(15);
                        }
                        return;
                    }
                    if (menu.kind == TextMenus::Kind::player) {
                        // These are local choices fitted from the actual player
                        // and inventory. An external tree cannot supply them.
                        command = normalized(menu.text);
                        order.command.fill(0);
                        command.copy(order.command.data(), order.command.size()-1);
                    } else {
                        if (parsed.malformed) { answer(order.ticket,script::incomplete_command); return; }
                        command = std::move(canonical);
                    }
                    if (command == "inventory" || command == "items") {
                        const auto owned = carried_items(state->index);
                        if (!owned) answer(order.ticket, "Waiting for the inventory board.");
                        else {
                            std::string line = "You carry";
                            for (auto item : *owned) { line += (line == "You carry" ? " " : ", "); line += label(item); }
                            if (owned->empty()) line += " nothing";
                            line += ".";
                            if (owned->empty() && interface_bytes_) {
                                line += " Fitted items:";
                                for (std::size_t i = 0; i < items_; ++i) line += " " + label(i) + ".";
                            }
                            answer(order.ticket, line);
                        }
                        return;
                    }
                    // "Use" asks which control is available. It never sends
                    // a fabricated control instruction to the fitted machine.
                    if (command.starts_with("use ") || command.starts_with("open ")) {
                        auto name = command.substr(command.find(' ')+1);
                        if (name.starts_with("the ")) name.erase(0,4);
                        const auto fixed = text_adventure_target(adventure, name, true);
                        const auto tool = text_adventure_target(adventure, name);
                        if (fixed >= 0 && tool == -1 && adventure.data("object_targets")) {
                            if (!fixed)
                                answer(order.ticket,script::controls_hint);
                            else if (!state->allows(ControlPermission::rack))
                                answer(order.ticket,rack_refusal);
                            else
                                answer(order.ticket,script::controls_hint);
                        } else if (tool >= 0 && fixed == -1 && may_take(tool)) {
                            answer(order.ticket,"Try take " + label(tool) + " or type inventory to check what you carry.");
                        } else {
                            answer(order.ticket,script::choices_hint);
                        }
                        return;
                    }
                    const bool take = command.starts_with("take ");
                    if (take || command.starts_with("go ")) {
                        const auto name = command.substr(take ? 5 : 3);
                        const auto item = text_adventure_target(adventure, name);
                        const auto object = text_adventure_target(adventure, name, true);
                        if (item == -2 || object == -2 || (item >= 0 && object >= 0)) {
                            answer(order.ticket, "Several objects match. Type objects and use the full name.");
                            return;
                        }
                        if (take && item < 0) {
                            answer(order.ticket, object >= 0 ? script::mounted
                                                             : script::no_item);
                            return;
                        }
                        if (item >= 0 || object >= 0) {
                            std::string destination;
                            std::int32_t target{};
                            if (object >= 0) {
                                const auto* targets = static_cast<const std::int32_t*>(adventure.data("object_targets"));
                                if (!targets || targets[object] <= 0) {
                                    answer(order.ticket, script::no_route);
                                    return;
                                }
                                target = targets[object] - 1;
                                const auto* room = static_cast<const char*>(adventure.data("rooms")) +
                                    current_room * sizeof(TextAdventureRoom);
                                const auto* text = room + offsetof(TextAdventureRoom, objects) + object * text_adventure_label_bytes;
                                destination.assign(text, std::find(text, text + text_adventure_label_bytes, '\0'));
                            } else {
                                if (take) {
                                    if (!may_take(item)) { answer(order.ticket, rack_refusal); return; }
                                    const auto owned = carried_items(state->index);
                                    if (!owned) { answer(order.ticket, "Waiting for the inventory board."); return; }
                                    if (std::find(owned->begin(), owned->end(), item) != owned->end()) {
                                        answer(order.ticket, "You already carry " + label(item) + ".");
                                        return;
                                    }
                                }
                                target = static_cast<const std::int32_t*>(adventure.data("item_targets"))[item];
                                if (target < 0) { answer(order.ticket,script::no_route); return; }
                                destination = label(item);
                            }
                            const studio::machines::MapPlayerJourney request{seat_, {++request_id_, std::int32_t(current_room), target}};
                            if (!ports.publish(ports.host, 12, &request, sizeof(request))) {
                                answer(order.ticket, "PATHER did not accept the destination.");
                            } else {
                                moving_ = order.ticket;
                                moving_gemma_ = order.wait_for_gemma();
                                if (take) take_item_ = std::size_t(item);
                                pickup_on_arrival_ = take;
                                approach_label_ = destination;
                                deadline_ = now + std::chrono::seconds(150);
                                answer(order.ticket | text_adventure_progress, "Walking to " + destination + ".");
                            }
                            return;
                        }
                    }
                }
            }
            studio::machines::MapOrder move{};
            while (!keyed && ports.consume(ports.host, 6, &move, sizeof(move), &size)) {
                if (size != sizeof(move) || move.kind != studio::machines::MapOrder::occupant ||
                    move.a < 0 || move.a >= room_count) continue;
                current_room = static_cast<std::uint32_t>(move.a);
                visited[current_room] = 1;
            }
            const auto map_actor = *static_cast<const std::uint32_t*>(adventure.data("map_actor"));
            const auto map_item = *static_cast<const std::uint32_t*>(adventure.data("map_item"));
            auto& map_carried = *static_cast<std::uint32_t*>(adventure.data("map_carried"));
            if (keyed) map_carried = inventory_has_map(belongings_, map_actor, map_item);
            for (std::uint64_t tensor{}; !keyed && ports.consume(ports.host, 7, &tensor, sizeof(tensor), &size);) {
                if (size != sizeof(tensor)) continue;
                map_carried = inventory_has_map(tensor, map_actor, map_item);
                if (tensor) nodus_tensor_destroy(tensor);
            }
            std::string arrival;
            JourneyResult result{};
            bool arrived = false;
            if (keyed) {
                studio::navigation::PlayerJourneyResult receipt{};
                while (ports.consume(ports.host, 13, &receipt, sizeof(receipt), &size)) {
                    if (size != sizeof(receipt) || receipt.seat != seat_ || receipt.result.ticket != request_id_) continue;
                    result = receipt.result;
                    arrived = true;
                    break;
                }
            } else arrived = ports.consume(ports.host, 5, &result, sizeof(result), &size) &&
                             size == sizeof(result) && result.ticket == request_id_;
            if (moving_) {
                if (arrived) {
                    if (keyed && pickup_on_arrival_ && pickup_authorized && result.status &&
                        result.action == studio::navigation::JourneyAction::approach_object &&
                        result.arrival_room == std::int32_t(current_room)) {
                        // The walker has reached and faced the authored grip. Request an
                        // ordinary pickup from the admitted seat. Walk / Collide supplies
                        // the eye and occlusion, and only Inventory can assign custody.
                        studio::machines::KeyedActorControl control{};
                        control.identity = seat_.identity;
                        control.control[6] = studio::signals::player_pickup;
                        control.control[7] = 1.;
                        const auto input = studio::machines::map_control_event(control, seat_.session);
                        if (ports.publish(ports.host, 19, &input, sizeof(input))) {
                            take_ticket_ = *moving_;
                            moving_.reset();
                            pickup_on_arrival_ = false;
                            deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(4);
                            return;
                        }
                        arrival = "The player controls were busy. ";
                    } else if (pickup_on_arrival_) arrival = "Walk / Collide did not reach the item. ";
                    if (result.arrival_room >= 0 && static_cast<std::uint32_t>(result.arrival_room) < room_count) {
                        current_room = static_cast<std::uint32_t>(result.arrival_room);
                        visited[current_room] = 1;
                        if (keyed) static_cast<std::uint8_t*>(adventure.data("player_visits"))[
                            (map_actor - 1) * text_adventure_room_capacity + current_room] = 1;
                    }
                    if (arrival.empty()) {
                        arrival = result.status ? "Walk / Collide confirmed arrival. " : "Walk / Collide reported a blocked route. ";
                        if (keyed && result.status && result.action == studio::navigation::JourneyAction::approach_object &&
                            !approach_label_.empty()) {
                            arrival += script::inspect_hint(approach_label_,false) + " ";
                        }
                    }
                } else if (std::chrono::steady_clock::now() >= deadline_) {
                    arrival = "No arrival receipt from Walk / Collide. Last observed location follows. ";
                } else {
                    return;
                }
                order.ticket = *moving_;
                moving_.reset();
                pickup_on_arrival_ = false;
                std::memcpy(order.command.data(), "where", sizeof("where"));
                order.command.back() = moving_gemma_ ? 1 : 0;
            } else if (!keyed && (!ports.consume(ports.host, 0, &order, sizeof(order), &size) ||
                       size != sizeof(order) || !order.ticket || (order.ticket & text_adventure_progress))) {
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
                    const studio::machines::MapPlayerJourney journey{seat_, request};
                    if (keyed ? ports.publish(ports.host, 12, &journey, sizeof(journey))
                              : ports.publish(ports.host, 4, &request, sizeof(request))) {
                        moving_ = order.ticket;
                        moving_gemma_ = order.wait_for_gemma();
                        approach_label_.clear();
                        deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(150);
                        reply.ticket |= text_adventure_progress;
                        if (!send_reply(reply)) pending_ = reply;
                        return;
                    }
                    constexpr char unavailable[] = "PATHER did not accept the destination.";
                    std::memcpy(reply.paragraph.data(), unavailable, sizeof(unavailable));
                }
                if (!arrival.empty()) {
                    arrival += reply.paragraph.data();
                    arrival.copy(reply.paragraph.data(), reply.paragraph.size() - 1);
                    reply.paragraph.back() = 0;
                }
                const auto* scene = static_cast<const char*>(adventure.data("narrator_scene"));
                const bool gemma = order.wait_for_gemma();
                if (gemma && !narrator_connected_) {
                    constexpr std::string_view unavailable = "\n\nGemma is unavailable. The native state is shown above.";
                    const auto length = std::char_traits<char>::length(reply.paragraph.data());
                    unavailable.copy(reply.paragraph.data() + length, reply.paragraph.size() - length - 1);
                }
                if (narrator_connected_ && (*scene || (gemma && reply.paragraph.front()))) {
                    TextAdventureNarration request;
                    request.ticket = ++request_id_;
                    request.command = order.command;
                    request.draft = reply.paragraph;
                    // The player-visible draft already incorporates the current seat's notice rolls.
                    // A web turn never sends the wider room state to the model.
                    if (gemma) request.scene = reply.paragraph;
                    else std::memcpy(request.scene.data(), scene, request.scene.size());
                    if (ports.publish(ports.host, 2, &request, sizeof(request))) {
                        waiting_ = reply;
                        waiting_gemma_ = gemma;
                        // Give the relay time to report its 720-second launcher deadline.
                        deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(730);
                        TextAdventureReply progress;
                        progress.ticket = order.ticket | text_adventure_progress;
                        const auto message = gemma ? std::string_view("Waiting for Gemma.") : std::string_view("Waiting for narration.");
                        message.copy(progress.paragraph.data(), progress.paragraph.size() - 1);
                        if (!send_reply(progress)) pending_ = progress;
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
        if (!send_reply(reply)) pending_ = reply;
    }

private:
    static std::string normalized(std::string s) {
        for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
        const auto start = s.find_first_not_of(" \t\r\n");
        if (start == std::string::npos) return {};
        return s.substr(start, s.find_last_not_of(" \t\r\n") - start + 1);
    }
    std::optional<std::vector<std::size_t>> carried_items(std::size_t slot) const {
        NodusTensorDesc shape{};
        if (!belongings_ || nodus_tensor_describe(belongings_, &shape) != NODUS_OK ||
            shape.dtype != NODUS_DTYPE_I64 || shape.rank != 1 || shape.shape[0] < 3 || shape.shape[0] > 1'000'000) return {};
        std::vector<std::int64_t> values(shape.shape[0]);
        const auto bytes = values.size() * sizeof(values.front());
        if (nodus_tensor_read(belongings_, 0, values.data(), bytes) != std::int64_t(bytes)) return {};
        const auto actors = values[0], width = values[1], count = values[2];
        if (actors != capacity_ || width < 0 || width > 1'000'000 || count < 0 || count > 1'000'000) return {};
        const auto start = 3 + actors * (1 + width);
        if (start + 3 * count != std::int64_t(values.size())) return {};
        std::vector<std::size_t> items;
        for (auto i = start; i < std::int64_t(values.size()); i += 3)
            if (values[i] == std::int64_t(slot + 1) && values[i+1] > 0 && values[i+2] > 0 && values[i+2] <= items_)
                items.push_back(std::size_t(values[i+2] - 1));
        return items;
    }
    static std::uint8_t* visit_page(GenericObject& adventure, std::size_t slot, const studio::machines::WalkActorIdentity& id) {
        auto* owner = static_cast<char*>(adventure.data("player_identity")) + slot * id.size();
        auto* page = static_cast<std::uint8_t*>(adventure.data("player_visits")) + slot * text_adventure_room_capacity;
        if (!std::equal(id.begin(), id.end(), owner)) {
            std::copy(id.begin(), id.end(), owner);
            std::fill_n(page, text_adventure_room_capacity, 0);
        }
        return page;
    }
    void read_player_state(const ToolRowPortAccess& ports) {
        std::size_t size{};
        for (std::uint64_t tensor{}; ports.consume(ports.host, 21, &tensor, sizeof(tensor), &size);) {
            if (size != sizeof(tensor) || !tensor) continue;
            NodusTensorDesc desc{};
            if (nodus_tensor_describe(tensor, &desc) == NODUS_OK && desc.dtype == NODUS_DTYPE_U8 &&
                desc.rank == 1 && desc.shape[0] > 0 && desc.shape[0] <= TextMenus::max_bytes) {
                std::string tree(desc.shape[0], '\0');
                if (nodus_tensor_read(tensor, 0, tree.data(), tree.size()) == std::int64_t(tree.size()))
                    menus_.submit(tree);
            }
            nodus_tensor_destroy(tensor);
        }
        for (TextMenuReceipt receipt{}; ports.consume(ports.host, 23, &receipt, sizeof(receipt), &size);)
            if (size == sizeof(receipt) && action_ && receipt.matches(*action_) && !object_reply_)
                object_reply_ = receipt.response.reply;
        // The same controller receives player input while a text journey is
        // pending. Manual commands may interrupt that journey on its own tick.
        studio::machines::MapPlaybackEvent input{};
        while (ports.can_publish(ports.host, 19, 1) && ports.consume(ports.host, 18, &input, sizeof(input), &size))
            if (size == sizeof(input) && !ports.publish(ports.host, 19, &input, size))
                throw std::runtime_error("Player control lost controller admission");
        for (std::int32_t connected{}; ports.consume(ports.host, 17, &connected, sizeof(connected), &size);)
            if (size == sizeof(connected)) safe_connected_ = connected != 0;
        for (PlayerTextReply reply{}; ports.consume(ports.host, 16, &reply, sizeof(reply), &size);)
            if (size == sizeof(reply) && safe_ticket_ && reply.seat == seat_ && reply.reply.ticket == *safe_ticket_)
                safe_result_ = reply.reply;
        for (std::uint64_t tensor{}; ports.consume(ports.host, 11, &tensor, sizeof(tensor), &size);) {
            network_.clear();
            if (size != sizeof(tensor) || !tensor) continue;
            NodusTensorDesc desc{};
            if (nodus_tensor_describe(tensor, &desc) == NODUS_OK && desc.rank == 1 &&
                desc.dtype == NODUS_DTYPE_F64 && desc.shape[0] <= 64 * 1024 * 1024 / sizeof(double)) {
                network_.resize(desc.shape[0]);
                const auto bytes = network_.size() * sizeof(double);
                if (nodus_tensor_read(tensor, 0, network_.data(), bytes) != std::int64_t(bytes)) network_.clear();
            }
            nodus_tensor_destroy(tensor);
        }
        for (std::uint64_t tensor{}; ports.consume(ports.host, 7, &tensor, sizeof(tensor), &size);) {
            if (size != sizeof(tensor)) continue;
            if (belongings_) nodus_tensor_destroy(belongings_);
            belongings_ = tensor;
        }
        if (!belongings_ && !requested_belongings_) {
            const studio::machines::InventoryOrder request{0,0,studio::machines::inventory_tell,0};
            requested_belongings_ = ports.publish(ports.host, 20, &request, sizeof(request)) != 0;
        }
    }
    struct Service { std::uint64_t order; std::int64_t ticket; std::size_t item; };
    std::optional<Service> service_;
    std::optional<TextAdventureOrder> query_;
    std::uint64_t query_ticket_{}, interface_bytes_{};
    bool have_poses_{};
    static bool library_connected(const ToolRowPortAccess& p) {
        return p.connected && p.connected(p.host,26)==1 && p.carries && p.carries(p.host,27,0)==1;
    }
    std::optional<bool> library_reply(const ToolRowPortAccess& p, GenericObject& adventure) {
        using namespace studio::machines;
        std::size_t bytes{};
        const auto count = *static_cast<const std::uint32_t*>(adventure.data("instance_count"));
        for (std::uint64_t tensor{}; p.consume(p.host,27,&tensor,sizeof(tensor),&bytes);) {
            if (bytes!=sizeof(tensor) || !tensor) continue;
            ObjectInstanceReply head{};
            NodusTensorDesc desc{};
            const bool header = nodus_tensor_describe(tensor,&desc)==NODUS_OK && desc.rank==1 &&
                desc.dtype==NODUS_DTYPE_U8 && desc.shape[0]>=sizeof(head) &&
                nodus_tensor_read(tensor,0,&head,sizeof(head))==sizeof(head);
            if (!header || head.ticket!=query_ticket_) { nodus_tensor_destroy(tensor); continue; }
            const auto n=std::size_t(count)*sizeof(ObjectInstanceOrdinal);
            bool valid = count && head.ready==1 && head.entries==count && desc.shape[0]==sizeof(head)+n;
            std::vector<ObjectInstanceOrdinal> entries(valid ? count : 0);
            if (valid) valid = nodus_tensor_read(tensor,sizeof(head),entries.data(),n)==std::int64_t(n);
            nodus_tensor_destroy(tensor);
            if (!valid) return false;
            std::vector<bool> registered(count);
            for (const auto& entry : entries) {
                if (entry.ordinal < 0 || std::uint32_t(entry.ordinal)>=count || registered[entry.ordinal]) return false;
                registered[entry.ordinal]=true;
            }
            const auto* items = static_cast<const std::int32_t*>(adventure.data("item_instance"));
            const auto* targets = static_cast<const std::int32_t*>(adventure.data("item_targets"));
            const auto* permissions = static_cast<const std::uint8_t*>(adventure.data("item_access"));
            for (std::size_t i=0;i<items_;++i) {
                if (items[i]==-1 && targets[i]==-1 && permissions[i]==std::uint8_t(ControlPermission::unclassified)) continue;
                if (items[i]<0 || std::uint32_t(items[i])>=count || !registered[items[i]]) return false;
            }
            return true;
        }
        return {};
    }
    void receive_poses(GenericObject& adventure, const ToolRowPortAccess& p) {
        using namespace studio::machines;
        const auto* poses=static_cast<const std::int32_t*>(adventure.data("item_pose"));
        auto* present=static_cast<std::uint8_t*>(adventure.data("item_present"));
        std::size_t size{};
        const bool connected=p.carries && p.carries(p.host,24,0)==1;
        if (!connected || !have_poses_) {
            have_poses_=false;
            std::fill_n(present,items_,0);
        }
        for (std::uint64_t tensor{}; p.consume(p.host,24,&tensor,sizeof(tensor),&size);) {
            if (size!=sizeof(tensor) || !tensor) continue;
            NodusTensorDesc d{};
            // Drain the former owner's queued handles, but a sample left over
            // after disconnection cannot authorize a new service action.
            bool valid=connected && nodus_tensor_describe(tensor,&d)==NODUS_OK && d.rank==1 && d.dtype==NODUS_DTYPE_U8 &&
                d.shape[0] && d.shape[0]%sizeof(PoseChange)==0 && d.shape[0]/sizeof(PoseChange)<=items_*2+1;
            std::vector<PoseChange> changes(valid ? d.shape[0]/sizeof(PoseChange) : 0);
            if (valid) valid=nodus_tensor_read(tensor,0,changes.data(),d.shape[0])==std::int64_t(d.shape[0]);
            nodus_tensor_destroy(tensor);
            for (const auto& change : changes) if (change.mode!=pose_replace && change.mode!=pose_multiply) valid=false;
            have_poses_=valid;
            std::fill_n(present,items_,valid ? 1 : 0);
            if (valid) for (const auto& change : changes)
                if (change.pose!=pose_none && change.matrix==pose_hidden())
                    for (std::size_t i=0;i<items_;++i) if (poses[i]==std::int32_t(change.pose)) present[i]=2;
        }
    }
    std::optional<ClassBinding> player_binding_;
    bool menus_fitted_ = false;
    TextMenus menus_;
    std::optional<TextMenuAction> action_;
    std::optional<TextAdventureReply> object_reply_;
    std::size_t capacity_{};
    std::size_t items_{}, take_item_{};
    std::string approach_label_;
    bool safe_connected_{};
    std::optional<std::uint64_t> safe_ticket_, take_ticket_;
    bool pickup_on_arrival_{};
    std::optional<TextAdventureReply> safe_result_;
    PlayerJourneySeat seat_{};
    std::vector<double> network_;
    std::uint64_t belongings_{};
    bool requested_belongings_{};
    std::optional<TextAdventureReply> pending_;
    std::optional<TextAdventureReply> waiting_;
    bool waiting_gemma_{};
    std::optional<std::uint64_t> moving_;
    bool moving_gemma_{};
    std::chrono::steady_clock::time_point deadline_{};
    std::uint64_t request_id_{};
    bool narrator_connected_{};
};
} // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new TextAdventureIO(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* tool) { delete tool; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }

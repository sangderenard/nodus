// The Living Map inventory. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "inventory.h"
#include "house_map.h"
#include "projectile_signals.h"
#include "pose_change.h"
#include "walk_signals.h"

#include "row_settings.h"
#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "exec_row.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <limits>
#include <span>
#include <map>
#include <optional>
#include <set>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace studio::machines {
namespace {
using Field = InventoryField;

// The config's saved form: counts, then plain values. Every count is bounded on reading.
constexpr std::uint64_t max_entries = 1u << 20;
using inventory_format::U64;
bool get(house::Reader& r, std::size_t& v) { U64 x{}; if (!r(x).ok) return false; v = std::size_t(x); return true; }
bool get(house::Reader& r, std::vector<std::size_t>& v) {
    U64 n{};
    if (!r(n).ok || n > max_entries) return false;
    v.assign(std::size_t(n),0);
    for (auto& e : v) if (!get(r,e)) return false;
    return true;
}
bool get(house::Reader& r, std::vector<bool>& v) {
    U64 n{};
    if (!r(n).ok || n > max_entries) return false;
    v.assign(std::size_t(n),false);
    for (std::size_t i = 0; i < v.size(); ++i) { std::uint8_t b{}; if (!r(b).ok) return false; v[i] = b != 0; }
    return true;
}
bool get(house::Reader& r, std::string& s) { return r(s).ok; }
bool get(house::Reader& r, std::vector<std::string>& v) {
    U64 n{};
    if (!r(n).ok || n > max_entries) return false;
    v.assign(std::size_t(n),std::string());
    for (auto& e : v) if (!r(e).ok) return false;
    return true;
}
bool get(house::Reader& r, InventoryKnob& k) {
    std::int32_t plate{}; std::uint8_t flag{};
    if (!get(r,k.board) || !r(plate)(flag)(k.revision).ok) return false;
    k.plate = plate; k.requires_revised_plate = flag != 0;
    return true;
}
bool get(house::Reader& r, std::optional<std::size_t>& v) {
    std::uint8_t has{}; U64 x{};
    if (!r(has)(x).ok) return false;
    v = has ? std::optional<std::size_t>(std::size_t(x)) : std::nullopt;
    return true;
}
bool get(house::Reader& r, InventoryMount& m) {
    std::optional<std::size_t> plate;
    if (!get(r,m.boards) || !get(r,plate) || !get(r,m.variant_plate)) return false;
    m.plate = plate;
    return true;
}
bool get(house::Reader& r, InventoryPickupTarget& t) {
    return r(t.pose)(t.center)(t.normal)(t.radius).ok;
}
bool get(house::Reader& r, InventoryGameItem& item) {
    return r(item.kind)(item.mode)(item.loaded).ok && valid_game_item(item);
}
bool get(house::Reader& r, InventoryPlacement& item) {
    return r(item.catalogue)(item.half)(item.origin).ok;
}
bool get(house::Reader& r, InventoryStockPile& pile) {
    return r(pile.first_pose)(pile.layers)(pile.used).ok;
}
bool get(house::Reader& r, InventoryPlacementBounds& b) {
    return r(b.min_x)(b.max_x)(b.min_z)(b.max_z).ok &&
        std::isfinite(b.min_x) && std::isfinite(b.max_x) && std::isfinite(b.min_z) && std::isfinite(b.max_z) &&
        b.min_x < b.max_x && b.min_z < b.max_z;
}
template <class V> bool get(house::Reader& r, std::map<std::size_t,V>& m) {
    U64 n{};
    if (!r(n).ok || n > max_entries) return false;
    m.clear();
    for (U64 i = 0; i < n; ++i) {
        std::size_t k{}; V v{};
        if (!get(r,k) || !get(r,v)) return false;
        m.emplace(k,std::move(v));
    }
    return true;
}

class Inventory final : public ITool {
public:
    Inventory() { reset(); }
    const char* id_cstr() const noexcept override { return "inventory"; }
    // Save the inventory's current fields, including registered units and their custody.
    bool serialize(OutputArchive& out) const override {
        auto save = c_;
        save.initial.assign(fields_.begin(),fields_.end());
        return inventory_format::save(save,out);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        InventoryConfig c;
        std::uint32_t magic{}, version{};
        if (!r(magic)(version).ok || magic != house::magic("INVT") || (version < 2 || (version > 8 && version != 10)) ||
            !get(r,c.width) || !get(r,c.actors) ||
            !get(r,c.release) || !get(r,c.rack_mounts) || !get(r,c.harness_plates) ||
            !get(r,c.bench_parent) || !get(r,c.cover_of_fastener) || !get(r,c.panel_cover) ||
            !get(r,c.revisions) || !get(r,c.output_items) || !get(r,c.workpieces) || !get(r,c.fixed_bins) ||
            !get(r,c.portable) || !get(r,c.mounts) || !get(r,c.mount_revisions) || !get(r,c.knobs) ||
            !get(r,c.covers) || !get(r,c.override_sockets) || !get(r,c.override_cards))
            return false;
        U64 starting{};
        if (!r(starting).ok || (starting != 0 && starting != U64(Field::count))) return false;
        c.initial.resize(std::size_t(starting));
        for (auto& field : c.initial) if (!r(field).ok) return false;
        if (version >= 3 && (!get(r,c.pickup_targets) || !get(r,c.pickup_actor) ||
                             !get(r,c.unit_codes) || !get(r,c.pickup_profiles)))
            return false;
        if (version >= 4 && !get(r,c.lift_key)) return false;
        if (version >= 5 && (!get(r,c.game_items) || !r(c.next_game_shot).ok || !c.next_game_shot)) return false;
        std::uint8_t attributed{};
        if (version>=6 && (!r(attributed).ok || attributed>1)) return false;
        c.attributed_shots=attributed!=0;
        if (version>=7 && (!get(r,c.guest_actions) || c.guest_actions.size()>c.revisions.size() ||
            std::ranges::any_of(c.guest_actions,[](auto a) {
                return (a & ~(InventoryConfig::pickup|InventoryConfig::hold|InventoryConfig::fire)) != 0;
            }))) return false;
        if (version>=8 && !get(r,c.fixed_service)) return false;
        for (const auto& [cover,wrench] : c.fixed_service) {
            const auto release = c.release.find(cover);
            const auto parent = c.bench_parent.find(cover);
            if (!c.covers.contains(cover) || release == c.release.end() || release->second.empty() ||
                parent == c.bench_parent.end() || cover >= c.revisions.size() || parent->second >= c.revisions.size() ||
                !inventory_service_revision(wrench) || !c.pickup_targets.contains(cover)) return false;
            for (const auto bolt : release->second) {
                const auto seat = c.cover_of_fastener.find(bolt);
                const auto owner = c.bench_parent.find(bolt);
                if (bolt >= c.revisions.size() || !c.pickup_targets.contains(bolt) ||
                    seat == c.cover_of_fastener.end() || seat->second != cover ||
                    owner == c.bench_parent.end() || owner->second != parent->second) return false;
            }
        }
        for (const auto& [item,game] : c.game_items)
            if (item >= c.revisions.size() || item >= c.portable.size() || !c.portable[item]) return false;
        if (c.lift_key && (*c.lift_key >= c.revisions.size() || c.pickup_actor >= c.actors ||
                           *c.lift_key >= c.portable.size() || !c.portable[*c.lift_key])) return false;
        if ((!c.unit_codes.empty() && c.unit_codes.size() != c.revisions.size()) ||
            (!c.pickup_profiles.empty() && c.pickup_profiles.size() != c.revisions.size())) return false;
        if (!c.pickup_targets.empty() && c.pickup_actor >= c.actors) return false;
        const auto finite=[](const auto& values) {
            return std::ranges::all_of(values,[](double value) { return std::isfinite(value); });
        };
        for (const auto& [item,target] : c.pickup_targets)
            if (item >= c.revisions.size() || item >= c.output_items.size() ||
                !finite(target.center) || !finite(target.normal) || !std::isfinite(target.radius) || target.radius <= 0)
                return false;
        if (version == 10) {
            U64 obstacles{};
            if (!get(r,c.developer) || !get(r,c.placement_floor) || !r(obstacles).ok || obstacles > max_entries)
                return false;
            c.placement_obstacles.resize(std::size_t(obstacles));
            for (auto& obstacle : c.placement_obstacles) if (!get(r,obstacle)) return false;
            for (const auto& [part,place] : c.developer)
                if (part >= c.revisions.size() || part >= c.output_items.size() || !c.output_items[part] ||
                    !c.pickup_targets.contains(part) || c.pickup_targets.at(part).pose <= 0 ||
                    !finite(place.half) || !finite(place.origin) ||
                    std::ranges::any_of(place.half, [](double h) { return h <= 0.; })) return false;
        }
        if (version == 10) {
            std::uint8_t shared{};
            U64 count{};
            if (!r(shared)(count).ok || shared > 1 || (shared && count == 0) ||
                count > c.developer.size() || c.pickup_actor >= c.actors) return false;
            c.shared_catalogue = shared != 0;
            c.catalogue.resize(std::size_t(count));
            for (auto& item : c.catalogue)
                if (!r(item.id)(item.revision)(item.title).ok || item.id.empty() || item.revision.size() != 64 ||
                    item.title.empty() || item.title.size() > 400) return false;
            for (const auto& [part,place] : c.developer)
                if (c.catalogue.empty() ? place.catalogue >= 9 :
                    place.catalogue >= c.catalogue.size() || c.revisions[part] != c.catalogue[place.catalogue].revision)
                    return false;
        }
        if (version == 10) {
            if (!get(r,c.stock_piles)) return false;
            std::set<std::int32_t> occupied;
            for (const auto& [part,place] : c.developer) occupied.insert(c.pickup_targets.at(part).pose);
            for (const auto& [part,pile] : c.stock_piles) {
                if (!c.developer.contains(part) || pile.first_pose <= 0 || pile.first_pose > INT32_MAX-100 ||
                    !pile.layers || pile.layers > 100 || pile.used > 100) return false;
                for (int i=0; i<pile.layers; ++i)
                    if (!occupied.insert(pile.first_pose+i).second) return false;
            }
        }
        for (const auto profile : c.pickup_profiles)
            if (profile && (profile > c.output_items.size() || !c.output_items[profile-1])) return false;
        if (c.width > max_entries || c.actors > max_entries || c.actors*c.width > max_entries) return false;
        for (std::size_t f = 0; f < c.initial.size(); ++f)
            if (c.initial[f].size() != size_of(c, Field(f), c.revisions.size())) return false;
        c_ = std::move(c);
        reset();
        return true;
    }
    const char* name_cstr() const noexcept override { return "Living Map inventory"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return c_.developer.empty() ? 21 : 24; }
    ToolRowPort row_port(int32_t pin) const override {
        switch (pin) {
        case 0: return {ToolPortKind::Argument,0.f,.2f,"inventory_order",sizeof(InventoryOrder)};
        case 1: return {ToolPortKind::Return,1.f,.2f,"inventory_receipt",sizeof(InventoryReceipt)};
        case 2: return {ToolPortKind::Argument,0.f,.5f,"edits",sizeof(InventoryEdit)};
        case 3: return {ToolPortKind::Argument,0.f,.8f,"load",sizeof(std::uint64_t)};
        case 4: return {ToolPortKind::Return,1.f,.8f,"state",sizeof(std::uint64_t)};
        case 5: return {ToolPortKind::Return,1.f,.5f,"state for the poses",sizeof(std::uint64_t)};
        case 14:return {ToolPortKind::Return,1.f,.9f,"state for installed sockets",sizeof(std::uint64_t)};
        case 6: return {ToolPortKind::Argument,0.f,.65f,"aimed pickup",sizeof(InventoryPickupRay)};
        case 7: return {ToolPortKind::Return,1.f,.65f,"unclaimed use",sizeof(InventoryPickupRay)};
        case 9: return {ToolPortKind::Argument,0.f,.9f,"actor pickup",sizeof(ActorUseRay)};
        case 10: return {ToolPortKind::Return,1.f,.9f,"actor unclaimed use",sizeof(ActorUseRay)};
        case 11: return {ToolPortKind::Argument,0.f,.95f,"admitted fire",sizeof(AdmittedFire)};
        case 12: return {ToolPortKind::Return,1.f,.95f,"shot request",
                         static_cast<std::uint32_t>(c_.attributed_shots?sizeof(ActorShotRequest):sizeof(ShotRequest))};
        case 13: return {ToolPortKind::Argument,0.f,.95f,"reload",sizeof(std::uint64_t)};
        case 15: return {ToolPortKind::Return,1.f,.3f,"hands",sizeof(ActorHand)};
        case 16: return {ToolPortKind::Return,1.f,.97f,"unclaimed fire",sizeof(AdmittedFire)};
        case 17: return {ToolPortKind::Argument,0.f,.99f,"slots watched",sizeof(std::int64_t)};
        case 18: return {ToolPortKind::Return,1.f,.99f,"slots",sizeof(HotbarSlots)};
        case 19: return {ToolPortKind::Return,1.f,.995f,"belongings",sizeof(std::uint64_t)};
        case 20: return {ToolPortKind::Argument,0.f,.75f,"inventory_service_order",sizeof(InventoryServiceOrder)};
        case 21: return {ToolPortKind::Argument,0.f,.98f,"placement aim",sizeof(InventoryPickupRay)};
        case 22: return {ToolPortKind::Return,1.f,.98f,"placed poses",sizeof(WalkEdit)};
        case 23: return {ToolPortKind::Return,1.f,.98f,"save map",sizeof(std::uint64_t)};
        default: return {ToolPortKind::Return,1.f,.35f,"lift key",sizeof(std::uint8_t)};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::size_t size{};
        for (std::uint64_t load{}; ports.consume(ports.host,3,&load,sizeof(load),&size);) {
            if (size == sizeof(load)) this->load(load);
            if (load) nodus_tensor_destroy(load);
        }
        for (InventoryEdit edit; ports.consume(ports.host,2,&edit,sizeof(edit),&size);)
            if (size == sizeof(edit)) apply(edit);
        if (!c_.developer.empty())
            for (InventoryPickupRay aim{}; ports.consume(ports.host,21,&aim,sizeof(aim),&size);)
                if (size == sizeof(aim)) placement_aim_ = aim;
        collect_approval(ports);
        InventoryOrder order{};
        while (!save_map_ && ports.can_publish(ports.host,1,1) && ports.consume(ports.host,0,&order,sizeof(order),&size)) {
            if (size != sizeof(order)) { context.succeeded = false; return; }
            if (order.action == inventory_tell) { belongings_sent_.clear(); belongings_dirty_ = true; continue; }
            std::int64_t result = 0;
            if (order.actor.valid() && (!order.actor.guest || guest_order(order)) &&
                (order.action != inventory_use || order.target < 0 || !fixed_cover(std::size_t(order.target)))) {
                const bool local = !order.actor.guest && order.actor.slot == c_.pickup_actor;
                if (local && order.action == inventory_catalogue && !c_.catalogue.empty()) {
                    if (!c_.shared_catalogue) send_catalogue(nullptr, false);
                    else if (!approval_ && !request_approval(order)) send_catalogue(nullptr, true);
                    continue;
                }
                if (order.action == inventory_spawn && c_.shared_catalogue) {
                    if (local && order.target >= 0 && std::uint64_t(order.target) < c_.catalogue.size() &&
                        request_approval(order)) continue;
                } else if (local && !c_.developer.empty() && order.action == inventory_save) {
                    save_map_ = 1;
                    result = 1;
                } else resolve(result,order.actor.slot,order.action,order.target);
            }
            const InventoryReceipt receipt{order.ticket,result};
            ports.publish(ports.host,1,&receipt,sizeof(receipt));
            mark_changed();
        }
        InventoryServiceOrder service{};
        while (ports.can_publish(ports.host,1,1) && ports.consume(ports.host,20,&service,sizeof(service),&size)) {
            if (size != sizeof(service)) { context.succeeded = false; return; }
            const auto& request = service.order;
            std::int64_t result{};
            if (request.action == inventory_use && request.actor.valid() && !request.actor.guest &&
                request.actor.slot < c_.actors && request.target >= 0 && fixed_cover(std::size_t(request.target)) &&
                aimed_target(service.ray) == std::optional<std::size_t>(std::size_t(request.target)))
                resolve(result,request.actor.slot,request.action,request.target);
            const InventoryReceipt receipt{request.ticket,result};
            ports.publish(ports.host,1,&receipt,sizeof(receipt));
            if (result > 0) mark_changed();
        }
        for (InventoryPickupRay ray{}; ports.consume(ports.host,6,&ray,sizeof(ray),&size);)
            if (size == sizeof(ray) && !pickup(ray,c_.pickup_actor) && (!ports.connected || ports.connected(ports.host,7)))
                unclaimed_.push_back(ray);
        while (!unclaimed_.empty() && ports.can_publish(ports.host,7,1) &&
               ports.publish(ports.host,7,&unclaimed_.front(),sizeof(InventoryPickupRay)))
            unclaimed_.pop_front();
        while(!actor_unclaimed_.empty()&&ports.can_publish(ports.host,10,1)&&
              ports.publish(ports.host,10,&actor_unclaimed_.front(),sizeof(ActorUseRay)))actor_unclaimed_.pop_front();
        for(ActorUseRay request{};actor_unclaimed_.empty()&&ports.consume(ports.host,9,&request,sizeof(request),&size);) {
            if(size!=sizeof(request)||!request.actor.valid()||request.actor.slot>=c_.actors||
               pickup(request.ray,request.actor.slot,request.actor.guest)||request.actor.guest)continue;
            if(!ports.can_publish(ports.host,10,1)||!ports.publish(ports.host,10,&request,sizeof(request)))
                actor_unclaimed_.push_back(request);
        }
        // Authoritative single-shot custody: wait for the ordinary projectile
        // FIFO to accept the shot before consuming the equipped unit's state.
        const bool shoots = !ports.connected || ports.connected(ports.host,12);   // a house may have no projectile board
        for (AdmittedFire fire{}; (!shoots || ports.can_publish(ports.host,12,1)) &&
             ports.consume(ports.host,11,&fire,sizeof(fire),&size);) {
            if (size != sizeof(fire)) { context.succeeded=false; return; }
            if (!fire_game_item(fire,ports,shoots)) { context.succeeded=false; return; }
        }
        for (std::uint64_t actor{}; ports.consume(ports.host,13,&actor,sizeof(actor),&size);)
            if (size==sizeof(actor)) reload_game_item(actor);
        if (state_dirty_ && ports.can_publish(ports.host,4,1)) state_dirty_ = !send(ports,4);
        if (poses_dirty_ && ports.can_publish(ports.host,5,1)) poses_dirty_ = !send(ports,5);
        if (sockets_dirty_ && ports.connected && ports.connected(ports.host,14) && ports.can_publish(ports.host,14,1))
            sockets_dirty_=!send(ports,14);
        // Derive authorization from final custody. Retain the latest value until the wire accepts it.
        const std::uint8_t key_held = c_.lift_key &&
            field(Field::held_by)[*c_.lift_key] == std::int64_t(c_.pickup_actor+1);
        if ((!key_sent_ || *key_sent_ != key_held) && ports.can_publish(ports.host,8,1) &&
            ports.publish(ports.host,8,&key_held,sizeof(key_held))) key_sent_ = key_held;
        // The item in each hand, for a machine that works by the tool held (the ground, by the shovel).
        if (ports.connected && ports.connected(ports.host,15)) {
            hands_sent_.resize(c_.actors,-1);
            for (std::size_t actor=0;actor<c_.actors;++actor) {
                const ActorHand hand{actor,selected_item(actor),std::uint64_t(actor==c_.pickup_actor)};
                if (hands_sent_[actor]==hand.item) continue;
                if (!ports.can_publish(ports.host,15,1) || !ports.publish(ports.host,15,&hand,sizeof(hand))) break;
                hands_sent_[actor]=hand.item;
            }
        }
        for (std::int64_t watched{}; ports.consume(ports.host,17,&watched,sizeof(watched),&size);)
            if (size == sizeof(watched)) {
                watched_ = watched > 0 && std::uint64_t(watched) <= c_.actors ? watched : 0;
                slots_sent_.reset();
            }
        if (belongings_dirty_ && ports.connected && ports.connected(ports.host,19) && ports.can_publish(ports.host,19,1)) {
            auto now = belongings();
            if (now == belongings_sent_) belongings_dirty_ = false;
            else if (publish_tensor(ports,19,now)) { belongings_sent_ = std::move(now); belongings_dirty_ = false; }
        }
        if (!catalogue_packet_.empty() && ports.can_publish(ports.host,19,1) && publish_tensor(ports,19,catalogue_packet_))
            catalogue_packet_.clear();
        if (watched_) {
            const auto now = slots_of(watched_);
            if (slots_sent_ != now && ports.can_publish(ports.host,18,1) &&
                ports.publish(ports.host,18,&now,sizeof(now))) slots_sent_ = now;
        }
        while (!world_poses_.empty() && ports.can_publish(ports.host,22,1) &&
               ports.publish(ports.host,22,&world_poses_.begin()->second,sizeof(WalkEdit))) world_poses_.erase(world_poses_.begin());
        if (save_map_ && !approval_ && ports.can_publish(ports.host,23,1) &&
            ports.publish(ports.host,23,&save_map_,sizeof(save_map_))) save_map_ = 0;
    }
private:
    using Approved = std::set<std::pair<std::string,std::string>>;

    void send_catalogue(const Approved* approved, bool unavailable) {
        catalogue_packet_ = {inventory_catalogue_packet, unavailable ? 1 : 0};
        if (unavailable) return;
        for (std::size_t i=0; i<c_.catalogue.size(); ++i) {
            const auto& definition = c_.catalogue[i];
            if (approved && !approved->contains({definition.id,definition.revision})) continue;
            catalogue_packet_.push_back(std::int64_t(i));
            catalogue_packet_.push_back(std::int64_t(definition.title.size()));
            for (unsigned char byte : definition.title) catalogue_packet_.push_back(byte);
        }
    }

    bool request_approval(const InventoryOrder& order) {
        if (approval_) return false;
        using nodus::exec::process_environment;
        const auto python = process_environment("NODUS_MACHINE_OBJECT_PYTHON");
        const auto client = process_environment("NODUS_MACHINE_OBJECT_CLIENT");
        if (python.empty() || client.empty()) return false;
        std::error_code error;
        const auto scratch = std::filesystem::temp_directory_path(error);
        if (error) return false;
        const nodus::exec::Program program{python,{"-B",client},scratch.string(),nodus::exec::declared_core_roots(),
                                          nodus::exec::declared_work_roots()};
        std::string why;
        if (!approval_child_.start(program, why, false, 1u << 20)) return false;
        approval_child_.finish_input();
        approval_due_ = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        approval_ = order;
        approval_aim_ = placement_aim_;
        return true;
    }

    void collect_approval(const ToolRowPortAccess& ports) {
        if (!approval_) return;
        approval_child_.take(approval_bytes_, (1u << 20) + 1 - approval_bytes_.size());
        const bool expired = std::chrono::steady_clock::now() >= approval_due_ || approval_bytes_.size() > (1u << 20);
        if (!expired && (!approval_child_.finished() || !approval_child_.output_drained())) return;
        const auto order = *approval_;
        if (order.action == inventory_spawn && !ports.can_publish(ports.host,1,1)) return;
        const bool ok = !expired && approval_child_.exit_code() == 0;
        Approved approved;
        if (ok) {
            std::istringstream reply(approval_bytes_);
            for (std::string id, revision; reply >> id >> revision;) approved.emplace(std::move(id),std::move(revision));
        }
        approval_child_.stop();
        approval_.reset();
        approval_bytes_.clear();
        if (order.action == inventory_catalogue) {
            send_catalogue(&approved, !ok);
            return;
        }
        const auto& definition = c_.catalogue[std::size_t(order.target)];
        std::int64_t result{};
        if (approved.contains({definition.id,definition.revision})) {
            std::swap(placement_aim_,approval_aim_);
            resolve(result,order.actor.slot,order.action,order.target);
            std::swap(placement_aim_,approval_aim_);
            if (result) mark_changed();
        }
        const InventoryReceipt receipt{order.ticket,result};
        ports.publish(ports.host,1,&receipt,sizeof(receipt));
    }

    std::vector<std::int64_t> belongings() {
        std::vector<std::int64_t> v{std::int64_t(c_.actors),std::int64_t(c_.width),0};
        const auto selected=field(Field::selected),slots=field(Field::slots),owners=field(Field::held_by);
        v.insert(v.end(),selected.begin(),selected.end());
        v.insert(v.end(),slots.begin(),slots.end());
        for (std::size_t i=0;i<items();++i)
            if (owners[i]>0 && std::size_t(owners[i])<=c_.actors) {
                v.insert(v.end(),{owners[i],std::int64_t(i+1),std::int64_t(profile_of(i)+1)});
                ++v[2];
            }
        return v;
    }
    HotbarSlots slots_of(std::int64_t actor) {
        HotbarSlots s{actor,field(Field::selected)[std::size_t(actor-1)],{}};
        const auto slots=field(Field::slots).subspan(std::size_t(actor-1)*c_.width,c_.width);
        for (std::size_t i=0;i<std::min(s.shown.size(),slots.size());++i) {
            if (slots[i]<=0 || std::size_t(slots[i])>items()) continue;
            const auto held = std::size_t(slots[i]-1);
            const auto profile = std::int64_t(profile_of(held)+1);
            const auto stock = stock_quantities_.find(held);
            s.shown[i] = stock == stock_quantities_.end() ? profile : hotbar_stock(profile, stock->second);
        }
        return s;
    }
    // The item (from 1) in the actor's selected slot while the actor holds it; 0 with an empty hand.
    std::int64_t selected_item(std::uint64_t actor) {
        if (actor>=c_.actors || !c_.width) return 0;
        const auto selected=field(Field::selected)[actor];
        if (selected<=0 || std::size_t(selected)>c_.width) return 0;
        const auto equipped=field(Field::slots)[actor*c_.width+std::size_t(selected-1)];
        if (equipped<=0 || std::size_t(equipped)>items()) return 0;
        return field(Field::held_by)[std::size_t(equipped-1)]==std::int64_t(actor+1) ? equipped : 0;
    }
    auto equipped_pistol(std::uint64_t actor) {
        if (actor>=c_.actors || !c_.width) return c_.game_items.end();
        const auto selected=field(Field::selected)[actor];
        if (selected<=0 || std::size_t(selected)>c_.width) return c_.game_items.end();
        const auto equipped=field(Field::slots)[actor*c_.width+std::size_t(selected-1)];
        if (equipped<=0 || std::size_t(equipped)>items()) return c_.game_items.end();
        const auto index=std::size_t(equipped-1);
        const auto item=c_.game_items.find(index);
        if (item==c_.game_items.end() || item->second.kind!="pistol" ||
            field(Field::held_by)[index]!=std::int64_t(actor+1)) return c_.game_items.end();
        return item;
    }
    bool fire_game_item(const AdmittedFire& fire,const ToolRowPortAccess& ports,bool shoots) {
        if (!fire.actor.valid()) return true;
        if (fire.actor.guest) {
            const auto equipped=selected_item(fire.actor.slot);
            if (equipped<=0 || !guest_allows(std::size_t(equipped-1),InventoryConfig::fire)) return true;
        }
        const auto item=equipped_pistol(fire.actor.slot);
        // A pull with no pistol in the hand fires nothing here: it goes on to whatever works by the trigger of the tool
        // held (the ground fills by the shovel's). A pull its wire cannot take is dropped.
        if (item==c_.game_items.end() && ports.connected && ports.connected(ports.host,16) &&
            ports.can_publish(ports.host,16,1)) ports.publish(ports.host,16,&fire,sizeof(fire));
        if (!shoots || item==c_.game_items.end() || !item->second.loaded || !c_.next_game_shot ||
            c_.next_game_shot==std::numeric_limits<std::uint64_t>::max()) return true;
        const auto finite=[](const auto& v) { return std::ranges::all_of(v,[](double x){return std::isfinite(x);}); };
        const auto norm=std::hypot(fire.direction[0],fire.direction[1],fire.direction[2]);
        if (!finite(fire.eye) || !finite(fire.direction) || std::abs(norm*norm-1.)>1e-5) return true;
        ShotRequest request{c_.next_game_shot,fire.eye,fire.direction,{}};
        std::copy(item->second.mode.begin(),item->second.mode.end(),request.calibre.begin());
        if (c_.attributed_shots) {
            const ActorShotRequest shot{request,fire.actor.slot,item->first};
            if (!ports.publish(ports.host,12,&shot,sizeof(shot))) return false;
        } else if (!ports.publish(ports.host,12,&request,sizeof(request))) return false;
        item->second.loaded=0;
        ++c_.next_game_shot;
        mark_changed();
        return true;
    }

    void reload_game_item(std::uint64_t actor) {
        const auto pistol=equipped_pistol(actor);
        if (pistol==c_.game_items.end() || pistol->second.loaded) return;
        // These are the finite, authored fictional game tokens physically
        // held by the actor, not an amount supplied by a client or a recipe.
        auto owners=field(Field::held_by);
        const std::array<std::string_view,4> kinds{"case","slug","primer","filler"};
        std::array<std::size_t,4> stock{};
        for (std::size_t k=0;k<kinds.size();++k) {
            const auto token=std::ranges::find_if(c_.game_items,[&](const auto& candidate) {
                return candidate.second.kind==kinds[k] && owners[candidate.first]==std::int64_t(actor+1) &&
                    (candidate.second.mode.empty() || candidate.second.mode==pistol->second.mode);
            });
            if (token==c_.game_items.end()) return;
            stock[k]=token->first;
        }
        auto slots=field(Field::slots).subspan(actor*c_.width,c_.width);
        for (const auto token:stock) {
            // -2 is consumed stock. The existing hidden-owner pose rule
            // hides it, and the ordinary pickup/drop/storage rules cannot
            // return consumed material to any player's custody.
            owners[token]=-2;
            for (auto& slot:slots) if (slot==std::int64_t(token+1)) slot=0;
        }
        pistol->second.loaded=1;
        mark_changed();
    }

    void reset() {
        approval_child_.stop();
        approval_.reset();
        approval_bytes_.clear();
        catalogue_packet_.clear();
        const auto items = c_.revisions.size();
        for (int f = 0; f < int(Field::count); ++f) fields_[f].assign(size_of(c_,Field(f),items),0);
        if (c_.initial.size() == std::size_t(Field::count))
            for (int f = 0; f < int(Field::count); ++f)
                if (c_.initial[f].size() == fields_[f].size()) fields_[f] = c_.initial[f];
        c_.unit_codes.resize(items);
        c_.pickup_profiles.resize(items);
        unclaimed_.clear();
        actor_unclaimed_.clear();
        key_sent_.reset();
        hands_sent_.clear();
        placement_aim_.reset();
        save_map_ = 0;
        world_poses_.clear();
        for (const auto& [item,placement] : c_.developer) update_world_pose(item);
        mark_changed();
    }
    void mark_changed() { state_dirty_ = poses_dirty_ = sockets_dirty_ = belongings_dirty_ = true; }
    static std::size_t size_of(const InventoryConfig& c, Field f, std::size_t items) {
        switch (f) {
        case Field::selected: return c.actors;
        case Field::slots: return c.actors*c.width;
        case Field::workbench: return 1;
        default: return items;
        }
    }
    std::span<std::int64_t> field(Field f) { return fields_[std::size_t(f)]; }
    std::size_t items() const { return c_.revisions.size(); }
    void load(std::uint64_t signal) {
        NodusTensorDesc desc{};
        if (!signal || nodus_tensor_describe(signal,&desc) != NODUS_OK || desc.dtype != NODUS_DTYPE_I64 ||
            desc.rank != 1 || desc.shape[0] < 3) return;
        std::vector<std::int64_t> v(desc.shape[0]);
        const auto bytes = std::int64_t(v.size()*sizeof(std::int64_t));
        if (nodus_tensor_read(signal,0,v.data(),bytes) != bytes || std::size_t(v[0]) != items() ||
            std::size_t(v[1]) != c_.actors || std::size_t(v[2]) != c_.width) return;
        std::size_t at = 3, total = 3;
        for (int f = 0; f < int(Field::count); ++f) total += fields_[f].size();
        if (v.size() != total) return;
        for (auto& values : fields_) {
            std::copy_n(v.begin()+std::ptrdiff_t(at),values.size(),values.begin());
            at += values.size();
        }
        mark_changed();
    }
    void apply(const InventoryEdit& edit) {
        const std::string text(edit.text.data(),strnlen(edit.text.data(),edit.text.size()));
        switch (edit.kind) {
        case InventoryEdit::set: {
            if (edit.field >= Field::count) return;
            auto& values = fields_[std::size_t(edit.field)];
            if (edit.index >= 0 && std::size_t(edit.index) < values.size()) values[std::size_t(edit.index)] = edit.value;
            break;
        }
        case InventoryEdit::append:
        case InventoryEdit::release: {
            const auto tab = text.find('\t');
            auto revision = text.substr(0,tab);
            auto unit = tab == std::string::npos ? std::string() : text.substr(tab+1);
            // A register's repeated receipt is still the same physical part.
            if (!unit.empty() && std::ranges::find(c_.unit_codes,unit) != c_.unit_codes.end()) return;
            std::size_t profile = 0;
            if (edit.kind == InventoryEdit::release) {
                if (edit.index < 0 || std::size_t(edit.index) >= c_.output_items.size() ||
                    !c_.output_items[edit.index] || unit.empty()) return;
                const auto item = std::size_t(edit.index);
                const bool matches = c_.revisions[item].empty() || c_.revisions[item] == revision;
                // The first new unit can occupy the authored workpiece itself. It keeps the original mount/bench
                // rules. Later units have their own index and queue at the same pickup geometry.
                if (matches && c_.unit_codes[item].empty() && !field(Field::output_released)[item] &&
                    !field(Field::held_by)[item] && !is_installed(item) &&
                    field(Field::workbench)[0] != std::int64_t(item+1)) {
                    c_.revisions[item] = std::move(revision);
                    c_.unit_codes[item] = std::move(unit);
                    field(Field::output_released)[item] = 1;
                    break;
                }
                // An incompatible result remains a registered loose unit, without this template's geometry.
                if (matches) profile = item+1;
            }
            c_.revisions.push_back(std::move(revision));
            c_.unit_codes.push_back(std::move(unit));
            c_.pickup_profiles.push_back(profile);
            for (int f = 0; f < int(Field::count); ++f)
                if (Field(f) != Field::selected && Field(f) != Field::slots && Field(f) != Field::workbench)
                    fields_[f].push_back(0);
            field(Field::output_released).back() = 1;
            break;
        }
        case InventoryEdit::revision:
            if (edit.index >= 0 && std::size_t(edit.index) < items()) c_.revisions[std::size_t(edit.index)] = text;
            break;
        case InventoryEdit::mount_revision:
            if (const auto found = c_.mount_revisions.find(std::size_t(edit.index)); found != c_.mount_revisions.end())
                found->second = text;
            break;
        case InventoryEdit::stock_used:
            if (edit.index >= 0 && edit.value >= 0 && edit.value <= 100 &&
                c_.stock_piles.contains(std::size_t(edit.index)) && ready(std::size_t(edit.index)))
                use_stock(std::size_t(edit.index),int(edit.value));
            break;
        case InventoryEdit::stock_quantity:
            if (edit.index < 0 || std::size_t(edit.index) >= items() || edit.value < 0 ||
                std::uint64_t(edit.value) > UINT32_MAX) return;
            stock_quantities_[std::size_t(edit.index)] = std::uint32_t(edit.value);
            break;
        }
        mark_changed();
    }
    bool is_installed(std::size_t item) {
        const auto installed = field(Field::installed);
        return std::ranges::find(installed,std::int64_t(item+1)) != installed.end();
    }
    bool ready(std::size_t item) {
        return field(Field::output_released)[item] && !field(Field::held_by)[item] &&
               field(Field::workbench)[0] != std::int64_t(item+1) && !is_installed(item);
    }
    void update_world_pose(std::size_t item) {
        const auto found = c_.developer.find(item);
        if (found == c_.developer.end()) return;
        const bool visible=ready(item);
        const auto world=pose_rigid({0.,1.,0.},0.,{},found->second.origin);
        const auto publish=[&](int pose,double fraction,double bottom=0.) {
            WalkEdit edit{WalkEdit::pose,pose};
            auto matrix=visible && fraction>0.?world:pose_hidden();
            if (visible && fraction>0.) {
                matrix[5]=float(fraction);
                matrix[13]+=float(bottom*(1.-fraction));
            }
            std::ranges::copy(matrix,edit.values.begin());
            world_poses_.insert_or_assign(pose,edit);
        };
        const auto pile=c_.stock_piles.find(item);
        const double remaining=pile==c_.stock_piles.end()?1.:(100.-pile->second.used)/100.;
        publish(c_.pickup_targets.at(item).pose,remaining);
        if (pile==c_.stock_piles.end()) return;
        const auto& stock=pile->second;
        const auto layer_height=2.*found->second.half[1]/stock.layers;
        for (int layer=0; layer<stock.layers; ++layer)
            publish(stock.first_pose+layer,std::clamp(remaining*stock.layers-layer,0.,1.),layer*layer_height);
    }
    void use_stock(std::size_t item,int used) {
        c_.stock_piles.at(item).used=std::uint8_t(used);
        if (used==100) field(Field::output_released)[item]=0;
        update_world_pose(item);
    }
    bool place_in_world(std::size_t item) {
        if (!placement_aim_) return false;
        const auto& aim = *placement_aim_;
        const double length = std::hypot(aim.direction[0],aim.direction[2]);
        if (!std::isfinite(length) || length < .01 || !std::isfinite(aim.reach) || aim.reach < .4) return false;
        auto& part = c_.developer.at(item);
        const auto& floor = c_.placement_floor;
        const double aimed_floor = aim.direction[1] < -.05 ?
            (part.origin[1]-aim.eye[1])/aim.direction[1] : 0.;
        const double intended = aimed_floor > .3 && aimed_floor < aim.reach ?
            std::clamp(aimed_floor*length,.72,2.6) : 1.2;
        // Keep the player outside the installed bounds when laying a full-size assembly.
        const double apart_x = std::abs(aim.direction[0]) > .0001 ?
            (part.half[0]+.35) * length / std::abs(aim.direction[0]) : std::numeric_limits<double>::infinity();
        const double apart_z = std::abs(aim.direction[2]) > .0001 ?
            (part.half[2]+.35) * length / std::abs(aim.direction[2]) : std::numeric_limits<double>::infinity();
        const double distance = std::max(intended,std::min(apart_x,apart_z));
        const double x = aim.eye[0] + aim.direction[0]*distance/length;
        const double z = aim.eye[2] + aim.direction[2]*distance/length;
        const InventoryPlacementBounds footprint{x-part.half[0],x+part.half[0],z-part.half[2],z+part.half[2]};
        if (!std::isfinite(x) || !std::isfinite(z) || footprint.min_x < floor.min_x || footprint.max_x > floor.max_x ||
            footprint.min_z < floor.min_z || footprint.max_z > floor.max_z) return false;
        const auto overlaps = [&](const InventoryPlacementBounds& b) {
            return footprint.min_x < b.max_x && footprint.max_x > b.min_x &&
                   footprint.min_z < b.max_z && footprint.max_z > b.min_z;
        };
        if (std::ranges::any_of(c_.placement_obstacles,overlaps)) return false;
        for (const auto& [other,p] : c_.developer)
            if (other != item && ready(other) && overlaps({p.origin[0]-p.half[0],p.origin[0]+p.half[0],
                                                           p.origin[2]-p.half[2],p.origin[2]+p.half[2]})) return false;
        part.origin = {x,part.origin[1],z};
        field(Field::output_released)[item] = 1;
        return true;
    }
    std::size_t profile_of(std::size_t item) const {
        return c_.pickup_profiles[item] ? c_.pickup_profiles[item]-1 : item;
    }
    bool send(const ToolRowPortAccess& ports, int pin) {
        std::vector<std::int64_t> v{std::int64_t(items()),std::int64_t(c_.actors),std::int64_t(c_.width)};
        for (const auto& values : fields_) v.insert(v.end(),values.begin(),values.end());
        // The pose row also receives the availability of each authored profile. Several units can wait at a tray;
        // its geometry remains visible until the last available unit is picked up.
        if (pin == 5) {
            const auto at = v.size();
            const auto authored=std::min(c_.output_items.size(),items());
            v.resize(at+2*authored+1,0);
            for (std::size_t i = 0; i < items(); ++i) {
                const auto profile = profile_of(i);
                if (profile < c_.output_items.size() && c_.output_items[profile] && ready(i)) v[at+profile] = 1;
            }
            // The mounted unit may have an appended index. Give the pose row the corresponding authored geometry
            // profile, only after checking the actual unit revision against the seat's declared fit.
            for (std::size_t seat=0; seat<authored; ++seat) {
                const auto item=field(Field::installed)[seat];
                if (item<=0 || std::size_t(item)>items()) continue;
                const auto actual=std::size_t(item-1), profile=profile_of(actual);
                if (profile>=authored || c_.revisions[actual]!=c_.revisions[profile]) continue;
                if (const auto cover=c_.covers.find(seat); cover!=c_.covers.end() && profile!=seat) {
                    if (!cover->second || profile!=*cover->second) continue;
                    if (const auto rev=c_.mount_revisions.find(seat); rev!=c_.mount_revisions.end() &&
                        c_.revisions[actual]!=rev->second) continue;
                }
                v[at+authored+seat]=std::int64_t(profile+1);
            }
            const auto bench=field(Field::workbench)[0];
            if (bench>0 && std::size_t(bench)<=items()) {
                const auto actual=std::size_t(bench-1), profile=profile_of(actual);
                if (profile<authored && c_.revisions[actual]==c_.revisions[profile] &&
                    !field(Field::held_by)[actual] && !is_installed(actual))
                    v[at+2*authored]=std::int64_t(profile+1);
            }
        }
        return publish_tensor(ports,pin,v);
    }
    static bool publish_tensor(const ToolRowPortAccess& ports, int pin, const std::vector<std::int64_t>& v) {
        const std::uint64_t shape = v.size();
        const auto signal = nodus_tensor_create(NODUS_DTYPE_I64,1,&shape);
        const auto bytes = std::int64_t(v.size()*sizeof(std::int64_t));
        if (!signal || nodus_tensor_write(signal,0,v.data(),bytes) != bytes ||
            !ports.publish(ports.host,pin,&signal,sizeof(signal))) {
            if (signal) nodus_tensor_destroy(signal);
            return false;
        }
        return true;
    }
    bool guest_allows(std::size_t item,InventoryConfig::GuestAction action) const {
        if (item>=items()) return false;
        const auto profile=profile_of(item);
        return profile<c_.guest_actions.size() && (c_.guest_actions[profile]&action)!=0;
    }
    bool guest_order(const InventoryOrder& order) {
        if(order.actor.slot>=c_.actors||order.target<0)return false;
        // Pickup has to be aimed. A direct item or slot selection cannot
        // perform any of the inventory's service, mount or editing actions.
        if(order.action==inventory_put_back)return true;
        if(order.action==inventory_hold)return guest_allows(std::size_t(order.target),InventoryConfig::hold);
        if(order.action!=inventory_choose||std::size_t(order.target)>=c_.width)return false;
        const auto item=field(Field::slots)[order.actor.slot*c_.width+std::size_t(order.target)];
        return !item || (item>0 && guest_allows(std::size_t(item-1),InventoryConfig::hold));
    }
    std::optional<std::size_t> fixed_cover(std::size_t item) const {
        if (c_.fixed_service.contains(item)) return item;
        const auto seat = c_.cover_of_fastener.find(item);
        if (seat != c_.cover_of_fastener.end() && c_.fixed_service.contains(seat->second)) return seat->second;
        return std::nullopt;
    }
    bool fixed_chassis(std::size_t item) const {
        return std::ranges::any_of(c_.fixed_service,[&](const auto& cover) {
            return c_.bench_parent.at(cover.first) == item;
        });
    }
    std::optional<std::size_t> aimed_target(const InventoryPickupRay& ray,bool* valid=nullptr) {
        const auto finite=[](const auto& p) {
            return std::ranges::all_of(p,[](double x) { return std::isfinite(x); });
        };
        const auto dot=[](const auto& a,const auto& b) { return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; };
        const bool aimed = finite(ray.eye) && finite(ray.direction) && std::isfinite(ray.reach) &&
            ray.reach >= 0. && std::abs(dot(ray.direction,ray.direction)-1.) <= 1e-5;
        if (valid) *valid = aimed;
        if (!aimed) return std::nullopt;
        std::optional<std::size_t> closest;
        double nearest=InventoryPickupRay::max_reach, nearest_error=1.;
        for (std::size_t i = 0; i < items(); ++i) {
            const auto target = c_.pickup_targets.find(profile_of(i));
            if (target == c_.pickup_targets.end()) continue;
            const bool output=i>=c_.output_items.size() || c_.output_items[i];
            const bool socket=fixed_cover(i) || c_.override_sockets.contains(i);
            if (!socket && (output ? !ready(i) : field(Field::held_by)[i] || is_installed(i) ||
                                     field(Field::workbench)[0]==std::int64_t(i+1))) continue;
            auto t = target->second;
            if (const auto pile=c_.stock_piles.find(i); pile!=c_.stock_piles.end())
                t.center[1]*=(100.-pile->second.used)/100.;
            if (const auto placed = c_.developer.find(i); placed != c_.developer.end())
                for (int axis=0; axis<3; ++axis) t.center[axis] += placed->second.origin[axis];
            const bool oriented=dot(t.normal,t.normal)>0.;
            const auto facing=dot(ray.direction,t.normal);
            if (oriented && facing>=-.12) continue;
            const std::array<double,3> offset{t.center[0]-ray.eye[0], t.center[1]-ray.eye[1], t.center[2]-ray.eye[2]};
            // A sheet grip is a marked point on an authored plane. Intersect that plane first so two adjacent
            // fragments on the same tray cannot hide each other's grip merely by projecting nearer to the eye.
            const auto along=oriented ? dot(offset,t.normal)/facing : dot(offset,ray.direction);
            if (along < .02 || along > InventoryPickupRay::max_reach || along > nearest+.025 ||
                (along > ray.reach + .006 && t.pose != ray.blocked_pose)) continue;
            const std::array<double,3> miss{offset[0]-along*ray.direction[0],offset[1]-along*ray.direction[1],
                                             offset[2]-along*ray.direction[2]};
            const auto error=dot(miss,miss)/(t.radius*t.radius);
            if (error > 1. || (along >= nearest-.025 && error >= nearest_error)) continue;
            closest=i; nearest=along; nearest_error=error;
        }
        return closest;
    }
    bool pickup(const InventoryPickupRay& ray,std::size_t actor,bool guest=false) {
        bool valid{};
        const auto closest = aimed_target(ray,&valid);
        if (!closest) return !valid;
        std::int64_t result{};
        const auto index=*closest;
        // First resolve the actual hit. Skipping a denied target during the
        // search would let the ray act through it on something behind it.
        if (guest && (fixed_cover(index) || !guest_allows(index,InventoryConfig::pickup))) return true;
        if (const auto pile=c_.stock_piles.find(index); pile!=c_.stock_piles.end()) {
            use_stock(index,std::min(100,pile->second.used+(100+pile->second.layers-1)/pile->second.layers));
            mark_changed();
            return true;
        }
        const bool output=index>=c_.output_items.size() || c_.output_items[index];
        resolve(result,std::int64_t(actor),output && !c_.override_sockets.contains(index)?4:inventory_use,std::int64_t(index));
        if (result) mark_changed();
        return true;
    }
    const std::string& mount_revision(std::size_t seat) const { return c_.mount_revisions.at(seat); }
    // The inventory's rules, as the house has always kept them.
    void resolve(std::int64_t& result, std::int64_t actor, std::int64_t action, std::int64_t target) {
        if (actor < 0 || static_cast<std::size_t>(actor) >= c_.actors || !c_.width || target < 0) return;
        auto& selected = field(Field::selected)[std::size_t(actor)];
        auto slots = field(Field::slots).subspan(std::size_t(actor)*c_.width,c_.width);
        if (action == inventory_spawn || action == inventory_drop) {
            if (std::size_t(actor) != c_.pickup_actor) return;
            if (action == inventory_spawn) {
                for (const auto& [item,placement] : c_.developer) {
                    if (placement.catalogue != std::uint64_t(target) || field(Field::output_released)[item]) continue;
                    if (place_in_world(item)) {
                        if (auto pile=c_.stock_piles.find(item); pile!=c_.stock_piles.end()) pile->second.used=0;
                        result = 1;
                        update_world_pose(item);
                    }
                    break;
                }
            } else {
                const auto held = selected_item(std::uint64_t(actor));
                if (held <= 0 || !c_.developer.contains(std::size_t(held-1)) || !place_in_world(std::size_t(held-1))) return;
                field(Field::held_by)[held-1] = 0;
                for (auto& slot : slots) if (slot == held) slot = 0;
                update_world_pose(std::size_t(held-1));
                result = 1;
            }
            return;
        }
        if (action == 2) {
            if (static_cast<std::size_t>(target) >= c_.width) return;
            selected = target + 1;
            result = 1;
            return;
        }
        if (action == inventory_put_back) {
            // What is carried goes back to where it is kept; what is fitted or on the bench stays, and so does a made part.
            for (std::size_t item=0; item<std::min(c_.portable.size(),items()); ++item) {
                if (!c_.portable[item] || field(Field::held_by)[item]!=actor+1 || is_installed(item) ||
                    field(Field::workbench)[0]==std::int64_t(item+1)) continue;
                field(Field::held_by)[item]=0;
                for (auto& slot:slots) if (slot==std::int64_t(item+1)) slot=0;
                update_world_pose(item);
                result=1;
            }
            selected=1;   // as every actor starts: the first tool taken is in the hand
            return;
        }
        const auto items = this->items();
        const auto is_workpiece = [&](std::size_t index) {
            const auto profile = profile_of(index);
            return profile < c_.workpieces.size() && c_.workpieces[profile];
        };
        auto owners = field(Field::held_by);
        auto installed = field(Field::installed);
        const auto equipped = selected ? slots[std::size_t(selected-1)] : 0;
        auto& workbench = field(Field::workbench)[0];
        const auto& keys = c_.revisions;
        if (action==8 || action==9) {
            if (static_cast<std::size_t>(target)>=items || installed[target] || workbench==target+1) return;
            if (action==8 && owners[target]==actor+1) {
                owners[target]=-1;
                for (auto& slot:slots) if (slot==target+1) slot=0;
                if (equipped==target+1) selected=0;
                result=1;
            } else if (action==9 && owners[target]==-1) {
                owners[target]=actor+1;
                if (const auto free=std::ranges::find(slots,0); free!=slots.end()) *free=target+1;
                result=1;
            }
            if (result) update_world_pose(std::size_t(target));
            return;
        }
        if (action == 7) {
            if (static_cast<std::size_t>(target)>=c_.portable.size() || !c_.portable[target] ||
                owners[target]!=actor+1 || installed[target] || workbench==target+1) return;
            owners[target]=0;
            for (auto& slot:slots) if (slot==target+1) slot=0;
            if (equipped==target+1) selected=0;
            update_world_pose(std::size_t(target));
            result=1;
            return;
        }
        if (action == 3) {
            if (!equipped || fixed_chassis(std::size_t(equipped-1)) || owners[equipped-1] != actor+1 ||
                !(is_workpiece(equipped-1) || (c_.release.contains(equipped-1) && !c_.bench_parent.contains(equipped-1))))
                return;
            if (workbench) {
                result = -3;
                return;
            }
            workbench = equipped;
            owners[equipped-1] = 0;
            slots[selected-1] = 0;
            selected = 0;
            result = 1;
            return;
        }
        if ((action != 1 && action != 4 && action != 5 && action != 6) ||
            static_cast<std::size_t>(target) >= items) return;
        const auto kind = field(Field::tool);
        const bool live = static_cast<std::size_t>(target) >= c_.output_items.size();
        const bool output = live || c_.output_items[target];
        const auto hotbar_slot = [&](bool make_room) {
            auto slot = std::find(slots.begin(),slots.end(),0);
            if (slot != slots.end() || !make_room) return slot;
            const auto spare = std::find_if(slots.rbegin(),slots.rend(),[&](std::int64_t item) {
                return item != equipped && !kind[item-1];
            });
            return spare == slots.rend() ? slots.end()-1 : spare.base()-1;
        };
        if (action == 5) {
            if (owners[target] != actor+1) return;
            auto slot = std::find(slots.begin(),slots.end(),target+1);
            if (slot == slots.end()) slot = hotbar_slot(true);
            *slot = target+1;
            selected = slot-slots.begin()+1;
            result = 1;
            return;
        }
        if (action == 6) {
            if (!live || owners[target] != actor+1 || equipped != target+1) return;
            owners[target] = 0;
            slots[selected-1] = 0;
            selected = 0;
            result = 1;
            return;
        }
        if (action == 4) {
            if (!output || !ready(std::size_t(target))) return;
            owners[target] = actor+1;
            *hotbar_slot(true) = target+1;
            update_world_pose(std::size_t(target));
            result = 1;
            return;
        }
        if (!live && c_.fixed_bins[target]) return;
        if (output) {
            if (is_workpiece(target) && workbench == target+1) {
                workbench = 0;
                owners[target] = actor+1;
                *hotbar_slot(true) = target+1;
                result = 1;
            }
            return;
        }
        const auto parent = c_.bench_parent.find(target);
        const bool needs_driver = field(Field::requires_tool)[target];
        if (fixed_chassis(std::size_t(target))) return;
        const auto fixed = fixed_cover(std::size_t(target));
        if (!fixed && parent != c_.bench_parent.end() && workbench != std::int64_t(parent->second)+1) return;
        if (fixed && std::size_t(target) != *fixed) {
            const auto& wrench = c_.fixed_service.at(*fixed);
            if (equipped <= 0 || std::size_t(equipped) > items || owners[equipped-1] != actor+1 ||
                keys[equipped-1] != wrench || c_.unit_codes[equipped-1].empty() ||
                !field(Field::output_released)[equipped-1]) {
                result = -1;
                return;
            }
            if (!installed[*fixed]) {
                result = -4;
                return;
            }
        }
        const auto service_mount = [&](const auto& fits) {
            auto& mounted = installed[target];
            if (mounted) {
                owners[mounted-1] = actor+1;
                *hotbar_slot(true) = std::exchange(mounted,0);
                result = 1;
            } else if (equipped && owners[equipped-1] == actor+1 && fits(std::size_t(equipped-1))) {
                mounted = equipped;
                owners[equipped-1] = 0;
                slots[selected-1] = 0;
                selected = 0;
                result = 2;
            } else result = -8;
        };
        if (const auto socket = c_.override_sockets.find(target); socket != c_.override_sockets.end()) {
            service_mount([&](std::size_t item) {
                const auto card = c_.override_cards.find(item);
                return card != c_.override_cards.end() && card->second == socket->second;
            });
            return;
        }
        if (const auto cover = c_.covers.find(target); cover != c_.covers.end()) {
            const auto& screws = c_.release.at(target);
            if (installed[target] && std::any_of(screws.begin(),screws.end(),[&](auto screw) { return !owners[screw]; })) {
                result = -2;
                return;
            }
            service_mount([&](std::size_t item) {
                if (item==cover->first) return true;
                if (!cover->second || profile_of(item)!=*cover->second) return false;
                const auto expected=c_.mount_revisions.find(cover->first);
                return keys.at(item)==(expected==c_.mount_revisions.end()?keys.at(*cover->second):expected->second);
            });
            return;
        }
        if (const auto knob = c_.knobs.find(target); knob != c_.knobs.end()) {
            const auto& mount = knob->second;
            if (!installed[mount.board] || (mount.plate >= 0 && !installed[mount.plate]) ||
                (mount.requires_revised_plate &&
                 installed[mount.plate] != std::int64_t(c_.mounts.at(std::size_t(mount.plate)).variant_plate)+1)) {
                result = -12;
                return;
            }
            service_mount([&](std::size_t item) {
                return item == static_cast<std::size_t>(target) || keys.at(item) == mount.revision;
            });
            return;
        }
        if (const auto cover = c_.panel_cover.find(target); cover != c_.panel_cover.end()) {
            if (cover->second!=static_cast<std::size_t>(target) && installed[cover->second]) {
                result = -7;
                return;
            }
            if (installed[target] && std::any_of(c_.knobs.begin(),c_.knobs.end(),[&](const auto& knob) {
                    const auto& [seat,mount] = knob;
                    return mount.board == static_cast<std::size_t>(target) && installed[seat] &&
                           installed[seat] != std::int64_t(seat)+1;
                })) {
                result = -13;
                return;
            }
            const auto option = c_.mounts.find(target);
            if (option != c_.mounts.end()) {
                const auto& mount = option->second;
                if (std::any_of(mount.boards.begin(),mount.boards.end(),[&](auto board) { return installed[board]; })) {
                    result = -10;
                    return;
                }
                if (mount.plate && !installed[*mount.plate]) {
                    result = -9;
                    return;
                }
            }
            service_mount([&](std::size_t item) {
                if (option == c_.mounts.end()) return keys.at(item) == keys.at(target);
                const auto& mount = option->second;
                if (!mount.plate)
                    return item == static_cast<std::size_t>(target) || (item == mount.variant_plate &&
                        keys.at(item) == mount_revision(option->first));
                const auto& revision = installed[*mount.plate] == std::int64_t(mount.variant_plate)+1
                    ? mount_revision(option->first) : keys.at(target);
                return keys.at(item) == revision;
            });
            return;
        }
        if (owners[target]) {
            if (owners[target] != actor+1) return;
            if (const auto harness = c_.harness_plates.find(target); harness != c_.harness_plates.end() &&
                std::any_of(harness->second.begin(),harness->second.end(),[&](auto plate) { return !installed[plate]; })) {
                result = -11;
                return;
            }
            const bool is_chassis = parent == c_.bench_parent.end() && c_.release.contains(target);
            const auto mount = c_.rack_mounts.find(target);
            if (parent == c_.bench_parent.end() && !is_chassis && mount == c_.rack_mounts.end()) return;
            if (mount != c_.rack_mounts.end() &&
                std::any_of(mount->second.begin(),mount->second.end(),[&](std::size_t chassis) {
                    return owners[chassis] || workbench == std::int64_t(chassis)+1;
                })) {
                result = -6;
                return;
            }
            if (!fixed && needs_driver && (!equipped || kind[equipped-1]!=1)) {
                result = -1;
                return;
            }
            if (const auto cover = c_.cover_of_fastener.find(target);
                cover != c_.cover_of_fastener.end() && !installed[cover->second]) {
                result = -4;
                return;
            }
            if (!needs_driver && mount == c_.rack_mounts.end() && equipped != target+1) return;
            owners[target] = 0;
            if (const auto slot = std::find(slots.begin(),slots.end(),target+1); slot != slots.end())
                *slot = 0;
            if (equipped == target+1) selected = 0;
            result = 2;
            return;
        }
        if (workbench == target+1 && std::any_of(c_.bench_parent.begin(),c_.bench_parent.end(),[&](const auto& part) {
                if (std::int64_t(part.second) != target || c_.panel_cover.contains(part.first) ||
                    c_.knobs.contains(part.first)) return false;
                return c_.covers.contains(part.first) ? !installed[part.first] : owners[part.first] != 0;
            })) {
            result = -5;
            return;
        }
        auto slot = hotbar_slot(false);
        if (const auto unit = c_.release.find(target); unit != c_.release.end()) {
            if (workbench != target+1 && std::any_of(unit->second.begin(),unit->second.end(),
                                                    [&](std::size_t part) { return !owners[part]; })) {
                result = -2;
                return;
            }
            // Keep the machine selectable even when its loose hardware filled the hotbar.
            // The displaced item stays in the same player's inventory.
            if (slot == slots.end()) slot = hotbar_slot(true);
        }
        if (!fixed && needs_driver && (!equipped || kind[equipped-1]!=1)) {
            result = -1;
            return;
        }
        owners[target] = actor + 1;
        if (workbench == target+1) workbench = 0;
        // The hotbar is a view of inventory. Items remain carried after its ten slots fill.
        if (slot != slots.end()) *slot = target + 1;
        result = 1;
    }

    InventoryConfig c_;
    std::array<std::vector<std::int64_t>,std::size_t(Field::count)> fields_;
    std::deque<InventoryPickupRay> unclaimed_;
    std::deque<ActorUseRay> actor_unclaimed_;
    std::optional<std::uint8_t> key_sent_;
    std::vector<std::int64_t> hands_sent_;   // by actor, the item its hand was last said to have; -1 none yet
    std::int64_t watched_{};
    std::optional<HotbarSlots> slots_sent_;
    std::map<std::size_t,std::uint32_t> stock_quantities_;
    std::vector<std::int64_t> belongings_sent_;
    std::optional<InventoryPickupRay> placement_aim_;
    std::vector<std::int64_t> catalogue_packet_;
    nodus::exec::Child approval_child_;
    std::optional<InventoryOrder> approval_;
    std::optional<InventoryPickupRay> approval_aim_;
    std::chrono::steady_clock::time_point approval_due_{};
    std::string approval_bytes_;
    std::map<std::size_t,WalkEdit> world_poses_;
    std::uint64_t save_map_{};
    bool state_dirty_{true}, poses_dirty_{true}, sockets_dirty_{true}, belongings_dirty_{true};
};
} // namespace

ITool* make_inventory() { return new Inventory(); }
} // namespace studio::machines

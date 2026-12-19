// The Living Map inventory. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "inventory.h"

#include "row_settings.h"
#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cstring>
#include <span>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace studio::machines {
namespace {
using Field = InventoryField;

// The config's saved form: counts, then plain values (magic 'INVT', version 1). Every count is bounded on reading.
constexpr std::uint64_t max_entries = 1u << 20;
using U64 = std::uint64_t;
void put(house::Writer& w, std::size_t v) { w(U64(v)); }
void put(house::Writer& w, const std::vector<std::size_t>& v) { w(U64(v.size())); for (const auto e : v) put(w,e); }
void put(house::Writer& w, const std::vector<bool>& v) { w(U64(v.size())); for (const bool e : v) w(std::uint8_t(e ? 1 : 0)); }
void put(house::Writer& w, const std::string& s) { w(s); }
void put(house::Writer& w, const std::vector<std::string>& v) { w(U64(v.size())); for (const auto& e : v) w(e); }
void put(house::Writer& w, const std::optional<std::size_t>& v);
void put(house::Writer& w, const InventoryKnob& k) {
    w(U64(k.board))(std::int32_t(k.plate))(std::uint8_t(k.requires_revised_plate ? 1 : 0))(k.revision);
}
void put(house::Writer& w, const InventoryMount& m) {
    put(w,m.boards);
    put(w,m.plate);
    put(w,m.variant_plate);
}
void put(house::Writer& w, const std::optional<std::size_t>& v) { w(std::uint8_t(v ? 1 : 0))(U64(v.value_or(0))); }
template <class V> void put(house::Writer& w, const std::map<std::size_t,V>& m) {
    w(U64(m.size()));
    for (const auto& [k,v] : m) { put(w,k); put(w,v); }
}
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
    // Settings: the table's shape and every config map (magic 'INVT', version 1).
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("INVT"), 1)) return false;
        put(w,c_.width); put(w,c_.actors);
        put(w,c_.release); put(w,c_.rack_mounts); put(w,c_.harness_plates);
        put(w,c_.bench_parent); put(w,c_.cover_of_fastener); put(w,c_.panel_cover);
        put(w,c_.revisions);
        put(w,c_.output_items); put(w,c_.workpieces); put(w,c_.fixed_bins); put(w,c_.portable);
        put(w,c_.mounts); put(w,c_.mount_revisions); put(w,c_.knobs); put(w,c_.covers);
        put(w,c_.override_sockets); put(w,c_.override_cards);
        return w.ok;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        InventoryConfig c;
        if (!house::open_settings(r,house::magic("INVT"),1) || !get(r,c.width) || !get(r,c.actors) ||
            !get(r,c.release) || !get(r,c.rack_mounts) || !get(r,c.harness_plates) ||
            !get(r,c.bench_parent) || !get(r,c.cover_of_fastener) || !get(r,c.panel_cover) ||
            !get(r,c.revisions) || !get(r,c.output_items) || !get(r,c.workpieces) || !get(r,c.fixed_bins) ||
            !get(r,c.portable) || !get(r,c.mounts) || !get(r,c.mount_revisions) || !get(r,c.knobs) ||
            !get(r,c.covers) || !get(r,c.override_sockets) || !get(r,c.override_cards))
            return false;
        if (c.width > max_entries || c.actors > max_entries || c.actors*c.width > max_entries) return false;
        c_ = std::move(c);
        reset();
        return true;
    }
    const char* name_cstr() const noexcept override { return "Living Map inventory"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 5; }
    ToolRowPort row_port(int32_t pin) const override {
        switch (pin) {
        case 0: return {ToolPortKind::Argument,0.f,.2f,"inventory_order",sizeof(InventoryOrder)};
        case 1: return {ToolPortKind::Return,1.f,.2f,"inventory_receipt",sizeof(InventoryReceipt)};
        case 2: return {ToolPortKind::Argument,0.f,.5f,"edits",sizeof(InventoryEdit)};
        case 3: return {ToolPortKind::Argument,0.f,.8f,"load",sizeof(std::uint64_t)};
        default: return {ToolPortKind::Return,1.f,.8f,"state",sizeof(std::uint64_t)};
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
        InventoryOrder order{};
        while (ports.can_publish(ports.host,1,1) && ports.consume(ports.host,0,&order,sizeof(order),&size)) {
            if (size != sizeof(order)) { context.succeeded = false; return; }
            std::int64_t result = 0;
            resolve(result,order.actor,order.action,order.target);
            const InventoryReceipt receipt{order.ticket,result};
            ports.publish(ports.host,1,&receipt,sizeof(receipt));
            dirty_ = true;
        }
        if (dirty_ && ports.can_publish(ports.host,4,1)) send(ports);
    }
private:
    void reset() {
        const auto items = c_.revisions.size();
        for (int f = 0; f < int(Field::count); ++f) fields_[f].assign(size_of(Field(f),items),0);
        dirty_ = true;
    }
    std::size_t size_of(Field f, std::size_t items) const {
        switch (f) {
        case Field::selected: return c_.actors;
        case Field::slots: return c_.actors*c_.width;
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
        dirty_ = true;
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
            c_.revisions.push_back(text);
            for (int f = 0; f < int(Field::count); ++f)
                if (Field(f) != Field::selected && Field(f) != Field::slots && Field(f) != Field::workbench)
                    fields_[f].push_back(0);
            field(Field::output_released).back() = 1;
            break;
        case InventoryEdit::revision:
            if (edit.index >= 0 && std::size_t(edit.index) < items()) c_.revisions[std::size_t(edit.index)] = text;
            break;
        case InventoryEdit::mount_revision:
            if (const auto found = c_.mount_revisions.find(std::size_t(edit.index)); found != c_.mount_revisions.end())
                found->second = text;
            break;
        }
        dirty_ = true;
    }
    void send(const ToolRowPortAccess& ports) {
        std::vector<std::int64_t> v{std::int64_t(items()),std::int64_t(c_.actors),std::int64_t(c_.width)};
        for (const auto& values : fields_) v.insert(v.end(),values.begin(),values.end());
        const std::uint64_t shape = v.size();
        const auto signal = nodus_tensor_create(NODUS_DTYPE_I64,1,&shape);
        const auto bytes = std::int64_t(v.size()*sizeof(std::int64_t));
        if (!signal || nodus_tensor_write(signal,0,v.data(),bytes) != bytes ||
            !ports.publish(ports.host,4,&signal,sizeof(signal))) {
            if (signal) nodus_tensor_destroy(signal);
            return;
        }
        dirty_ = false;
    }
    const std::string& mount_revision(std::size_t seat) const { return c_.mount_revisions.at(seat); }
    // The inventory's rules, as the house has always kept them.
    void resolve(std::int64_t& result, std::int64_t actor, std::int64_t action, std::int64_t target) {
        if (actor < 0 || static_cast<std::size_t>(actor) >= c_.actors || target < 0) return;
        auto& selected = field(Field::selected)[std::size_t(actor)];
        auto slots = field(Field::slots).subspan(std::size_t(actor)*c_.width,c_.width);
        if (action == 2) {
            if (static_cast<std::size_t>(target) >= c_.width) return;
            selected = target + 1;
            result = 1;
            return;
        }
        const auto items = this->items();
        const auto is_workpiece = [&](std::size_t index) { return index < c_.workpieces.size() && c_.workpieces[index]; };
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
            return;
        }
        if (action == 7) {
            if (static_cast<std::size_t>(target)>=c_.portable.size() || !c_.portable[target] ||
                owners[target]!=actor+1 || installed[target] || workbench==target+1) return;
            owners[target]=0;
            for (auto& slot:slots) if (slot==target+1) slot=0;
            if (equipped==target+1) selected=0;
            result=1;
            return;
        }
        if (action == 3) {
            if (!equipped || owners[equipped-1] != actor+1 ||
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
            if (!output || !field(Field::output_released)[target] ||
                owners[target] || workbench == target+1 ||
                std::find(installed.begin(),installed.end(),target+1) != installed.end()) return;
            owners[target] = actor+1;
            *hotbar_slot(true) = target+1;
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
        if (parent != c_.bench_parent.end() && workbench != std::int64_t(parent->second)+1) return;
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
            service_mount([&](std::size_t item) { return item == cover->first || item == cover->second; });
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
            if (needs_driver && (!equipped || kind[equipped-1]!=1)) {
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
        if (needs_driver && (!equipped || kind[equipped-1]!=1)) {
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
    bool dirty_{true};
};
} // namespace

ITool* make_inventory() { return new Inventory(); }
} // namespace studio::machines

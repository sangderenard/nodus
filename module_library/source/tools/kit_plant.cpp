// kit_plant: keeps this instance's kits with one other instance (kit_records.h). Ports: "orders" out and "results" in,
// cabled to the link that reaches that instance's row worker (row_worker.cpp); "pack" out and "parts" in, cabled to the
// packer row on the Free table beside it (kit_pack.cpp), which reads the sources of a kit carried whole one at a time.
// Such a kit is planted with only the list of what it needs (`wants`); each part that comes back joins the kit, and the
// other side is asked to build it at once, so packing here and building there go on together and nothing waits for the
// whole. Its table is laid there when the last part is built.
//
// A kit is a group of tables compiled as one row. For each one the row sees to it that the other side holds what the
// settings say: it asks whether the row is built there, sends its source if not, then has its table laid, and goes on
// asking now and then, so a worker that came back empty is given its kits again. A kit marked lifted is stopped there.
// Where each kit really stands is written out with the settings (serialize); nothing here changes this canvas: moving
// the group's cables onto the kit's roots is the canvas's own doing (nodus_headless_hand_kit). A kit of this instance
// (`local`) needs no asking: its table was laid in the group's canvas as it was kept, so it stands as laid, or lifted.
#include "kit_records.h"

#include <chrono>
#include <cstdio>
#include <map>

namespace nodus::work {

class KitPlantTool final : public ITool {
    using Clock = std::chrono::steady_clock;
    enum Kind : uint8_t { kAskBuilt, kSendSource, kLay, kLift, kDuty };
public:
    const char* id_cstr() const noexcept override { return "nodus.kit.plant"; }
    const char* name_cstr() const noexcept override { return "Kit planter"; }
    ToolCaps caps() const override { return ToolCaps::None; }
    void initialize(const ToolInitContext& ctx) override {
        if (ctx.serialized_path && ctx.serialized_path[0]) { FileInputArchive in(ctx.serialized_path); if (in.ok()) deserialize(in); }
    }
    void shutdown() override { waits_.clear(); }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out, true); }
    bool deserialize(InputArchive& in) override {
        KitPlantSettings s;
        if (!s.deserialize(in)) return false;
        // What this row has heard itself stays; a kit it did not have starts as planned, whatever the bytes say.
        for (auto& k : s.kits) {
            k.stage = kKitPlanned; k.said.clear();
            for (const auto& had : settings_.kits)
                if (had.key == k.key) { k.stage = had.stage; k.said = had.said; }
            for (const auto& had : settings_.kits) if (had.key == k.key) k.built = had.built;
            k.duty_held = 0; k.duty_said.clear();      // what the other side has answered about its duty is heard here only
            for (const auto& had : settings_.kits) if (had.key == k.key) { k.duty_held = had.duty_held; k.duty_said = had.duty_said; }
            if (k.local) k.stage = k.lifted ? kKitLifted : kKitLaid;      // laid in the group's canvas before it was kept
            if (!k.lifted && (k.stage == kKitLifted || k.stage == kKitRefused)) { k.stage = kKitPlanned; k.said.clear(); }
        }
        settings_ = std::move(s);
        return true;
    }
    int32_t port_count() const override { return 0; }
    ToolPortSpec port_spec(int32_t) const override { return {}; }
    int32_t row_port_count() const override { return 4; }
    ToolRowPort row_port(int32_t i) const override {
        if (i == 0) return {ToolPortKind::Return, 1.f, .3f, "orders", 8};
        if (i == 1) return {ToolPortKind::Argument, 0.f, .3f, "results", 8};
        if (i == 2) return {ToolPortKind::Return, 1.f, .7f, "pack", 8};
        if (i == 3) return {ToolPortKind::Argument, 0.f, .7f, "parts", 8};
        return {};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        const auto* ports = ctx.row_ports;
        if (!ports || !ports->consume || !ports->publish) return;
        for (uint64_t h = 0;;) {
            size_t n = 0;
            if (!ports->consume(ports->host, 1, &h, sizeof(h), &n) || n != sizeof(h)) break;
            if (!h) continue;
            answered(link::tensor_of(h));
            nodus_tensor_destroy(h);
        }
        for (uint64_t h = 0;;) {
            size_t n = 0;
            if (!ports->consume(ports->host, 3, &h, sizeof(h), &n) || n != sizeof(h)) break;
            if (!h) continue;
            packed(link::tensor_of(h));
            nodus_tensor_destroy(h);
        }
        const auto now = Clock::now();
        // What a carried kit still needs is asked of the packer one at a time, so the parts come in the kit's own order.
        for (auto& k : settings_.kits) {
            if (k.wants.empty() || k.lifted || k.stage == kKitRefused) continue;
            auto& w = waits_[k.key];
            if (w.packing && now < w.pack_until) continue;
            PackOrder order;
            order.kit = k.key; order.index = uint32_t(k.packed()); order.repo = k.repo; order.version = k.wants.front().version; order.row = k.wants.front().row;
            const uint64_t h = link::handle_of(bytes_tensor(order.encode()));
            if (!h || !ports->publish(ports->host, 2, &h, sizeof(h))) { if (h) nodus_tensor_destroy(h); continue; }
            w.packing = true; w.pack_until = now + std::chrono::minutes(5);
        }
        for (auto& k : settings_.kits) {
            if (k.local) continue;      // nothing is sent: its table is in the group's own canvas
            auto& w = waits_[k.key];
            const size_t parts = k.packed();      // a kit carried whole has a source for each row library it needs
            if (!parts) continue;                 // none packed yet
            if (w.part >= parts) { if (!k.wants.empty() && !k.lifted) continue; w.part = 0; }      // the next one is being packed
            // An order whose answer has not come is not asked again before its time: a build may take minutes.
            if (w.id && now < w.until) continue;
            // A change of duty (docs/TWIN_DUTY.md) does not wait for the next look at how the kit stands.
            const bool duty = k.stage == kKitLaid && k.carried && k.dutied && !k.lifted && k.duty_held != k.duty_asked && now >= w.duty_next;
            if (now < w.next && !duty) continue;
            WorkItem item;
            Kind kind = kAskBuilt;
            bool whole = false;
            const auto name = [](uint64_t of) {
                uint8_t key[8];
                link::put_le(key, of, 8);
                TensorBytes named; named.dtype = NODUS_DTYPE_U64; named.shape = {1}; named.bytes.assign(key, key + 8);
                return named;
            };
            // One the other side has said it cannot build is not asked of it again; the kit goes on without it.
            while (!k.lifted && k.stage < kKitBuilt && w.part < parts && k.plan.is_absent(k.part_key(w.part))) ++w.part;
            if (w.part >= parts) { if (k.wants.empty() && !k.lifted && k.stage < kKitBuilt) { w.part = 0; k.stage = kKitBuilt; } continue; }
            const TensorBytes named = name(k.key), part = name(k.part_key(w.part));
            if (k.lifted) {
                if (!k.wipe && (k.stage == kKitLifted || k.stage == kKitPlanned)) continue;
                kind = kLift; item.definition = kLiftKit; item.inputs = {named};
                if (k.wipe) item.inputs.push_back(name(1));      // cleared: taken out of the other canvas
            } else if (k.stage == kKitRefused) continue;
            else if (k.stage >= kKitBuilt && !k.wants.empty()) { k.stage = kKitAsked; continue; }      // it has grown since
            else if (duty) { kind = kDuty; item.definition = kDutyKit; item.inputs = {named, bytes_tensor(k.duty.encode())}; w.asked = k.duty_asked; w.duty_next = now + std::chrono::seconds(15); }
            else if (k.stage >= kKitBuilt) {
                // It is asked first only whether it stands there (it may, from before this planter was loaded), and again
                // now and then once it is laid: the whole plan goes only when it does not, to be laid from.
                const bool standing = k.stage == kKitLaid || !w.checked;
                kind = kLay; item.definition = kLayKit; item.inputs = {named, bytes_tensor(standing ? k.plan.head().encode() : k.plan.encode())};
                if (standing) item.inputs.push_back(name(1));
                whole = !standing;
            }
            else if (k.stage == kKitSent && !w.id) { kind = kSendSource; item.definition = kBuildRow; item.inputs = {part, bytes_tensor(k.part(w.part))}; }
            else { kind = kAskBuilt; item.definition = kBuildRow; item.inputs = {part}; }
            item.id = next_ += 2;
            const uint64_t h = link::handle_of(bytes_tensor(link::encode_work(item)));
            if (!h || !ports->publish(ports->host, 0, &h, sizeof(h))) { if (h) nodus_tensor_destroy(h); continue; }
            w.id = item.id; w.kind = kind; w.standing = kind == kLay && !whole;
            w.until = now + (kind == kSendSource || whole ? std::chrono::minutes(20) : std::chrono::seconds(30));
            w.next = now + std::chrono::seconds(k.stage == kKitLaid ? 15 : 2);
            if (k.stage == kKitPlanned) k.stage = kKitAsked;
        }
    }

private:
    struct Wait { uint64_t id = 0; Kind kind = kAskBuilt; Clock::time_point until{}, next{}, pack_until{}, duty_next{}; size_t part = 0; uint32_t asked = 0; bool packing = false, standing = false, checked = false; };
    // A part from the packer: the next source of the kit it names, or why there is none.
    void packed(const TensorBytes& t) {
        PackPart part;
        if (t.dtype != NODUS_DTYPE_U8 || !part.decode(t.bytes)) return;
        for (auto& k : settings_.kits) {
            if (k.key != part.kit) continue;
            waits_[k.key].packing = false;
            if (k.wants.empty() || part.index != k.packed()) return;      // the answer to an order that was asked twice
            RowParcel parcel;
            if (part.parcel.empty() || !parcel.decode(part.parcel)) {
                k.stage = kKitRefused; k.said = k.wants.front().row + ": " + (part.why.empty() ? std::string("its source could not be packed") : part.why);
                std::fprintf(stderr, "[kit planter] kit %s: %s\n", kit_name(k.key).c_str(), k.said.c_str());
                return;
            }
            k.plan.needs.push_back(parcel.key());
            if (k.parcel.empty()) k.parcel = std::move(part.parcel); else k.more.push_back(std::move(part.parcel));
            k.made.resize(k.plan.needs.size() - 1);
            k.made.push_back(k.wants.front().row);
            k.wants.erase(k.wants.begin());
            return;
        }
    }
    void answered(const TensorBytes& t) {
        WorkOutputs out;
        if (t.dtype != NODUS_DTYPE_U8 || !link::decode_outputs(t.bytes, out) || !out.id) return;
        for (auto& k : settings_.kits) {
            auto& w = waits_[k.key];
            if (w.id != out.id) continue;
            w.id = 0;
            const std::string says(out.row_output.bytes.begin(), out.row_output.bytes.end());
            const auto refuse = [&](const char* what) {
                k.stage = kKitRefused; k.said = says.empty() ? what : says.substr(0, 2000);
                std::fprintf(stderr, "[kit planter] kit %s: %s\n", kit_name(k.key).c_str(), k.said.c_str());
            };
            if (w.kind == kLift) {
                if (out.status == kRowDone) {
                    k.stage = kKitLifted;
                    if (k.wipe) { k.wipe = false; k.said = says.empty() ? "cleared there" : says.substr(0, 400); std::fprintf(stderr, "[kit planter] kit %s: %s\n", kit_name(k.key).c_str(), k.said.c_str()); }
                }
            }
            else if (w.kind == kDuty) {      // the other side's word on its duty; refused, it is asked again in a while
                k.duty_said = says.substr(0, 400);
                if (out.status == kRowDone) k.duty_held = w.asked;
                else std::fprintf(stderr, "[kit planter] kit %s: its duty was not taken there: %s\n", kit_name(k.key).c_str(), k.duty_said.c_str());
            }
            else if (k.lifted) {}
            else if (w.kind == kAskBuilt || w.kind == kSendSource) {
                // Built there: the next source is asked after, and with the last one the kit is built.
                const auto next_part = [&] {
                    ++w.part; w.next = {};
                    k.built = 0;
                    for (size_t i = 0; i < w.part && i < k.packed(); ++i) if (!k.plan.is_absent(k.part_key(i))) ++k.built;
                    if (w.part >= k.packed() && k.wants.empty()) { w.part = 0; k.stage = kKitBuilt; } else k.stage = kKitAsked;
                };
                if (out.status == kRowDone) next_part();
                else if (w.kind == kSendSource && out.status == kRowNotBuilt && k.carried && w.part < k.made.size() && !k.made[w.part].empty()) {
                    // Capacity: the other side cannot build this row. The kit is laid without it, and its tables there stand stopped.
                    k.plan.absent.push_back({k.part_key(w.part), k.made[w.part]});
                    std::fprintf(stderr, "[kit planter] kit %s goes without row %s: %s\n", kit_name(k.key).c_str(), k.made[w.part].c_str(), says.substr(0, 400).c_str());
                    next_part();
                }
                else if (w.kind == kAskBuilt && out.status == kRowMissing) { k.stage = kKitSent; w.next = {}; }
                else refuse(w.kind == kAskBuilt ? "the worker takes no rows" : "it was not built there");
            } else if (out.status == kRowDone) {
                k.stage = kKitLaid; k.said = says; w.checked = false;
                if (!w.standing) k.duty_held = 0;      // laid from nothing, it runs whole there: its duty is said again
            }
            else if (out.status == kRowMissing && w.standing && k.stage != kKitLaid) { w.checked = true; w.next = {}; }      // it does not stand there: the whole plan goes next
            else if (out.status == kRowMissing) { k.stage = kKitAsked; w.part = 0; w.next = {}; k.plan.absent.clear(); w.checked = false; }      // a worker that came back empty is asked for every row again
            else refuse("its table was not laid there");
            return;
        }
    }

    KitPlantSettings settings_;
    std::map<uint64_t, Wait> waits_;
    uint64_t next_ = (uint64_t(Clock::now().time_since_epoch().count()) << 8) | 1;
};

}  // namespace nodus::work

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new nodus::work::KitPlantTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }

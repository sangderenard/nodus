// kit_plant: keeps this instance's kits with one other instance (kit_records.h). Ports: "orders" out and "results" in,
// cabled to the link that reaches that instance's row worker (row_worker.cpp).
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
    enum Kind : uint8_t { kAskBuilt, kSendSource, kLay, kLift };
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
            if (k.local) k.stage = k.lifted ? kKitLifted : kKitLaid;      // laid in the group's canvas before it was kept
            if (!k.lifted && (k.stage == kKitLifted || k.stage == kKitRefused)) { k.stage = kKitPlanned; k.said.clear(); }
        }
        settings_ = std::move(s);
        return true;
    }
    int32_t port_count() const override { return 0; }
    ToolPortSpec port_spec(int32_t) const override { return {}; }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t i) const override {
        if (i == 0) return {ToolPortKind::Return, 1.f, .5f, "orders", 8};
        if (i == 1) return {ToolPortKind::Argument, 0.f, .5f, "results", 8};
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
        const auto now = Clock::now();
        for (auto& k : settings_.kits) {
            if (k.local) continue;      // nothing is sent: its table is in the group's own canvas
            auto& w = waits_[k.key];
            const auto parts = kit_parts(k);      // a kit carried whole has a source for each row library it needs
            if (parts.empty()) continue;
            if (w.part >= parts.size()) w.part = 0;
            // An order whose answer has not come is not asked again before its time: a build may take minutes.
            if (w.id && now < w.until) continue;
            if (now < w.next) continue;
            WorkItem item;
            Kind kind = kAskBuilt;
            const auto name = [](uint64_t of) {
                uint8_t key[8];
                link::put_le(key, of, 8);
                TensorBytes named; named.dtype = NODUS_DTYPE_U64; named.shape = {1}; named.bytes.assign(key, key + 8);
                return named;
            };
            const TensorBytes named = name(k.key), part = name(parts[w.part].first);
            if (k.lifted) {
                if (k.stage == kKitLifted || k.stage == kKitPlanned) continue;
                kind = kLift; item.definition = kLiftKit; item.inputs = {named};
            } else if (k.stage == kKitRefused) continue;
            else if (k.stage >= kKitBuilt) { kind = kLay; item.definition = kLayKit; item.inputs = {named, bytes_tensor(k.plan.encode())}; }
            else if (k.stage == kKitSent && !w.id) { kind = kSendSource; item.definition = kBuildRow; item.inputs = {part, bytes_tensor(*parts[w.part].second)}; }
            else { kind = kAskBuilt; item.definition = kBuildRow; item.inputs = {part}; }
            item.id = next_ += 2;
            const uint64_t h = link::handle_of(bytes_tensor(link::encode_work(item)));
            if (!h || !ports->publish(ports->host, 0, &h, sizeof(h))) { if (h) nodus_tensor_destroy(h); continue; }
            w.id = item.id; w.kind = kind;
            w.until = now + (kind == kSendSource ? std::chrono::minutes(20) : std::chrono::seconds(30));
            w.next = now + std::chrono::seconds(k.stage == kKitLaid ? 15 : 2);
            if (k.stage == kKitPlanned) k.stage = kKitAsked;
        }
    }

private:
    struct Wait { uint64_t id = 0; Kind kind = kAskBuilt; Clock::time_point until{}, next{}; size_t part = 0; };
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
            if (w.kind == kLift) { if (out.status == kRowDone) k.stage = kKitLifted; }
            else if (k.lifted) {}
            else if (w.kind == kAskBuilt || w.kind == kSendSource) {
                // Built there: the next source is asked after, and with the last one the kit is built.
                if (out.status == kRowDone) { w.next = {}; if (++w.part >= kit_parts(k).size()) { w.part = 0; k.stage = kKitBuilt; } else k.stage = kKitAsked; }
                else if (w.kind == kAskBuilt && out.status == kRowMissing) { k.stage = kKitSent; w.next = {}; }
                else refuse(w.kind == kAskBuilt ? "the worker takes no rows" : "it was not built there");
            } else if (out.status == kRowDone) { k.stage = kKitLaid; k.said = says; }
            else if (out.status == kRowMissing) { k.stage = kKitAsked; w.part = 0; w.next = {}; }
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

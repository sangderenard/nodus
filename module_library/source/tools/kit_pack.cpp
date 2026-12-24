// kit_pack: packs the sources a kit carried whole takes with it (kit_records.h), one row library for each order.
// Ports: "orders" in, from the kit's planter (kit_plant.cpp), and "parts" out, back to it.
//
// Owner, 2026-12-24: "do not make the kit a blocking process put it on a free table". A canvas tree uses hundreds of row
// libraries, and reading each one's source out of its history takes Git a moment; done by the canvas itself, the whole
// tree stood for most of a minute while a house was packed. So the canvas only writes down what the kit needs, and this
// row, on a Free table of its own beside the planter, reads them one after another while everything else runs. Each
// part goes back to the planter as it is made, so how far the packing has got is the planter's to say at any moment.
#include "kit_records.h"

#include <cstdio>

namespace nodus::work {

class KitPackTool final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "nodus.kit.pack"; }
    const char* name_cstr() const noexcept override { return "Kit packer"; }
    ToolCaps caps() const override { return ToolCaps::None; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override { if (held_) nodus_tensor_destroy(held_); held_ = 0; }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive&) const override { return true; }
    bool deserialize(InputArchive&) override { return true; }
    int32_t port_count() const override { return 0; }
    ToolPortSpec port_spec(int32_t) const override { return {}; }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t i) const override {
        if (i == 0) return {ToolPortKind::Argument, 0.f, .5f, "orders", 8};
        if (i == 1) return {ToolPortKind::Return, 1.f, .5f, "parts", 8};
        return {};
    }
    // One order a run: the table is Free, so its next run follows at once while orders wait, and nothing else waits on it.
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        const auto* ports = ctx.row_ports;
        if (!ports || !ports->consume || !ports->publish) return;
        if (held_) {      // a part its cable had no room for
            if (!ports->publish(ports->host, 1, &held_, sizeof(held_))) return;
            held_ = 0;
        }
        uint64_t h = 0;
        size_t n = 0;
        if (!ports->consume(ports->host, 0, &h, sizeof(h), &n) || n != sizeof(h) || !h) return;
        const auto given = link::tensor_of(h);
        nodus_tensor_destroy(h);
        PackOrder order;
        if (given.dtype != NODUS_DTYPE_U8 || !order.decode(given.bytes)) return;      // no order: nobody waits
        PackPart part;
        part.kit = order.kit; part.index = order.index;
        const auto parcel = parcel_of_version(order.repo, order.version, part.why);
        if (parcel.ok()) part.parcel = parcel.encode();
        else if (part.why.empty()) part.why = "its source could not be read";
        if (!parcel.ok()) std::fprintf(stderr, "[kit packer] %s: %s\n", order.row.c_str(), part.why.c_str());
        held_ = link::handle_of(bytes_tensor(part.encode()));
        if (held_ && ports->publish(ports->host, 1, &held_, sizeof(held_))) held_ = 0;
    }

private:
    uint64_t held_ = 0;
};

}  // namespace nodus::work

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new nodus::work::KitPackTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }

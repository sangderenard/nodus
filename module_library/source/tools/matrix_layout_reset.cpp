#include "house/row_settings.h"

#include <cstdint>
#include <optional>

namespace {

class MatrixLayoutReset final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "matrix_layout_reset"; }
    const char* name_cstr() const noexcept override { return "Matrix layout reset"; }
    ToolCaps caps() const override { return ToolCaps::None; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 2; }

    ToolRowPort row_port(int32_t port) const override {
        if (port == 0) return {ToolPortKind::Argument, 0.f, .5f, "layout revision", sizeof(std::uint64_t)};
        if (port == 1) return {ToolPortKind::Return, 1.f, .5f, "reset", sizeof(std::uint64_t)};
        return {};
    }

    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        const auto* ports = ctx.row_ports;
        if (!ports || !ports->consume || !ports->publish) return;

        if (!pending_) {
            std::uint64_t revision = 0;
            std::size_t size = 0;
            if (!ports->consume(ports->host, 0, &revision, sizeof(revision), &size)) return;
            if (size != sizeof(revision)) {
                ctx.succeeded = false;
                return;
            }
            if (published_ == revision) return;
            pending_ = revision;
        }

        // Hold the revision when its reset cable is full. The next revision
        // stays in the input FIFO until this one has been sent.
        if (ports->can_publish && !ports->can_publish(ports->host, 1, 1)) return;
        if (ports->publish(ports->host, 1, &*pending_, sizeof(std::uint64_t))) {
            published_ = pending_;
            pending_.reset();
        }
    }

private:
    std::optional<std::uint64_t> published_;
    std::optional<std::uint64_t> pending_;
};

}  // namespace

HOUSE_ROW_PLUGIN(new MatrixLayoutReset())

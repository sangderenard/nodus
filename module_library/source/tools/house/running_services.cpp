// running_services: which other instances are running, as this instance's own graph knows them: every one that is linked to it, and
// those such a one passes on (graph_peer.h). It is asked on the canvas's hook port, one instance a request, and changes nothing.
//
// Its answer is a tensor of 24 rows of six numbers, whose bytes are a name each, the rest of it zero: the names in their order, once each.
// It goes out after every round, whether or not it has changed, so that whoever hears nothing for a while knows that too.
#include "canvas_hook.h"
#include "canvas_timing_snapshot.h"
#include "graph_peer.h"
#include "row_settings.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "tool_registry.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <set>
#include <string>
#include <vector>

namespace nodus::house {

class RunningServices final : public ITool {
    using Clock = std::chrono::steady_clock;
public:
    static constexpr std::size_t most = 24, letters = 48;
    ~RunningServices() override {
        if (request_) nodus_tensor_destroy(request_);
        if (names_) nodus_tensor_destroy(names_);
    }
    const char* id_cstr() const noexcept override { return "running_services"; }
    const char* name_cstr() const noexcept override { return "Running services"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    std::int32_t row_port_count() const override { return 3; }
    ToolRowPort row_port(std::int32_t i) const override {
        if (i == 0) return {ToolPortKind::Argument, 0.f, .5f, "answers", 8};
        if (i == 1) return {ToolPortKind::Return, 1.f, .3f, "requests", 8};
        if (i == 2) return {ToolPortKind::Return, 1.f, .7f, "services", 8};
        return {};
    }

    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& port = *context.row_ports;
        std::uint64_t handle{};
        for (std::size_t n{}; port.consume(port.host, 0, &handle, sizeof(handle), &n);) {
            if (n != sizeof(handle) || !handle) continue;
            hear(handle);
            nodus_tensor_destroy(handle);
        }
        if (names_ && port.publish(port.host, 2, &names_, sizeof(names_))) names_ = 0;
        const auto now = Clock::now();
        if (waits_ && now - sent_ > std::chrono::seconds(5)) { waits_ = false; next_ = 0; found_.clear(); }     // lost
        // A round starts once a second at the most; within it the next instance is asked for as soon as the last is heard.
        if (!request_ && !waits_ && (next_ || now - began_ > std::chrono::seconds(1))) {
            if (!next_) began_ = now;
            tag_ += 2;
            const auto bytes = canvas_hook::request(canvas_hook::Op::PeerGraph, tag_, -1, next_, -2, -1, "", nullptr, 0);
            const std::uint64_t shape[1]{bytes.size()};
            request_ = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
            if (request_) nodus_tensor_write(request_, 0, bytes.data(), bytes.size());
        }
        if (request_ && port.publish(port.host, 1, &request_, sizeof(request_))) { request_ = 0; waits_ = true; sent_ = now; }
    }

private:
    void hear(std::uint64_t handle) {
        NodusTensorDesc d{};
        if (nodus_tensor_describe(handle, &d) != NODUS_OK || d.dtype != NODUS_DTYPE_U8 || d.rank != 1) return;
        std::vector<std::uint8_t> bytes(std::size_t(d.shape[0]));
        if (nodus_tensor_read(handle, 0, bytes.data(), bytes.size()) != std::int64_t(bytes.size())) return;
        canvas_hook::Result result;
        if (bytes.size() < sizeof(result)) return;
        std::memcpy(&result, bytes.data(), sizeof(result));
        if (result.tag != tag_ || !waits_) return;
        waits_ = false;
        graph_peer::Peer peer;
        if (bytes.size() > sizeof(result) && graph_peer::decode_peer(bytes.data(), bytes.size(), peer) && !peer.name.empty() && peer.name.size() < letters)
            found_.insert(peer.name);
        if (result.status == 1 && ++next_ < result.value) return;
        next_ = 0;
        if (result.status == 1) tell();
        found_.clear();
    }
    void tell() {
        std::array<char, most * letters> text{};
        std::size_t k = 0;
        for (const auto& name : found_)
            if (k < most) std::memcpy(text.data() + letters * k++, name.data(), name.size());
        if (names_) nodus_tensor_destroy(names_);
        const std::uint64_t shape[2]{most, letters / sizeof(double)};
        names_ = nodus_tensor_create(NODUS_DTYPE_F64, 2, shape);
        if (names_) nodus_tensor_write(names_, 0, text.data(), text.size());
    }

    std::set<std::string> found_;
    std::uint64_t request_{}, names_{};
    std::uint64_t tag_{0x5e41};
    std::int32_t next_{};
    bool waits_{};
    Clock::time_point began_{}, sent_{};
};

ITool* make_running_services() { return new RunningServices(); }
}  // namespace nodus::house

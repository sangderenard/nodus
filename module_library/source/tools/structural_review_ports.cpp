// The Blueprint rigid-body expansion contacts and the Machine Sim card table.
// Incomplete requests and undelivered replies stay on the saved table.
#include "common/tensors/abstraction/tensor_abi.h"
#include "tool_api.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string_view>

namespace {

template<class T>
T* field(const ToolTableObject& table, const char* name, std::uint64_t lanes, std::string_view type,
         std::uint64_t* actual = nullptr) {
    std::uint64_t count{};
    const char* storage{};
    auto* value = table.field(table.host, name, &count, &storage);
    if (actual) *actual = count;
    return value && count && (!lanes || count == lanes) && storage && storage == type ? static_cast<T*>(value) : nullptr;
}

template<class T>
bool send(const ToolRowPortAccess& ports, int pin, NodusTensorDType dtype, const T* values, std::uint64_t lanes) {
    if (ports.can_publish && !ports.can_publish(ports.host, pin, 1)) return false;
    const auto token = nodus_tensor_create(dtype, 1, &lanes);
    if (!token) return false;
    const auto bytes = lanes * sizeof(T);
    if (nodus_tensor_write(token, 0, values, bytes) == std::int64_t(bytes) &&
        ports.publish(ports.host, pin, &token, sizeof(token))) return true;
    nodus_tensor_destroy(token);
    return false;
}

template<class T>
std::int64_t take(const ToolRowPortAccess& ports, int pin, int dtype, T* out, std::uint64_t lanes) {
    std::uint64_t token{};
    std::size_t used{};
    if (!ports.consume(ports.host, pin, &token, sizeof(token), &used)) return 0;
    if (used != sizeof(token) || !token) return -1;
    NodusTensorDesc tensor{};
    const auto bytes = lanes * sizeof(T);
    const bool read = nodus_tensor_describe(token, &tensor) == NODUS_OK && tensor.rank == 1 &&
        tensor.dtype == dtype && tensor.shape[0] == lanes &&
        nodus_tensor_read(token, 0, out, bytes) == std::int64_t(bytes);
    nodus_tensor_destroy(token);
    return read ? 1 : -1;
}

class StructuralReviewPorts final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "nodus.studio.structural_review_ports"; }
    const char* name_cstr() const noexcept override { return "Blueprint structural review ports"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override {
        return out.write(&phase_, sizeof(phase_));
    }
    bool deserialize(InputArchive& in) override {
        std::uint8_t phase{};
        if (!in.read(&phase, sizeof(phase)) || phase > 2) return false;
        phase_ = phase;
        return true;
    }
    int32_t row_port_count() const override { return 10; }
    ToolRowPort row_port(int32_t pin) const override {
        switch (pin) {
        case 0: return {ToolPortKind::Argument, 0.f, .25f, "member_key", 8};
        case 1: return {ToolPortKind::Argument, 0.f, .70f, "load", 8};
        case 2: return {ToolPortKind::Return, 1.f, .50f, "reaction", 8};
        case 3: return {ToolPortKind::Return, 1.f, .75f, "settled_pose", 8};
        case 4: return {ToolPortKind::Return, 1.f, .25f, "member request", 8};
        case 5: return {ToolPortKind::Return, 1.f, .45f, "load request", 8};
        case 6: return {ToolPortKind::Argument, 0.f, .50f, "review reaction", 8};
        case 7: return {ToolPortKind::Argument, 0.f, .75f, "review pose", 8};
        case 8: return {ToolPortKind::Return, 1.f, .90f, "review status", 8};
        case 9: return {ToolPortKind::Argument, 0.f, .90f, "settling status", 8};
        default: return {};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.object || !context.row_ports) return;
        const auto& table = *context.object;
        const auto& ports = *context.row_ports;
        if (phase_ == 2) {
            context.succeeded = review(table, ports);
            return;
        }
        auto* request = field<std::int64_t>(table, "request_id", 1, "int64");
        auto* result = field<std::int64_t>(table, "completed_id", 1, "int64");
        auto* status = field<std::int64_t>(table, "status", 1, "int64");
        auto* sent = field<std::int64_t>(table, "published_id", 1, "int64");
        auto* have_key = field<std::int64_t>(table, "received_key", 1, "int64");
        auto* have_load = field<std::int64_t>(table, "received_load", 1, "int64");
        auto* key = field<std::int64_t>(table, "member_key", 2, "int64");
        auto* load = field<double>(table, "load", 7, "float64");
        auto* reaction = field<double>(table, "reaction", 7, "float64");
        if (!request || !result || !status || !sent || !have_key || !have_load || !key || !load || !reaction) {
            context.succeeded = false;
            return;
        }

        if (phase_ == 1) {
            if (*result <= *sent) return;
            const bool send_status = ports.connected && ports.connected(ports.host, 8);
            if (*status == 0) {
                auto* reaction_sent = field<std::int64_t>(table, "published_reaction_id", 1, "int64");
                // Status can stall after the reaction, so validate retry state before even sending the pose.
                if (send_status && !reaction_sent) { context.succeeded = false; return; }
                if (ports.connected && ports.connected(ports.host, 3)) {
                    std::uint64_t lanes{};
                    const auto* pose = field<double>(table, "settled_displacement", 0, "float64", &lanes);
                    auto* pose_sent = field<std::int64_t>(table, "published_pose_id", 1, "int64");
                    if (!pose || !pose_sent) { context.succeeded = false; return; }
                    if (*pose_sent < *result) {
                        if (!send(ports, 3, NODUS_DTYPE_F64, pose, lanes)) return;
                        *pose_sent = *result;
                    }
                }
                if (!reaction_sent) {
                    if (!send(ports, 2, NODUS_DTYPE_F64, reaction, 7)) return;
                } else if (*reaction_sent < *result) {
                    if (!send(ports, 2, NODUS_DTYPE_F64, reaction, 7)) return;
                    *reaction_sent = *result;
                }
            }
            if (send_status && !send(ports, 8, NODUS_DTYPE_I64, status, 1)) return;
            *sent = *result;
            return;
        }
        if (*request != *result || *result != *sent || *request == std::numeric_limits<std::int64_t>::max()) return;
        if (!*have_key) *have_key = take(ports, 0, NODUS_DTYPE_I64, key, 2);
        if (!*have_load) *have_load = take(ports, 1, NODUS_DTYPE_F64, load, 7);
        if (*have_key && *have_load) {
            ++*request;
            if (*have_key < 0 || *have_load < 0) {
                *result = *request;
                *status = -1;
            }
            *have_key = *have_load = 0;
        }
    }

private:
    static bool review(const ToolTableObject& table, const ToolRowPortAccess& ports) {
        const auto* key = field<std::int64_t>(table, "member_key", 2, "int64");
        const auto* load = field<double>(table, "load", 7, "float64");
        const auto* request = field<std::int64_t>(table, "request_id", 1, "int64");
        auto* active = field<std::int64_t>(table, "active_id", 1, "int64");
        auto* completed = field<std::int64_t>(table, "completed_id", 1, "int64");
        auto* status = field<std::int64_t>(table, "status", 1, "int64");
        auto* pending_status = field<std::int64_t>(table, "pending_status", 1, "int64");
        auto* have_status = field<std::int64_t>(table, "received_status", 1, "int64");
        auto* active_key = field<std::int64_t>(table, "active_member_key", 2, "int64");
        auto* active_load = field<double>(table, "active_load", 7, "float64");
        auto* key_sent = field<std::int64_t>(table, "sent_key", 1, "int64");
        auto* load_sent = field<std::int64_t>(table, "sent_load", 1, "int64");
        auto* have_reaction = field<std::int64_t>(table, "received_reaction", 1, "int64");
        auto* have_pose = field<std::int64_t>(table, "received_pose", 1, "int64");
        auto* reaction = field<double>(table, "reaction", 7, "float64");
        std::uint64_t lanes{};
        auto* pose = field<double>(table, "settled_displacement", 0, "float64", &lanes);
        if (!key || !load || !request || !active || !completed || !status || !pending_status || !have_status || !active_key || !active_load
            || !key_sent || !load_sent || !have_reaction || !have_pose || !reaction || !pose) return false;
        if (!*active) {
            if (*request <= *completed) return true;
            *active = *request;
            std::copy_n(key, 2, active_key);
            std::copy_n(load, 7, active_load);
            *key_sent = *load_sent = *have_status = *have_reaction = *have_pose = 0;
        }
        if (!*key_sent) *key_sent = send(ports, 4, NODUS_DTYPE_I64, active_key, 2);
        if (!*load_sent) *load_sent = send(ports, 5, NODUS_DTYPE_F64, active_load, 7);
        if (!*have_status) *have_status = take(ports, 9, NODUS_DTYPE_I64, pending_status, 1);
        if (!*have_status) return true;
        if (*have_status > 0 && *pending_status == 0) {
            if (!*have_reaction) *have_reaction = take(ports, 6, NODUS_DTYPE_F64, reaction, 7);
            if (!*have_pose) *have_pose = take(ports, 7, NODUS_DTYPE_F64, pose, lanes);
            if (!*have_reaction || !*have_pose) return true;
            if (*have_reaction < 0 || *have_pose < 0) *pending_status = -1;
        }
        *status = *have_status < 0 ? -1 : *pending_status;
        *completed = *active;
        *active = 0;
        return true;
    }
    std::uint8_t phase_{};
};

} // namespace

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new StructuralReviewPorts(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* tool) { delete tool; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }

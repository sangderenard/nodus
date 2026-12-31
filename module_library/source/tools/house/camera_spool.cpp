// A camera's own spool (camera_spool.h). Machine code: compiled with STUDIO_MACHINE_ROW.
#include "camera_spool.h"

#include "common/tensors/abstraction/tensor_abi.h"
#include "tool_api.h"

#include <array>
#include <cmath>
#include <deque>
#include <optional>
#include <vector>

namespace studio::machines {
namespace {

class CameraSpool final : public ITool {
public:
    CameraSpool() { settle(); }
    ~CameraSpool() override { drop(); }
    const char* id_cstr() const noexcept override { return "camera_spool"; }
    const char* name_cstr() const noexcept override { return "Camera spool"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override { drop(); }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        if (!s_.deserialize(in)) return false;
        drop();
        settle();
        return true;
    }
    int32_t row_port_count() const override { return 2 * n() + 3; }
    ToolRowPort row_port(int32_t pin) const override {
        static const char* orders[]{"order_0", "order_1", "order_2", "order_3", "order_4", "order_5", "order_6", "order_7"};
        static const char* taken[]{"taken_0", "taken_1", "taken_2", "taken_3", "taken_4", "taken_5", "taken_6", "taken_7"};
        const float at = .1f + .8f * float(pin) / float(row_port_count() - 1);
        if (pin < n()) return {ToolPortKind::Argument, 0.f, at, orders[pin], 8};
        if (pin == n()) return {ToolPortKind::Return, 1.f, at, "shutter", 8};
        if (pin == n() + 1) return {ToolPortKind::Argument, 0.f, at, "photo", sizeof(PhotoTaken)};
        if (pin < 2 * n() + 2) return {ToolPortKind::Return, 1.f, at, taken[pin - n() - 2], sizeof(PhotoTaken)};
        return {ToolPortKind::Return, 1.f, at, "state", sizeof(CameraSpoolState)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        for (int k = 0; k < n(); ++k)
            while (std::int64_t(lanes_[k].waiting.size()) < s_.capacity) {
                std::uint64_t order{};
                if (!ports.consume(ports.host, k, &order, sizeof(order), &used)) break;
                if (used == sizeof(order) && order) accept(k, order);
            }
        for (PhotoTaken photo{}; ports.consume(ports.host, n() + 1, &photo, sizeof(photo), &used);)
            if (used == sizeof(photo)) receive(photo);
        for (int k = 0; k < n(); ++k) {
            auto& back = lanes_[k].back;
            const int pin = n() + 2 + k;
            while (!back.empty() && ports.can_publish(ports.host, pin, 1) &&
                   ports.publish(ports.host, pin, &back.front(), sizeof(PhotoTaken))) back.pop_front();
        }
        fire(ports);
        CameraSpoolState now{0, exposing_ ? 1 : 0, taken_, failed_};
        for (const auto& lane : lanes_) now.waiting += std::int64_t(lane.waiting.size());
        const int state = 2 * n() + 2;
        if (now != sent_ && ports.can_publish(ports.host, state, 1) && ports.publish(ports.host, state, &now, sizeof(now)))
            sent_ = now;
    }

private:
    struct Order { std::uint64_t ticket{}, tensor{}; };
    struct Lane { std::deque<Order> waiting; std::deque<PhotoTaken> back; };
    struct Exposing { int lane{}; std::uint64_t ticket{}, serial{}; };

    int n() const { return int(s_.requesters); }
    void settle() {
        lanes_.assign(std::size_t(n()), {});
        exposing_.reset();
        sent_.reset();
        next_ = 0;
        taken_ = failed_ = 0;
    }
    void drop() {
        for (auto& lane : lanes_) {
            for (const auto& order : lane.waiting) nodus_tensor_destroy(order.tensor);
            for (const auto& photo : lane.back) if (photo.image) nodus_tensor_destroy(photo.image);
            lane = {};
        }
    }
    // An order that names no ticket cannot be answered; it is refused here.
    void accept(int lane, std::uint64_t tensor) {
        NodusTensorDesc d{};
        std::array<double, 2> header{};
        if (nodus_tensor_describe(tensor, &d) == NODUS_OK && d.dtype == NODUS_DTYPE_F64 && d.rank == 1 && d.shape[0] >= photo_head &&
            nodus_tensor_read(tensor, 0, header.data(), sizeof(header)) == std::int64_t(sizeof(header)) &&
            header[0] == photo_order_mark && header[1] >= 0. && header[1] <= 9e15 && header[1] == std::floor(header[1]))
            lanes_[lane].waiting.push_back({std::uint64_t(header[1]), tensor});
        else
            nodus_tensor_destroy(tensor);
    }
    void receive(const PhotoTaken& photo) {
        if (!exposing_ || photo.ticket != exposing_->serial) {
            if (photo.image) nodus_tensor_destroy(photo.image);
            return;
        }
        ++(photo.image ? taken_ : failed_);
        lanes_[exposing_->lane].back.push_back({exposing_->ticket, photo.image});
        exposing_.reset();
    }
    void fire(const ToolRowPortAccess& ports) {
        if (exposing_ || !ports.can_publish(ports.host, n(), 1)) return;
        for (int i = 0; i < n(); ++i) {
            const int k = (next_ + i) % n();
            auto& waiting = lanes_[k].waiting;
            if (waiting.empty()) continue;
            const auto order = waiting.front();
            const double serial = double(serial_ + 1);
            if (nodus_tensor_write(order.tensor, sizeof(double), &serial, sizeof(serial)) != std::int64_t(sizeof(serial)) ||
                !ports.publish(ports.host, n(), &order.tensor, sizeof(order.tensor))) return;
            waiting.pop_front();
            exposing_ = Exposing{k, order.ticket, ++serial_};
            next_ = (k + 1) % n();
            return;
        }
    }

    CameraSpoolSettings s_;
    std::vector<Lane> lanes_;
    std::optional<Exposing> exposing_;          // the order the shutter has
    std::optional<CameraSpoolState> sent_;
    std::uint64_t serial_{};
    std::int64_t taken_{}, failed_{};
    int next_{};
};

}  // namespace

ITool* make_camera_spool() { return new CameraSpool(); }

}  // namespace studio::machines

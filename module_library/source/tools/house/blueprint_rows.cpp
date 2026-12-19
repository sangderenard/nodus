// The Blueprint's fiber and DVI-D rows. Machine code: compiled with STUDIO_MACHINE_ROW.
#include "blueprint_rows.h"
#include "row_settings.h"

#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <string>
#include <string_view>

namespace studio::machines {
namespace {
struct Rowless : ITool {
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
};
std::uint64_t bytes_tensor(const std::uint8_t* data, std::size_t size) {
    const std::uint64_t shape[]{size};
    auto id = nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
    if (id && nodus_tensor_write(id,0,data,size) != std::int64_t(size)) { nodus_tensor_destroy(id); id = 0; }
    return id;
}
bool send(const ToolRowPortAccess& ports, int pin, std::uint64_t& id) {
    if (id && ports.publish(ports.host,pin,&id,sizeof(id))) { id = 0; return true; }
    return false;
}

class Publisher final : public Rowless {
public:
    Publisher() { status_.revision = 1; }
    ~Publisher() override { if (pending_) nodus_tensor_destroy(pending_); }
    const char* id_cstr() const noexcept override { return "blueprint_publish"; }
    const char* name_cstr() const noexcept override { return "Blueprint LC transmitter"; }
    // Settings: the number of reference cards (magic 'HBPB', version 1).
    bool serialize(OutputArchive& out) const override {
        return BlueprintPublishSettings{cards_}.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::int64_t cards{};
        if (!house::open_settings(r, house::magic("HBPB"), 1) || !r(cards).ok || cards < 0 || cards > 1'000'000) return false;
        cards_ = cards;
        return true;
    }
    int32_t row_port_count() const override { return 7; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 6) return {ToolPortKind::Return,1.f,.9f,"status for the display",sizeof(BlueprintStatus)};
        if (pin == 3) return {ToolPortKind::Argument,0.f,.2f,"manifest",8};
        if (pin == 4) return {ToolPortKind::Argument,0.f,.4f,"mesh",8};
        if (pin == 5) return {ToolPortKind::Argument,0.f,.6f,"slide",8};
        if (pin == 1) return {ToolPortKind::Argument,0.f,.8f,"presses",sizeof(std::int64_t)};
        if (pin == 2) return {ToolPortKind::Return,1.f,.8f,"status",sizeof(BlueprintStatus)};
        return {ToolPortKind::Return,1.f,.5f,"fiber",8};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& fiber = *context.row_ports;
        std::size_t got{};
        for (std::int64_t command{}; fiber.consume(fiber.host,1,&command,sizeof(command),&got);) {
            if (got != sizeof(command)) continue;
            if (command == 1 || command == 2) status_.channel = command-1;
            if ((command == 3 || command == 4) && cards_)
                status_.reference = (status_.reference + (command == 4 ? 1 : cards_-1)) % cards_;
            if (command == 5) ++status_.revision;
            if (command == 6) status_.wall = !status_.wall;
        }
        // The map's assets arrive as u8 tensors from file rows; the newest of each is kept, and a new one resends the map.
        const auto take = [&](int pin, std::vector<std::uint8_t>& into) {
            for (std::uint64_t id{}; fiber.consume(fiber.host,pin,&id,sizeof(id),&got);) {
                NodusTensorDesc desc{};
                if (got != sizeof(id) || !id) continue;
                if (nodus_tensor_describe(id,&desc) == NODUS_OK && desc.dtype == NODUS_DTYPE_U8 && desc.rank == 1 &&
                    desc.shape[0] <= 256ull*1024*1024) {
                    std::vector<std::uint8_t> bytes(desc.shape[0]);
                    if (bytes.empty() || nodus_tensor_read(id,0,bytes.data(),bytes.size()) == std::int64_t(bytes.size())) {
                        into = std::move(bytes);
                        published_ = 0;
                        if (pending_) { nodus_tensor_destroy(pending_); pending_ = 0; }
                    }
                }
                nodus_tensor_destroy(id);
            }
        };
        take(3,manifest_);
        take(4,mesh_);
        take(5,slide_);
        if (!(status_ == sent_) && fiber.can_publish(fiber.host,2,1) &&
            fiber.publish(fiber.host,2,&status_,sizeof(status_))) sent_ = status_;
        // A second copy of the status for the Blueprint's display row (a pin has one wire).
        if (!(status_ == display_sent_) && fiber.can_publish(fiber.host,6,1) &&
            fiber.publish(fiber.host,6,&status_,sizeof(status_))) display_sent_ = status_;
        // Send for as long as the fiber takes packets; a refused packet waits for the next run.
        while (!manifest_.empty() && fiber.can_publish(fiber.host,0,1)) {
            if (!pending_) {
                if (published_ != status_.revision) {
                    const auto header = "nodus.blueprint.map.v1\n" + std::to_string(status_.revision) + " ";
                    std::vector<std::uint8_t> bytes{'M'};
                    bytes.insert(bytes.end(),header.begin(),header.end());
                    bytes.insert(bytes.end(),manifest_.begin(),manifest_.end());
                    pending_ = bytes_tensor(bytes.data(),bytes.size());
                    published_ = status_.revision;
                    mesh_at_ = slide_at_ = 0;
                } else if (!block(mesh_,mesh_at_,'G') && !block(slide_,slide_at_,'S')) return;
                if (!pending_) { context.succeeded = false; return; }
            }
            if (!send(fiber,0,pending_)) return;
        }
    }
private:
    bool block(const std::vector<std::uint8_t>& source, std::size_t& at, std::uint8_t kind) {
        if (at >= source.size()) return false;
        const auto n = std::min(blueprint_block_bytes,source.size()-at);
        std::vector<std::uint8_t> bytes(1+n);
        bytes[0] = kind;
        std::copy_n(source.begin()+std::ptrdiff_t(at),n,bytes.begin()+1);
        pending_ = bytes_tensor(bytes.data(),bytes.size());
        at += n;
        return true;
    }
    std::vector<std::uint8_t> manifest_, mesh_, slide_;
    std::int64_t cards_{}, published_{};
    BlueprintStatus status_{}, sent_{-1}, display_sent_{-1};
    std::size_t mesh_at_{}, slide_at_{};
    std::uint64_t pending_{};
};

class Receiver final : public Rowless {
public:
    ~Receiver() override { if (pending_) nodus_tensor_destroy(pending_); }
    const char* id_cstr() const noexcept override { return "blueprint_receive"; }
    // No settings (magic 'HBPR', version 1): the row is its ports.
    bool serialize(OutputArchive& out) const override { house::Writer w{out}; return house::open_settings(w,house::magic("HBPR"),1); }
    bool deserialize(InputArchive& in) override { house::Reader r{in}; return house::open_settings(r,house::magic("HBPR"),1); }
    const char* name_cstr() const noexcept override { return "Walk / Collide LC receiver"; }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t pin) const override {
        return {pin ? ToolPortKind::Return : ToolPortKind::Argument,float(pin),.5f,pin ? "delivery" : "fiber",8};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports || stopped_) return;
        const auto& fiber = *context.row_ports;
        for (;;) {
            if (pending_ && !send(fiber,1,pending_)) return;
            if (!fiber.can_publish(fiber.host,1,1)) return;
            std::size_t n{};
            std::uint64_t id{};
            if (!fiber.consume(fiber.host,0,&id,sizeof(id),&n)) return;
            NodusTensorDesc desc{};
            std::uint8_t kind{};
            if (n != sizeof(id) || nodus_tensor_describe(id,&desc) != NODUS_OK || desc.dtype != NODUS_DTYPE_U8 ||
                desc.rank != 1 || desc.shape[0] < 2 || desc.shape[0] > 1+blueprint_block_bytes ||
                nodus_tensor_read(id,0,&kind,1) != 1 || (kind != 'M' && kind != 'G' && kind != 'S')) {
                if (n == sizeof(id) && id) nodus_tensor_destroy(id);
                constexpr std::string_view reason = "EInvalid Blueprint fiber packet";
                pending_ = bytes_tensor(reinterpret_cast<const std::uint8_t*>(reason.data()),reason.size());
                stopped_ = true;
                send(fiber,1,pending_);
                return;
            }
            pending_ = id;
        }
    }
private:
    std::uint64_t pending_{};
    bool stopped_{};
};

class VideoOut final : public Rowless {
public:
    ~VideoOut() override { if (pending_) nodus_tensor_destroy(pending_); }
    const char* id_cstr() const noexcept override { return "blueprint_video_tx"; }
    // No settings (magic 'HBVO', version 1): the row is its ports.
    bool serialize(OutputArchive& out) const override { house::Writer w{out}; return house::open_settings(w,house::magic("HBVO"),1); }
    bool deserialize(InputArchive& in) override { house::Reader r{in}; return house::open_settings(r,house::magic("HBVO"),1); }
    const char* name_cstr() const noexcept override { return "Blueprint DVI-D output"; }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t pin) const override {
        return {pin ? ToolPortKind::Argument : ToolPortKind::Return,float(!pin),.5f,pin ? "frame in" : "frame",8};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& cable = *context.row_ports;
        std::size_t n{};
        for (std::uint64_t id{}; cable.consume(cable.host,1,&id,sizeof(id),&n);)
            if (n == sizeof(id) && id) {
                if (pending_) nodus_tensor_destroy(pending_);
                pending_ = id;
            }
        if (cable.can_publish(cable.host,0,1)) send(cable,0,pending_);
    }
private:
    std::uint64_t pending_{};
};

class VideoIn final : public Rowless {
public:
    ~VideoIn() override { if (pending_) nodus_tensor_destroy(pending_); }
    const char* id_cstr() const noexcept override { return "blueprint_video_rx"; }
    // No settings (magic 'HBVI', version 1): the row is its ports.
    bool serialize(OutputArchive& out) const override { house::Writer w{out}; return house::open_settings(w,house::magic("HBVI"),1); }
    bool deserialize(InputArchive& in) override { house::Reader r{in}; return house::open_settings(r,house::magic("HBVI"),1); }
    const char* name_cstr() const noexcept override { return "Ceiling projector DVI-D input"; }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t pin) const override {
        return {pin ? ToolPortKind::Return : ToolPortKind::Argument,float(pin),.5f,pin ? "picture" : "frame",8};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& cable = *context.row_ports;
        std::size_t n{};
        for (std::uint64_t id{}; cable.consume(cable.host,0,&id,sizeof(id),&n);)
            if (n == sizeof(id) && id) {
                NodusTensorDesc desc{};
                if (nodus_tensor_describe(id,&desc) != NODUS_OK || desc.dtype != NODUS_DTYPE_U8 || desc.rank != 1 ||
                    !desc.shape[0] || desc.shape[0] > 64ull*1024*1024) { nodus_tensor_destroy(id); continue; }
                if (pending_) nodus_tensor_destroy(pending_);
                pending_ = id;
            }
        if (cable.can_publish(cable.host,1,1)) send(cable,1,pending_);
    }
private:
    std::uint64_t pending_{};
};
} // namespace

ITool* make_blueprint_publisher() { return new Publisher; }
ITool* make_blueprint_receiver() { return new Receiver; }
ITool* make_blueprint_video_out() { return new VideoOut; }
ITool* make_blueprint_video_in() { return new VideoIn; }
} // namespace studio::machines

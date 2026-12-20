// The Phong renderer's still spool rows (still_spool.h): rows in Nodus's catalogue (../still_spool.cpp,
// ../still_result.cpp, ../frame_bmp.cpp). They read only their pins and their table's stack.
#include "still_spool.h"
#include "pixel_frame.h"
#include "row_settings.h"

#include "tool_api.h"
#include "value_types.h"
#include "common/tensors/abstraction/abstract_tensor_handle.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <deque>
#include <optional>
#include <vector>

namespace studio::machines {
namespace {

class SpoolRow : public ITool {
public:
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override { return s_.deserialize(in); }
protected:
    int n() const { return int(s_.requesters); }
    StillSpoolSettings s_;
};

class StillSpool final : public SpoolRow {
public:
    const char* id_cstr() const noexcept override { return "still_spool"; }
    const char* name_cstr() const noexcept override { return "Still spool"; }
    int32_t row_port_count() const override { return n()+3; }
    ToolRowPort row_port(int32_t pin) const override {
        static const char* names[]{"spool_0","spool_1","spool_2","spool_3","spool_4","spool_5","spool_6","spool_7"};
        const float at = .1f+.8f*float(pin)/float(row_port_count()-1);
        if (pin < n()) return {ToolPortKind::Argument,0.f,at,names[pin],sizeof(StillOrder)};
        if (pin == n()) return {ToolPortKind::Return,1.f,at,"mixer_order",sizeof(std::int64_t)};
        if (pin == n()+1) return {ToolPortKind::Argument,0.f,at,"mixer_still",8};
        return {ToolPortKind::Return,1.f,at,"pending",sizeof(StillPending)};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        if (!ctx.row_ports || !ctx.stack.raw) return;
        const auto& ports = *ctx.row_ports;
        std::size_t got{};
        // One order at a time, round robin over the requesters, once the mixer has answered the last.
        for (int i = 0; i < n() && !asked_; ++i) {
            const int k = (next_+i)%n();
            StillOrder order{};
            if (!ports.can_publish(ports.host,n(),1) || !ports.consume(ports.host,k,&order,sizeof(order),&got)) continue;
            if (got != sizeof(order)) continue;
            const std::int64_t feed = order.feed;
            if (!ports.publish(ports.host,n(),&feed,sizeof(feed))) continue;
            asked_ = StillPending{k,order.serial,order.feed,0};
            next_ = (k+1)%n();
        }
        // The mixer's answer: the frame onto the stack for the rows after this one, or none.
        std::uint64_t frame{};
        if (asked_ && ports.can_publish(ports.host,n()+2,1) && ports.consume(ports.host,n()+1,&frame,sizeof(frame),&got)) {
            auto pending = *asked_;
            asked_.reset();
            if (got != sizeof(frame) || !pixel_frame_valid(frame) ||
                !raw_stack_push_abstract_tensor(*ctx.stack.raw,{frame})) {
                if (got == sizeof(frame) && frame) nodus_tensor_destroy(frame);
                pending.none = 1;
            }
            ports.publish(ports.host,n()+2,&pending,sizeof(pending));
        }
    }
private:
    std::optional<StillPending> asked_;
    int next_{};
};

class StillResultRow final : public SpoolRow {
public:
    ~StillResultRow() override = default;
    const char* id_cstr() const noexcept override { return "still_result"; }
    const char* name_cstr() const noexcept override { return "Still result"; }
    int32_t row_port_count() const override { return 1+2*n(); }
    ToolRowPort row_port(int32_t pin) const override {
        static const char* results[]{"result_0","result_1","result_2","result_3","result_4","result_5","result_6","result_7"};
        static const char* stills[]{"still_0","still_1","still_2","still_3","still_4","still_5","still_6","still_7"};
        const float at = .1f+.8f*float(pin)/float(row_port_count()-1);
        if (pin == 0) return {ToolPortKind::Argument,0.f,at,"pending",sizeof(StillPending)};
        const int k = (pin-1)/2;
        if ((pin-1)%2 == 0) return {ToolPortKind::Return,1.f,at,results[k],sizeof(StillResult)};
        return {ToolPortKind::Return,1.f,at,stills[k],8};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        if (!ctx.row_ports || !ctx.stack.raw) return;
        const auto& ports = *ctx.row_ports;
        std::size_t got{};
        for (StillPending p{}; ports.consume(ports.host,0,&p,sizeof(p),&got);)
            if (got == sizeof(p) && p.requester >= 0 && p.requester < n()) waiting_.push_back(p);
        while (!waiting_.empty()) {
            const auto p = waiting_.front();
            const int result_pin = 1+2*int(p.requester), still_pin = result_pin+1;
            if (!ports.can_publish(ports.host,result_pin,1) || !ports.can_publish(ports.host,still_pin,1)) return;
            StillResult result{p.serial,p.feed,0};
            std::uint64_t still{};
            if (!p.none) {
                // The still the file write row left: the BMP's bytes, the copy it did not take.
                nodus::tensors::AbstractTensorHandle h{};
                if (!raw_stack_pop_abstract_tensor(*ctx.stack.raw,h)) return;
                still = h.id;
                result.ok = still != 0;
            }
            waiting_.pop_front();
            ports.publish(ports.host,result_pin,&result,sizeof(result));
            if (still && !ports.publish(ports.host,still_pin,&still,sizeof(still))) nodus_tensor_destroy(still);
        }
    }
private:
    std::deque<StillPending> waiting_;
};

class FrameBmp final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "frame_bmp"; }
    const char* name_cstr() const noexcept override { return "Frame to BMP"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        if (!ctx.stack.raw) return;
        auto& stack = *ctx.stack.raw;
        nodus::tensors::AbstractTensorHandle top{};
        if (!raw_stack_peek_abstract_tensor(stack,top) || !pixel_frame_valid(top.id)) return;
        NodusTensorDesc d{};
        nodus_tensor_describe(top.id,&d);
        const auto h = std::uint32_t(d.shape[0]), w = std::uint32_t(d.shape[1]);
        std::vector<std::uint8_t> rgba(d.total_bytes);
        if (nodus_tensor_read(top.id,0,rgba.data(),rgba.size()) != std::int64_t(rgba.size())) { ctx.succeeded = false; return; }
        // A 32-bit BMP: 14-byte file header, 40-byte info header, rows bottom up as BGRA.
        const std::uint32_t pixels = w*h*4, size = 54+pixels;
        std::vector<std::uint8_t> bmp(size);
        const auto put = [&](std::size_t at, std::uint32_t v, int bytes) { for (int i = 0; i < bytes; ++i) bmp[at+i] = std::uint8_t(v >> (8*i)); };
        bmp[0] = 'B'; bmp[1] = 'M';
        put(2,size,4); put(10,54,4); put(14,40,4); put(18,w,4); put(22,h,4); put(26,1,2); put(28,32,2); put(34,pixels,4);
        for (std::uint32_t y = 0; y < h; ++y)
            for (std::uint32_t x = 0; x < w; ++x) {
                const auto* s = &rgba[(std::size_t(y)*w+x)*4];
                auto* o = &bmp[54+(std::size_t(h-1-y)*w+x)*4];
                o[0] = s[2]; o[1] = s[1]; o[2] = s[0]; o[3] = s[3];
            }
        const std::uint64_t shape[]{bmp.size()};
        const auto file = nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
        if (!file || nodus_tensor_write(file,0,bmp.data(),bmp.size()) != std::int64_t(bmp.size())) {
            if (file) nodus_tensor_destroy(file);
            ctx.succeeded = false;
            return;
        }
        raw_stack_pop_abstract_tensor(stack,top);
        if (!raw_stack_push_abstract_tensor(stack,{file})) {
            raw_stack_push_abstract_tensor(stack,top);
            nodus_tensor_destroy(file);
            ctx.succeeded = false;
            return;
        }
        nodus_tensor_destroy(top.id);
    }
};

} // namespace

ITool* make_still_spool() { return new StillSpool(); }
ITool* make_still_result() { return new StillResultRow(); }
ITool* make_frame_bmp() { return new FrameBmp(); }
} // namespace studio::machines

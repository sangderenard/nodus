// The exposure rack's HDR boards. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "hdr_board.h"
#include "row_settings.h"

#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "value_types.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace studio::machines {
namespace {

constexpr int monitor_samples = hdr_monitor_width*hdr_monitor_height*3;
constexpr std::string_view still_success = "NODUS_STUDIO_STILL_COMPLETE";

std::uint8_t encode_display(double linear) {
    const double srgb = linear < .0031308 ? linear*12.92 : 1.055*std::pow(linear,1./2.4)-.055;
    return static_cast<std::uint8_t>(std::lround(255*std::clamp(srgb,0.,1.)));
}
std::uint8_t display_sample(float sample, double scale) {
    const double x = std::max(0., sample*scale);
    return encode_display(std::clamp((x*(2.51*x+.03))/(x*(2.43*x+.59)+.14),0.,1.));
}

struct Fit { int width, height, left, top; };
Fit fit(int source_width, int source_height) {
    const double ratio = std::min(double(hdr_monitor_width)/source_width,double(hdr_monitor_height)/source_height);
    const int w = std::clamp(int(std::lround(source_width*ratio)),1,hdr_monitor_width);
    const int h = std::clamp(int(std::lround(source_height*ratio)),1,hdr_monitor_height);
    return {w,h,(hdr_monitor_width-w)/2,(hdr_monitor_height-h)/2};
}

struct Handle {
    std::uint64_t id{};
    ~Handle() { if (id) nodus_tensor_destroy(id); }
};

class Normalizer final : public ITool {
public:
    Normalizer() = default;
    ~Normalizer() override { for (auto& p : pending_) if (p) nodus_tensor_destroy(p); if (order_) nodus_tensor_destroy(order_); }
    const char* id_cstr() const noexcept override { return "hdr_normalizer"; }
    // No settings (magic 'HHNZ', version 1): the row is its ports.
    bool serialize(OutputArchive& out) const override { house::Writer w{out}; return house::open_settings(w,house::magic("HHNZ"),1); }
    bool deserialize(InputArchive& in) override { house::Reader r{in}; return house::open_settings(r,house::magic("HHNZ"),1); }
    const char* name_cstr() const noexcept override { return "Exposure Normalizer"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 12; }
    ToolRowPort row_port(int32_t i) const override {
        switch (i) {
        case 0: return {ToolPortKind::Argument,0.f,.1f,"linear",8};
        case 1: return {ToolPortKind::Return,1.f,.1f,"accumulator",8};
        case 2: return {ToolPortKind::Return,1.f,.2f,"hdr",8};
        case 3: return {ToolPortKind::Return,1.f,.3f,"still order",8};
        case 4: return {ToolPortKind::Argument,0.f,.2f,"still receipt",8};
        case 5: return {ToolPortKind::Argument,0.f,.3f,"capture",8};
        case 6: return {ToolPortKind::Argument,0.f,.4f,"exposure",sizeof(HdrExposure)};
        case 7: return {ToolPortKind::Argument,0.f,.5f,"controls",sizeof(HdrControl)};
        case 8: return {ToolPortKind::Return,1.f,.5f,"result",sizeof(HdrResult)};
        case 9: return {ToolPortKind::Return,1.f,.6f,"state",sizeof(HdrState)};
        case 10: return {ToolPortKind::Argument,0.f,.6f,"still preview",sizeof(HdrStillPreview)};
        default: return {ToolPortKind::Return,1.f,.7f,"still events",sizeof(HdrStillEvent)};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports || !context.object) return;
        const auto& port = *context.row_ports;
        const auto& table = *context.object;
        const auto scalar = [&](const char* name) -> double& {
            std::uint64_t count{};
            const char* kind{};
            auto* data = table.field(table.host,name,&count,&kind);
            if (!data || count != 1 || !kind || std::string_view(kind) != "float64")
                throw std::runtime_error("Invalid HDR board field " + std::string(name));
            return *static_cast<double*>(data);
        };
        const auto integer = [&](const char* name) -> std::int64_t& {
            std::uint64_t count{};
            const char* kind{};
            auto* data = table.field(table.host,name,&count,&kind);
            if (!data || count != 1 || !kind || std::string_view(kind) != "int64")
                throw std::runtime_error("Invalid HDR board field " + std::string(name));
            return *static_cast<std::int64_t*>(data);
        };
        bool changed = !state_sent_;
        try {
            if (failed_) return;
            std::size_t bytes{};
            for (HdrExposure exposure{}; port.consume(port.host,6,&exposure,sizeof(exposure),&bytes);)
                if (bytes == sizeof(exposure)) { scalar("camera_ev") = exposure.ev; scalar("peak") = exposure.peak; }
            for (HdrControl control{}; port.consume(port.host,7,&control,sizeof(control),&bytes);) {
                if (bytes != sizeof(control)) continue;
                if (control.action == HdrControl::manual)
                    integer("manual") = control.steps ? control.steps > 0 : !integer("manual");
                else if (control.action == HdrControl::trim)
                    scalar("trim_ev") = std::clamp(scalar("trim_ev")+.25*(control.steps ? control.steps : 1),-6.,6.);
                adjust_ = changed = true;
            }
            for (std::uint64_t id{}; port.consume(port.host,0,&id,sizeof(id),&bytes);) {
                Handle input{id};
                if (bytes != sizeof(id) || !id) throw std::runtime_error("Invalid HDR optical frame handle");
                receive_image(input.id,scalar,integer,port);
            }
            changed |= capture_tick(port,scalar,integer);
            if (std::exchange(adjust_,false) && !preview_.empty()) {
                const auto scale = normalization(scalar,integer);
                scalar("scale") = scale;
                publish_preview(1,scale);
            }
            for (int layer = 0; layer < 2; ++layer)
                if (pending_[layer] && port.can_publish(port.host,layer+1,1) &&
                    port.publish(port.host,layer+1,&pending_[layer],sizeof(pending_[layer]))) {
                    pending_[layer] = 0;
                    if (still_normalizing_) shown_[layer] = true;
                }
            if (still_normalizing_ && shown_[0] && shown_[1]) {
                still_normalizing_ = false;
                const HdrStillEvent event{HdrStillEvent::normalized,1,scalar("peak"),scalar("scale")};
                port.publish(port.host,11,&event,sizeof(event));
                normalized_ = true;
            }
        } catch (const std::exception& error) {
            failed_ = true;
            changed = true;
            std::strncpy(message_.data(),error.what(),message_.size()-1);
            context.succeeded = false;
        }
        if (changed && port.can_publish(port.host,9,1)) {
            HdrState state{};
            try { state.trim_ev = scalar("trim_ev"); state.manual = integer("manual"); state.capture = integer("capture"); }
            catch (...) {}
            state.failed = failed_;
            state.message = message_;
            if (port.publish(port.host,9,&state,sizeof(state))) state_sent_ = true;
        }
    }

private:
    template<class Scalar, class Integer>
    double normalization(Scalar& scalar, Integer& integer) const {
        return std::exp2(scalar("camera_ev")+scalar("trim_ev"))/(integer("manual") ? 1. : std::max(1.,scalar("peak")));
    }
    void publish_preview(int layer, double scale) {
        if (pending_[layer]) nodus_tensor_destroy(std::exchange(pending_[layer],0));
        std::vector<std::uint8_t> pixels(monitor_samples);
        std::transform(preview_.begin(),preview_.end(),pixels.begin(),[layer,scale](float sample) {
            return layer ? display_sample(sample,scale) : encode_display(std::clamp(sample,0.f,1.f));
        });
        const std::uint64_t shape[]{hdr_monitor_height,hdr_monitor_width,3};
        pending_[layer] = nodus_tensor_create(NODUS_DTYPE_U8,3,shape);
        if (!pending_[layer] || nodus_tensor_write(pending_[layer],0,pixels.data(),pixels.size()) != pixels.size())
            throw std::runtime_error("Cannot prepare HDR monitor frame");
    }
    template<class Scalar, class Integer>
    void receive_image(std::uint64_t input, Scalar& scalar, Integer& integer, const ToolRowPortAccess& port) {
        NodusTensorDesc desc{};
        if (nodus_tensor_describe(input,&desc) != NODUS_OK || desc.dtype != NODUS_DTYPE_F32 ||
            desc.rank != 3 || desc.shape[2] != 3 || !desc.shape[0] || !desc.shape[1] ||
            desc.shape[0] > 16384 || desc.shape[1] > 16384 || desc.shape[0]*desc.shape[1] > 100'000'000)
            throw std::runtime_error("Invalid scene-linear RGB tensor at HDR input");
        const int height = int(desc.shape[0]), width = int(desc.shape[1]);
        const auto [thumb_width,thumb_height,left,top] = fit(width,height);
        preview_.assign(monitor_samples,0.f);
        std::vector<float> row(std::size_t(width)*3);
        const auto row_bytes = row.size()*sizeof(float);
        const auto read_row = [&](int y) {
            if (nodus_tensor_read(input,std::size_t(y)*row_bytes,row.data(),row_bytes) != row_bytes)
                throw std::runtime_error("Cannot read HDR input scanline");
        };
        auto& peak = scalar("peak");
        if (peak < 0.) {
            peak = 0.;
            for (int y = 0; y < height; ++y) {
                read_row(y);
                peak = std::max(peak,double(*std::max_element(row.begin(),row.end())));
            }
        }
        const double scale = normalization(scalar,integer);
        const HdrResult result{peak,scale};
        port.publish(port.host,8,&result,sizeof(result));
        int preview_y = 0;
        for (int y = 0; y < height; ++y) {
            const auto next_preview_row = [&] { return (2*preview_y+1)*height/(2*thumb_height); };
            if (next_preview_row() != y) continue;
            read_row(y);
            while (preview_y < thumb_height && next_preview_row() == y) {
                for (int x = 0; x < thumb_width; ++x) {
                    const auto source = 3*((2*x+1)*width/(2*thumb_width));
                    const auto target = 3*((top+preview_y)*hdr_monitor_width+left+x);
                    std::copy_n(row.data()+source,3,preview_.data()+target);
                }
                ++preview_y;
            }
        }
        scalar("scale") = scale;
        publish_preview(0,scale);
        publish_preview(1,scale);
        adjust_ = false;
    }
    // The still capture: the order arrives from whoever asked, goes out to the still table, its preview comes back
    // to be normalized and shown on both monitors, and the table's receipt ends it.
    template<class Scalar, class Integer>
    bool capture_tick(const ToolRowPortAccess& port, Scalar& scalar, Integer& integer) {
        bool changed = false;
        std::size_t bytes{};
        Handle token;
        if (port.consume(port.host,4,&token.id,sizeof(token.id),&bytes)) {
            NodusTensorDesc desc{};
            std::array<char,still_success.size()> tail{};
            const bool okay = token.id && nodus_tensor_describe(token.id,&desc) == NODUS_OK &&
                desc.total_bytes >= tail.size() &&
                nodus_tensor_read(token.id,desc.total_bytes-tail.size(),tail.data(),tail.size()) == tail.size() &&
                std::string_view(tail.data(),tail.size()) == still_success;
            const bool delivered = okay && normalized_;
            const HdrStillEvent event{HdrStillEvent::done,delivered};
            port.publish(port.host,11,&event,sizeof(event));
            working_ = false;
            integer("capture") = delivered ? 2 : -1;
            changed = true;
        }
        Handle order;
        if (port.consume(port.host,5,&order.id,sizeof(order.id),&bytes) && order.id && !working_) {
            if (order_) nodus_tensor_destroy(order_);
            order_ = std::exchange(order.id,0);
            working_ = true;
            normalized_ = still_normalizing_ = false;
            shown_ = {};
            integer("capture") = 1;
            changed = true;
        }
        if (order_ && port.can_publish(port.host,3,1) && port.publish(port.host,3,&order_,sizeof(order_))) order_ = 0;
        for (HdrStillPreview preview{}; port.consume(port.host,10,&preview,sizeof(preview),&bytes);) {
            Handle image{preview.image};
            if (bytes != sizeof(preview) || !working_ || normalized_ || still_normalizing_) continue;
            NodusTensorDesc desc{};
            if (!image.id || nodus_tensor_describe(image.id,&desc) != NODUS_OK || desc.dtype != NODUS_DTYPE_F32 ||
                desc.total_bytes != std::size_t(monitor_samples)*sizeof(float))
                throw std::runtime_error("Invalid still preview on the HDR board");
            scalar("camera_ev") = preview.exposure;
            scalar("peak") = preview.peak;
            receive_image(image.id,scalar,integer,port);
            still_normalizing_ = true;
            shown_ = {};
        }
        return changed;
    }

    std::vector<float> preview_;
    std::array<std::uint64_t,2> pending_{};
    std::array<bool,2> shown_{};
    std::uint64_t order_{};
    bool adjust_{}, working_{}, normalized_{}, still_normalizing_{}, failed_{}, state_sent_{};
    std::array<char,200> message_{};
};

class Monitor final : public ITool {
public:
    ~Monitor() override { if (pending_) nodus_tensor_destroy(pending_); }
    const char* id_cstr() const noexcept override { return "hdr_monitor"; }
    // No settings (magic 'HHMN', version 1): the row is its ports.
    bool serialize(OutputArchive& out) const override { house::Writer w{out}; return house::open_settings(w,house::magic("HHMN"),1); }
    bool deserialize(InputArchive& in) override { house::Reader r{in}; return house::open_settings(r,house::magic("HHMN"),1); }
    const char* name_cstr() const noexcept override { return "HDR monitor"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t i) const override {
        return i ? ToolRowPort{ToolPortKind::Return,1.f,.5f,"screen",8} : ToolRowPort{ToolPortKind::Argument,0.f,.5f,"image",8};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& port = *context.row_ports;
        std::size_t bytes{};
        for (std::uint64_t input{}; port.consume(port.host,0,&input,sizeof(input),&bytes);) {
            NodusTensorDesc desc{};
            if (bytes != sizeof(input) || !input || nodus_tensor_describe(input,&desc) != NODUS_OK ||
                desc.dtype != NODUS_DTYPE_U8 || desc.rank != 3 || desc.shape[0] != hdr_monitor_height ||
                desc.shape[1] != hdr_monitor_width || desc.shape[2] != 3) {
                if (input) nodus_tensor_destroy(input);
                context.succeeded = false;
                continue;
            }
            if (pending_) nodus_tensor_destroy(pending_);
            pending_ = input;   // the newest frame is the one the screen shows
        }
        if (pending_ && port.can_publish(port.host,1,1) && port.publish(port.host,1,&pending_,sizeof(pending_))) pending_ = 0;
    }
private:
    std::uint64_t pending_{};
};

class StillContact final : public ITool {
public:
    StillContact() = default;
    ~StillContact() override { if (pending_) nodus_tensor_destroy(pending_); }
    const char* id_cstr() const noexcept override { return "still_contact"; }
    const char* name_cstr() const noexcept override { return "Still contact"; }
    // Settings: which contact it is, 0 order or 1 receipt (magic 'HSTC', version 1).
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HSTC"),1) && w(port_).ok;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        int port{};
        if (!house::open_settings(r,house::magic("HSTC"),1) || !r(port).ok || port < 0 || port > 1) return false;
        shutdown();
        port_ = port;
        return true;
    }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override { if (pending_) nodus_tensor_destroy(std::exchange(pending_,0)); }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t) const override {
        return {port_ ? ToolPortKind::Return : ToolPortKind::Argument,float(port_),.5f,port_ ? "receipt" : "order",8};
    }
    void execute_stack(ToolStackContext& context) override {
        if (!context.row_ports || !context.stack.raw) return;
        const auto& cable = *context.row_ports;
        if (!port_) {
            shutdown();
            std::size_t bytes{};
            if (cable.consume(cable.host,0,&pending_,sizeof(pending_),&bytes))
                context.succeeded = bytes == sizeof(pending_) &&
                    raw_stack_push_abstract_tensor(*context.stack.raw,{pending_});
        } else {
            if (!pending_) {
                nodus::tensors::AbstractTensorHandle handle{};
                if (raw_stack_pop_abstract_tensor(*context.stack.raw,handle)) pending_ = handle.id;
            }
            if (pending_ && cable.can_publish(cable.host,0,1) &&
                cable.publish(cable.host,0,&pending_,sizeof(pending_))) pending_ = 0;
        }
    }
private:
    int port_{};
    std::uint64_t pending_{};
};

} // namespace

ITool* make_hdr_normalizer() { return new Normalizer; }
ITool* make_hdr_monitor() { return new Monitor; }
ITool* make_still_contact() { return new StillContact; }

} // namespace studio::machines

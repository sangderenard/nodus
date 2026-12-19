// The house network's rows. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "rest_rows.h"
#include "row_settings.h"

#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace studio::machines {
namespace {
class SpeakToMeBridgeIo final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "speaktome_bridge_io"; }
    // Settings: the game's address and its route port (magic 'HSBI', version 1).
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HSBI"),1) && w(ip_)(port_).ok;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::int64_t ip{};
        int port{};
        if (!house::open_settings(r,house::magic("HSBI"),1) || !r(ip)(port).ok || port < 0 || port > 65535) return false;
        ip_ = ip;
        port_ = port;
        return true;
    }
    const char* name_cstr() const noexcept override { return "SpeakToMe Bridge I/O"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 4; }
    ToolFlow flow_role() const override { return ToolFlow::If; }
    ToolRowPort row_port(int32_t pin) const override {
        constexpr const char* names[]{"request","response","route_request","route_reply"};
        constexpr uint32_t bytes[]{sizeof(uint64_t),sizeof(uint64_t),sizeof(RestOrder),sizeof(RestOrder)};
        const bool output = pin == 1 || pin == 2;
        return {output ? ToolPortKind::Return : ToolPortKind::Argument,output ? 1.f : 0.f,
                pin < 2 ? .3f : .7f,names[pin],bytes[pin]};
    }
    void execute_stack(ToolStackContext& context) override {
        context.flow_taken = false;
        if (!context.row_ports || !context.object) return;
        const auto& ports = *context.row_ports;
        const auto& object = *context.object;
        const auto field = [&](const char* name,uint64_t length,std::string_view storage) {
            uint64_t count{};
            const char* type{};
            auto* value = object.field(object.host,name,&count,&type);
            if (!value || count != length || !type || type != storage)
                throw std::runtime_error(std::string("Invalid SpeakToMe board field ")+name);
            return value;
        };
        auto& serial = *static_cast<int64_t*>(field("serial",1,"int64"));
        auto& completed = *static_cast<int64_t*>(field("completed",1,"int64"));
        if (serial != completed) {
            context.flow_taken = true;
            return;
        }
        auto* response = static_cast<char*>(field("response",bridge_reply_bytes,"uint8"));
        if (completed != delivered_) {
            if (!ports.can_publish(ports.host,1,1)) return;
            const std::uint64_t shape[]{bridge_reply_bytes};
            auto handle = nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
            if (!handle || nodus_tensor_write(handle,0,response,bridge_reply_bytes) != int64_t(bridge_reply_bytes)) {
                if (handle) nodus_tensor_destroy(handle);
                throw std::runtime_error("Cannot write the SpeakToMe Bridge's response");
            }
            if (!ports.publish(ports.host,1,&handle,sizeof(handle))) {
                nodus_tensor_destroy(handle);
                return;
            }
            delivered_ = completed;
        }
        std::size_t bytes{};
        if (waiting_) {
            RestOrder route{};
            if (!ports.consume(ports.host,3,&route,sizeof(route),&bytes)) return;
            waiting_ = false;
            if (bytes == sizeof(route) && route[0] == serial+1 && route[1] == port_) {
                ++serial;
                context.flow_taken = true;
            }
            else {
                std::fill_n(response,bridge_reply_bytes,'\0');
                constexpr std::string_view error = R"({"error":"SpeakToMe Bridge route unavailable"})";
                std::copy(error.begin(),error.end(),response);
                completed = ++serial;
            }
            return;
        }
        if (!ports.can_publish(ports.host,2,1)) return;
        auto* request = field("request",bridge_request_bytes,"uint8");
        uint64_t handle{};
        if (!ports.consume(ports.host,0,&handle,sizeof(handle),&bytes)) return;
        const auto received = bytes == sizeof(handle) && handle &&
            nodus_tensor_read(handle,0,request,bridge_request_bytes) == bridge_request_bytes;
        if (handle) nodus_tensor_destroy(handle);
        if (!received) throw std::runtime_error("Invalid SpeakToMe work order tensor");
        const RestOrder lookup{serial+1,ip_,80};
        waiting_ = ports.publish(ports.host,2,&lookup,sizeof(lookup));
    }
private:
    int64_t ip_{}, delivered_{};
    int port_{};
    bool waiting_{};
};

bool take_order(const ToolRowPortAccess& port, int index, RestOrder& order) {
    std::size_t size{};
    return port.consume(port.host,index,&order,sizeof(order),&size) && size == sizeof(order);
}

class EthernetOrders final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "ethernet_orders"; }
    // No settings (magic 'HETO', version 1): the row is its ports.
    bool serialize(OutputArchive& out) const override { house::Writer w{out}; return house::open_settings(w,house::magic("HETO"),1); }
    bool deserialize(InputArchive& in) override { house::Reader r{in}; return house::open_settings(r,house::magic("HETO"),1); }
    const char* name_cstr() const noexcept override { return "Ethernet route orders"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 4; }
    ToolRowPort row_port(int32_t i) const override {
        constexpr const char* names[]{"orders","request","reply","results"};
        const bool transmit = i == 1 || i == 3;
        return {transmit ? ToolPortKind::Return : ToolPortKind::Argument,transmit ? 1.f : 0.f,
                i < 2 ? .33f : .67f,names[i],sizeof(RestOrder)};
    }
    void execute_stack(ToolStackContext& context) override {
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        for (int lane = 0; lane < 2; ++lane) {
            const int input = 2*lane, output = input+1;
            if (!ports.can_publish(ports.host,output,1)) continue;
            RestOrder order{};
            if (!pending[lane] && take_order(ports,input,order)) pending[lane] = order;
            if (pending[lane] && ports.publish(ports.host,output,&*pending[lane],sizeof(order)))
                pending[lane].reset();
        }
        context.succeeded = true;
    }

private:
    std::array<std::optional<RestOrder>,2> pending;
};

class RestDispatch final : public ITool {
public:
    RestDispatch() { configure(1,1); }
    const char* id_cstr() const noexcept override { return "rest_dispatch"; }
    // Settings: the number of cards and of routes in its table (magic 'HRDS', version 1).
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HRDS"),1) && w(std::uint64_t(pending.size()))(std::uint64_t(routes)).ok;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::uint64_t cards{}, count{};
        if (!house::open_settings(r,house::magic("HRDS"),1) || !r(cards)(count).ok || !cards || cards > 4096 ||
            !count || count > (1u<<24)) return false;
        configure(std::size_t(cards),std::size_t(count));
        return true;
    }
    const char* name_cstr() const noexcept override { return "RestRoute work orders"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return static_cast<int32_t>(names.size()); }
    ToolRowPort row_port(int32_t i) const override {
        const bool transmit = i%2;
        return {transmit ? ToolPortKind::Return : ToolPortKind::Argument,transmit ? 1.f : 0.f,
                float(i/2+1)/float(pending.size()+1),names[i].c_str(),sizeof(RestOrder)};
    }
    void execute_stack(ToolStackContext& context) override {
        if (!context.row_ports || !context.object) return;
        const auto& ports = *context.row_ports;
        const auto& state = *context.object;
        const auto field = [&](const char* name) {
            uint64_t count{};
            const char* type{};
            const auto* data = static_cast<const int64_t*>(state.field(state.host,name,&count,&type));
            return count >= routes && type && std::string_view(type) == "int64" ? data : nullptr;
        };
        const auto* ip = field("game_ip");
        const auto* port = field("game_port");
        const auto* local = field("local_port");
        const auto* count = field("action_count");
        if (!ip || !port || !local || !count) return;
        for (std::size_t i = 0; i < pending.size(); ++i) {
            const auto input = static_cast<int32_t>(2*i), output = input+1;
            if (!ports.can_publish(ports.host,output,1)) continue;
            RestOrder query{};
            if (!pending[i] && take_order(ports,input,query)) {
                RestOrder answer{query[0],0,0};
                const auto [first,last] = std::equal_range(ip,ip+routes,query[1]);
                for (auto it = first; it != last; ++it) {
                    const auto k = it-ip;
                    if (port[k] != query[2]) continue;
                    answer[1]=local[k];
                    answer[2]=count[k];
                    break;
                }
                pending[i] = answer;
            }
            if (pending[i] && ports.publish(ports.host,output,&*pending[i],sizeof(query)))
                pending[i].reset();
        }
        context.succeeded = true;
    }

private:
    void configure(std::size_t cards, std::size_t route_count) {
        routes = route_count;
        pending.assign(cards,std::nullopt);
        names.clear();
        for (std::size_t i = 0; i < cards; ++i) {
            names.push_back("request_"+std::to_string(i));
            names.push_back("reply_"+std::to_string(i));
        }
    }
    std::size_t routes{};
    std::vector<std::optional<RestOrder>> pending;
    std::vector<std::string> names;
};
} // namespace

ITool* make_ethernet_orders() { return new EthernetOrders; }
ITool* make_rest_dispatch() { return new RestDispatch; }
ITool* make_speaktome_bridge_io() { return new SpeakToMeBridgeIo; }
} // namespace studio::machines

#pragma once
// The row's source: module_library/source/tools/tcp_byte_stream.cpp.

#include "tool_registry.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace nodus::net {

// A graph row for a bounded, framed TCP byte stream. The row's Argument and
// Return ports carry U8 AbstractTensor values through ordinary Nodus edges.
// The connection is loopback-only and uses ContractListener's existing Hello
// admission before switching to u64 little-endian length + payload frames.
struct TcpByteStreamConfig {
    std::string id;
    std::uint16_t port=0;
    std::size_t maximum_frame_bytes=4*1024*1024;
    std::size_t pending_frames=8;
    // Zero keeps duplex single-peer mode; nonzero selects an output-only exit.
    std::size_t broadcast_readers=0;
    // Optional native row ports: 0 absent, positive fixed record bytes,
    // -1 a U8 tensor handle. The original stack contract remains the default.
    std::int32_t send_bytes=0, receive_bytes=0;
    // A device peer uses the same local stream as a dialer. Reconnectable
    // streams retain admitted records but discard incomplete socket frames.
    bool dial=false, reconnectable=false, zero_on_disconnect=false;
    // Nonzero on a reconnecting dialer: the first port of the service it dials. It then has a fourth pin, "service", and an int32
    // there, another service's first port, has it leave this one and dial the same stream of that one.
    std::uint16_t service_port=0;
    bool serialize(OutputArchive& out) const {
        const std::uint32_t head[3]={0x31424354,service_port?4u:3u,static_cast<std::uint32_t>(id.size())};
        const std::uint64_t values[4]={port,maximum_frame_bytes,pending_frames,broadcast_readers};
        const std::int32_t pins[2]={send_bytes,receive_bytes};
        const std::uint8_t transport[3]={std::uint8_t(dial),std::uint8_t(reconnectable),std::uint8_t(zero_on_disconnect)};
        return out.write(head,sizeof(head)) && out.write(id.data(),id.size()) && out.write(values,sizeof(values)) && out.write(pins,sizeof(pins)) && out.write(transport,sizeof(transport)) &&
            (!service_port || out.write(&service_port,sizeof(service_port)));
    }
};

class TcpByteStreamTool final : public ITool {
public:
    explicit TcpByteStreamTool(TcpByteStreamConfig config);
    TcpByteStreamTool();                                   // no settings: configure() or the saved state gives them
    void configure(TcpByteStreamConfig config);
    bool serialize(OutputArchive& out) const override;
    bool deserialize(InputArchive& in) override;
    const TcpByteStreamConfig& config() const noexcept { return config_; }
    ~TcpByteStreamTool() noexcept override;
    const char* id_cstr() const noexcept override{return config_.id.empty()?"tcp_byte_stream":config_.id.c_str();}
    const char* name_cstr() const noexcept override{return config_.broadcast_readers?"TCP broadcast exit":"TCP byte stream";}
    ToolCaps caps() const override{return ToolCaps::None;}
    int32_t port_count() const override{return config_.broadcast_readers?1:2;}
    ToolPortSpec port_spec(int32_t index) const override{
        if(index==0)return {ToolPortKind::Argument,1};
        if(index==1&&!config_.broadcast_readers)return {ToolPortKind::Return,1};
        return {};
    }
    // send, receive and, where it reconnects, whether it is connected (int32, sent when it changes); on a dialer also the service it is to dial
    int32_t row_port_count() const override { return config_.send_bytes || config_.receive_bytes ? config_.reconnectable ? config_.dial && config_.service_port ? 4 : 3 : 2 : 0; }
    ToolRowPort row_port(int32_t pin) const override;
    void initialize(const ToolInitContext&) override;
    void shutdown() override;
    void tick(double,HostAPI&) override;
    void render(RenderContext&) override{}
    void execute_stack(ToolStackContext&) override;
    std::uint16_t listen_port() const noexcept;
    bool uncertain_delivery() const noexcept;
private:
    struct Impl;
    bool ensure_impl();
    TcpByteStreamConfig config_;
    std::unique_ptr<Impl> impl_;
};

bool register_tcp_byte_stream(ToolRegistry& registry,TcpByteStreamConfig config);

} // namespace nodus::net

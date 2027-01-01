// tcp_byte_stream: a graph row for a bounded, framed TCP byte stream (include/tcp_byte_stream_tool.h).
// The row tool's source, in the module library (case 74fd8157): the Menu lists it, the canvas compiler inlines it,
// it builds as its own plugin DLL, and the image registers configured rows from it (src/tcp_byte_stream_tool.cpp).
// Its settings are its saved state (serialize/deserialize); a row made with no settings has no listener.
#include "tcp_byte_stream_tool.h"

#include "common/tensors/abstraction/tensor_abi.h"
#include "contract_listener.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <deque>
#include <exception>
#include <vector>
#include <chrono>
#if defined(_WIN32)
#pragma comment(lib,"ws2_32.lib")
#endif

namespace nodus::net {
namespace {
std::uint64_t load_length(const std::array<std::uint8_t,8>& bytes){
    std::uint64_t value=0;
    for(std::size_t i=0;i<8;i++)value|=std::uint64_t(bytes[i])<<(8*i);
    return value;
}
void store_length(std::vector<std::uint8_t>& bytes,std::uint64_t value){
    for(std::size_t i=0;i<8;i++)bytes[i]=std::uint8_t(value>>(8*i));
}
}

struct TcpByteStreamTool::Impl {
    struct Outbound {std::vector<std::uint8_t> bytes;std::size_t sent=0;};
    struct Reader {
        SOCKET socket=INVALID_SOCKET;
        std::shared_ptr<const std::vector<std::uint8_t>> current;
        std::shared_ptr<const std::vector<std::uint8_t>> latest;
        std::size_t sent=0;
        std::uint64_t dropped=0;
    };
    explicit Impl(const TcpByteStreamConfig& config)
        :maximum(config.maximum_frame_bytes),capacity(config.pending_frames),max_readers(config.broadcast_readers),
         dial_port(config.dial?config.port:0),reconnectable(config.reconnectable),
         disconnect_bytes(config.zero_on_disconnect?config.receive_bytes:0) {
        if(config.dial)contracts::ensure_sockets();
        else listener=std::make_unique<contracts::ContractListener>(config.port);
    }
    ~Impl(){
        if(peer!=INVALID_SOCKET)contracts::WireSocket::close_socket(peer);
        if(dialing!=INVALID_SOCKET)contracts::WireSocket::close_socket(dialing);
        for(auto& reader:readers)contracts::WireSocket::close_socket(reader.socket);
    }
    std::unique_ptr<contracts::ContractListener> listener;
    SOCKET peer=INVALID_SOCKET;
    SOCKET dialing=INVALID_SOCKET;
    std::uint16_t dial_port=0;
    bool reconnectable=false,dial_connected=false;
    std::int32_t disconnect_bytes=0;
    std::size_t greeting_sent=0;
    std::chrono::steady_clock::time_point dial_after{};
    std::size_t maximum=0,capacity=0;
    std::size_t max_readers=0;
    std::vector<Reader> readers;
    std::shared_ptr<const std::vector<std::uint8_t>> latest_broadcast;
    std::deque<Outbound> outbound;
    std::deque<std::vector<std::uint8_t>> inbound;
    std::array<std::uint8_t,8> length_bytes{};
    std::size_t length_read=0,body_read=0;
    std::vector<std::uint8_t> body;
    bool uncertain=false;
    std::int32_t told=-1;                                  // the last state sent on "connected"

    void close_peer(){
        if(peer!=INVALID_SOCKET)contracts::WireSocket::close_socket(peer);
        peer=INVALID_SOCKET;
        if(disconnect_bytes>0)inbound.emplace_back(std::size_t(disconnect_bytes),0);
        if(!reconnectable && (!outbound.empty()||length_read||body_read))uncertain=true;
        outbound.clear();body.clear();length_read=body_read=0;
    }
    void close_dial() {
        if(dialing!=INVALID_SOCKET)contracts::WireSocket::close_socket(dialing);
        dialing=INVALID_SOCKET;dial_connected=false;greeting_sent=0;
        dial_after=std::chrono::steady_clock::now()+std::chrono::milliseconds(100);
    }
    // To the same stream of another service: what this one had not sent or finished receiving goes with its connection.
    void dial(std::uint16_t port) {
        if(port==dial_port)return;
        if(peer!=INVALID_SOCKET)close_peer();
        close_dial();
        outbound.clear();
        dial_port=port;dial_after={};
    }
    void poll_dial() {
        if(peer!=INVALID_SOCKET||uncertain)return;
        if(dialing==INVALID_SOCKET) {
            if(std::chrono::steady_clock::now()<dial_after)return;
            dialing=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
            if(dialing==INVALID_SOCKET||!contracts::WireSocket::set_nonblocking(dialing)){close_dial();return;}
            sockaddr_in address{};address.sin_family=AF_INET;address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
            address.sin_port=htons(dial_port);
            dial_connected=connect(dialing,reinterpret_cast<sockaddr*>(&address),sizeof(address))==0;
            if(!dial_connected) {
#ifdef _WIN32
                if(WSAGetLastError()!=WSAEWOULDBLOCK){close_dial();return;}
#else
                if(errno!=EINPROGRESS && errno!=EWOULDBLOCK){close_dial();return;}
#endif
            }
        }
        if(!dial_connected) {
            fd_set write,failed;FD_ZERO(&write);FD_ZERO(&failed);FD_SET(dialing,&write);FD_SET(dialing,&failed);
            timeval timeout{};
            const auto ready=select(int(dialing)+1,nullptr,&write,&failed,&timeout);
            if(ready<0 || FD_ISSET(dialing,&failed)){close_dial();return;}
            if(!ready || !FD_ISSET(dialing,&write))return;
            int error{};
#ifdef _WIN32
            int size=sizeof(error);
#else
            socklen_t size=sizeof(error);
#endif
            if(getsockopt(dialing,SOL_SOCKET,SO_ERROR,reinterpret_cast<char*>(&error),&size)!=0 || error){close_dial();return;}
            dial_connected=true;
        }
        contracts::WireMessage hello{};hello.kind=contracts::WireKind::Hello;
        hello.result.loan.work.id=1;hello.result.loan.work.engine=1;hello.result.loan.work.revision=2;
        const auto greeting=contracts::WireSocket::encode(hello);
        const auto n=::send(dialing,reinterpret_cast<const char*>(greeting.data()+greeting_sent),int(greeting.size()-greeting_sent),0);
        if(n<0){if(!contracts::WireSocket::would_block())close_dial();return;}
        if(n==0){close_dial();return;}
        greeting_sent+=std::size_t(n);
        if(greeting_sent==greeting.size()) {peer=dialing;dialing=INVALID_SOCKET;dial_connected=false;greeting_sent=0;}
    }
    void poll(){
        if(max_readers){
            listener->poll([this](SOCKET accepted,std::uint64_t,std::uint64_t){
                if(readers.size()>=max_readers)contracts::WireSocket::close_socket(accepted);
                else readers.push_back(Reader{accepted,latest_broadcast});
            });
            for(std::size_t i=0;i<readers.size();){
                auto& reader=readers[i];bool lost=false;
                for(int step=0;step<8;step++){
                    if(!reader.current){
                        reader.current=std::move(reader.latest);reader.sent=0;
                        if(!reader.current)break;
                    }
                    const auto left=reader.current->size()-reader.sent;
                    const auto n=::send(reader.socket,reinterpret_cast<const char*>(
                        reader.current->data()+reader.sent),
                        static_cast<int>(std::min<std::size_t>(left,65536)),0);
                    if(n<0){if(!contracts::WireSocket::would_block())lost=true;break;}
                    if(n==0){lost=true;break;}
                    reader.sent+=static_cast<std::size_t>(n);
                    if(reader.sent==reader.current->size()){
                        reader.current.reset();reader.sent=0;
                    }
                }
                if(lost){contracts::WireSocket::close_socket(reader.socket);
                    readers.erase(readers.begin()+i);}
                else ++i;
            }
            return;
        }
        if(dial_port)poll_dial();
        else listener->poll([this](SOCKET accepted,std::uint64_t,std::uint64_t){
            if(peer!=INVALID_SOCKET||uncertain)
                contracts::WireSocket::close_socket(accepted);
            else peer=accepted;
        });
        if(peer==INVALID_SOCKET||uncertain)return;
        // Bounded nonblocking work per table visit. A full inbound queue
        // stops recv so the kernel FIFO ultimately pressures the sender.
        // The bound is on bytes, not calls, so a queue of small packets moves in one visit.
        constexpr std::size_t visit_bytes=512*1024;
        for(std::size_t moved=0;moved<visit_bytes&&!outbound.empty();){
            auto& frame=outbound.front();
            const auto left=frame.bytes.size()-frame.sent;
            const auto n=::send(peer,reinterpret_cast<const char*>(
                frame.bytes.data()+frame.sent),
                static_cast<int>(std::min<std::size_t>(left,65536)),0);
            if(n<0){if(!contracts::WireSocket::would_block())close_peer();break;}
            if(n==0){close_peer();break;}
            moved+=static_cast<std::size_t>(n);
            frame.sent+=static_cast<std::size_t>(n);
            if(frame.sent==frame.bytes.size())outbound.pop_front();
        }
        for(std::size_t moved=0;moved<visit_bytes&&peer!=INVALID_SOCKET&&
                         inbound.size()<capacity;){
            if(length_read<8){
                const auto n=::recv(peer,reinterpret_cast<char*>(
                    length_bytes.data()+length_read),
                    static_cast<int>(8-length_read),0);
                if(n<0){if(!contracts::WireSocket::would_block())close_peer();break;}
                if(n==0){close_peer();break;}
                moved+=static_cast<std::size_t>(n);
                length_read+=static_cast<std::size_t>(n);
                if(length_read<8)continue;
                const auto size=load_length(length_bytes);
                if(size==0||size>maximum){close_peer();uncertain=true;break;}
                body.resize(static_cast<std::size_t>(size));
            }
            const auto n=::recv(peer,reinterpret_cast<char*>(body.data()+body_read),
                static_cast<int>(std::min<std::size_t>(body.size()-body_read,65536)),0);
            if(n<0){if(!contracts::WireSocket::would_block())close_peer();break;}
            if(n==0){close_peer();break;}
            moved+=static_cast<std::size_t>(n);
            body_read+=static_cast<std::size_t>(n);
            if(body_read==body.size()){
                inbound.push_back(std::move(body));
                body.clear();length_read=body_read=0;
            }
        }
    }
    void broadcast(std::shared_ptr<const std::vector<std::uint8_t>> frame){
        latest_broadcast=frame;
        for(auto& reader:readers){
            if(!reader.current)reader.current=frame;
            else {if(reader.latest)reader.dropped++;reader.latest=frame;}
        }
    }
};

TcpByteStreamTool::TcpByteStreamTool(TcpByteStreamConfig config)
    :config_(std::move(config)){}
TcpByteStreamTool::TcpByteStreamTool()=default;
void TcpByteStreamTool::configure(TcpByteStreamConfig config){
    shutdown();config_=std::move(config);
}
// Saved state: the row's settings (magic "TCB1", version 1, id, port, frame limit, pending frames, broadcast readers).
namespace {
constexpr std::uint32_t kTcpSettingsMagic=0x31424354,kTcpSettingsVersion=4;
}
bool TcpByteStreamTool::serialize(OutputArchive& out) const { return config_.serialize(out); }
ToolRowPort TcpByteStreamTool::row_port(int32_t pin) const {
    if(pin==3)return {ToolPortKind::Argument,0.f,.1f,"service",4};
    if(pin==2)return {ToolPortKind::Return,1.f,.9f,"connected",4};
    const auto bytes=pin==0?config_.send_bytes:config_.receive_bytes;
    return {pin==0?ToolPortKind::Argument:ToolPortKind::Return,pin==0?0.f:1.f,.5f,pin==0?"send":"receive",std::uint32_t(bytes<0?8:bytes)};
}
bool TcpByteStreamTool::deserialize(InputArchive& in){
    std::uint32_t head[3]={};
    if(!in.read(head,sizeof(head))||head[0]!=kTcpSettingsMagic||head[1]<1||head[1]>kTcpSettingsVersion||head[2]>4096)return false;
    TcpByteStreamConfig read;read.id.resize(head[2]);
    std::uint64_t values[4]={};
    if(!in.read(read.id.data(),read.id.size())||!in.read(values,sizeof(values))||values[0]>0xFFFF)return false;
    read.port=static_cast<std::uint16_t>(values[0]);read.maximum_frame_bytes=values[1];
    read.pending_frames=values[2];read.broadcast_readers=values[3];
    if(head[1]>=2) {
        std::int32_t pins[2]{};
        if(!in.read(pins,sizeof(pins)) || pins[0]<-1 || pins[1]<-1 ||
            (pins[0]>0 && std::uint64_t(pins[0])>read.maximum_frame_bytes) ||
            (pins[1]>0 && std::uint64_t(pins[1])>read.maximum_frame_bytes) ||
            (read.broadcast_readers && pins[1])) return false;
        read.send_bytes=pins[0];read.receive_bytes=pins[1];
    }
    if(head[1]>=3) {
        std::uint8_t transport[3]{};
        if(!in.read(transport,sizeof(transport)) || transport[0]>1 || transport[1]>1 || transport[2]>1 ||
            (transport[0] && (!read.port || read.broadcast_readers)) ||
            (transport[2] && (read.receive_bytes<=0 || !transport[1])))return false;
        read.dial=transport[0];read.reconnectable=transport[1];
        read.zero_on_disconnect=transport[2];
    }
    if(head[1]>=4 && (!in.read(&read.service_port,sizeof(read.service_port)) || !read.dial || !read.reconnectable ||
                      !read.service_port || read.service_port>read.port))return false;
    configure(std::move(read));
    return true;
}
TcpByteStreamTool::~TcpByteStreamTool() noexcept{shutdown();}
void TcpByteStreamTool::initialize(const ToolInitContext& ctx){
    if(ctx.serialized_path&&ctx.serialized_path[0]!='\0'){
        FileInputArchive in(ctx.serialized_path);
        if(in.ok())deserialize(in);
    }
    ensure_impl();
}
bool TcpByteStreamTool::ensure_impl(){
    if(impl_)return true;
    if(config_.id.empty())return false;
    try{impl_=std::make_unique<Impl>(config_);return true;}
    catch(const std::exception& e){
        std::fprintf(stderr,"[tcp-byte-stream] %s: %s\n",config_.id.c_str(),e.what());
    }
    return false;
}
void TcpByteStreamTool::shutdown(){impl_.reset();}
void TcpByteStreamTool::tick(double,HostAPI&){if(impl_)impl_->poll();}
std::uint16_t TcpByteStreamTool::listen_port() const noexcept{
    return impl_&&impl_->listener?impl_->listener->port():0;
}
bool TcpByteStreamTool::uncertain_delivery() const noexcept{
    return impl_&&impl_->uncertain;
}
void TcpByteStreamTool::execute_stack(ToolStackContext& context){
    context.succeeded=false;
    // Restoring a saved row can deserialize after initialize. Bind only when the
    // graph actually runs the restored row, never when the house is merely laid.
    if(!ensure_impl())return;
    impl_->poll();
    if(row_port_count()) {
        if(!context.row_ports)return;
        const auto& ports=*context.row_ports;
        const auto tell=[&] {
            const std::int32_t connected=impl_->peer!=INVALID_SOCKET;
            if(row_port_count()>=3 && connected!=impl_->told && ports.publish(ports.host,2,&connected,sizeof(connected)))impl_->told=connected;
        };
        if(row_port_count()==4) {
            std::int32_t service{};
            std::size_t used{};
            const std::int32_t stream=config_.port-config_.service_port;
            while(ports.consume(ports.host,3,&service,sizeof(service),&used))
                if(used==sizeof(service) && service>=1024 && service<=65535-stream)impl_->dial(std::uint16_t(service+stream));
        }
        tell();
        // Take every waiting packet, at most a queue's worth per visit so a live producer cannot hold the row.
        for(std::size_t taken=0;taken<impl_->capacity && config_.send_bytes && !impl_->uncertain &&
            (config_.broadcast_readers || (impl_->peer!=INVALID_SOCKET && impl_->outbound.size()<impl_->capacity));++taken) {
            std::size_t used{};
            std::vector<std::uint8_t> bytes;
            std::uint64_t tensor{};
            if(config_.send_bytes>0) {
                bytes.resize(std::size_t(config_.send_bytes));
                if(!ports.consume(ports.host,0,bytes.data(),bytes.size(),&used)) break;
                if(used!=bytes.size()) bytes.clear();
            } else {
                if(!ports.consume(ports.host,0,&tensor,sizeof(tensor),&used)) break;
                if(used!=sizeof(tensor) || !tensor) continue;
                NodusTensorDesc desc{};
                if(nodus_tensor_describe(tensor,&desc)==NODUS_OK && desc.dtype==NODUS_DTYPE_U8 && desc.rank==1 &&
                   desc.total_bytes && desc.total_bytes<=impl_->maximum) {
                    bytes.resize(std::size_t(desc.total_bytes));
                    if(nodus_tensor_read(tensor,0,bytes.data(),bytes.size())!=std::int64_t(bytes.size())) bytes.clear();
                }
                nodus_tensor_destroy(tensor);
            }
            if(!bytes.empty()) {
                if(config_.broadcast_readers) {
                    auto frame=std::make_shared<std::vector<std::uint8_t>>(bytes.size()+8);
                    store_length(*frame,bytes.size());
                    std::copy(bytes.begin(),bytes.end(),frame->begin()+8);
                    impl_->broadcast(frame);
                } else {
                    Impl::Outbound frame;
                    frame.bytes.resize(bytes.size()+8);
                    store_length(frame.bytes,bytes.size());
                    std::copy(bytes.begin(),bytes.end(),frame.bytes.begin()+8);
                    impl_->outbound.push_back(std::move(frame));
                }
            }
        }
        while(config_.receive_bytes && !impl_->inbound.empty() && ports.can_publish(ports.host,1,1)) {
            auto& bytes=impl_->inbound.front();
            if(config_.receive_bytes>0) {
                if(bytes.size()==std::size_t(config_.receive_bytes) && !ports.publish(ports.host,1,bytes.data(),bytes.size())) break;
            } else {
                const std::uint64_t shape=bytes.size();
                const auto tensor=nodus_tensor_create(NODUS_DTYPE_U8,1,&shape);
                if(!tensor) break;
                if(nodus_tensor_write(tensor,0,bytes.data(),bytes.size())!=std::int64_t(bytes.size()) ||
                   !ports.publish(ports.host,1,&tensor,sizeof(tensor))) { nodus_tensor_destroy(tensor); break; }
            }
            impl_->inbound.pop_front();
        }
        impl_->poll();
        tell();
        context.succeeded=true;
        return;
    }
    if(!context.stack.raw)return;
    auto& stack=*context.stack.raw;
    if(config_.broadcast_readers){
        nodus::tensors::AbstractTensorHandle input{};
        if(!raw_stack_pop_abstract_tensor(stack,input))return;
        NodusTensorDesc desc{};
        if(nodus_tensor_describe(input.id,&desc)!=NODUS_OK||
           desc.dtype!=NODUS_DTYPE_U8||desc.rank!=1||
           !desc.total_bytes||desc.total_bytes>impl_->maximum){
            raw_stack_push_abstract_tensor(stack,input);return;
        }
        auto frame=std::make_shared<std::vector<std::uint8_t>>(
            static_cast<std::size_t>(desc.total_bytes)+8);
        store_length(*frame,desc.total_bytes);
        if(nodus_tensor_read(input.id,0,frame->data()+8,desc.total_bytes)!=
           static_cast<std::int64_t>(desc.total_bytes)){
            raw_stack_push_abstract_tensor(stack,input);return;
        }
        impl_->broadcast(frame);
        impl_->poll();
        context.succeeded=true;
        return;
    }
    bool accepted_input=false;
    nodus::tensors::AbstractTensorHandle input{};
    if(raw_stack_pop_abstract_tensor(stack,input)){
        if(impl_->uncertain||impl_->peer==INVALID_SOCKET||
           impl_->outbound.size()>=impl_->capacity){
            raw_stack_push_abstract_tensor(stack,input);return;
        }
        NodusTensorDesc desc{};
        if(nodus_tensor_describe(input.id,&desc)!=NODUS_OK||
           desc.dtype!=NODUS_DTYPE_U8||desc.rank!=1||
           !desc.total_bytes||desc.total_bytes>impl_->maximum){
            raw_stack_push_abstract_tensor(stack,input);return;
        }
        Impl::Outbound frame;
        frame.bytes.resize(static_cast<std::size_t>(desc.total_bytes)+8);
        store_length(frame.bytes,desc.total_bytes);
        if(nodus_tensor_read(input.id,0,frame.bytes.data()+8,desc.total_bytes)!=
           static_cast<std::int64_t>(desc.total_bytes)){
            raw_stack_push_abstract_tensor(stack,input);return;
        }
        impl_->outbound.push_back(std::move(frame));
        impl_->poll();
        accepted_input=true;
    }
    if(impl_->inbound.empty()){
        context.succeeded=accepted_input;return;
    }
    auto& bytes=impl_->inbound.front();
    const std::uint64_t shape[1]={bytes.size()};
    const auto tensor=nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
    if(!tensor){context.succeeded=accepted_input;return;}
    if(nodus_tensor_write(tensor,0,bytes.data(),bytes.size())!=
           static_cast<std::int64_t>(bytes.size())||
       !raw_stack_push_abstract_tensor(stack,{tensor})){
        nodus_tensor_destroy(tensor);
        context.succeeded=accepted_input;return;
    }
    impl_->inbound.pop_front();
    context.succeeded=true;
}

} // namespace nodus::net

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new nodus::net::TcpByteStreamTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* tool) { delete tool; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }

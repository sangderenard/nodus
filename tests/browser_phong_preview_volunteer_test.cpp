// Paired with Turing's browser_phong_preview_volunteer_fixture.html. These
// are the actual placed native host/source roles exchanging ordinary library
// orders, volunteer batches, settlements and result frames on their ports.
#include "house/browser_phong_preview_host.h"
#include "house/browser_phong_preview_source.h"
#include "house_row_test_ports.h"
#include <fstream>

using namespace nodus::link;
using namespace studio::machines;
using Library=nodus::gpu::TensorStateLibraryTool;

int main(int argc,char** argv) {
    if(argc!=3)return 2;
    const auto package=std::filesystem::u8path(argv[1]),grant_path=std::filesystem::u8path(argv[2]);
    constexpr std::uint64_t account=42;
    BrowserPreviewHostSettings config;config.prefix=studio_browser_preview_prefix;config.port=studio_browser_preview_port;
    config.package=package.generic_string();config.target=studio_browser_preview_target;config.card=studio_browser_preview_card;
    config.program=studio_browser_preview_program;
    Library library(64ull<<20,{},false);library.configure_worker_ports({config.target});
    library.configure_program_targets({{config.program,{config.target}}});library.configure_order_ports({"preview"});library.initialize({});
    BrowserPreviewHost host(library,config);BrowserPreviewSource source(library,config);
    house_test::Ports native,network,producer;
    native.available[1]=native.available[2]=native.available[library.settled_pin()]=true;
    network.available[1]=network.available[2]=true;producer.available[1]=producer.available[3]=true;
    const auto run=[&](ITool& row,house_test::Ports& pins,std::uint64_t token=0) {
        RawStackFrame frame{};raw_stack_init_frame(frame,4096);
        if(token)raw_stack_push_abstract_tensor(frame,{token});
        ToolStackContext context{};context.stack.raw=&frame;context.row_ports=&pins.access;
        row.execute_stack(context);raw_stack_free_mask(frame);if(frame.backend)gp_mem_backend_release(frame.backend);
        return context.succeeded;
    };
    network.send(0,BrowserPreviewJoin{1,account});run(host,network);
    if(network.outputs[1].empty())return 3;
    const auto grant=network.take<BrowserPreviewGrant>(1);
    if(!grant.status || grant.account!=account)return 4;
    {
        std::ofstream out(grant_path);
        out<<"{\"controlUrl\":\"ws://127.0.0.1:"<<grant.port<<"/ws/link/"<<config.prefix<<"/control\","
           <<"\"bulkUrl\":\"ws://127.0.0.1:"<<grant.port<<"/ws/link/"<<config.prefix<<"/bulk\","
           <<"\"controlTicket\":\""<<base64(grant.control.data(),grant.control.size())<<"\",\"bulkTicket\":\""<<base64(grant.bulk.data(),grant.bulk.size())
           <<"\",\"account\":\""<<account<<"\",\"program\":\""<<config.program<<"\"}";
    }
    std::printf("Browser preview native grant ready\n");std::fflush(stdout);
    std::size_t frames=0,drawn=0;
    for(auto end=std::chrono::steady_clock::now()+std::chrono::seconds(70);std::chrono::steady_clock::now()<end && frames<2;) {
        if(!native.outputs[2].empty()) {
            const auto batch=native.take<std::uint64_t>(2);run(host,network,batch);run(library,native,batch);
        } else run(host,network);
        while(!network.outputs[2].empty())producer.send(0,network.take<BrowserPreviewJoin>(2));
        while(!native.outputs[library.settled_pin()].empty())producer.send(2,native.take<Library::Settled>(library.settled_pin()));
        run(source,producer);
        while(!producer.outputs[1].empty()) {
            const auto token=producer.take<std::uint64_t>(1);
            NodusTensorDesc desc{};
            if(nodus_tensor_describe(token,&desc)==NODUS_OK && desc.dtype==NODUS_DTYPE_U64 && desc.rank==1 && desc.shape[0]==7) {
                const std::uint64_t shape[]{1,10};native.send(0,nodus_tensor_create(NODUS_DTYPE_U64,2,shape));
            }
            native.send(library.settled_pin()+1,token);run(library,native);
        }
        while(!native.outputs[1].empty())nodus_tensor_destroy(native.take<std::uint64_t>(1));
        while(!producer.outputs[3].empty()) {
            const auto token=producer.take<std::uint64_t>(3);NodusTensorDesc desc{};
            if(nodus_tensor_describe(token,&desc)!=NODUS_OK || desc.dtype!=NODUS_DTYPE_U8 || desc.rank!=3 ||
               desc.shape[0]!=160 || desc.shape[1]!=160 || desc.shape[2]!=4)return 5;
            std::vector<std::uint8_t> pixels(desc.total_bytes);
            if(nodus_tensor_read(token,0,pixels.data(),pixels.size())!=std::int64_t(pixels.size()))return 6;
            nodus_tensor_destroy(token);std::size_t count=0;
            for(std::size_t i=0;i<pixels.size();i+=4)if(pixels[i]||pixels[i+1]||pixels[i+2])++count;
            if(!count)return 7;
            ++frames;drawn=count;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto observed=library.work_performance(Library::ExecutionApi::Volunteer,config.target-1,config.program,1);
    for(auto end=std::chrono::steady_clock::now()+std::chrono::milliseconds(300);std::chrono::steady_clock::now()<end;) {
        run(host,network);std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    std::printf("Browser rendered %zu actual Studio pixels; %zu native published frames, measured %llu ns.\n",drawn,frames,
                static_cast<unsigned long long>(observed?observed->average_total_ns:0));
    host.shutdown();library.shutdown();return frames==2 && observed && observed->samples==2?0:8;
}

// Paired with Turing's browser_phong_preview_volunteer_fixture.html. The
// native library transfers actual authored Studio vertices, packed instances,
// poses and materials to a browser over a real authenticated Nodus Link. The
// library receives and admits the browser's actual rendered RGBA result.
#include "house/browser_phong_preview.h"
#include "house_row_test_ports.h"
#include <fstream>
#include <iomanip>
#include <sstream>
#include <cmath>
#include <ctime>

using namespace nodus::link;
using namespace studio::machines;
using Library=nodus::gpu::TensorStateLibraryTool;

int main(int argc,char** argv) {
    if(argc!=3)return 2;
    const auto package=std::filesystem::u8path(argv[1]),grant=std::filesystem::u8path(argv[2]);
    constexpr std::uint64_t card=31,process=1,base=4001,order_address=4010,result_address=4011;
    constexpr std::uint64_t target=Library::kRemoteTargetBase+1,program=0x535450524556ull,account=42,work_id=10001;
    constexpr std::uint64_t width=160,height=160;
    std::ifstream scene(package/"render-scene.sdl.txt");
    std::string line;while(std::getline(scene,line) && !line.starts_with("instance ")){}
    std::istringstream fields(line);std::string tag;std::uint64_t first{},vertices{};
    std::int32_t material{},pose{},opaque{},segment=-1,emitter=0;
    std::array<float,3> center{},translation{};std::array<float,9> basis{};
    if(!(fields>>tag>>first>>vertices>>material>>pose>>opaque) || tag!="instance" || !vertices || pose<0)return 3;
    for(auto& v:center)if(!(fields>>v))return 3;
    for(auto& v:translation)if(!(fields>>v))return 3;
    for(auto& v:basis)if(!(fields>>v))return 3;
    fields>>segment>>emitter;
    struct Instance {std::array<float,16> transform{};std::int32_t material{},pose{},segment{},emitter{};float gain{1};};
    static_assert(sizeof(Instance)==84);
    Instance instance;instance.material=material;instance.pose=pose;instance.segment=segment;instance.emitter=emitter;
    for(int column=0;column<3;++column)std::copy_n(basis.begin()+column*3,3,instance.transform.begin()+column*4);
    std::copy(translation.begin(),translation.end(),instance.transform.begin()+12);instance.transform[15]=1;
    std::vector<float> mesh(vertices*6);
    std::ifstream geometry(package/"geometry.f32",std::ios::binary);geometry.seekg(std::streamoff(first*24));
    if(!geometry.read(reinterpret_cast<char*>(mesh.data()),std::streamsize(mesh.size()*sizeof(float))))return 4;
    const std::array<float,16> identity{1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    std::vector<std::array<float,16>> poses(std::size_t(pose)+1,identity);
    std::array<float,3> low{INFINITY,INFINITY,INFINITY},high{-INFINITY,-INFINITY,-INFINITY};
    for(std::size_t v=0;v<mesh.size();v+=6)for(std::size_t i=0;i<3;++i) {
        const auto& m=instance.transform;const float point=m[i]*mesh[v]+m[i+4]*mesh[v+1]+m[i+8]*mesh[v+2]+m[i+12];
        low[i]=std::min(low[i],point);high[i]=std::max(high[i],point);
    }
    const auto scale=1.6f/std::max({high[0]-low[0],high[1]-low[1],high[2]-low[2]});
    if(!std::isfinite(scale))return 5;
    const std::array<float,16> mvp{scale,0,0,0,0,scale,0,0,0,0,scale,0,
        -(low[0]+high[0])*.5f*scale,-(low[1]+high[1])*.5f*scale,-(low[2]+high[2])*.5f*scale,1};

    Library library(64ull<<20,{},false);library.configure_worker_ports({target});
    library.configure_program_targets({{program,{target}}});library.configure_order_ports({"preview"});library.initialize({});
    house_test::Ports pins;pins.available[1]=pins.available[2]=pins.available[library.settled_pin()]=true;
    const auto run=[&](ITool& tool,std::uint64_t token,bool native) {
        RawStackFrame frame{};raw_stack_init_frame(frame,4096);
        if(token)raw_stack_push_abstract_tensor(frame,{token});
        ToolStackContext context{};context.stack.raw=&frame;if(native)context.row_ports=&pins.access;
        tool.execute_stack(context);raw_stack_free_mask(frame);if(frame.backend)gp_mem_backend_release(frame.backend);
    };
    const auto request=[&](Library::Operation operation,std::uint64_t address,const void* data,std::size_t size,std::uint64_t quota=0) {
        const std::array<std::uint64_t,Library::kRequestWords> header{std::uint64_t(operation),card,process,address,quota};
        const std::uint64_t shape[]{sizeof(header)+size};const auto token=nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
        if(!token || nodus_tensor_write(token,0,header.data(),sizeof(header))!=sizeof(header) ||
           (size && nodus_tensor_write(token,sizeof(header),data,size)!=std::int64_t(size)))return false;
        pins.send(library.settled_pin()+1,token);run(library,0,true);
        if(pins.outputs[library.settled_pin()].empty())return false;
        return pins.take<Library::Settled>(library.settled_pin())[3]==0;
    };
    if(!request(Library::Operation::Card,0,nullptr,0,32ull<<20))return 6;
    BrowserPhongPreviewOrder draw;draw.base=base;draw.first=first;draw.vertices=vertices;draw.instances=1;
    draw.poses=poses.size();draw.width=width;draw.height=height;draw.writes=127;draw.model_view=identity;draw.model_view_projection=mvp;
    const auto put=[&](std::size_t slot,const void* data,std::size_t bytes) {
        draw.resources[slot]={base+slot,0,bytes};return request(Library::Operation::Write,base+slot,data,bytes);
    };
    if(!put(0,mesh.data(),mesh.size()*sizeof(float)) || !put(1,&instance,sizeof(instance)) || !put(2,poses.data(),poses.size()*sizeof(poses[0])))return 7;
    constexpr const char* tables[]{"pbr.f32","phong.f32","enamel.f32","texstack.f32"};
    for(std::size_t i=0;i<4;++i) {
        std::ifstream file(package/tables[i],std::ios::binary);
        std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(file)),{});
        if(bytes.empty() || !put(i+3,bytes.data(),bytes.size()))return 8;
    }
    draw.result={result_address,0,width*height*4};
    if(!request(Library::Operation::Allocate,result_address,nullptr,0,draw.result.capacity) ||
       !request(Library::Operation::Write,order_address,&draw,sizeof(draw)))return 9;

    Key key{};random_bytes(key.data(),key.size());ListenerConfig config;config.prefix="studio-preview-fixture";config.key=key;
    LinkListener listener(config);const auto id=new_link_id();const auto now=std::uint64_t(std::time(nullptr));
    const auto control=sign_ticket(make_ticket(Channel::Control,Role::Dialer,id,config.prefix,account,now,60),key);
    const auto bulk=sign_ticket(make_ticket(Channel::Bulk,Role::Dialer,id,config.prefix,account,now,60),key);
    {
        std::ofstream out(grant);
        out<<"{\"controlUrl\":\"ws://127.0.0.1:"<<listener.port()<<"/ws/link/"<<config.prefix<<"/control\","
           <<"\"bulkUrl\":\"ws://127.0.0.1:"<<listener.port()<<"/ws/link/"<<config.prefix<<"/bulk\","
           <<"\"controlTicket\":\""<<base64(control.data(),control.size())<<"\",\"bulkTicket\":\""<<base64(bulk.data(),bulk.size())
           <<"\",\"account\":\""<<account<<"\",\"program\":\""<<program<<"\"}";
    }
    std::printf("Browser preview grant ready for real package range %llu+%llu\n",static_cast<unsigned long long>(first),static_cast<unsigned long long>(vertices));std::fflush(stdout);
    std::unique_ptr<Link> link;
    for(auto end=std::chrono::steady_clock::now()+std::chrono::seconds(50);std::chrono::steady_clock::now()<end && !link;) {
        listener.poll(std::uint64_t(std::time(nullptr)));link=listener.take();std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    if(!link)return 10;
    ControlMux control_mux(*link);ContractRouter router(control_mux);BulkMux bulk_mux(*link);
    BrowserPhongPreviewOwner owner(library,card,program);
    LibraryVolunteerLane worker(library,router,bulk_mux,account,target,program,
        [&](const auto& slot){return owner.prepare(slot);},[&](const auto& slot,const auto& output){return owner.admit(slot,output);});
    if(!worker.enroll())return 11;
    const std::uint64_t shape[]{1,10},ticket_shape[]{7};
    const auto submit=[&](std::uint64_t generation) {
        pins.send(0,nodus_tensor_create(NODUS_DTYPE_U64,2,shape));const auto ticket=nodus_tensor_create(NODUS_DTYPE_U64,1,ticket_shape);
        const std::array<std::uint64_t,7> order{card,order_address,1,generation,0,0,program};
        nodus_tensor_write(ticket,0,order.data(),sizeof(order));run(library,ticket,true);
    };
    const auto settled=[&](std::uint64_t generation) {
        for(auto end=std::chrono::steady_clock::now()+std::chrono::seconds(40);std::chrono::steady_clock::now()<end;) {
            if(!pins.outputs[2].empty()) {const auto batch=pins.take<std::uint64_t>(2);run(worker,batch,false);run(library,batch,true);}
            else run(worker,0,false);
            if(!pins.outputs[library.settled_pin()].empty()) {
                const auto receipt=pins.take<Library::Settled>(library.settled_pin());return receipt[2]==generation && !receipt[3];
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    };
    submit(work_id);if(!settled(work_id))return 12;
    auto pixels=library.borrow_cpu_region(card,result_address,0,draw.result.capacity,false,true,true);
    std::size_t drawn=0;
    const auto* rgba=static_cast<const std::uint8_t*>(pixels.data());
    for(std::size_t i=0;i<draw.result.capacity;i+=4)if(rgba[i]||rgba[i+1]||rgba[i+2])++drawn;
    if(!drawn)return 13;
    pixels=Library::CpuLoan{};
    // The second actual library loan uses its same acknowledged browser
    // geometry/materials, dispatching only the draw matrices and dimensions.
    draw.writes=0;if(!request(Library::Operation::Write,order_address,&draw,sizeof(draw)))return 14;
    submit(work_id+1);if(!settled(work_id+1))return 15;
    const auto observed=library.work_performance(Library::ExecutionApi::Volunteer,target-1,program,1);
    for(auto end=std::chrono::steady_clock::now()+std::chrono::milliseconds(300);std::chrono::steady_clock::now()<end;) {link->poll();std::this_thread::sleep_for(std::chrono::milliseconds(2));}
    std::printf("PASS: browser rendered %zu actual Studio pixels; two native receipts, resident second draw, measured %llu ns.\n",drawn,
                static_cast<unsigned long long>(observed?observed->average_total_ns:0));
    worker.shutdown();library.shutdown();return observed && observed->samples==2?0:16;
}

#include "house/archive_gl_replay_dispatch.h"
#include "tensor_state_library_tool.h"
#include "value_types.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house_row_test_ports.h"
#include <memory>
#include <cstdio>
#include <cstdlib>
#if defined(_WIN32)
#include <stdlib.h>
#endif

using namespace studio::machines;
using Library=nodus::gpu::TensorStateLibraryTool;

int main() {
#if defined(_WIN32)
    _set_error_mode(_OUT_TO_STDERR);
#endif
    constexpr std::uint64_t card=11,process=1,address=101,program=71;
    constexpr std::size_t capacity=sizeof(ArchiveReplayEventHeader)+sizeof(ArchiveReplayTerminal);
    Library library(16ull<<20,{},false);
    library.configure_worker_ports({Library::kCpuTarget});
    library.configure_program_targets({{program,{Library::kCpuTarget}}});
    library.configure_order_ports({"archive replay"});
    library.initialize({});
    const int settled_pin=library.settled_pin();
    house_test::Ports native;
    native.available[1]=native.available[2]=native.available[settled_pin]=true;
    const auto library_run=[&](std::uint64_t token) {
        native.send(settled_pin+1,token);
        RawStackFrame frame{};
        raw_stack_init_frame(frame,4096);
        ToolStackContext context{};
        context.stack.raw=&frame;
        context.row_ports=&native.access;
        library.execute_stack(context);
        assert(context.succeeded);
        raw_stack_free_mask(frame);
        if(frame.backend)gp_mem_backend_release(frame.backend);
    };
    const auto request=[&](Library::Operation op,std::uint64_t at,std::size_t bytes,std::uint64_t quota=0) {
        const std::array<std::uint64_t,Library::kRequestWords> words{std::uint64_t(op),card,process,at,quota};
        const std::uint64_t shape[]{sizeof(words)+bytes};
        const auto token=nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
        assert(token && nodus_tensor_write(token,0,words.data(),sizeof(words))==sizeof(words));
        if(bytes) {
            const std::vector<std::uint8_t> clean(bytes);
            assert(nodus_tensor_write(token,sizeof(words),clean.data(),bytes)==std::int64_t(bytes));
        }
        return token;
    };
    library_run(request(Library::Operation::Card,0,0,1u<<20));
    assert(native.take<Library::Settled>(settled_pin)[3]==0);
    library_run(request(Library::Operation::Write,address,capacity));
    assert(native.take<Library::Settled>(settled_pin)[3]==0);

    auto dispatch=std::unique_ptr<ITool>(make_archive_gl_replay_dispatch());
    MemoryOutputArchive config;
    assert((ArchiveGlReplayDispatchSettings{card,process,address,capacity,program,81,99}.serialize(config)));
    MemoryInputArchive settings(config.bytes);
    assert(dispatch->deserialize(settings));
    house_test::Ports pins;
    pins.available[3]=true;
    const ArchiveReplayRegion region{card,900,64,128};
    ArchiveReplayTerminal terminal{};
    terminal.receipt.order.card=card;
    terminal.receipt.status=ArchiveReplayStatus::complete;
    terminal.pose_bytes=64;terminal.mesh_bytes=128;
    pins.send(0,archive_replay_event_tensor(ArchiveReplayEventKind::region,region));
    pins.send(0,archive_replay_event_tensor(ArchiveReplayEventKind::receipt,terminal,2));
    pins.run(*dispatch);
    assert(pins.inputs[0].size()==2 && pins.outputs[1].empty());
    pins.available[1]=true;
    const auto execute_event=[&](std::uint64_t generation,ArchiveReplayEventKind kind,std::uint64_t status) {
        pins.run(*dispatch);
        const auto store=pins.take<std::uint64_t>(1);
        std::array<std::uint64_t,Library::kRequestWords> words{};
        assert(nodus_tensor_read(store,0,words.data(),sizeof(words))==sizeof(words));
        assert(words[0]==std::uint64_t(Library::Operation::WriteRegion) && words[3]==address && !words[4]);
        pins.run(*dispatch);
        assert(pins.outputs[1].empty() && pins.outputs[3].empty());
        library_run(store);
        const auto accepted=native.take<Library::Settled>(settled_pin);
        assert(accepted[0]==card && accepted[1]==address && !accepted[2] && !accepted[3]);
        {
            auto loan=library.borrow_cpu(card,address,false);
            assert(loan);
            ArchiveReplayEventHeader header{};
            std::memcpy(&header,loan.data(),sizeof(header));
            assert(header.kind==kind && valid_archive_replay_event(header,sizeof(header)+header.bytes));
        }
        pins.send(2,accepted);
        pins.run(*dispatch);
        const auto work=pins.take<std::uint64_t>(1);
        std::array<std::uint64_t,7> ticket{};
        assert(nodus_tensor_read(work,0,ticket.data(),sizeof(ticket))==sizeof(ticket));
        assert(ticket[0]==card && ticket[1]==address && ticket[3]==generation && !ticket[5] && ticket[6]==program);
        pins.run(*dispatch);
        assert(pins.outputs[1].empty() && pins.outputs[3].empty());
        const std::uint64_t shape[]{1,10};
        native.send(0,nodus_tensor_create(NODUS_DTYPE_U64,2,shape));
        library_run(work);
        const auto batch=native.take<std::uint64_t>(2);
        std::array<std::uint64_t,10> slot{};
        assert(nodus_tensor_read(batch,0,slot.data(),sizeof(slot))==sizeof(slot));
        assert(slot[0]==7 && slot[4]==generation && slot[6]==Library::kCpuTarget && slot[7]==program);
        // CPU fixture supplies a regular worker receipt, not a real GL identity.
        slot={9,status,Library::kCpuTarget,1,10,generation,address,0,10,status?0ull:1ull};
        assert(nodus_tensor_write(batch,0,slot.data(),sizeof(slot))==sizeof(slot));
        library_run(batch);
        const auto done=native.take<Library::Settled>(settled_pin);
        assert(done[0]==card && done[1]==address && done[2]==generation && done[3]==status);
        pins.send(2,done);
        pins.run(*dispatch);
        while(!native.outputs[1].empty())nodus_tensor_destroy(native.take<std::uint64_t>(1));
    };
    execute_event(81,ArchiveReplayEventKind::region,0);
    assert(pins.outputs[3].empty());
    execute_event(82,ArchiveReplayEventKind::receipt,0);
    pins.run(*dispatch);
    const auto completed=pins.take<ArchiveReplayTerminal>(3);
    assert(completed.receipt.status==ArchiveReplayStatus::complete && completed.pose_bytes==64);

    // A real terminal work failure cannot become an accepted source receipt.
    pins.send(0,archive_replay_event_tensor(ArchiveReplayEventKind::receipt,terminal,2));
    execute_event(83,ArchiveReplayEventKind::receipt,Library::kTerminalWorkFailure);
    pins.run(*dispatch);
    const auto rejected=pins.take<ArchiveReplayTerminal>(3);
    assert(rejected.receipt.status==ArchiveReplayStatus::gl_rejected &&
           rejected.receipt.library_status==Library::kTerminalWorkFailure);
    library.shutdown();
}
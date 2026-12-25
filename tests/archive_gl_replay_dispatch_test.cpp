#include "house/archive_gl_replay_dispatch.h"
#include "house/archive_variant_result.h"
#include "tensor_state_library_tool.h"
#include "gpu_work_row_tool.h"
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
    library.configure_order_ports({"legacy", "archive replay", "other"});
    assert(library.configure_order_replies({{1,"archive settled"},{2,"other settled"}}));
    library.initialize({});
    const int settled_pin=library.settled_pin();
    const int archive_pin=settled_pin+4,other_pin=settled_pin+5;
    house_test::Ports native;
    native.available[1]=native.available[2]=native.available[settled_pin]=native.available[archive_pin]=native.available[other_pin]=true;
    const auto library_run=[&](std::uint64_t token,int lane=1) {
        if(token)native.send(settled_pin+1+lane,token);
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
    assert(native.take<Library::Settled>(archive_pin)[3]==0);
    library_run(request(Library::Operation::Allocate,address,0,capacity));
    assert(native.take<Library::Settled>(archive_pin)[3]==0);
    assert(library.borrow_cpu(card,address,false).bytes()==capacity);
    native.available[archive_pin]=false;
    library_run(request(Library::Operation::Status,0,0));
    assert(native.outputs[archive_pin].empty());
    library_run(request(Library::Operation::Status,0,0),2);
    assert(native.take<Library::Settled>(other_pin)[3]==0);
    library_run(request(Library::Operation::Status,0,0),0);
    assert(native.take<Library::Settled>(settled_pin)[3]==0);
    native.available[archive_pin]=true;
    library_run(0);
    assert(native.take<Library::Settled>(archive_pin)[3]==0);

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
    const auto execute_event=[&](std::uint64_t generation,ArchiveReplayEventKind kind,std::uint64_t status,std::function<void()> before_receipt={}) {
        pins.run(*dispatch);
        const auto store=pins.take<std::uint64_t>(1);
        std::array<std::uint64_t,Library::kRequestWords> words{};
        assert(nodus_tensor_read(store,0,words.data(),sizeof(words))==sizeof(words));
        assert(words[0]==std::uint64_t(Library::Operation::WriteRegion) && words[3]==address && !words[4]);
        pins.run(*dispatch);
        assert(pins.outputs[1].empty() && pins.outputs[3].empty());
        library_run(store);
        const auto accepted=native.take<Library::Settled>(archive_pin);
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
        const std::uint64_t shape[]{1,nodus::gpu::VolunteerSlots::kWords};
        native.send(0,nodus_tensor_create(NODUS_DTYPE_U64,2,shape));
        library_run(work);
        const auto batch=native.take<std::uint64_t>(2);
        std::array<std::uint64_t,nodus::gpu::VolunteerSlots::kWords> slot{};
        assert(nodus_tensor_read(batch,0,slot.data(),sizeof(slot))==sizeof(slot));
        assert(slot[0]==nodus::gpu::VolunteerSlots::kWork && slot[4]==generation && slot[6]==Library::kCpuTarget && slot[7]==program);
        if(before_receipt)before_receipt();
        // CPU fixture supplies a regular worker receipt, not a real GL identity.
        slot={nodus::gpu::VolunteerSlots::kReceipt,status,Library::kCpuTarget,1,10,generation,address,0,10,status?0ull:1ull};
        assert(nodus_tensor_write(batch,0,slot.data(),sizeof(slot))==sizeof(slot));
        library_run(batch);
        const auto done=native.take<Library::Settled>(archive_pin);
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
    // The bound path reads the actual library-owned result after the matching
    // worker settles. A blocked VCR port preserves the one owned frame and
    // prevents another event from overwriting the result range.
    constexpr std::uint64_t result_address=102;
    library_run(request(Library::Operation::Write,result_address,sizeof(PanoramaVariantFrame)));
    assert(native.take<Library::Settled>(archive_pin)[3]==0);
    const ArchiveReplayBinding binding{result_address,0,sizeof(PanoramaVariantFrame)};
    dispatch.reset(make_archive_gl_replay_dispatch([&](const ArchiveRefinementSource& source,std::uint64_t generation) {
        return take_archive_variant_result(library,card,binding,source,generation);
    }));
    MemoryInputArchive bound_config(config.bytes);
    assert(dispatch->deserialize(bound_config) && dispatch->row_port_count()==5);
    auto& source=terminal.receipt.order.target;
    source.request={{{42,0},1,0},4,2};
    source.eye={1.,2.,3.};source.room=-1;source.geometry={11,12};
    pins.send(0,archive_replay_event_tensor(ArchiveReplayEventKind::receipt,terminal,2));
    pins.run(*dispatch);
    assert(pins.inputs[0].size()==1 && pins.outputs[1].empty());
    pins.available[4]=true;
    std::uint64_t pixel_token{};
    execute_event(81,ArchiveReplayEventKind::receipt,0,[&] {
        const std::uint64_t shape[]{2,4,4};
        pixel_token=nodus_tensor_create(NODUS_DTYPE_U8,3,shape);
        PanoramaVariantFrame variant{};
        variant.variant=source.request.variant;
        variant.exposure.frame={{42,source.eye,source.room,4,2},pixel_token,81};
        variant.exposure.environment=source.environment;variant.exposure.geometry=source.geometry;
        assert(!write_archive_variant_result(library,card,binding,variant,source,82));
        assert(write_archive_variant_result(library,card,binding,variant,source,81));
        assert(!write_archive_variant_result(library,card,binding,variant,source,81));
        pins.available[4]=false;
    });
    pins.send(0,archive_replay_event_tensor(ArchiveReplayEventKind::receipt,terminal,2));
    pins.run(*dispatch);
    assert(pins.outputs[4].empty() && pins.outputs[3].empty() && pins.inputs[0].size()==1);
    pins.available[4]=true;
    pins.run(*dispatch);
    const auto variant=pins.take<PanoramaVariantFrame>(4);
    const auto actual=pins.take<ArchiveReplayTerminal>(3);
    assert(variant.exposure.frame.pixels==pixel_token && actual.receipt.status==ArchiveReplayStatus::complete);
    nodus_tensor_destroy(pixel_token);
    // A settlement that has no matching output does not advertise a render.
    execute_event(82,ArchiveReplayEventKind::receipt,0);
    pins.run(*dispatch);
    assert(pins.outputs[4].empty());
    assert(pins.take<ArchiveReplayTerminal>(3).receipt.status==ArchiveReplayStatus::gl_rejected);
    library.shutdown();
}

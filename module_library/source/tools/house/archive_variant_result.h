#pragma once
#include "archive_replay.h"
#include "tensor_state_library_tool.h"

namespace studio::machines {
// A single result range belongs to one archive volunteer/dispatch lane.
// The settled work id is its existing FIFO ownership transfer.
inline bool valid_archive_variant_result(const PanoramaVariantFrame& frame,const ArchiveRefinementSource& source,
                                         std::uint64_t generation) {
    const auto& held=frame.exposure.frame;
    const auto& expected=source.request;
    NodusTensorDesc pixels{};
    return generation && frame.variant.node.take_ticket==expected.variant.node.take_ticket &&
        frame.variant.node.frame_ordinal==expected.variant.node.frame_ordinal &&
        frame.variant.quality==expected.variant.quality && frame.variant.exposure_variant==expected.variant.exposure_variant &&
        held.request.ticket==expected.variant.node.take_ticket && held.request.eye==source.eye &&
        held.request.room==source.room && held.request.width==expected.width && held.request.height==expected.height &&
        held.render_generation==generation &&
        frame.exposure.geometry.source_stream==source.geometry.source_stream && frame.exposure.geometry.sequence==source.geometry.sequence &&
        !std::memcmp(&frame.exposure.environment,&source.environment,sizeof(RecordedSky)) &&
        held.pixels && nodus_tensor_describe(held.pixels,&pixels)==NODUS_OK && pixels.dtype==NODUS_DTYPE_U8 &&
        pixels.rank==3 && pixels.shape[0]==expected.height && pixels.shape[1]==expected.width && pixels.shape[2]==4;
}
inline bool valid_archive_variant_binding(const ArchiveReplayBinding& binding) {
    return binding.address && binding.offset<=SIZE_MAX-sizeof(PanoramaVariantFrame) &&
           binding.capacity>=sizeof(PanoramaVariantFrame);
}
inline nodus::gpu::TensorStateLibraryTool::CpuLoan archive_variant_result_loan(
    nodus::gpu::TensorStateLibraryTool& library,std::uint64_t card,const ArchiveReplayBinding& binding) {
    if(!valid_archive_variant_binding(binding))return {};
    return library.borrow_cpu_region(card,binding.address,std::size_t(binding.offset),sizeof(PanoramaVariantFrame),true,true,true);
}
inline bool write_archive_variant_result(nodus::gpu::TensorStateLibraryTool& library,std::uint64_t card,
    const ArchiveReplayBinding& binding,const PanoramaVariantFrame& frame,const ArchiveRefinementSource& source,
    std::uint64_t generation) {
    if(!valid_archive_variant_result(frame,source,generation))return false;
    auto loan=archive_variant_result_loan(library,card,binding);
    if(!loan)return false;
    PanoramaVariantFrame prior{};
    std::memcpy(&prior,loan.data(),sizeof(prior));
    if(prior.exposure.frame.pixels)return false;
    std::memcpy(loan.data(),&frame,sizeof(frame));
    return true;
}
inline std::optional<PanoramaVariantFrame> take_archive_variant_result(nodus::gpu::TensorStateLibraryTool& library,
    std::uint64_t card,const ArchiveReplayBinding& binding,const ArchiveRefinementSource& source,std::uint64_t generation) {
    auto loan=archive_variant_result_loan(library,card,binding);
    if(!loan)return {};
    PanoramaVariantFrame frame{};
    std::memcpy(&frame,loan.data(),sizeof(frame));
    std::memset(loan.data(),0,sizeof(frame));
    if(!valid_archive_variant_result(frame,source,generation)) {
        if(frame.exposure.frame.pixels)nodus_tensor_destroy(frame.exposure.frame.pixels);
        return {};
    }
    return frame;
}
inline void discard_archive_variant_result(nodus::gpu::TensorStateLibraryTool& library,std::uint64_t card,
    const ArchiveReplayBinding& binding) {
    auto loan=archive_variant_result_loan(library,card,binding);
    if(!loan)return;
    PanoramaVariantFrame frame{};
    std::memcpy(&frame,loan.data(),sizeof(frame));
    std::memset(loan.data(),0,sizeof(frame));
    if(frame.exposure.frame.pixels)nodus_tensor_destroy(frame.exposure.frame.pixels);
}
}

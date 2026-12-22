#pragma once
#include "archive_replay.h"
#include "archive_gl_geometry_views.h"
#include "tensor_state_library_tool.h"

namespace studio::machines {
// The library owns these native buffers. The current, registered assigned
// OpenGL manager lane alone can consume accepted replay events and views.
struct ArchiveGlReplayResult {
    ArchiveReplayTerminal terminal{};
    std::optional<ArchiveGlGeometryViews> geometry;
};
class ArchiveGlReplayOwner {
public:
    ArchiveGlReplayOwner(nodus::gpu::TensorStateLibraryTool& library,std::uint64_t card,std::uint64_t target,
                         const gp_gl_compute_context& context,const gp_mem_backend_opengl_limits& limits)
        :library_(library),card_(card),context_id_(context.context_id) {
        const auto expected=library.device_identity(target);
        nodus::gpu::OpenGLDeviceIdentity actual{};
        if(!expected || nodus::gpu::query_opengl_device_identity(context,actual)!=nodus::gpu::OpenGLIdentityStatus::available ||
           actual.adapter!=expected->adapter || actual.node_mask!=expected->node_mask ||
           gp_mem_backend_get_registered_gl_context(context.context_id)!=context.context_id)
            throw std::runtime_error("Archive GL owner lacks the library-selected registered context");
        bank_=std::make_unique<nodus::gpu::TensorStateLibraryTool::OpenGLBank>(library,card,std::size_t(target-1),context,limits);
    }
    ArchiveGlReplayOwner(const ArchiveGlReplayOwner&)=delete;
    ArchiveGlReplayOwner& operator=(const ArchiveGlReplayOwner&)=delete;

    std::optional<ArchiveGlReplayResult> accept(std::span<const std::uint8_t> bytes) {
        ArchiveReplayEventHeader header{};
        if(bytes.size()<sizeof(header))throw std::runtime_error("Incomplete archive GL event");
        std::memcpy(&header,bytes.data(),sizeof(header));
        if(!valid_archive_replay_event(header,bytes.size()))throw std::runtime_error("Invalid archive GL event");
        if(header.kind==ArchiveReplayEventKind::region) {
            ArchiveReplayRegion region{};
            std::memcpy(&region,bytes.data()+sizeof(header),sizeof(region));
            if(region.card!=card_ || !region.address || !region.bytes || region.offset>SIZE_MAX ||
               region.bytes>SIZE_MAX-region.offset)throw std::runtime_error("Invalid archive GL input region");
            if(!rejected_) {
                try {
                    const nodus::gpu::VulkanStateBank::Range range{std::size_t(region.offset),std::size_t(region.offset+region.bytes)};
                    bank_->copy_slice(region.address,std::span(&range,1));
                } catch(...) {rejected_=true;throw;}
            }
            return {};
        }
        // Only the extent-bearing terminal can supply exact geometry views.
        if(header.version!=2)throw std::runtime_error("Archive GL terminal lacks exact geometry extents");
        ArchiveGlReplayResult result{};
        std::memcpy(&result.terminal,bytes.data()+sizeof(header),sizeof(result.terminal));
        auto& receipt=result.terminal.receipt;
        if(receipt.order.card!=card_)throw std::runtime_error("Archive GL terminal belongs to another library card");
        if(!rejected_ && receipt.status==ArchiveReplayStatus::complete) {
            try {result.geometry=geometry(result.terminal);}
            catch(...) {receipt.status=ArchiveReplayStatus::gl_rejected;}
        } else if(rejected_ && receipt.status==ArchiveReplayStatus::complete)receipt.status=ArchiveReplayStatus::gl_rejected;
        // This is the actual outcome of the accepted region sequence, not a
        // separate cache flag. The next order starts after its terminal receipt.
        rejected_=false;
        return result;
    }

    // CPU draw metadata (pose-space bounds, glass ordering, and optional
    // authored mesh bounds) is borrowed directly from the source range.
    // Keep the loan alive while a draw uses its span; never re-read GPU data.
    nodus::gpu::TensorStateLibraryTool::CpuLoan host_poses(const ArchiveReplayTerminal& source) {
        return host_geometry(source,source.receipt.order.poses,source.pose_bytes);
    }
    nodus::gpu::TensorStateLibraryTool::CpuLoan host_mesh(const ArchiveReplayTerminal& source) {
        return host_geometry(source,source.receipt.order.mesh,source.mesh_bytes);
    }
    // A typed renderer can read small producer-owned material/light inputs
    // from exactly the library range and declared input length. No GPU readback.
    std::optional<std::uint64_t> input_extent(const ArchiveReplayTerminal& source,std::uint64_t channel) {
        if(source.receipt.status!=ArchiveReplayStatus::complete || source.receipt.order.card!=card_)return {};
        const auto slot=archive_replay_slot(channel);
        if(!slot)return {};
        const auto& order=source.receipt.order;
        const auto& directory=order.input_lengths;
        const auto relative=*slot*sizeof(std::uint64_t);
        if(relative>directory.capacity || sizeof(std::uint64_t)>directory.capacity-relative ||
           directory.offset>SIZE_MAX-relative)return {};
        std::uint64_t bytes{};
        {
            const auto loan=library_.borrow_cpu_region(card_,directory.address,std::size_t(directory.offset+relative),
                                                        sizeof(bytes),false,true,true);
            if(!loan)return {};
            std::memcpy(&bytes,loan.data(),sizeof(bytes));
        }
        return bytes;
    }
    nodus::gpu::TensorStateLibraryTool::CpuLoan host_input(const ArchiveReplayTerminal& source,std::uint64_t channel) {
        const auto bytes=input_extent(source,channel);
        const auto slot=archive_replay_slot(channel);
        if(!bytes || !*bytes || !slot)return {};
        const auto& binding=source.receipt.order.inputs[*slot];
        if(!binding.address || *bytes>binding.capacity || binding.offset>SIZE_MAX || *bytes>SIZE_MAX-binding.offset)return {};
        return library_.borrow_cpu_region(card_,binding.address,std::size_t(binding.offset),std::size_t(*bytes),false,true,true);
    }
private:
    nodus::gpu::TensorStateLibraryTool::CpuLoan host_geometry(const ArchiveReplayTerminal& source,
        const ArchiveReplayBinding& binding,std::uint64_t bytes) {
        if(source.receipt.status!=ArchiveReplayStatus::complete || source.receipt.order.card!=card_ ||
           !binding.address || !bytes || bytes>binding.capacity || binding.offset>SIZE_MAX || bytes>SIZE_MAX-binding.offset)return {};
        return library_.borrow_cpu_region(card_,binding.address,std::size_t(binding.offset),std::size_t(bytes),false,true,true);
    }
    ArchiveGlGeometryViews geometry(const ArchiveReplayTerminal& source) {
        const auto& order=source.receipt.order;
        const auto& pose=order.poses;
        const auto& mesh=order.mesh;
        const auto valid=[](const ArchiveReplayBinding& b,std::uint64_t bytes) {
            return b.address && bytes && bytes<=b.capacity && b.offset<=SIZE_MAX && bytes<=SIZE_MAX-b.offset;
        };
        if(order.resident_package!=order.target.package || !valid(pose,source.pose_bytes) || !valid(mesh,source.mesh_bytes))
            throw std::runtime_error("Invalid exact archive GL geometry extents");
        ArchiveGlGeometryViews result{};
        result.context_id=context_id_;
        if(pose.address==mesh.address) {
            const auto first=std::min(pose.offset,mesh.offset);
            const auto last=std::max(pose.offset+source.pose_bytes,mesh.offset+source.mesh_bytes);
            const auto resident=last-first;
            result.poses=bank_->view(pose.address,std::size_t(pose.offset),std::size_t(source.pose_bytes),std::size_t(first),std::size_t(resident));
            result.mesh=bank_->view(mesh.address,std::size_t(mesh.offset),std::size_t(source.mesh_bytes),std::size_t(first),std::size_t(resident));
        } else {
            result.poses=bank_->view(pose.address,std::size_t(pose.offset),std::size_t(source.pose_bytes),
                                     std::size_t(pose.offset),std::size_t(source.pose_bytes));
            result.mesh=bank_->view(mesh.address,std::size_t(mesh.offset),std::size_t(source.mesh_bytes),
                                    std::size_t(mesh.offset),std::size_t(source.mesh_bytes));
        }
        return result;
    }
    nodus::gpu::TensorStateLibraryTool& library_;
    std::uint64_t card_{};
    std::uintptr_t context_id_{};
    std::unique_ptr<nodus::gpu::TensorStateLibraryTool::OpenGLBank> bank_;
    bool rejected_{};
};
}
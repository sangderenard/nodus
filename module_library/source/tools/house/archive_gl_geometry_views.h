#pragma once
#include "kernel_opengl_runner.h"
#include "mem_backend.h"
#include <cstdint>
#include <limits>

namespace studio::machines {
// Process-local views issued by the actual library GL owner. These never go
// on a graph edge, over REST or into a saved canvas.
struct ArchiveGlGeometryViews {
    std::uintptr_t context_id{};
    gp_gl_storage_binding poses{},mesh{};
};
inline bool checked_archive_geometry_views(const ArchiveGlGeometryViews& views,const gp_gl_compute_context& context,
                                           std::uint64_t vertices,std::uint64_t authored_poses) {
    constexpr std::size_t vertex_bytes=6*sizeof(float),pose_bytes=16*sizeof(float);
    const auto maximum=std::uint64_t(std::numeric_limits<std::intptr_t>::max());
    if(!context.context_id || views.context_id!=context.context_id || !context.current_context ||
       context.current_context(context.user)!=context.context_id ||
       gp_mem_backend_get_registered_gl_context(context.context_id)!=context.context_id ||
       !vertices || vertices>maximum/vertex_bytes || authored_poses>maximum/pose_bytes)return false;
    const auto valid=[&](const gp_gl_storage_binding& binding) {
        return binding.buffer && binding.bytes && binding.offset<=maximum &&
            binding.bytes<=maximum-binding.offset;
    };
    return valid(views.mesh) && valid(views.poses) &&
        views.mesh.bytes==vertices*vertex_bytes && views.mesh.offset%alignof(float)==0 &&
        views.poses.bytes%pose_bytes==0 && views.poses.offset%alignof(float)==0 &&
        views.poses.bytes>=authored_poses*pose_bytes;
}
}
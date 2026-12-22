#pragma once
#include "archive_workspace.h"
#include "mem_backend_opengl.h"
#include "opengl_protected_process.h"

namespace studio::machines {
struct ArchiveLibrarySessionSettings {
    std::vector<std::uint8_t> library_settings;
    ArchiveWorkspaceSettings workspace;
    std::string job,dispatch;
    std::uint64_t target{},program{};
    gp_mem_backend_opengl_limits limits{};
    nodus::gpu::ProtectedContextPolicy policy{nodus::gpu::ProtectedContextPolicy::RequireNvAffinity};
    bool valid() const {
        return !library_settings.empty() && workspace.valid() && !job.empty() && !dispatch.empty() &&
            job!=dispatch && target && target<=workspace.gpu_quota.size() && program &&
            limits.max_buffer_bytes && limits.max_total_bytes && limits.max_buffers &&
            limits.max_total_bytes<=workspace.gpu_quota[target-1] &&
            (policy==nodus::gpu::ProtectedContextPolicy::RequireNvAffinity ||
             policy==nodus::gpu::ProtectedContextPolicy::VerifiedDefaultDc);
    }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return valid() && house::open_settings(w,house::magic("ARLS"),1) && w(library_settings).ok &&
            workspace.serialize(out) && w(job)(dispatch)(target)(program)(limits)(policy).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        return house::open_settings(r,house::magic("ARLS"),1) && r(library_settings).ok &&
            workspace.deserialize(in) && r(job)(dispatch)(target)(program)(limits)(policy).ok && valid();
    }
};
}

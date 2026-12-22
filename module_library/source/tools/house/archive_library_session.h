#pragma once
#include "archive_workspace.h"
#include "mem_backend_opengl.h"
#include "opengl_protected_process.h"
#include "browser_phong_preview_settings.h"

namespace studio::machines {
struct ArchiveLibrarySessionSettings {
    std::vector<std::uint8_t> library_settings;
    ArchiveWorkspaceSettings workspace;
    std::string job,dispatch;
    std::uint64_t target{},program{};
    gp_mem_backend_opengl_limits limits{};
    nodus::gpu::ProtectedContextPolicy policy{nodus::gpu::ProtectedContextPolicy::RequireNvAffinity};
    std::optional<BrowserPreviewHostSettings> browser;
    bool valid() const {
        return !library_settings.empty() && workspace.valid() && !job.empty() && !dispatch.empty() &&
            job!=dispatch && target && target<=workspace.gpu_quota.size() && program &&
            limits.max_buffer_bytes && limits.max_total_bytes && limits.max_buffers &&
            limits.max_total_bytes<=workspace.gpu_quota[target-1] &&
            (policy==nodus::gpu::ProtectedContextPolicy::RequireNvAffinity ||
             policy==nodus::gpu::ProtectedContextPolicy::VerifiedDefaultDc) && (!browser || browser->valid());
    }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return valid() && house::open_settings(w,house::magic("ARLS"),browser?2:1) && w(library_settings).ok &&
            workspace.serialize(out) && w(job)(dispatch)(target)(program)(limits)(policy).ok && (!browser || browser->serialize(out));
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t magic{},version{};browser.reset();
        if(!r(magic)(version).ok || magic!=house::magic("ARLS") || (version!=1 && version!=2) || !r(library_settings).ok ||
           !workspace.deserialize(in) || !r(job)(dispatch)(target)(program)(limits)(policy).ok)return false;
        if(version==2) {browser.emplace();if(!browser->deserialize(in))return false;}
        return valid();
    }
};
}

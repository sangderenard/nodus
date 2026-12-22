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
    std::vector<std::uint64_t> candidate_targets;
    bool valid() const {
        return !library_settings.empty() && workspace.valid() && !job.empty() && !dispatch.empty() &&
            job!=dispatch && program &&
            limits.max_buffer_bytes && limits.max_total_bytes && limits.max_buffers &&
            (candidate_targets.empty()?target && target<=workspace.gpu_quota.size() && limits.max_total_bytes<=workspace.gpu_quota[target-1]:
             !target && workspace.program==program && limits.max_total_bytes<=workspace.program_gpu_quota &&
             std::ranges::all_of(candidate_targets,[&](auto candidate){return candidate && candidate<=workspace.gpu_quota.size();})) &&
            (policy==nodus::gpu::ProtectedContextPolicy::RequireNvAffinity ||
             policy==nodus::gpu::ProtectedContextPolicy::VerifiedDefaultDc) && (!browser || browser->valid());
    }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        const auto version=candidate_targets.empty()?(browser?2u:1u):3u;
        return valid() && house::open_settings(w,house::magic("ARLS"),version) && w(library_settings).ok &&
            workspace.serialize(out) && w(job)(dispatch)(target)(program)(limits)(policy).ok &&
            (version<3 || w(candidate_targets)(bool(browser)).ok) && (!browser || browser->serialize(out));
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t magic{},version{};browser.reset();candidate_targets.clear();
        if(!r(magic)(version).ok || magic!=house::magic("ARLS") || (version<1 || version>3) || !r(library_settings).ok ||
           !workspace.deserialize(in) || !r(job)(dispatch)(target)(program)(limits)(policy).ok)return false;
        bool with_browser=version==2;
        if(version==3 && (!r(candidate_targets)(with_browser).ok || candidate_targets.empty()))return false;
        if(with_browser) {browser.emplace();if(!browser->deserialize(in))return false;}
        return valid();
    }
};
}

#pragma once
#include "archive_replay.h"
#include <algorithm>

namespace studio::machines {
// Saved native allocation contract for one replay lane. Its fixed addresses
// belong to the declared card; the existing library admits every allocation.
struct ArchiveWorkspaceSettings {
    std::string archive;
    std::uint64_t card{},process{},base{},ram_quota{};
    std::array<std::uint64_t,3> gpu_quota{};
    std::uint64_t program{},program_gpu_quota{};
    bool valid() const {
        return !archive.empty() && card && process && base && ram_quota &&
            base<=UINT64_MAX-(archive_replay_inputs+4) && bool(program)==bool(program_gpu_quota) &&
            (!program || std::ranges::none_of(gpu_quota,[](auto q){return q!=0;}));
    }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return valid() && house::open_settings(w,house::magic("ARWS"),program?2:1) &&
            w(archive)(card)(process)(base)(ram_quota)(gpu_quota).ok && (!program || w(program)(program_gpu_quota).ok);
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t tag{},version{};program=program_gpu_quota=0;
        return r(tag)(version).ok && tag==house::magic("ARWS") && (version==1 || version==2) &&
            r(archive)(card)(process)(base)(ram_quota)(gpu_quota).ok && (version==1 || r(program)(program_gpu_quota).ok) && valid();
    }
    std::uint64_t event_address() const{return base+3;}
    ArchiveReplayBinding variant_result() const{return {base+4,0,sizeof(PanoramaVariantFrame)};}
};
ITool* make_archive_workspace();
}

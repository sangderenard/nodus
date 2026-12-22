#pragma once
#include "archive_replay.h"

namespace studio::machines {
// Saved native allocation contract for one replay lane. Its fixed addresses
// belong to the declared card; the existing library admits every allocation.
struct ArchiveWorkspaceSettings {
    std::string archive;
    std::uint64_t card{},process{},base{},ram_quota{};
    std::array<std::uint64_t,3> gpu_quota{};
    bool valid() const {
        return !archive.empty() && card && process && base && ram_quota &&
            base<=UINT64_MAX-(archive_replay_inputs+4);
    }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return valid() && house::open_settings(w,house::magic("ARWS"),1) &&
            w(archive)(card)(process)(base)(ram_quota)(gpu_quota).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        return house::open_settings(r,house::magic("ARWS"),1) &&
            r(archive)(card)(process)(base)(ram_quota)(gpu_quota).ok && valid();
    }
    std::uint64_t event_address() const{return base+3;}
    ArchiveReplayBinding variant_result() const{return {base+4,0,sizeof(PanoramaVariantFrame)};}
};
ITool* make_archive_workspace();
}

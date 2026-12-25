#pragma once
#include "archive_replay.h"
#include <functional>

namespace studio::machines {
// The native session owner supplies the event buffer and its ordinary
// volunteer program/work-id range. No worker or device is selected here.
struct ArchiveGlReplayDispatchSettings {
    std::uint64_t card{},process{},address{},capacity{},program{},first_generation{},last_generation{};
    std::string bound_id;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        const auto version=bound_id.empty()?1u:2u;
        return house::open_settings(w,house::magic("ARGL"),version) &&
            w(card)(process)(address)(capacity)(program)(first_generation)(last_generation).ok &&
            (version==1 || w(bound_id).ok);
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t magic{},version{};bound_id.clear();
        return r(magic)(version).ok && magic==house::magic("ARGL") && (version==1 || version==2) &&
            r(card)(process)(address)(capacity)(program)(first_generation)(last_generation).ok &&
            card && process && address && program && last_generation &&
            (!first_generation || first_generation<=last_generation || first_generation-last_generation==1) &&
            capacity>=sizeof(ArchiveReplayEventHeader)+sizeof(ArchiveReplayTerminal) &&
            (version==1 || (r(bound_id).ok && !bound_id.empty()));
    }
};
ITool* make_archive_gl_replay_dispatch();
// The bound session supplies its actual library result extent. The ordinary
// plugin retains its original four-port contract.
using ArchiveVariantTake=std::function<std::optional<PanoramaVariantFrame>(const ArchiveRefinementSource&,std::uint64_t)>;
ITool* make_archive_gl_replay_dispatch(ArchiveVariantTake take);
}
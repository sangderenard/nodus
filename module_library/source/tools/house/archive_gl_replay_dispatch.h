#pragma once
#include "archive_replay.h"
#include <functional>

namespace studio::machines {
// The native session owner supplies the event buffer and its ordinary
// volunteer program/work-id range. No worker or device is selected here.
struct ArchiveGlReplayDispatchSettings {
    std::uint64_t card{},process{},address{},capacity{},program{},first_generation{},last_generation{};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("ARGL"),1) &&
            w(card)(process)(address)(capacity)(program)(first_generation)(last_generation).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        return house::open_settings(r,house::magic("ARGL"),1) &&
            r(card)(process)(address)(capacity)(program)(first_generation)(last_generation).ok &&
            card && process && address && program && last_generation &&
            (!first_generation || first_generation<=last_generation || first_generation-last_generation==1) &&
            capacity>=sizeof(ArchiveReplayEventHeader)+sizeof(ArchiveReplayTerminal);
    }
};
ITool* make_archive_gl_replay_dispatch();
// The bound session supplies its actual library result extent. The ordinary
// plugin retains its original four-port contract.
using ArchiveVariantTake=std::function<std::optional<PanoramaVariantFrame>(const ArchiveRefinementSource&,std::uint64_t)>;
ITool* make_archive_gl_replay_dispatch(ArchiveVariantTake take);
}
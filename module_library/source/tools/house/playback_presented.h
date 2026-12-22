#pragma once
#include "playback_signals.h"
#include "pather.h"
#include "house_map.h"
#include "vcr_capture.h"

namespace studio::machines {
struct PlaybackSettings {
    std::string directory;
    std::uint64_t identity_bytes{64}, capacity{32};
    std::vector<std::string> reserved;
    navigation::Card navigation;
    std::uint64_t next_shot_ticket{1};
    bool refinement_observation{};
    bool browser_observation{};
    bool keyed_live_mode{};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        const auto version=keyed_live_mode?5u:browser_observation?4u:refinement_observation?3u:2u;
        return house::open_settings(w,house::magic("PPLY"),version) &&
            w(directory)(identity_bytes)(capacity)(reserved)(next_shot_ticket).ok &&
            (version<3 || w(refinement_observation).ok) && (version<4 || w(browser_observation).ok) && (version<5||w(keyed_live_mode).ok) && navigation.serialize(out);
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        PlaybackSettings s;
        std::uint32_t magic{},version{};
        if (!r(magic)(version).ok || magic!=house::magic("PPLY") || (version<1 || version>5) ||
            !r(s.directory)(s.identity_bytes)(s.capacity)(s.reserved).ok || s.directory.empty() ||
            s.identity_bytes<2 || s.identity_bytes>64 || !s.capacity || s.capacity>4096 ||
            s.reserved.size()>s.capacity || (version>=2 && !r(s.next_shot_ticket).ok) ||
            (version>=3 && !r(s.refinement_observation).ok) ||
            (version==3 && !s.refinement_observation) || (version>=4 && (!r(s.browser_observation).ok || !s.browser_observation)) ||
            (version>=5&&(!r(s.keyed_live_mode).ok||!s.keyed_live_mode)) || !s.next_shot_ticket || !s.navigation.deserialize(in)) return false;
        *this=std::move(s);
        return true;
    }
};
ITool* make_playback_presented();
}

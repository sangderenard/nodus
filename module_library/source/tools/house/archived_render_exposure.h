#pragma once
#include "phong_view_packet.h"
#include <cstdint>

namespace studio::machines {
// Channel 63 is the renderer's actual selected exposure metadata in the
// existing source trailer; it fits the existing archive replay input layout.
// The selected slot is recorded by the draw that actually chooses it.
inline constexpr std::uint64_t render_selected_exposure_channel=63;
enum class ArchivedExposureKind : std::uint32_t { traversal=1, arrival=2 };
struct ArchivedRenderExposure {
    std::uint64_t frame_order{}; // selected view order; zero for default/arrival without a paired view
    std::uint32_t view_slot{};
    ArchivedExposureKind kind{};
    double ev{};
    std::uint32_t preview{},reserved{};
};
static_assert(sizeof(ArchivedRenderExposure)==32);
inline bool valid_archived_render_exposure(const ArchivedRenderExposure& exposure) {
    const bool view=exposure.view_slot==1 || exposure.view_slot==std::uint32_t(phong_bake_feed+1);
    return std::isfinite(exposure.ev) && exposure.preview<=1 && !exposure.reserved &&
        (exposure.kind==ArchivedExposureKind::traversal?view && exposure.frame_order:
         exposure.kind==ArchivedExposureKind::arrival && (view || (!exposure.view_slot && !exposure.frame_order && exposure.ev==0.)));
}
}

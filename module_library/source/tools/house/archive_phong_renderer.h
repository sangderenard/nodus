#pragma once
#include "archive_gl_replay_owner.h"

namespace studio::machines {
// Construct and destroy on the actual assigned GL manager lane, with its
// registered context current. The existing render's native VCR frame is the
// only exported value; geometry views never leave this lane.
class ArchivePhongRenderer {
public:
    virtual ~ArchivePhongRenderer()=default;
    virtual PanoramaVariantFrame draw(ArchiveGlReplayOwner& owner,const ArchiveGlReplayResult& source,
        std::uint64_t generation)=0;
};
std::unique_ptr<ArchivePhongRenderer> make_archive_phong_renderer(
    const std::filesystem::path& archive,const gp_gl_compute_context& context,
    const nodus::gpu::OpenGLDeviceIdentity& identity);
}

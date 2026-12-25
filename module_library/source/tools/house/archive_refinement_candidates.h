#pragma once
#include "archive_node.h"

namespace studio::machines {
struct ArchiveRefinementCandidateSettings {
    std::string archive;
    std::uint32_t quality{1},exposure_variant{},width{2048},height{1024};
    bool scan_completed{};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        const auto version=scan_completed?2u:1u;
        return house::open_settings(w,house::magic("ARFC"),version) &&
            w(archive)(quality)(exposure_variant)(width)(height).ok && (version==1 || w(scan_completed).ok);
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t magic{},version{};scan_completed=false;
        return r(magic)(version).ok && magic==house::magic("ARFC") && (version==1 || version==2) &&
            r(archive)(quality)(exposure_variant)(width)(height).ok && !archive.empty() &&
            quality && height && height<=4096 && width==2*height && (version==1 || (r(scan_completed).ok && scan_completed));
    }
};
// Deduplicate against a completed native variant receipt and the retained
// encoded image, not a remembered pending flag.
inline bool retained_variant(const std::filesystem::path& archive,const ArchiveRefinementRequest& request) {
    const auto directory=archive/("take-"+std::to_string(request.variant.node.take_ticket))/"variants"/
        panorama_variant_name(request.variant,request.width);
    const auto recorded=archive_node_detail::exact<RecordedPanoramaVariant>(directory/"variant.native");
    if(!recorded || recorded->magic!=house::magic("VCQV") || recorded->version!=1)return false;
    const auto& receipt=recorded->receipt;
    std::error_code error;
    return receipt.status==1 && receipt.variant.node.take_ticket==request.variant.node.take_ticket &&
        receipt.variant.node.frame_ordinal==request.variant.node.frame_ordinal &&
        receipt.variant.quality==request.variant.quality && receipt.variant.exposure_variant==request.variant.exposure_variant &&
        receipt.width==request.width && receipt.height==request.height &&
        std::filesystem::file_size(directory/"panorama.webp",error)>0 && !error;
}
ITool* make_archive_refinement_candidates();
}
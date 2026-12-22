#include "house/archive_render_input.h"
#include <chrono>

using namespace studio::machines;

int main() {
    const auto log=std::filesystem::temp_directory_path()/
        ("nodus-archive-input-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup {
        std::filesystem::path log;
        ~Cleanup(){std::error_code error;std::filesystem::remove_all(log,error);}
    } cleanup{log};
    constexpr std::uint64_t stream=11;
    const auto directory=log/"geometry-11";
    std::filesystem::create_directories(directory);
    std::ofstream packets(directory/"packets.sgd",std::ios::binary);
    std::ofstream index(directory/"packets.index",std::ios::binary);
    const auto write=[](auto& file,const auto& value){
        return bool(file.write(reinterpret_cast<const char*>(&value),sizeof(value)));
    };
    const GeometryArchiveHeader archive{house::magic("SGAR"),1,stream};
    if(!write(packets,archive) || !write(index,archive))return 1;
    const ArchivedRenderExposure exposure{123,5,ArchivedExposureKind::traversal,-2.,1,0};
    const auto bytes=std::span(reinterpret_cast<const std::uint8_t*>(&exposure),sizeof(exposure));
    const auto append=[&](std::uint64_t sequence,std::uint64_t base,std::uint64_t channel,
                          std::span<const std::uint8_t> content) {
        GeometryHeader header{};
        header.version=2;header.flags=base?0:geometry_keyframe;
        header.sequence=sequence;header.base_sequence=base;
        const std::uint64_t size=sizeof(header)+sizeof(std::uint64_t)+sizeof(GeometryRenderInputHeader)+content.size();
        const GeometryArchiveIndex entry{sequence,std::uint64_t(packets.tellp()),stream};
        const GeometryRenderInputHeader item{channel,content.size()};
        return write(packets,size) && write(packets,header) && write(packets,std::uint64_t(1)) &&
            write(packets,item) && (content.empty() || bool(packets.write(reinterpret_cast<const char*>(content.data()),content.size()))) &&
            write(index,entry);
    };
    if(!append(11,0,render_selected_exposure_channel,bytes) ||
       !append(12,11,40,bytes) ||
       !append(13,12,render_selected_exposure_channel,{}))return 2;
    packets.close();index.close();
    const auto inherited=geometry_archive_latest_input(log,{stream,12},render_selected_exposure_channel);
    if(!inherited || inherited->reference.sequence!=11 || inherited->range.bytes!=sizeof(exposure))return 3;
    const auto actual=geometry_archive_exact_input<ArchivedRenderExposure>(log,{stream,12},render_selected_exposure_channel);
    if(!actual || !valid_archived_render_exposure(*actual) || actual->frame_order!=123 || actual->ev!=-2.)return 4;
    const auto empty=geometry_archive_latest_input(log,{stream,13},render_selected_exposure_channel);
    if(!empty || empty->range.bytes || empty->reference.sequence!=13 ||
       geometry_archive_exact_input<ArchivedRenderExposure>(log,{stream,13},render_selected_exposure_channel))return 5;
    if(geometry_archive_latest_input(log,{stream,13},66) ||
       geometry_archive_latest_input(log,{stream,14},render_selected_exposure_channel))return 6;
    if(valid_archived_render_exposure({0,5,ArchivedExposureKind::traversal,-2.,1,0}) ||
       !valid_archived_render_exposure({0,0,ArchivedExposureKind::arrival,0.,1,0}))return 7;
}

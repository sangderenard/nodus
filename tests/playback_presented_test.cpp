#include "house/playback_presented.h"
#include "house/projectile_signals.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house_row_test_ports.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>

using namespace studio;
using namespace studio::machines;

int main() {
    const auto root=std::filesystem::temp_directory_path()/
        ("nodus-playback-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto take=root/"take-25";
    std::filesystem::create_directories(take);
    const RecordedCameraHeader header{house::magic("VCPF"),1,25};
    const RecordedCameraFrame recorded[]{
        {0,{1,{1.,1.65,1.},{0.,0.,1.},1,0}},
        {1,{2,{4.,4.65,1.},{0.,0.,1.},1,0}},
        {2,{}},
        {3,{4,{1.,1.65,1.},{0.,0.,1.},0,0}}
    };
    std::ofstream file(take/"camera.frames.part",std::ios::binary);
    file.write(reinterpret_cast<const char*>(&header),sizeof(header));
    file.write(reinterpret_cast<const char*>(&recorded),sizeof(recorded));
    file.close();
    assert(file);
    PlaybackSettings config;
    config.directory=root.generic_string();
    config.reserved={"Player","Resident","Bake"};
    config.capacity=8;
    config.refinement_observation=true;
    config.navigation.rooms={{"lower",{{{0,0,0},{2,0,0},{0,0,2},0}}},
                             {"upper",{{{3,3,0},{2,0,0},{0,0,2},0}}}};
    MemoryOutputArchive settings;
    assert(config.serialize(settings));
    auto row=std::unique_ptr<ITool>(make_playback_presented());
    MemoryInputArchive input(settings.bytes);
    assert(row->deserialize(input));
    house_test::Ports p;
    PlaybackPresented event{25,0,{1.,0.,0.}};
    const auto named=[&](const char* name) { event.identity.fill(0); std::copy_n(name,std::strlen(name),event.identity.begin()); };
    named("Avatar");
    p.available[1]=true;
    p.available[6]=true;
    p.send(0,event); p.run(*row); // a partial index cannot affect the map
    assert(p.outputs[1].empty() && p.outputs[6].empty());
    std::filesystem::rename(take/"camera.frames.part",take/"camera.frames");
    p.run(*row); // recorder completion by itself does not update avatar state
    assert(p.outputs[1].empty());
    p.available[1]=false;
    p.send(0,event); p.run(*row);
    assert(p.inputs[0].size()==1);
    p.available[1]=true;
    p.run(*row);
    const auto first=p.take<MapOrder>(1);
    assert(first.kind==MapOrder::occupant && first.a==0 && first.feet==Vec({1.,0.,1.}) && first.identity==event.identity);
    const auto first_node=p.take<ArchiveNodeReference>(6);
    assert(first_node.take_ticket==25 && first_node.frame_ordinal==0);
    event.frame_ordinal=1;
    named("Player"); p.send(0,event); p.run(*row);
    assert(p.outputs[1].empty());
    named("Second"); p.send(0,event); p.run(*row);
    const auto second=p.take<MapOrder>(1);
    assert(second.a==1 && std::abs(second.feet[1]-3.)<1e-9 && second.identity==event.identity);
    assert(p.take<ArchiveNodeReference>(6).frame_ordinal==1);
    event.frame_ordinal=2; p.send(0,event); p.run(*row);
    event.frame_ordinal=100; p.send(0,event); p.run(*row);
    event.frame_ordinal=3; p.send(0,event); p.run(*row); // fixed image cannot claim another look direction
    assert(p.outputs[1].empty());
    event.direction={0.,0.,1.}; p.send(0,event); p.run(*row);
    assert(p.take<MapOrder>(1).a==0);
    assert(p.take<ArchiveNodeReference>(6).frame_ordinal==3);
    event.direction={2.,0.,0.}; p.send(0,event); p.run(*row);
    assert(p.outputs[1].empty());
    // The arrival panorama is independently recorded and points to the upper room, even when
    // the final listed movie frame was lower. Free looking changes direction, not location.
    const RecordedPanoramaPose panorama{house::magic("VCPP"),1,{25,{4.,4.65,1.},1,4096,2048},7};
    std::ofstream photo(take/"panorama.pose",std::ios::binary);
    photo.write(reinterpret_cast<const char*>(&panorama),sizeof(panorama)); photo.close();
    assert(photo);
    event.frame_ordinal=playback_panorama_frame;
    event.direction={0.,1.,0.}; p.send(0,event); p.run(*row);
    assert(p.take<MapOrder>(1).a==1);
    assert(p.take<ArchiveNodeReference>(6).frame_ordinal==playback_panorama_frame);
    event.direction={0.,0.,-1.}; p.send(0,event); p.run(*row);
    assert(p.take<MapOrder>(1).a==1 && p.outputs[6].empty());
    // A use is the current displayed frame, not arbitrary historical footage or a caller-supplied world pose.
    auto use=event;use.direction={-1.,0.,0.};
    p.send(4,PlaybackEvent{PlaybackEvent::use,0,use});p.run(*row);
    assert(p.outputs[5].empty());
    p.available[5]=true;p.run(*row);
    const auto use_event=p.take<MapPlaybackEvent>(5);
    assert(use_event.kind==MapPlaybackEvent::use);
    const auto& admitted=use_event.frame;
    assert(admitted.identity==event.identity&&admitted.room==1&&admitted.eye==Vec({4.,4.65,1.})&&admitted.direction==use.direction);
    use.frame_ordinal=1;p.send(4,PlaybackEvent{PlaybackEvent::use,0,use});p.run(*row);
    assert(p.outputs[5].empty());
    use=event;use.identity.fill(0);std::copy_n("Unknown",7,use.identity.begin());
    p.send(4,PlaybackEvent{PlaybackEvent::use,0,use});p.run(*row);assert(p.outputs[5].empty());
    // A reliable shot click may follow later transient presentations. Native history
    // proves the actual frame, and the trusted recorded eye is the only origin.
    PlaybackTrigger click{};
    click.frame=event;
    click.frame.frame_ordinal=1;
    click.frame.direction={-1.,0.,0.};
    std::copy_n("test_calibre",12,click.calibre.begin());
    p.available[3]=false;
    p.send(2,click); p.run(*row);
    assert(p.inputs[2].size()==1 && p.outputs[3].empty());
    p.available[3]=true; p.run(*row);
    auto shot=p.take<ShotRequest>(3);
    assert(shot.ticket==1 && shot.eye==Vec({4.,4.65,1.}) && shot.direction==click.frame.direction && shot.calibre==click.calibre);
    p.send(2,click); p.run(*row);
    shot=p.take<ShotRequest>(3);
    assert(shot.ticket==2); // repeated clicks are separate native requests
    click.frame.frame_ordinal=100;
    p.send(2,click); p.run(*row);
    assert(p.outputs[3].empty());
    click.frame=event;
    p.send(2,click); p.run(*row);
    shot=p.take<ShotRequest>(3);
    assert(shot.ticket==3 && shot.eye==Vec({4.,4.65,1.}));
    MemoryOutputArchive next;
    assert(row->serialize(next));
    row.reset(make_playback_presented());
    MemoryInputArchive restored(next.bytes);
    assert(row->deserialize(restored));
    p.send(0,event); p.run(*row); p.take<MapOrder>(1);
    p.send(2,click); p.run(*row);
    assert(p.take<ShotRequest>(3).ticket==4);
    // The shared event lane preserves presentation, use and trigger ordering even when map output is full.
    auto ordered=event;ordered.identity.fill(0);std::copy_n("Ordered",7,ordered.identity.begin());
    ordered.frame_ordinal=0;ordered.direction={0.,0.,1.};
    p.available[5]=false;
    p.send(4,PlaybackEvent{PlaybackEvent::present,0,ordered});
    p.send(4,PlaybackEvent{PlaybackEvent::use,0,ordered});
    p.send(4,PlaybackEvent{PlaybackEvent::trigger,0,ordered,click.calibre});
    p.run(*row);assert(p.outputs[5].empty()&&p.outputs[3].empty()&&p.inputs[4].size()==2);
    p.available[5]=true;p.run(*row);
    const auto move_event=p.take<MapPlaybackEvent>(5),ordered_use=p.take<MapPlaybackEvent>(5),ordered_fire=p.take<MapPlaybackEvent>(5);
    assert(move_event.kind==MapPlaybackEvent::present&&ordered_use.kind==MapPlaybackEvent::use&&ordered_use.frame.eye==Vec({1.,1.65,1.}));
    assert(ordered_fire.kind==MapPlaybackEvent::trigger&&ordered_fire.frame.identity==ordered.identity&&
           ordered_fire.frame.eye==Vec({1.,1.65,1.})&&p.outputs[3].empty()); // inventory owns the actual shot
    config.browser_observation=true;
    config.keyed_live_mode=true;
    MemoryOutputArchive keyed_settings;
    assert(config.serialize(keyed_settings));
    row.reset(make_playback_presented());
    MemoryInputArchive keyed_input(keyed_settings.bytes);
    assert(row->deserialize(keyed_input));
    PlaybackPresented joining{};
    std::copy_n("web-player",10,joining.identity.begin());
    for (const std::uint64_t kind : {MapLiveMode::legacy,MapLiveMode::public_guest,MapLiveMode::authenticated}) {
        auto packet=playback_mode_event(PlaybackEvent::live_enter,joining,42);
        std::memcpy(packet.calibre.data()+sizeof(std::uint64_t),&kind,sizeof(kind));
        p.send(4,packet);
        p.run(*row);
        const auto forwarded=p.take<MapPlaybackEvent>(5);
        const auto mode=map_mode(forwarded);
        assert(forwarded.kind==MapPlaybackEvent::live_enter && mode.identity==joining.identity &&
               mode.session==42 && mode.seat_kind==kind);
    }
    std::filesystem::remove(take/"camera.frames");
    std::filesystem::remove(take/"panorama.pose");
    std::filesystem::remove(take); std::filesystem::remove(root);
}

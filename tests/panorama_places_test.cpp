#include "house/panorama_places.h"
#include "house/map_places.h"
#include "common/tensors/abstraction/tensor_abi.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house_row_test_ports.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>

using namespace studio::machines;

int main() {
    const auto root=std::filesystem::temp_directory_path()/
        ("nodus-places-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto places=root/"places";
    std::filesystem::create_directories(places/panorama_place_name(12));
    const auto list=places/"places.txt";
    const auto row=[&](bool timed=false) {
        auto made=std::unique_ptr<ITool>(make_panorama_places());
        MemoryOutputArchive saved;
        assert((PanoramaPlacesSettings{list.generic_string(),root.generic_string(),64,timed}.serialize(saved)));
        MemoryInputArchive input(saved.bytes);
        assert(made->deserialize(input));
        return made;
    };
    house_test::Ports pins;
    pins.available[0]=true;
    // No list: nothing is asked for.
    auto idle=row();
    pins.run(*idle);
    assert(pins.outputs[0].empty());

    std::ofstream(list)<<"# the first set\n\nplace 11 2 1.5 4.65 -3\nplace 12 2 2.5 4.65 -3\nplace 13 3 3.5 4.65 -3\n";
    // Place 12 was kept by an earlier run.
    const RecordedPanoramaPose pose{house::magic("VCPP"),1,PanoramaRequest{12,{2.5,4.65,-3.},2,64,32,panorama_place},5};
    std::ofstream(places/panorama_place_name(12)/"panorama.pose",std::ios::binary).write(reinterpret_cast<const char*>(&pose),sizeof(pose));
    auto working=row();
    pins.run(*working);
    const auto first=pins.take<PanoramaRequest>(0);
    assert(first.ticket==11 && first.room==2 && first.eye[0]==1.5 && first.eye[1]==4.65 && first.eye[2]==-3. &&
           first.width==64 && first.height==32 && first.standalone==panorama_place);
    pins.run(*working);
    assert(pins.outputs[0].empty());                       // one at a time
    pins.send(1,PanoramaReceipt{11,0});                    // refused: the others come first
    pins.run(*working);
    assert(pins.take<PanoramaRequest>(0).ticket==13);
    pins.send(1,PanoramaReceipt{13,1});
    pins.run(*working);
    assert(pins.take<PanoramaRequest>(0).ticket==11);
    pins.send(1,PanoramaReceipt{11,1});
    pins.run(*working);
    pins.run(*working);
    assert(pins.outputs[0].empty());                       // all are taken

    // A whole round without a picture ends the work.
    auto refused=row();
    for (std::uint64_t ticket:{11,13}) {
        pins.run(*refused);
        assert(pins.take<PanoramaRequest>(0).ticket==ticket);
        pins.send(1,PanoramaReceipt{ticket,0});
    }
    pins.run(*refused);
    pins.run(*refused);
    assert(pins.outputs[0].empty());

    // A line that is not a place, or a ticket that already names another picture, stops the whole list.
    for (const char* wrong:{"place 11 2 1.5 4.65\n","place 11 2 1 2 3\nplace 11 2 1 2 4\n","place 12 2 9.5 4.65 -3\n"}) {
        std::ofstream(list)<<wrong;
        auto stopped=row();
        pins.run(*stopped);
        assert(pins.outputs[0].empty());
    }
    // The map's own set, on the pin: what is kept is not taken again, and what an earlier map chose goes; a listed place stays.
    {
        std::filesystem::remove(list);
        const auto t=[](std::uint64_t n){return studio::map_place_mark|n;};
        const auto keep=[&](std::uint64_t ticket,double x) {
            const RecordedPanoramaPose kept{house::magic("VCPP"),1,PanoramaRequest{ticket,{x,1.6,0.},1,64,32,panorama_place},5};
            std::filesystem::create_directories(places/panorama_place_name(ticket));
            std::ofstream(places/panorama_place_name(ticket)/"panorama.pose",std::ios::binary).write(reinterpret_cast<const char*>(&kept),sizeof(kept));
        };
        keep(t(1),1.);keep(t(9),9.);
        const studio::MapPlace set[]{{t(1),1,0,{1.,1.6,0.}},{t(2),1,0,{2.,1.6,0.}}};
        const std::uint64_t shape[1]{sizeof(set)};
        const auto tensor=nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
        nodus_tensor_write(tensor,0,set,sizeof(set));
        auto chosen=row();
        pins.send(2,tensor);
        pins.run(*chosen);
        const auto asked=pins.take<PanoramaRequest>(0);
        assert(asked.ticket==t(2) && asked.eye[0]==2. && asked.room==1 && asked.standalone==panorama_place);
        assert(std::filesystem::exists(places/panorama_place_name(t(1))) && !std::filesystem::exists(places/panorama_place_name(t(9))) &&
               std::filesystem::exists(places/panorama_place_name(12)));
        pins.send(1,PanoramaReceipt{t(2),1});
        pins.run(*chosen);
        pins.run(*chosen);
        assert(pins.outputs[0].empty());
        std::filesystem::remove_all(places/panorama_place_name(t(1)));
    }
    {
        const auto coarse=studio::map_place_mark|31, extra=studio::map_place_mark|32;
        const studio::MapPlace set[]{{coarse,1,0,{1.,1.6,0.}},{extra,1,studio::map_place_extra,{2.,1.6,0.}}};
        const auto send_set=[&] {
            const std::uint64_t shape[]{sizeof(set)};
            const auto tensor=nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
            assert(nodus_tensor_write(tensor,0,set,sizeof(set))==sizeof(set));
            pins.send(2,tensor);
        };
        const auto clock=[&](double days) {
            EnvironmentReading reading;
            reading.sky.days=days;
            reading.sky.revision=1.;
            pins.send(3,reading);
            return reading.sky;
        };
        const auto retain=[&](const PanoramaRequest& request) {
            const auto dir=panorama_place_directory(places,request);
            std::filesystem::create_directories(dir);
            const RecordedPanoramaPose saved{house::magic("VCPP"),1,request,5};
            std::ofstream(dir/"panorama.pose",std::ios::binary).write(reinterpret_cast<const char*>(&saved),sizeof(saved));
            std::ofstream(dir/"panorama.webp",std::ios::binary).put('W');
        };
        const auto accept=[&](ITool& baker,const PanoramaRequest& request) {
            pins.send(1,PanoramaReceipt{request.ticket,1});
            pins.run(baker);
        };
        auto timed=row(true);
        send_set();
        pins.run(*timed);
        assert(pins.outputs[0].empty()); // cannot select a day slot before observing the house clock
        assert(panorama_day_slot(0.,-300)==1); // noon UTC is closest to 06:00 at 75 degrees west
        const auto first_sky=clock(.25); // 18:00
        pins.run(*timed);
        const auto first=pins.take<PanoramaRequest>(0);
        assert(first.ticket==coarse && is_timed_panorama(first) && (panorama_bake(first)&15)==3);
        assert(panorama_bake_matches(first,first_sky));
        assert(!panorama_bake_matches(first,SkyState{}));
        retain(first);
        // Restart in the same period, with a completed on-disk capture.
        timed=row(true);
        send_set();
        clock(.25);
        pins.run(*timed);
        assert(pins.outputs[0].empty()); // extra places must wait for all four base sets
        for (const double days:{.5,.75,1.}) {
            const auto sky=clock(days);
            pins.run(*timed);
            const auto request=pins.take<PanoramaRequest>(0);
            assert(request.ticket==coarse && (panorama_bake(request)&panorama_bake_background));
            assert(panorama_bake_matches(request,sky) && !panorama_bake_matches(request,first_sky));
            assert(panorama_place_directory(places,request)!=panorama_place_directory(places,first));
            accept(*timed,request);
        }
        pins.run(*timed);
        const auto added=pins.take<PanoramaRequest>(0);
        assert(added.ticket==extra && (panorama_bake(added)&15)==(2|panorama_bake_background));
        accept(*timed,added);
        pins.run(*timed);
        const auto better=pins.take<PanoramaRequest>(0);
        assert(better.ticket==coarse && better.width==4096 && better.height==2048 &&
               (panorama_bake(better)&panorama_bake_full_quality));
        assert(panorama_place_directory(places,better)!=panorama_place_directory(places,added));
        std::filesystem::remove_all(panorama_place_directory(places,first).parent_path().parent_path());
    }
    std::filesystem::remove(places/panorama_place_name(12)/"panorama.pose");
    std::filesystem::remove(places/panorama_place_name(12));
    std::filesystem::remove(list);
    std::filesystem::remove(places);
    std::filesystem::remove(root);
    std::puts("panorama places ok");
}

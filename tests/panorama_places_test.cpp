#include "house/panorama_places.h"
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
    const auto row=[&] {
        auto made=std::unique_ptr<ITool>(make_panorama_places());
        MemoryOutputArchive saved;
        assert((PanoramaPlacesSettings{list.generic_string(),root.generic_string(),64}.serialize(saved)));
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
    std::filesystem::remove(places/panorama_place_name(12)/"panorama.pose");
    std::filesystem::remove(places/panorama_place_name(12));
    std::filesystem::remove(list);
    std::filesystem::remove(places);
    std::filesystem::remove(root);
    std::puts("panorama places ok");
}

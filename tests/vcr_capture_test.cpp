#include "house/vcr_capture.h"
#include "common/tensors/abstraction/tensor_abi.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house_row_test_ports.h"
#include <filesystem>
#include <fstream>
#include <memory>
#include <chrono>
#include <thread>
#include "exec_pipe.h"

using namespace studio::machines;

int main(int argc,char** argv) {
    const auto root=std::filesystem::temp_directory_path() /
        ("nodus-vcr-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    auto vcr=std::unique_ptr<ITool>(make_vcr_capture());
    MemoryOutputArchive saved;
    const std::string ffmpeg=argc>1?argv[1]:"";
    const bool tiny=ffmpeg.empty() || argc>2;
    const std::uint64_t width=tiny?3:32, height=tiny?2:16;
    assert((VcrSettings{root.generic_string(),ffmpeg}.serialize(saved)));
    MemoryInputArchive input(saved.bytes);
    assert(vcr->deserialize(input));
    house_test::Ports pins;
    pins.available[1]=false;
    pins.send(0,VcrOrder{25,0,VcrOperation::begin});
    pins.run(*vcr);
    std::vector<std::uint8_t> expected;
    for (std::uint8_t n=1;n<=3;++n) {
        const std::uint64_t shape[]{height,width,4};
        const auto tensor=nodus_tensor_create(NODUS_DTYPE_U8,3,shape);
        std::vector<std::uint8_t> frame(width*height*4);
        for (std::size_t i=0;i<frame.size();++i) frame[i]=static_cast<std::uint8_t>(i+n);
        assert(tensor && nodus_tensor_write(tensor,0,frame.data(),frame.size())==frame.size());
        expected.insert(expected.end(),frame.begin(),frame.end());
        const auto pose=ffmpeg.empty()?RecordedCameraPose{}:RecordedCameraPose{n,{double(n),2.,3.},{0.,0.,1.},1,0};
        pins.send(0,VcrOrder{25,tensor,VcrOperation::frame,n,pose});
    }
    pins.send(0,VcrOrder{25,0,VcrOperation::finish});
    pins.run(*vcr);
    assert(pins.inputs[0].size()==5 && pins.outputs[1].empty());
    pins.available[1]=true;
    for (int i=0;i<5000 && pins.outputs[1].size()<5;++i) {
        pins.run(*vcr);
        if (!ffmpeg.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto begin=pins.take<VcrReceipt>(1);
    for (std::uint64_t n=1;n<=3;++n) {
        const auto frame=pins.take<VcrReceipt>(1);
        assert(frame.ticket==25 && frame.operation==VcrOperation::frame && frame.frames==n && frame.status==1);
    }
    const auto finish=pins.take<VcrReceipt>(1);
    assert(begin.ticket==25 && begin.operation==VcrOperation::begin && begin.status==1);
    assert(finish.ticket==25 && finish.operation==VcrOperation::finish && finish.status==1 &&
           finish.frames==3 && finish.width==width && finish.height==height);
    std::ifstream index(root/"take-25"/"camera.frames",std::ios::binary);
    RecordedCameraHeader camera_header{};
    assert(index.read(reinterpret_cast<char*>(&camera_header),sizeof(camera_header)) && camera_header.ticket==25 &&
           camera_header.magic==house::magic("VCPF") && camera_header.version==1);
    for (std::uint64_t ordinal=0;ordinal<3;++ordinal) {
        RecordedCameraFrame record{};
        assert(index.read(reinterpret_cast<char*>(&record),sizeof(record)) && record.ordinal==ordinal);
        assert(record.camera.frame_order==(ffmpeg.empty()?0:ordinal+1));
    }
    assert(index.peek()==std::char_traits<char>::eof());
    index.close();
    if (ffmpeg.empty()) {
        std::ifstream recorded(root/"take-25"/"frames.rgba",std::ios::binary);
        const std::vector<std::uint8_t> actual((std::istreambuf_iterator<char>(recorded)),{});
        assert(actual==expected);
    } else {
        std::ifstream camera(root/"take-25"/"camera.jsonl");
        std::string line;
        for(int n=0;n<3;++n) {
            assert(std::getline(camera,line));
            assert(line.find("\"frame\":"+std::to_string(n))!=std::string::npos);
            assert(line.find("\"order\":"+std::to_string(n+1))!=std::string::npos);
        }
        assert(!std::getline(camera,line));
        assert(!std::filesystem::exists(root/"take-25"/"frames.rgba"));
        if (!tiny) assert(std::filesystem::file_size(root/"take-25"/"playback.mp4")>0);
        nodus::exec::Child decoder;
        std::string why, decoded;
        assert(decoder.start({ffmpeg,{"-hide_banner","-loglevel","error","-i","frames.mkv",
             "-f","rawvideo","-pix_fmt","rgba","pipe:1"},(root/"take-25").generic_string(),{},{}},why));
        decoder.finish_input();
        for (int i=0;i<5000 && !decoder.finished();++i) {
            decoder.take(decoded);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        decoder.take(decoded);
        assert(decoder.finished() && decoder.exit_code()==0);
        assert(std::vector<std::uint8_t>(decoded.begin(),decoded.end())==expected);
        pins.available[3]=true;
        const std::uint64_t shape[]{2,4,4};
        const auto image=nodus_tensor_create(NODUS_DTYPE_U8,3,shape);
        std::vector<std::uint8_t> pixels(32,101);
        assert(image && nodus_tensor_write(image,0,pixels.data(),pixels.size())==pixels.size());
        pins.send(2,PanoramaFrame{PanoramaRequest{25,{1.,2.,3.},9,4,2},image,7});
        for(int i=0;i<5000 && pins.outputs[3].empty();++i) {
            pins.run(*vcr);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const auto panorama=pins.take<PanoramaReceipt>(3);
        assert(panorama.ticket==25 && panorama.status==1);
        assert(std::filesystem::file_size(root/"take-25"/"panorama.webp")>0);
        assert(std::filesystem::file_size(root/"take-25"/"panorama.json")>0);
        std::ifstream pose_file(root/"take-25"/"panorama.pose",std::ios::binary);
        RecordedPanoramaPose pose{};
        const std::array<double,3> eye{1.,2.,3.};
        assert(pose_file.read(reinterpret_cast<char*>(&pose),sizeof(pose)) && pose.request.ticket==25 &&
               pose.request.room==9 && pose.request.eye==eye && pose.render_generation==7);
        pose_file.close();
    }
    vcr->shutdown();
    std::filesystem::remove_all(root);
}

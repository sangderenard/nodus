#include "house/vcr_capture.h"
#include "house/archive_node.h"
#include "house_render_archive_fixture.h"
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
    const auto home=std::filesystem::temp_directory_path() /
        ("nodus-vcr-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto root=home/"vcr";
    auto vcr=std::unique_ptr<ITool>(make_vcr_capture());
    MemoryOutputArchive saved;
    const bool geometry=argc>1 && std::string_view(argv[argc-1])=="geometry";
    const bool environment=geometry || (argc>1 && std::string_view(argv[argc-1])=="environment");
    const std::string ffmpeg=argc>1 && std::string_view(argv[1])!="environment" && std::string_view(argv[1])!="geometry"?argv[1]:"";
    const bool format = argc==3 && (std::string_view(argv[2])=="apng" || std::string_view(argv[2])=="mjpeg");
    const bool tiny=ffmpeg.empty() || (argc>2 && !format);
    const std::uint64_t width=tiny?3:32, height=tiny?2:16;
    assert((VcrSettings{root.generic_string(),ffmpeg,std::uint8_t(geometry?2:environment?1:0),geometry && !ffmpeg.empty()}.serialize(saved)));
    MemoryInputArchive input(saved.bytes);
    assert(vcr->deserialize(input));
    house_test::Ports pins;
    pins.available[1]=false;
    const auto send=[&](VcrOrder order,RecordedSky sky={},RecordedGeometryReference reference={}) {
        if(geometry)pins.send(0,VcrGeometryOrder{order,sky,reference});
        else if(environment)pins.send(0,VcrExposureOrder{order,sky});
        else pins.send(0,order);
    };
    std::int64_t codec{};
    const ToolTableObject board{&codec, [](void*)->const char* {return "VcrCapture";},
        [](void* host,const char* name,std::uint64_t* count,const char** kind)->void* {
            if (std::string_view(name)!="codec") return nullptr;
            *count=1; *kind="int64"; return host;
        }};
    if (format) {
        pins.send(vcr->row_port_count()-1,std::int32_t{1});
        pins.run(*vcr,&board);
        assert(codec==1);
        if (std::string_view(argv[2])=="apng") {
            pins.send(vcr->row_port_count()-1,std::int32_t{-1});
            pins.run(*vcr,&board);
            assert(codec==0);
        }
    }
    send(VcrOrder{25,0,VcrOperation::begin});
    RecordedSky sky{};
    sky.sky.days=9849.5;sky.sky.revision=3.;sky.sky.cloud_cover=.4;
    sky.sky_texture_revision=5.;sky.cloud_texture_revision=6.;
    const RecordedGeometryReference base{9007199254740999ull,9007199254741000ull};
    pins.run(*vcr);
    std::vector<std::uint8_t> expected;
    for (std::uint8_t n=1;n<=3;++n) {
        const std::uint64_t shape[]{height,width,4};
        const auto tensor=nodus_tensor_create(NODUS_DTYPE_U8,3,shape);
        std::vector<std::uint8_t> frame(width*height*4);
        for (std::size_t i=0;i<frame.size();++i) frame[i]=static_cast<std::uint8_t>(i+n);
        assert(tensor && nodus_tensor_write(tensor,0,frame.data(),frame.size())==frame.size());
        expected.insert(expected.end(),frame.begin(),frame.end());
        const auto pose=ffmpeg.empty() && !environment?RecordedCameraPose{}:RecordedCameraPose{n,{double(n),2.,3.},{0.,0.,1.},1,0};
        if(n==3)sky.sky.days=9850.5;
        send(VcrOrder{25,tensor,VcrOperation::frame,n,pose},sky,n==3?RecordedGeometryReference{}:base);
    }
    send(VcrOrder{25,0,VcrOperation::finish});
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
        assert(record.camera.frame_order==(ffmpeg.empty() && !environment?0:ordinal+1));
    }
    assert(index.peek()==std::char_traits<char>::eof());
    index.close();
    if(environment) {
        std::ifstream baseline(root/"take-25"/"environment.frames",std::ios::binary);
        RecordedEnvironmentHeader header{};
        assert(baseline.read(reinterpret_cast<char*>(&header),sizeof(header)) && header.ticket==25 &&
               header.magic==house::magic("VCEF") && header.version==1);
        RecordedEnvironmentChange first{},last{};
        assert(baseline.read(reinterpret_cast<char*>(&first),sizeof(first)) && first.ordinal==0 && first.frame_order==1 &&
               first.environment.sky.days==9849.5 && first.environment.sky_texture_revision==5.);
        assert(baseline.read(reinterpret_cast<char*>(&last),sizeof(last)) && last.ordinal==2 && last.frame_order==3 &&
               last.environment.sky.days==9850.5 && last.environment.cloud_texture_revision==6.);
        assert(baseline.peek()==std::char_traits<char>::eof());  // unchanged frame 1 has no duplicate entry
    } else assert(!std::filesystem::exists(root/"take-25"/"environment.frames"));
    if(geometry) {
        std::ifstream log(root/"take-25"/"geometry.frames",std::ios::binary);
        RecordedGeometryHeader header{};
        RecordedGeometryChange first{},last{};
        assert(log.read(reinterpret_cast<char*>(&header),sizeof(header)) && header.magic==house::magic("VCGF") && header.ticket==25);
        assert(log.read(reinterpret_cast<char*>(&first),sizeof(first)) && first.ordinal==0 && first.frame_order==1 &&
               first.geometry.source_stream==base.source_stream && first.geometry.sequence==base.sequence);
        assert(log.read(reinterpret_cast<char*>(&last),sizeof(last)) && last.ordinal==2 && last.frame_order==3 &&
               !last.geometry.source_stream && !last.geometry.sequence);
        assert(log.peek()==std::char_traits<char>::eof());
        const auto middle=archived_node(root,{25,1}),last_node=archived_node(root,{25,2});
        assert(middle && middle->camera && middle->camera->frame_order==2 && middle->eye[0]==2.);
        assert(middle->environment && middle->environment->sky.days==9849.5 && middle->geometry && middle->geometry->sequence==base.sequence);
        assert(!middle->geometry_index); // a declared reference alone cannot prove a durable log exists
        assert(last_node && last_node->environment && last_node->environment->sky.days==9850.5 && !last_node->geometry);
        assert(!archived_node(root,{25,3}));
    }
    if (ffmpeg.empty()) {
        std::ifstream recorded(root/"take-25"/"frames.rgba",std::ios::binary);
        const std::vector<std::uint8_t> actual((std::istreambuf_iterator<char>(recorded)),{});
        assert(actual==expected);
        if(environment) {
            std::ifstream camera(root/"take-25"/"camera.jsonl");
            std::string line;
            assert(std::getline(camera,line) && line.find("\"days\":9849.5")!=std::string::npos);
            assert(std::getline(camera,line) && line.find("\"environment\"")==std::string::npos);
            assert(std::getline(camera,line) && line.find("\"days\":9850.5")!=std::string::npos);
            assert(!std::getline(camera,line));
        }
    } else {
        std::ifstream camera(root/"take-25"/"camera.jsonl");
        std::string line;
        for(int n=0;n<3;++n) {
            assert(std::getline(camera,line));
            assert(line.find("\"frame\":"+std::to_string(n))!=std::string::npos);
            assert(line.find("\"order\":"+std::to_string(n+1))!=std::string::npos);
            if(environment) {
                if(n==0)assert(line.find("\"days\":9849.5")!=std::string::npos);
                if(n==1)assert(line.find("\"environment\"")==std::string::npos);
                if(n==2)assert(line.find("\"days\":9850.5")!=std::string::npos);
            }
        }
        assert(!std::getline(camera,line));
        assert(!std::filesystem::exists(root/"take-25"/"frames.rgba"));
        if (!tiny) assert(std::filesystem::file_size(root/"take-25"/"playback.mp4")>0);
        if (format) assert(std::filesystem::file_size(root/"take-25"/(codec?"recording.avi":"recording.png"))>0);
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
        const PanoramaFrame panorama_frame{PanoramaRequest{25,{1.,2.,3.},9,4,2},image,7};
        if(geometry)pins.send(2,PanoramaGeometryFrame{panorama_frame,sky,base});
        else if(environment)pins.send(2,PanoramaExposureFrame{panorama_frame,sky});
        else pins.send(2,panorama_frame);
        for(int i=0;i<5000 && pins.outputs[3].empty();++i) {
            pins.run(*vcr);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const auto panorama=pins.take<PanoramaReceipt>(3);
        assert(panorama.ticket==25 && panorama.status==1);
        assert(std::filesystem::file_size(root/"take-25"/"panorama.webp")>0);
        assert(std::filesystem::file_size(root/"take-25"/"panorama.json")>0);
        const auto standalone_image=nodus_tensor_create(NODUS_DTYPE_U8,3,shape);
        assert(standalone_image&&nodus_tensor_write(standalone_image,0,pixels.data(),pixels.size())==pixels.size());
        const PanoramaFrame standalone{PanoramaRequest{2601,{2.,3.,4.},9,4,2,1},standalone_image,8};
        if(geometry)pins.send(2,PanoramaGeometryFrame{standalone,sky,base});
        else if(environment)pins.send(2,PanoramaExposureFrame{standalone,sky});else pins.send(2,standalone);
        for(int i=0;i<5000 && pins.outputs[3].empty();++i){pins.run(*vcr);std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        const auto stationary=pins.take<PanoramaReceipt>(3);assert(stationary.ticket==2601&&stationary.status==1);
        assert(std::filesystem::file_size(root/"take-2601"/"panorama.webp")>0&&!std::filesystem::exists(root/"take-2601"/"frames.mkv"));
        // A place of the map is kept beside the takes. One without a picture is refused and leaves nothing, a folder a
        // stopped run left is taken again, and a finished one is never written over.
        const auto kept_place=root/"places"/panorama_place_name(3101);
        const auto ask_place=[&](bool drawn,unsigned mode=panorama_place) {
            std::uint64_t token{};
            if(drawn) {
                token=nodus_tensor_create(NODUS_DTYPE_U8,3,shape);
                assert(token&&nodus_tensor_write(token,0,pixels.data(),pixels.size())==pixels.size());
            }
            const PanoramaFrame place{PanoramaRequest{3101,{2.,3.,4.},9,4,2,mode},token,9};
            if(geometry)pins.send(2,PanoramaGeometryFrame{place,sky,{}});
            else if(environment)pins.send(2,PanoramaExposureFrame{place,sky});else pins.send(2,place);
            for(int i=0;i<5000 && pins.outputs[3].empty();++i){pins.run(*vcr);std::this_thread::sleep_for(std::chrono::milliseconds(1));}
            const auto receipt=pins.take<PanoramaReceipt>(3);
            assert(receipt.ticket==3101);
            return receipt.status==1;
        };
        assert(!ask_place(false) && !std::filesystem::exists(kept_place));
        std::filesystem::create_directories(kept_place);
        std::ofstream(kept_place/"panorama.webp.part")<<"stopped";
        assert(ask_place(true) && std::filesystem::file_size(kept_place/"panorama.webp")>0 &&
               std::filesystem::exists(kept_place/"panorama.pose") && !std::filesystem::exists(root/"take-3101"));
        const auto written=std::filesystem::last_write_time(kept_place/"panorama.webp");
        assert(!ask_place(true) && std::filesystem::last_write_time(kept_place/"panorama.webp")==written);
        for(const auto& file:std::filesystem::directory_iterator(kept_place))std::filesystem::remove(file.path());
        std::filesystem::remove(kept_place);
        for(unsigned slot:{0,3}) {
            const auto mode=panorama_timed_place|(slot<<4);
            const auto path=panorama_place_directory(root/"places",PanoramaRequest{3101,{2.,3.,4.},9,4,2,mode});
            assert(ask_place(true,mode) && std::filesystem::file_size(path/"panorama.webp")>0);
            assert(archive_node_detail::panorama(path,3101)->request.standalone==mode);
            assert(!ask_place(true,mode));
            std::filesystem::remove(path/"panorama.webp");
            assert(ask_place(true,mode) && std::filesystem::file_size(path/"panorama.webp")>0);
        }
        std::filesystem::remove_all(root/"places");
        if(environment) {
            std::ifstream metadata(root/"take-25"/"panorama.json");
            std::string line;
            assert(std::getline(metadata,line) && line.find("\"days\":9850.5")!=std::string::npos);
            std::ifstream native(root/"take-25"/"panorama.environment",std::ios::binary);
            RecordedPanoramaEnvironment baseline{};
            assert(native.read(reinterpret_cast<char*>(&baseline),sizeof(baseline)) && baseline.ticket==25 &&
                   baseline.magic==house::magic("VCEP") && baseline.version==1 && baseline.render_generation==7 &&
                   baseline.environment.sky.days==9850.5 && baseline.environment.sky_texture_revision==5.);
            assert(native.peek()==std::char_traits<char>::eof());
        }
        if(geometry) {
            std::ifstream native(root/"take-25"/"panorama.geometry",std::ios::binary);
            RecordedPanoramaGeometry reference{};
            assert(native.read(reinterpret_cast<char*>(&reference),sizeof(reference)) && reference.magic==house::magic("VCPG") &&
                   reference.ticket==25 && reference.render_generation==7 && reference.geometry.sequence==base.sequence);
            const auto arrival=archived_node(root,{25,playback_panorama_frame});
            assert(arrival && arrival->room==9 && arrival->eye[0]==1. && arrival->geometry && arrival->geometry->sequence==base.sequence &&
                   arrival->environment && arrival->environment->sky.days==9850.5);
        }
        std::ifstream pose_file(root/"take-25"/"panorama.pose",std::ios::binary);
        RecordedPanoramaPose pose{};
        const std::array<double,3> eye{1.,2.,3.};
        assert(pose_file.read(reinterpret_cast<char*>(&pose),sizeof(pose)) && pose.request.ticket==25 &&
               pose.request.room==9 && pose.request.eye==eye && pose.render_generation==7);
        pose_file.close();
        if(geometry) {
            const auto coarse_path=root/"take-25"/"panorama.webp";
            const auto read_file=[](const std::filesystem::path& file) {
                std::ifstream in(file,std::ios::binary);
                return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),{});
            };
            const auto coarse=read_file(coarse_path);
            GeometryArchive source;
            source.configure((home/"geometry-log").generic_string());
            GeometryHeader h;
            h.version=2;h.flags=geometry_keyframe;h.sequence=base.source_stream;h.pose_count=1;
            std::vector<PoseChange> poses{{0,pose_replace,GeometryPose{}}};
            const std::array<std::uint8_t,4> material{1,2,3,4};
            const auto package=house_test::retained_render_fixture(home);
            const std::array<GeometryRenderInput,2> state{{{40,material},{render_package_identity_channel,
                {reinterpret_cast<const std::uint8_t*>(package.identity.data()),package.identity.size()}}}};
            auto packet=geometry_tensor(h,poses,{},state);
            assert(packet && source.append(packet,h));
            nodus_tensor_destroy(packet);
            h.flags=0;h.base_sequence=h.sequence;h.sequence=base.sequence;
            packet=geometry_tensor(h,{},{},state);
            assert(packet && source.append(packet,h));
            nodus_tensor_destroy(packet);
            source.configure(GeometryArchiveSettings{});

            // A variant for take 25 remains eligible after take 26 has finished.
            send(VcrOrder{26,0,VcrOperation::begin});
            const std::uint64_t frame_shape[]{height,width,4};
            const auto later_frame=nodus_tensor_create(NODUS_DTYPE_U8,3,frame_shape);
            assert(later_frame && nodus_tensor_write(later_frame,0,expected.data(),height*width*4)==height*width*4);
            send(VcrOrder{26,later_frame,VcrOperation::frame,1,RecordedCameraPose{1,{0.,0.,0.},{0.,0.,1.},1,0}},sky,base);
            send(VcrOrder{26,0,VcrOperation::finish});
            for(int i=0;i<5000 && pins.outputs[1].size()<3;++i) {
                pins.run(*vcr);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            for(int i=0;i<3;++i)assert(pins.take<VcrReceipt>(1).status==1);

            const auto middle=archived_node(root,{25,1});
            assert(middle && middle->environment && middle->geometry_index);
            pins.available[5]=true;
            const PanoramaVariantKey key{{25,1},2,0};
            const auto variant_image=[&](RecordedSky environment) {
                const std::uint64_t variant_shape[]{4,8,4};
                const auto token=nodus_tensor_create(NODUS_DTYPE_U8,3,variant_shape);
                const std::vector<std::uint8_t> rgba(4*8*4,88);
                assert(token && nodus_tensor_write(token,0,rgba.data(),rgba.size())==rgba.size());
                return PanoramaVariantFrame{key,{{PanoramaRequest{25,middle->eye,-1,8,4},token,42},environment,base}};
            };
            pins.send(4,variant_image(sky)); // wrong historical sky must fail
            for(int i=0;i<100 && pins.outputs[5].empty();++i)pins.run(*vcr);
            assert(pins.take<PanoramaVariantReceipt>(5).status==0);
            const auto destination=root/"take-25"/"variants"/panorama_variant_name(key,8);
            assert(!std::filesystem::exists(destination));
            pins.send(4,variant_image(*middle->environment));
            for(int i=0;i<5000 && pins.outputs[5].empty();++i) {
                pins.run(*vcr);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            const auto variant_receipt=pins.take<PanoramaVariantReceipt>(5);
            assert(variant_receipt.status==1 && variant_receipt.variant.node.frame_ordinal==1 && variant_receipt.width==8);
            assert(std::filesystem::file_size(destination/"panorama.webp")>0);
            assert(std::filesystem::file_size(destination/"variant.native")==sizeof(RecordedPanoramaVariant));
            const auto variant_bytes=read_file(destination/"panorama.webp");
            pins.send(4,variant_image(*middle->environment));
            for(int i=0;i<100 && pins.outputs[5].empty();++i)pins.run(*vcr);
            assert(pins.take<PanoramaVariantReceipt>(5).status==0);
            assert(read_file(coarse_path)==coarse && read_file(destination/"panorama.webp")==variant_bytes);
        }
    }
    vcr->shutdown();
    std::filesystem::remove_all(home);
}

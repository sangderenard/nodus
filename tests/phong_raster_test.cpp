// phong_raster_test: the Phong raster row draws one frame headless, on a context of its own, and the picture has the scene
// in it (not only the clear colour). Skips (exit 77) when this machine opens no OpenGL 4.3 context.
// With a packaged scene (argument 1, or the house export's game folder when it exists): studio.vert.glsl, studio.frag.glsl,
// studio-property.sdl.txt, geometry.f32, pbr/phong/enamel/texstack.f32, drawn by the Studio path, and the picture must be a lit
// scene: pixels that are not the clear colour, and varying.
#include "house/phong_raster.cpp"
#include "house_row_test_ports.h"
#include "house/render_package_archive.h"
#include "house/camera_rack.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>

int geometry_only(const std::filesystem::path& package,const std::filesystem::path& log) {
    using namespace studio::machines;
    const auto retained=retain_render_package(package,log);
    PhongRasterSettings config;config.shaders=package.generic_string();config.record_environment=2;config.render_package_identity=retained.identity;config.phong.addresses.card=1;config.phong.addresses.state=100;config.phong.addresses.view=200;
    MemoryOutputArchive serialized;assert(config.serialize(serialized));MemoryInputArchive loaded(serialized.bytes);
    PhongRasterRowImpl row;assert(row.deserialize(loaded));
    house_test::Ports pins;pins.available[raster_data_geometry_pin]=true;
    const auto packet=[&](int pin,const char* name) {
        std::ifstream input(package/name,std::ios::binary|std::ios::ate);assert(input);const std::uint64_t size=input.tellg();input.seekg(0);
        const std::uint64_t shape[]{size};const auto token=nodus_tensor_create(NODUS_DTYPE_U8,1,shape);assert(token);
        std::vector<std::uint8_t> buffer(1<<20);
        for(std::uint64_t at=0;at<size;){const auto bytes=std::min<std::uint64_t>(buffer.size(),size-at);input.read(reinterpret_cast<char*>(buffer.data()),bytes);assert(input&&nodus_tensor_write(token,at,buffer.data(),bytes)==std::int64_t(bytes));at+=bytes;}
        pins.send(pin,token);
    };
    // The native Camera publishes its optics even though it has no display,
    // and the actual Phong mirror packet is carried into the geometry feed.
    CameraRackSetup camera_config;camera_config.instances=1;camera_config.group_members={0};camera_config.group_defaults={true};camera_config.has_phong=true;camera_config.lens_fov=62.;
    auto camera=std::unique_ptr<ITool>(make_rack_camera());MemoryOutputArchive camera_saved;assert(camera_config.serialize(camera_saved));MemoryInputArchive camera_loaded(camera_saved.bytes);assert(camera->deserialize(camera_loaded));
    house_test::Ports camera_pins;camera_pins.available[17]=true;camera_pins.run(*camera);
    const auto camera_token=camera_pins.take<std::uint64_t>(17);NodusTensorDesc camera_desc{};assert(nodus_tensor_describe(camera_token,&camera_desc)==NODUS_OK);
    const std::array<std::uint64_t,12> mirror{8,config.phong.addresses.card,1,config.phong.addresses.state+phong_state_camera};
    const std::uint64_t mirror_shape[]{sizeof(mirror)+camera_desc.total_bytes};const auto mirror_token=nodus_tensor_create(NODUS_DTYPE_U8,1,mirror_shape);assert(mirror_token);
    std::vector<std::uint8_t> optics(camera_desc.total_bytes);assert(nodus_tensor_read(camera_token,0,optics.data(),optics.size())==std::int64_t(optics.size()));nodus_tensor_destroy(camera_token);
    assert(nodus_tensor_write(mirror_token,0,mirror.data(),sizeof(mirror))==sizeof(mirror));assert(nodus_tensor_write(mirror_token,sizeof(mirror),optics.data(),optics.size())==std::int64_t(optics.size()));pins.send(5,mirror_token);
    packet(6,"studio-property.sdl.txt");packet(7,"geometry.f32");packet(8,"pbr.f32");packet(9,"phong.f32");packet(10,"enamel.f32");packet(11,"texstack.f32");
    const auto tick=[&](){RawStackFrame frame{};raw_stack_init_frame(frame,4096);ToolStackContext context{};context.stack.raw=&frame;context.row_ports=&pins.access;
        row.execute_stack(context);assert(context.succeeded);raw_stack_free_mask(frame);if(frame.backend)gp_mem_backend_release(frame.backend);for(int i=0;i<5;++i)assert(pins.outputs[i].empty());assert(pins.outputs[raster_bake_video_pin].empty());};
    GeometryArchive archive;archive.configure(log.generic_string());
    const auto collect=[&](){const auto token=pins.take<std::uint64_t>(raster_data_geometry_pin);GeometryHeader header{};assert(nodus_tensor_read(token,0,&header,sizeof(header))==sizeof(header));assert(archive.append(token,header));nodus_tensor_destroy(token);return header;};
    const auto overlay=[&](std::uint8_t value) {
        const std::uint64_t shape[]{4,4,4};const auto token=nodus_tensor_create(NODUS_DTYPE_U8,3,shape);assert(token);
        std::array<std::uint8_t,64> pixels{};pixels.fill(value);assert(nodus_tensor_write(token,0,pixels.data(),pixels.size())==pixels.size());pins.send(18,token);
    };
    overlay(17);tick();const auto key=collect();assert(key.version==2&&key.flags==geometry_keyframe&&key.pose_count>1);
    const auto key_inputs=geometry_archive_render_inputs(log,archive.source_reference());assert(key_inputs&&std::ranges::any_of(*key_inputs,[](const auto& input){return input.channel==render_screen_pixels_channel+2&&input.bytes==64;}));
    overlay(33);tick();assert(pins.outputs[raster_data_geometry_pin].empty());
    PoseChange move{1,pose_replace,{}};move.matrix[0]=move.matrix[5]=move.matrix[10]=move.matrix[15]=1;move.matrix[12]=12.345f;
    pins.send(36,pose_changes_tensor({move}));tick();const auto delta=collect();assert(delta.base_sequence==key.sequence&&delta.pose_changes>0&&delta.flags==0);
    const auto reference=archive.source_reference();const auto pose=geometry_archive_pose(log,reference,1);assert(pose&&(*pose)[12]==move.matrix[12]);
    const auto delta_inputs=geometry_archive_render_inputs(log,reference);assert(delta_inputs&&std::ranges::none_of(*delta_inputs,[](const auto& input){return input.channel>=render_screen_size_channel&&input.channel<render_view_channel;}));
    overlay(55);
    tick();assert(pins.outputs[raster_data_geometry_pin].empty());
    std::ofstream(log/"fixture-reference.txt")<<reference.source_stream<<" "<<reference.sequence<<"\n";
    std::printf("PASS native CPU geometry source: stream %llu, sequence %llu, %u poses, no raster ticket or video frames\n",(unsigned long long)reference.source_stream,(unsigned long long)reference.sequence,key.pose_count);
    return 0;
}
int main(int argc, char** argv) {
    std::setvbuf(stdout,nullptr,_IONBF,0);   // a killed or hung run keeps the lines it reached
    if(argc==4&&std::string_view(argv[1])=="--geometry-only")return geometry_only(argv[2],argv[3]);
    {
        // A lamp on a posed part follows the part's pose, from where it was built, in both lists; no other lamp moves.
        using namespace studio::machines;
        const std::string text=
            "nodus.machine-studio-property.v1\nsun 0 -1 0 1 1 1\nvertices 3\n"
            "instance 0 3 0 2 1 0 0 0 0 0 0 1 0 0 0 1 0 0 0 1\n"
            "emissive_light 1 0 0 1 1 1 5 \"P\" \"studio/head\"\n"
            "emissive_light 0 2 0 1 1 1 5 \"P\" \"hall\"\n"
            "grouped_emissive_light 1 0 0 1 1 1 5 \"P\" \"studio/head\"\n";
        const auto check=[](bool good,const char* what) {
            if(!good)std::fprintf(stderr,"FAIL posed lamps: %s\n",what);
            return good;
        };
        const auto fixed=parse_scene(text,"",false);
        auto scene=parse_scene(text+"light_pose \"studio/head\" 2\n","",false);
        if(!check(fixed.lights[1].pose==0 && scene.lights[1].pose==2 && scene.lights[2].pose==0 && scene.grouped[1].pose==2,
                  "pose numbers"))return 1;
        if(!check(!pose_lights(scene,scene.poses) && !scene.light_revision && scene.lights[1].position==V3{1.,0.,0.},
                  "identity moves nothing"))return 1;
        scene.lights[1].built_axis={0.,0.,1.};
        scene.poses[2]=studio::machines::pose_rigid({0.,1.,0.},std::numbers::pi/2.,{0.,0.,0.},{10.,0.,0.});
        const auto close_to=[](const V3& a,const V3& b) {
            return std::abs(a[0]-b[0])<1e-5 && std::abs(a[1]-b[1])<1e-5 && std::abs(a[2]-b[2])<1e-5;
        };
        if(!check(pose_lights(scene,scene.poses) && scene.light_revision==1 && close_to(scene.lights[1].position,{10.,0.,-1.}) &&
                  close_to(scene.lights[1].axis,{1.,0.,0.}) && close_to(scene.grouped[1].position,{10.,0.,-1.}) &&
                  scene.lights[2].position==V3{0.,2.,0.},"a turned and moved head"))return 1;
        if(!check(!pose_lights(scene,scene.poses) && scene.light_revision==1 && close_to(scene.lights[1].position,{10.,0.,-1.}),
                  "the same pose twice"))return 1;
        scene.poses[2]=fixed.poses[2];
        if(!check(pose_lights(scene,scene.poses) && scene.lights[1].position==V3{1.,0.,0.},"back as built"))return 1;
        std::puts("ok   phong_raster posed lamps");
    }
    {
        // Photo orders (house/photo_order.h) and the subject's arithmetic, without GL.
        using namespace studio::machines;
        const auto check=[](bool good,const char* what) {
            if(!good)std::fprintf(stderr,"FAIL photo order: %s\n",what);
            return good;
        };
        const std::array<double,16> one{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
        PhotoOrder order;
        order.ticket=7;order.width=64;order.height=32;order.eye={1.,2.,3.};order.direction={1.,0.,0.};order.vertical_fov=40.;order.ev=-.25;order.studio={1.,2.,3.,4.,5.,6.};
        order.subject=one;order.subject[12]=5.;order.parts={{3,2},{9,1}};order.stands={{2,one}};
        const auto words=encode_photo_order(order);
        const auto back=decode_photo_order(words);
        if(!check(back && back->ticket==7 && back->width==64 && back->height==32 && back->eye==order.eye &&
                  back->direction==order.direction && back->up==order.up && back->vertical_fov==40. && back->ev==-.25 && back->studio==order.studio &&
                  back->subject==order.subject && back->parts==order.parts && back->stands==order.stands,"round trip"))return 1;
        auto background=order;
        background.job=RenderJob::rack_photograph;
        const auto patient=decode_photo_order(encode_photo_order(background));
        background.window=PhotoWindow{8,8,16,6};
        const auto cropped=decode_photo_order(encode_photo_order(background));
        if(!check(back->job==RenderJob::studio_photograph && patient && patient->job==RenderJob::rack_photograph && !patient->window && patient->stands==order.stands &&
                  cropped && cropped->job==RenderJob::rack_photograph && cropped->window==background.window,"background orders"))return 1;
        const auto refused=[&](std::size_t at,double value) {
            auto bad=words;bad[at]=value;
            return !decode_photo_order(bad);
        };
        if(!check(refused(0,0.) && refused(1,-1.) && refused(2,0.) && refused(2,1.5) && refused(3,photo_largest+1) &&
                  refused(13,0.) && refused(13,180.) && refused(4,std::nan("")) && refused(38,3.) &&
                  !decode_photo_order(std::span<const double>(words).first(words.size()-1)) && !decode_photo_order({}),"refusals"))return 1;
        const M4 identity{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
        M4 at=identity;at[12]=1.f;
        M4 pose=identity;pose[13]=2.f;
        const auto placed=subject_transform(order.subject,pose,at);
        if(!check(placed && (*placed)[12]==6.f && (*placed)[13]==2.f && (*placed)[14]==0.f,"subject * pose * part"))return 1;
        if(!check(!subject_transform(order.subject,pose_hidden(),at),"a hidden part is left out"))return 1;
        const std::array<GeometryPose,3> poses{identity,identity,identity};
        order.stands[0].second[12]=2.5;
        const auto moved=photo_stands(poses,order);
        if(!check(moved.size()==1 && moved[0].pose==2 && moved[0].mode==pose_replace && moved[0].matrix[12]==2.5f && moved[0].matrix[0]==1.f,"stands where the order puts them"))return 1;
        order.stands[0]={3,one};
        bool threw=false;
        try { photo_stands(poses,order); } catch (const std::exception&) { threw=true; }
        if(!check(threw,"a pose the raster does not have"))return 1;
        const std::array<float,8> two{0.f,0.f,0.f,0.f, 1.f,1.f,1.f,1.f};   // one column, bottom row first
        const auto rgb=exposed_bytes(two,1,2,0.,3), rgba=exposed_bytes(two,1,2,0.,4);
        if(!check(rgb.size()==6 && rgba.size()==8 && rgb[0]>rgb[3] && rgba[3]==255 && rgba[4]==rgb[3],"top row first"))return 1;
        std::puts("ok   phong_raster photo order and subject arithmetic");
    }
    {
        // The projection must preserve every viewing direction, including
        // both poles and the wrap around the south seam.
        using namespace studio::machines::panorama;
        constexpr int side=32,w=128,h=64;
        std::array<std::vector<float>,6> samples;
        const double tangent=std::tan(field_of_view*std::numbers::pi/360.);
        for (std::size_t f=0;f<faces.size();++f) {
            const auto& face=faces[f];
            auto& image=samples[f];
            image.resize(side*side*4);
            for (int y=0;y<side;++y) for (int x=0;x<side;++x) {
                const double u=(2.*(x+.5)/side-1.)*tangent, v=(2.*(y+.5)/side-1.)*tangent;
                const double length=std::sqrt(1.+u*u+v*v);
                for (int c=0;c<3;++c) image[(y*side+x)*4+c]=float((face.forward[c]+u*face.right[c]+v*face.up[c])/length);
                image[(y*side+x)*4+3]=1.f;
            }
        }
        const auto sphere=stitch(samples,side,w,h);
        for (int y=0;y<h;++y) for (int x=0;x<w;++x) {
            const auto expected=ray(x,y,w,h);
            for (int c=0;c<3;++c) if (std::abs(sphere[(y*w+x)*4+c]-expected[c])>.003) {
                std::fprintf(stderr,"FAIL panorama projection at %d,%d component %d\n",x,y,c);
                return 1;
            }
        }
        std::printf("ok panorama 360-degree projection\n");
        // The canonical Marble lens formulas all map the centre to the pupil axis.
        for(int code=0;code<5;++code) {
            const auto projection=static_cast<Projection>(code);
            const auto centre=film_ray(projection,player_focal_mm,0.,0.);
            if(!centre || *centre!=Direction{0.,0.,1.})return 1;
        }
        const auto equisolid=field_angle(Projection::equisolid,1.);
        const auto rectilinear=field_angle(Projection::rectilinear,1.);
        if(!equisolid || std::abs(*equisolid-std::numbers::pi/3.)>1e-12 ||
           !rectilinear || std::abs(*rectilinear-std::numbers::pi/4.)>1e-12 ||
           perspective_field(Projection::equisolid,8.,16./9.) ||
           !perspective_field(Projection::equisolid,20.,16./9.) ||
           film_ray(Projection::orthographic,8.,10.,0.))return 1;
    }
    std::fflush(stdout);
    studio::machines::PhongRasterSettings settings;       // no geometry file: the row's built-in room
    studio::machines::PhongRasterView view;
    constexpr int width = 320, height = 180;
    std::string error;
    const auto pixels = studio::machines::phong_raster_draw_one(settings,width,height,view,&error);
    if (pixels.empty()) { std::printf("SKIP no OpenGL 4.3 context: %s\n",error.c_str()); return 77; }
    std::size_t lit = 0, differs = 0;
    const float* first = pixels.data();
    for (std::size_t i = 0; i < std::size_t(width)*height; ++i) {
        const float* p = &pixels[i*4];
        if (p[0]+p[1]+p[2] > 0.f) ++lit;
        if (p[0] != first[0] || p[1] != first[1] || p[2] != first[2]) ++differs;
    }
    // The settings round trip as a saved row's do.
    studio::machines::PhongRasterSettings back;
    struct Sink final : OutputArchive { std::vector<std::uint8_t> b; bool write(const void* d, size_t n) override {
        b.insert(b.end(),static_cast<const std::uint8_t*>(d),static_cast<const std::uint8_t*>(d)+n); return true; } } sink;
    struct Source final : InputArchive { const std::vector<std::uint8_t>& b; size_t at{}; explicit Source(const std::vector<std::uint8_t>& v):b(v){}
        bool read(void* d, size_t n) override { if (at+n > b.size()) return false; std::memcpy(d,b.data()+at,n); at += n; return true; } };
    settings.geometry = "x";
    const bool saved = settings.serialize(sink);
    Source source{sink.b};
    const bool loaded = saved && back.deserialize(source) && back.geometry == "x";
    const bool ok = lit > std::size_t(width)*height/2 && differs > std::size_t(width)*height/10 && loaded;
    std::printf("%s phong_raster: %zu of %d pixels lit, %zu differ from the first, settings %s\n",ok ? "ok  " : "FAIL",lit,
                width*height,differs,loaded ? "round trip" : "DO NOT round trip");
    if (!ok) return 1;

    // The player's lens is bent on the card. Every pixel must be the one the map names, blended as PlayerLensMap::sample
    // blends it, to one step of 255; a second frame with the same lens, and a new lens, must hold too.
    {
        using namespace studio::machines;
        using Clock=std::chrono::steady_clock;
        Raster raster;
        std::string why;
        if(!raster.open("",why)){std::printf("FAIL lens pass: %s\n",why.c_str());return 1;}
        constexpr int w=1280,h=720;
        Target straight{};
        raster.draw_scene(straight,w,h,GL_RGBA8,PhongRasterView{});
        const auto source=raster.read8(straight);
        PlayerLensMap lens;
        for(const double focal:{20.,20.,30.}) {
            DrawRequest draw{};
            draw.width=w;draw.height=h;draw.player_focal_mm=focal;draw.player_projection=panorama::Projection::equisolid;
            const auto field=panorama::perspective_field(draw.player_projection,focal,double(w)/h);
            if(!field){std::puts("FAIL lens pass: no field");return 1;}
            draw.fov=*field;
            lens.update(draw);
            auto start=Clock::now();
            const auto card=raster.read8(raster.bend(straight,lens.map,lens.revision));
            const double card_ms=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
            start=Clock::now();
            std::vector<std::uint8_t> expected(card.size());
            for(int i=0;i<w*h;++i) {
                auto* out=&expected[std::size_t(i)*4];
                out[3]=255;
                if(const auto at=lens.map[i];at[0]>=-.5f && at[1]>=-.5f)PlayerLensMap::sample(source,w,h,at[0],at[1],out);
            }
            const double cpu_ms=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
            int worst=0;std::size_t moved=0;
            for(std::size_t i=0;i<card.size();++i) {
                worst=std::max(worst,std::abs(int(card[i])-int(expected[i])));
                moved+=card[i]!=source[i];
            }
            const bool same=worst<=1 && moved>card.size()/100;
            std::printf("%s lens pass %.0f mm: worst difference %d of 255, %zu bytes bent, card %.2f ms with readback, CPU %.2f ms\n",
                        same?"ok  ":"FAIL",focal,worst,moved,card_ms,cpu_ms);
            if(!same)return 1;
        }
    }

    // A raster using the assigned-device context path must prove the same
    // device identity as the actual current context before registration.
    {
        using namespace studio::machines;
        using namespace nodus::gpu;
        Raster initial;
        std::string why;
        if (!initial.open("",why)) return 1;
        const gp_gl_compute_context native{reinterpret_cast<uintptr_t>(wglGetCurrentContext()),
            wgl::procedure,wgl::current_context,nullptr};
        OpenGLDeviceIdentity adapter{};
        const auto identity=query_opengl_device_identity(native,adapter);
        initial.close();
        if (identity==OpenGLIdentityStatus::available) {
            Raster assigned;
            if (!assigned.open("",why,&adapter,ProtectedContextPolicy::VerifiedDefaultDc)) {
                std::fprintf(stderr,"Assigned raster context: %s\n",why.c_str());
                return 1;
            }
            const auto context=assigned.assigned_context();
            if (!context.context_id || gp_mem_backend_get_registered_gl_context(context.context_id)!=context.context_id)
                return 1;
            assigned.release_current();
            if (!assigned.current()) return 1;
            assigned.close();
            if (gp_mem_backend_get_registered_gl_context(context.context_id)) return 1;
            adapter.adapter[0]^=1;
            if (assigned.open("",why,&adapter,ProtectedContextPolicy::VerifiedDefaultDc) || assigned.ready()) return 1;
        } else std::puts("SKIP assigned raster: driver did not expose exact GL device identity");
    }

    // The Studio draw over a packaged scene.
    namespace fs = std::filesystem;
    fs::path package = argc > 1 ? fs::path(argv[1])
        : fs::path("C:/Users/alber/AppData/Local/Temp/claude/s/710569122489/scratchpad/house_export/stage/install/game");
    if (!fs::exists(package/"studio.frag.glsl")) {
        std::printf("SKIP no packaged scene at %s\n",package.string().c_str());
        return 0;
    }
    const auto read = [&](const char* name) {
        std::ifstream in(package/name,std::ios::binary);
        return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in),{});
    };
    studio::machines::PhongRasterScene scene;
    const auto property = read(fs::exists(package/"studio-property.sdl.txt") ? "studio-property.sdl.txt" : "studio-property.txt");
    scene.property.assign(property.begin(),property.end());
    scene.mesh = read("geometry.f32");
    for (const char* name : {"pbr","phong","enamel","texstack"}) scene.materials[name] = read((std::string(name)+".f32").c_str());
    if (argc == 4 && std::string_view(argv[3]) == "--live-panorama") {
        using namespace studio::machines;
        Raster raster;
        std::string why;
        if (!raster.open("",why)) { std::printf("SKIP live panorama: %s\n",why.c_str()); return 77; }
        raster.load_studio(package.string(),scene);
        auto& inputs=raster.studio()->inputs();
        inputs.have_lanes=true;
        DrawRequest player;
        player.eye={15.71,4.644,-3.78};
        player.feed=0;
        player.changed=true;
        const auto draw=[&](int shader,std::uint64_t level,double ev) {
            inputs.lanes[0].shader=shader;
            player.level=level;
            player.ev=ev;
            return capture_panorama(raster,player.eye,640,320,ev,false,&player);
        };
        const auto studio=draw(phong_shader_studio,0,0.);
        const auto base=draw(phong_shader_base,0,0.);
        const auto cartoon=draw(phong_shader_cartoon,0,0.);
        const auto coarse=draw(phong_shader_studio,phong_levels,0.);
        const auto dim=draw(phong_shader_studio,0,-2.);
        const bool good=studio!=base && studio!=cartoon && base!=cartoon && studio!=coarse && studio!=dim;
        std::printf("%s live panorama follows the player's shader, frame level, and exposure\n",good ? "PASS" : "FAIL");
        return good ? 0 : 1;
    }
    if (argc > 3 && std::string_view(argv[3]) == "--traversal") {
        using namespace studio::machines;
        Raster raster;
        std::string why;
        if (!raster.open("",why)) { std::printf("SKIP traversal: %s\n",why.c_str()); return 77; }
        try {
            raster.load_studio(package.string(),scene);
            DrawRequest request;
            request.eye={15.71,4.644,-3.78};
            request.direction={0.,0.,1.};
            request.width=width;
            request.height=height;
            request.target=&raster.prepare(raster.still_target(),width,height,GL_RGBA32F);
            request.plan.has_optics=true;
            request.plan.optics={35.,5.,4.,.036,.024,.035,.004375,1.};
            const auto frames=raster.studio()->capture_hdr(std::span<const DrawRequest>(&request,1));
            if (frames.size()!=1 || frames.front().size()!=std::size_t(width)*height*4) return 1;
            const auto& frame=frames.front();
            if (!std::ranges::all_of(frame,[](float value){return std::isfinite(value);}) ||
                *std::max_element(frame.begin(),frame.end())<=0.f) return 1;
            std::printf("ok traversal full HDR with camera optics\n");
            return 0;
        } catch (const std::exception& error) {
            std::printf("FAIL traversal: %s\n",error.what());
            return 1;
        }
    }
    // One picture for a look: <package> <out file> --view ex ey ez dx dy dz fov shader marks width height [shadows].
    // The linear RGBA floats, bottom row first, go to the file; shader and marks are the Phong panel's positions and
    // shadows its SHADOWS switch (0 fast, 1 full).
    if ((argc == 15 || argc == 16) && std::string_view(argv[3]) == "--view") {
        studio::machines::PhongRasterSettings one;
        one.shaders = package.string();
        studio::machines::PhongRasterView at;
        for (int i = 0; i < 3; ++i) { at.eye[i] = std::atof(argv[4+i]); at.direction[i] = std::atof(argv[7+i]); }
        at.fov = std::atof(argv[10]);
        at.shader = std::atoi(argv[11]);
        at.marks = std::atoi(argv[12]);
        at.full_shadows = argc == 16 && std::atoi(argv[15]) != 0;
        const int w = std::atoi(argv[13]), h = std::atoi(argv[14]);
        std::string failure;
        const auto begun = std::chrono::steady_clock::now();
        const auto picture = studio::machines::phong_raster_draw_one(one,w,h,at,&failure,&scene);
        const double ms = std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begun).count();
        if (picture.empty()) { std::printf("FAIL view: %s\n",failure.c_str()); return 1; }
        std::ofstream out(argv[2],std::ios::binary);
        out.write(reinterpret_cast<const char*>(picture.data()),std::streamsize(picture.size()*sizeof(float)));
        std::printf("ok   view %dx%d shader %d marks %d shadows %d: %.0f ms with its load\n",w,h,at.shader,at.marks,
                    int(at.full_shadows),ms);
        return 0;
    }
    // A photo order's picture of the packaged house: <package> <out.ppm> --photo ex ey ez dx dy dz fov ev width height
    // [the closed studio: least x y z, greatest x y z].
    if ((argc == 14 || argc == 20) && std::string_view(argv[3]) == "--photo") {
        using namespace studio::machines;
        Raster raster;
        std::string why;
        if (!raster.open("",why)) { std::printf("SKIP photo: %s\n",why.c_str()); return 77; }
        try {
            const auto text = reinterpret_cast<const char* (*)(unsigned)>(proc("glGetString"));
            std::printf("photo on %s\n",text ? text(0x1F01) : "an unnamed card");
            raster.load_studio(package.string(),scene);
            PhotoOrder order;
            for (std::size_t i = 0; i < 3; ++i) { order.eye[i] = std::atof(argv[4+i]); order.direction[i] = std::atof(argv[7+i]); }
            order.vertical_fov = std::atof(argv[10]);
            order.ev = std::atof(argv[11]);
            order.width = std::atoi(argv[12]);
            order.height = std::atoi(argv[13]);
            for (int i = 14; i < argc; ++i) order.studio[std::size_t(i-14)] = std::atof(argv[i]);
            for (int run = 0; run < 2; ++run) {
                const auto begun = std::chrono::steady_clock::now();
                Photographing work;
                work.order = order;
                const auto pixels = capture_photo(raster,work,std::chrono::steady_clock::time_point::max());
                std::printf("ok   photo %dx%d of the house in %.0f ms\n",order.width,order.height,
                            std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begun).count());
                std::ofstream out(argv[2],std::ios::binary);
                out << "P6 " << order.width << ' ' << order.height << " 255\n";
                out.write(reinterpret_cast<const char*>(pixels.data()),std::streamsize(pixels.size()));
            }
            return 0;
        } catch (const std::exception& error) {
            std::printf("FAIL photo: %s\n",error.what());
            return 1;
        }
    }
    if (argc > 3 && std::string_view(argv[3]) == "--panorama") {
        using namespace studio::machines;
        Raster raster;
        std::string why;
        if (!raster.open("",why)) { std::printf("SKIP panorama: %s\n",why.c_str()); return 77; }
        try {
            raster.load_studio(package.string(),scene);
            constexpr int w=4096,h=2048;
            const auto pixels=capture_panorama(raster,{15.71,4.644,-3.78},w,h,0.);
            const auto bmp=bmp_of8(pixels,w,h);
            std::ofstream out(argv[2],std::ios::binary);
            out.write(reinterpret_cast<const char*>(bmp.data()),std::streamsize(bmp.size()));
            if (!out) return 1;
            std::printf("ok panorama %d x %d\n",w,h);
            return 0;
        } catch (const std::exception& error) {
            std::printf("FAIL panorama: %s\n",error.what());
            return 1;
        }
    }
    // phong_raster_test <package> <unused> --live w h ex ey ez dx dy dz: a player's feed. The lamps' shadow pictures are
    // drawn again when a caster moves and at no other time (not when the sun turns or a photograph was drawn between), and
    // the frame is then a raster's of its own. Then what a frame costs by the shader and by the SHADOWS switch.
    if (argc == 12 && std::string_view(argv[3]) == "--live") {
        using namespace studio::machines;
        using Clock = std::chrono::steady_clock;
        const int w = std::atoi(argv[4]), h = std::atoi(argv[5]);
        const auto at = [&](int i) { return std::atof(argv[i]); };
        const V3 eye{at(6),at(7),at(8)}, direction{at(9),at(10),at(11)};
        const auto geometry = std::make_shared<StudioGeometryState>(parse_scene(scene.property,package.string()));
        SkyState sky{};
        sky.revision = 1.; sky.sun[0] = .3; sky.sun[1] = .8; sky.sun[2] = .5;
        sky.light[0] = -.3; sky.light[1] = -.8; sky.light[2] = -.5; sky.light_intensity = 1.;
        sky.light_color[0] = sky.light_color[1] = sky.light_color[2] = 1.;
        sky.moon[1] = -1.;
        struct Feed {
            Raster raster;
            DrawRequest request;
            Studio& studio() { return *raster.studio(); }
        };
        const auto open = [&](Feed& feed) {
            std::string why;
            if (!feed.raster.open("",why)) throw std::runtime_error(why);
            feed.raster.load_studio(package.string(),scene,geometry);
            auto& r = feed.request;
            r.target = &feed.raster.prepare(feed.raster.feed_target(0,3),w,h,GL_RGBA8);
            r.width = w; r.height = h; r.eye = eye; r.direction = direction; r.fov = 60.; r.feed = 0;
            auto& in = feed.studio().inputs();
            in.have_lanes = true;
            in.lanes[0] = {0.,1.,true,4,false};
        };
        const auto draw = [&](Feed& feed) {
            feed.raster.current();
            feed.studio().sync_geometry();
            feed.studio().inputs().sky = sky;
            const auto began = Clock::now();
            feed.studio().draw(feed.request);   // it waits for the card
            feed.request.changed = false;
            return std::chrono::duration<double,std::milli>(Clock::now()-began).count();
        };
        // Draws until no lamp's shadow picture has been drawn for 400 ms; the longest frame.
        const auto settle = [&](Feed& feed) {
            double worst = 0.;
            auto seen = feed.studio().lamp_shadow_passes();
            for (auto still = Clock::now(); Clock::now()-still < std::chrono::milliseconds(400);) {
                worst = std::max(worst,draw(feed));
                if (std::exchange(seen,feed.studio().lamp_shadow_passes()) != feed.studio().lamp_shadow_passes()) still = Clock::now();
            }
            return worst;
        };
        const auto picture = [&](Feed& feed) { feed.raster.current(); return feed.raster.read8(*feed.request.target); };
        const char* names[]{"Studio","Base","Cartoon"};
        try {
            Feed feed;
            open(feed);
            const auto fresh = [&](int shader) {
                Feed other;
                open(other);
                other.studio().inputs().lanes[0].shader = shader;
                settle(other);
                return picture(other);
            };
            std::set<int> casters;
            const auto placed = [](const auto& m, const V3& from) {
                V3 out{};
                for (std::size_t i = 0; i < 3; ++i) out[i] = m[i]*from[0]+m[4+i]*from[1]+m[8+i]*from[2]+m[12+i];
                return out;
            };
            for (const auto& p : geometry->scene.placements) {
                if (p.pose <= 0 || !p.opaque || geometry->scene.avatar_poses.contains(p.pose)) continue;
                const auto to = placed(geometry->base_poses[std::size_t(p.pose)],placed(p.transform,p.center));
                if (std::hypot(to[0]-eye[0],to[1]-eye[1],to[2]-eye[2]) < 5.) casters.insert(p.pose);
            }
            if (casters.empty()) throw std::runtime_error("No posed caster near the eye");
            bool good = true;
            for (int shader = 0; shader < 2; ++shader) {
                geometry->set_pose_changes(0,{});
                feed.studio().inputs().lanes[0].shader = shader;
                settle(feed);
                const auto drawn = [&] { return feed.studio().lamp_shadow_passes(); };
                const auto check = [&](const char* what, bool redrawn) {
                    const auto before = drawn();
                    const auto worst = settle(feed);
                    const auto count = drawn()-before;
                    const bool same = picture(feed) == fresh(shader), right = (count != 0) == redrawn;
                    std::printf("%s %s, %s: %llu lamp shadow pictures drawn, longest frame %.1f ms, %s\n",same && right ? "ok  " : "FAIL",
                                names[shader],what,static_cast<unsigned long long>(count),worst,
                                same ? "the same picture as a fresh raster's" : "ANOTHER PICTURE");
                    good = good && same && right;
                };
                check("nothing changed",false);
                sky.light[0] += .1; sky.revision += 1.;
                check("the sun turned",false);
                feed.request.changed = true;
                check("a photograph was drawn between",false);
                std::vector<PoseChange> moved;
                for (const int pose : casters) {
                    auto matrix = geometry->base_poses[std::size_t(pose)];
                    matrix[12] += .4f;
                    moved.push_back({std::uint32_t(pose),pose_replace,matrix});
                }
                geometry->set_pose_changes(0,moved);
                check("casters moved",true);
            }
            geometry->set_pose_changes(0,{});
            constexpr int rounds = 60;
            for (const bool full : {false,true}) for (int shader = 0; shader < 3; ++shader) {
                auto& lane = feed.studio().inputs().lanes[0];
                lane.shader = shader;
                lane.full_shadows = full;
                settle(feed);
                std::vector<double> ms;
                for (int k = 0; k < rounds; ++k) ms.push_back(draw(feed));
                std::ranges::sort(ms);
                std::printf("     %s, shadows %s, %d x %d, 4 samples: median %.1f ms of %d frames, least %.1f, nine in ten under %.1f\n",
                            names[shader],full ? "full" : "fast",w,h,ms[rounds/2],rounds,ms.front(),ms[rounds*9/10]);
            }
            return good ? 0 : 1;
        } catch (const std::exception& e) {
            std::printf("FAIL live: %s\n",e.what());
            return 1;
        }
    }
    // phong_raster_test <package> <unused> --panoramas <width>: places one after another on one raster, which keeps the
    // lamps' shadow maps between them. Each picture must be the one a raster of its own makes, also after a caster or a
    // lamp moved, a lamp was dimmed or switched, and other lamps are lit.
    if (argc > 4 && std::string_view(argv[3]) == "--panoramas") {
        using namespace studio::machines;
        using Clock = std::chrono::steady_clock;
        const int w = std::atoi(argv[4]);
        const auto geometry = std::make_shared<StudioGeometryState>(parse_scene(scene.property,package.string()));
        const std::array<V3,4> places{{{15.71,4.644,-3.78},{15.88,4.65,-1.32},{16.52,4.65,-2.73},{15.12,4.65,-23.02}}};
        std::map<std::string,double> levels;   // the light groups' levels, as house power gives them
        const auto fresh = [&](const V3& eye) {
            Raster raster;
            std::string why;
            if (!raster.open("",why)) throw std::runtime_error(why);
            raster.load_studio(package.string(),scene,geometry);
            raster.studio()->sync_geometry();
            raster.studio()->inputs().light_levels = levels;
            return capture_panorama(raster,eye,w,w/2,0.);
        };
        Raster raster;
        std::string why;
        if (!raster.open("",why)) { std::printf("SKIP panoramas: %s\n",why.c_str()); return 77; }
        try {
            raster.load_studio(package.string(),scene,geometry);
            raster.studio()->sync_geometry();
            const auto timed = [&](const V3& eye, const char* what) {
                if (!raster.current()) throw std::runtime_error("The raster's context cannot be made current");
                const auto began = Clock::now();
                auto pixels = capture_panorama(raster,eye,w,w/2,0.);
                std::printf("     panorama %d x %d, %s: %.0f ms\n",w,w/2,what,
                            std::chrono::duration<double,std::milli>(Clock::now()-began).count());
                return pixels;
            };
            timed(places[0],"shadows drawn");
            for (std::size_t i = 2; i < places.size(); ++i) timed(places[i],"shadows kept");
            const auto& eye = places[1];
            auto last = timed(eye,"shadows kept");
            bool ok = last == fresh(eye);
            std::printf("%s kept shadows: %s\n",ok ? "ok  " : "FAIL",ok ? "the same picture" : "ANOTHER PICTURE");
            // The base sphere is its own picture, the same each time, and leaves the full one as it was.
            raster.current();
            const auto base_timed = [&] {
                const auto began = Clock::now();
                auto pixels = capture_base_panorama(raster,eye,w,w/2,0.);
                std::printf("     base panorama %d x %d: %.0f ms\n",w,w/2,
                            std::chrono::duration<double,std::milli>(Clock::now()-began).count());
                return pixels;
            };
            const auto base = base_timed();
            std::size_t bright{};
            for (std::size_t i = 0; i < base.size(); i += 4) bright += base[i]+base[i+1]+base[i+2] > 30;
            const bool seen = bright*2 > base.size()/4, repeats = base == base_timed(), other = base != last;
            const bool kept = timed(eye,"after the base panoramas") == last;
            std::printf("%s base panorama: %zu of %zu points lit, %s, %s, the full picture %s\n",
                        seen && repeats && other && kept ? "ok  " : "FAIL",bright,base.size()/4,
                        repeats ? "the same twice" : "NOT THE SAME TWICE",other ? "not the full picture" : "THE FULL PICTURE",
                        kept ? "unchanged after it" : "CHANGED AFTER IT");
            ok = ok && seen && repeats && other && kept;
            // Each change must show in the picture, and the picture must be a fresh raster's.
            const auto check = [&](const char* what) {
                raster.current();   // the fresh raster took the thread's context
                raster.studio()->sync_geometry();
                raster.studio()->inputs().light_levels = levels;
                auto now = timed(eye,what);
                const bool same = now == fresh(eye), differs = now != last;
                std::printf("%s %s: %s, %s\n",same && differs ? "ok  " : "FAIL",what,same ? "the same picture" : "ANOTHER PICTURE",
                            differs ? "changed from the last" : "NOT CHANGED from the last");
                ok = ok && same && differs;
                last = std::move(now);
            };
            // Every opaque thing with a pose of its own within four metres of the eye (doors, furniture's moving parts),
            // and the lamp nearest it.
            const auto away = [&](const V3& at) {
                return std::hypot(at[0]-eye[0],at[1]-eye[1],at[2]-eye[2]);
            };
            std::set<int> casters;
            const auto placed = [](const auto& m, const V3& at) {
                V3 out{};
                for (std::size_t i = 0; i < 3; ++i) out[i] = m[i]*at[0]+m[4+i]*at[1]+m[8+i]*at[2]+m[12+i];
                return out;
            };
            for (const auto& p : geometry->scene.placements)
                if (p.pose > 0 && p.opaque && !geometry->scene.avatar_poses.contains(p.pose) &&
                    away(placed(geometry->base_poses[std::size_t(p.pose)],placed(p.transform,p.center))) < 4.)
                    casters.insert(p.pose);
            auto& lights = geometry->scene.lights;
            StudioLight* lamp{};
            for (std::size_t i = 2; i < lights.size(); ++i)
                if (lights[i].intensity > 0. && (!lamp || away(lights[i].position) < away(lamp->position))) lamp = &lights[i];
            if (casters.empty() || !lamp) throw std::runtime_error("No posed caster or no lamp near the eye");
            std::vector<PoseChange> moved;
            for (const int pose : casters) {
                auto matrix = geometry->base_poses[std::size_t(pose)];
                matrix[12] += .4f;
                moved.push_back({std::uint32_t(pose),pose_replace,matrix});
            }
            std::printf("     %zu casters near the eye move\n",casters.size());
            geometry->set_pose_changes(0,moved);
            check("casters moved");
            geometry->set_pose_changes(0,{});
            check("the casters moved back");
            lamp->position[0] += .5;
            check("a lamp moved");
            levels[lamp->group] = .3;
            check("a lamp dimmed");
            levels[lamp->group] = 0.;
            check("a lamp switched off");
            std::set<std::string> groups;
            for (std::size_t i = 2; i < lights.size(); ++i) groups.insert(lights[i].group);
            std::size_t k{};
            for (const auto& group : groups) levels[group] = k++%2 ? 1. : 0.;
            check("every other lamp group lit");
            levels.clear();
            check("every lamp lit again");
            return ok ? 0 : 1;
        } catch (const std::exception& error) {
            std::printf("FAIL panoramas: %s\n",error.what());
            return 1;
        }
    }
    studio::machines::PhongRasterSettings studio_settings;
    studio_settings.shaders = package.string();
    studio::machines::PhongRasterView eye;
    eye.eye[0] = 0.; eye.eye[1] = 4.; eye.eye[2] = 9.;
    eye.direction[0] = 0.; eye.direction[1] = -.35; eye.direction[2] = -1.;
    eye.fov = 55.;
    std::string failure;
    const auto picture = studio::machines::phong_raster_draw_one(studio_settings,width,height,eye,&failure,&scene);
    if (picture.empty()) { std::printf("FAIL studio draw: %s\n",failure.c_str()); return 1; }
    if (argc > 2) {   // the linear RGBA float pixels, bottom row first, for a look
        std::ofstream dump(argv[2],std::ios::binary);
        dump.write(reinterpret_cast<const char*>(picture.data()),std::streamsize(picture.size()*sizeof(float)));
    }
    constexpr float clear[3]{.035f,.075f,.12f};
    std::size_t scene_pixels = 0, varying = 0;
    double peak = 0.;
    for (std::size_t i = 0; i < std::size_t(width)*height; ++i) {
        const float* p = &picture[i*4];
        if (std::abs(p[0]-clear[0]) > 1e-4f || std::abs(p[1]-clear[1]) > 1e-4f || std::abs(p[2]-clear[2]) > 1e-4f) ++scene_pixels;
        if (std::abs(p[0]-picture[0]) > 1e-3f || std::abs(p[1]-picture[1]) > 1e-3f) ++varying;
        peak = std::max(peak,double(std::max({p[0],p[1],p[2]})));
    }
    const bool lit_scene = scene_pixels > std::size_t(width)*height/4 && varying > std::size_t(width)*height/10 && peak > .05;
    std::printf("%s phong_raster studio: %zu of %d pixels are scene, %zu vary, peak %.3f\n",lit_scene ? "ok  " : "FAIL",
                scene_pixels,width*height,varying,peak);
    if (!lit_scene) return 1;
    // The live shaders, where the package carries them: the same view by the base and by the cartoon shader. Each
    // must light the scene, and neither may be Marble Studio Phong's picture again (what a shader left out draws).
    if (fs::exists(package/"live_base.frag.glsl")) {
        for (const auto& [shader,name] : {std::pair{1,"base"},{2,"cartoon"}}) {
            auto live_eye = eye;
            live_eye.shader = shader;
            const auto begun = std::chrono::steady_clock::now();
            const auto live = studio::machines::phong_raster_draw_one(studio_settings,width,height,live_eye,&failure,&scene);
            const double ms = std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begun).count();
            if (live.empty()) { std::printf("FAIL live %s draw: %s\n",name,failure.c_str()); return 1; }
            if (argc > 2) {
                std::ofstream dump(std::string(argv[2])+"."+name,std::ios::binary);
                dump.write(reinterpret_cast<const char*>(live.data()),std::streamsize(live.size()*sizeof(float)));
            }
            std::size_t painted = 0, other = 0;
            double top = 0.;
            for (std::size_t i = 0; i < std::size_t(width)*height; ++i) {
                const float *p = &live[i*4], *s = &picture[i*4];
                if (std::abs(p[0]-clear[0]) > 1e-4f || std::abs(p[1]-clear[1]) > 1e-4f || std::abs(p[2]-clear[2]) > 1e-4f) ++painted;
                if (std::abs(p[0]-s[0]) > 2e-2f || std::abs(p[1]-s[1]) > 2e-2f || std::abs(p[2]-s[2]) > 2e-2f) ++other;
                top = std::max(top,double(std::max({p[0],p[1],p[2]})));
            }
            const bool good = painted > std::size_t(width)*height/4 && other > std::size_t(width)*height/10 && top > .05;
            std::printf("%s phong_raster live %s: %zu of %d pixels are scene, %zu are not Studio Phong's, peak %.3f, "
                        "%.0f ms with its load\n",good ? "ok  " : "FAIL",name,painted,width*height,other,top,ms);
            if (!good) return 1;
        }
    } else std::puts("SKIP live shaders: the package does not carry them");

    // A photo ordered on the row's port, with and without a second copy of the property as its subject.
    {
        using namespace studio::machines;
        // A small scene with the package's shaders and tables: a floor, a box and a glass box. The whole house takes
        // long enough per photograph for Windows to reset an integrated GPU.
        PhongRasterScene small;
        small.materials=scene.materials;
        {
            std::vector<float> cube;
            for (int axis = 0; axis < 3; ++axis) for (const float side : {-.5f,.5f}) {
                const int u=(axis+1)%3, v=(axis+2)%3;
                const float corners[4][2]{{-.5f,-.5f},{.5f,-.5f},{.5f,.5f},{-.5f,.5f}};
                for (const int k : {0,1,2,0,2,3}) {
                    const int c=side>0.f ? k : (4-k)%4;     // wound so the face turns outward
                    float vertex[6]{};
                    vertex[axis]=side;vertex[u]=corners[c][0];vertex[v]=corners[c][1];vertex[3+axis]=2.f*side;
                    cube.insert(cube.end(),vertex,vertex+6);
                }
            }
            const auto* bytes=reinterpret_cast<const std::uint8_t*>(cube.data());
            small.mesh.assign(bytes,bytes+cube.size()*sizeof(float));
        }
        const std::string text=
            "nodus.machine-studio-property.v1\nsun 0 -1 -.3 1 1 1\nvertices 36\nminimum -6 -1 -6\nmaximum 6 6 6\n"
            "emissive_light 2 4 3 1 1 1 20 \"P\" \"hall\"\n"
            "panel_screen \"glass\" 0 3 2 1 0 0 0 1 0 1 .5 4 2\n"
            "instance 0 36 0 0 1 0 0 0 0 -.1 0 10 0 0 0 .2 0 0 0 10\n"
            "instance 0 36 0 0 1 0 0 0 -1.5 .5 0 1 0 0 0 1 0 0 0 1\n"
            "instance 0 36 0 0 0 0 0 0 -.2 .5 1 .5 0 0 0 .5 0 0 0 .5\n";
        small.property.assign(text.begin(),text.end());
        {   // the tables' sizes, as the package declares them
            std::istringstream lines(std::string(property.begin(),property.end()));
            for (std::string line; std::getline(lines,line);)
                if (line.starts_with("material ")) small.property+=line+"\n";
        }
        PhongRasterSettings config;
        config.shaders=package.generic_string();
        config.phong.addresses.card=1;config.phong.addresses.state=100;config.phong.addresses.view=200;
        MemoryOutputArchive saved;
        if(!config.serialize(saved))return 1;
        MemoryInputArchive loaded(saved.bytes);
        PhongRasterRowImpl row;
        if(!row.deserialize(loaded))return 1;
        house_test::Ports pins;
        pins.available[raster_photo_pin]=true;
        pins.access.connected=[](void*,int) -> int32_t { return 0; };   // no geometry feed to wait on
        const auto packet=[&](int pin,const std::vector<std::uint8_t>& bytes) {
            const std::uint64_t shape[]{bytes.size()};
            const auto token=nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
            if(token && nodus_tensor_write(token,0,bytes.data(),bytes.size())==std::int64_t(bytes.size()))pins.send(pin,token);
        };
        packet(6,std::vector<std::uint8_t>(small.property.begin(),small.property.end()));packet(7,small.mesh);packet(8,small.materials["pbr"]);packet(9,small.materials["phong"]);
        packet(10,small.materials["enamel"]);packet(11,small.materials["texstack"]);
        const auto send=[&](const std::vector<double>& words) {
            const std::uint64_t shape[]{words.size()};
            const auto token=nodus_tensor_create(NODUS_DTYPE_F64,1,shape);
            if(token && nodus_tensor_write(token,0,words.data(),words.size()*sizeof(double))==std::int64_t(words.size()*sizeof(double)))
                pins.send(raster_photo_order_pin,token);
        };
        const auto tick=[&]() {
            RawStackFrame frame{};raw_stack_init_frame(frame,4096);
            ToolStackContext context{};context.stack.raw=&frame;context.row_ports=&pins.access;
            row.execute_stack(context);
            raw_stack_free_mask(frame);if(frame.backend)gp_mem_backend_release(frame.backend);
        };
        const std::array<double,16> one{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
        PhotoOrder order;
        order.width=320;order.height=180;order.eye={0.,4.,9.};
        const double length=std::sqrt(1.+.35*.35);
        order.direction={0.,-.35/length,-1./length};order.vertical_fov=55.;order.subject=one;
        const auto answered=[&](std::uint64_t ticket,std::vector<std::uint8_t>* picture) {
            if(pins.outputs[raster_photo_pin].empty())return false;
            const auto taken=pins.take<PhotoTaken>(raster_photo_pin);
            if(taken.ticket!=ticket)return false;
            if(!picture)return taken.image==0;
            NodusTensorDesc desc{};
            if(!taken.image || nodus_tensor_describe(taken.image,&desc)!=NODUS_OK || desc.dtype!=NODUS_DTYPE_U8 || desc.rank!=3 ||
               desc.shape[2]!=3)return false;
            picture->resize(std::size_t(desc.total_bytes));
            const bool read=nodus_tensor_read(taken.image,0,picture->data(),picture->size())==std::int64_t(picture->size());
            nodus_tensor_destroy(taken.image);
            return read;
        };
        const auto check=[](bool good,const char* what) {
            if(!good)std::printf("FAIL phong_raster photo: %s\n",what);
            return good;
        };
        std::vector<std::uint8_t> plain,with,again,large,moved;
        // A stand elsewhere than the walker has it: drawn where the order puts it, and back again after.
        order.ticket=1;order.stands={{0,one}};order.stands[0].second[12]=1.;
        send(encode_photo_order(order));tick();
        if(!check(answered(1,&moved),"no picture with a stand moved"))return 1;
        order.ticket=2;order.stands={{0,one}};
        send(encode_photo_order(order));tick();
        if(!check(answered(2,&plain),"no picture") || !check(plain!=moved,"the stand is not where the order puts it"))return 1;
        order.ticket=8;order.stands={{9999,one}};
        send(encode_photo_order(order));tick();
        if(!check(answered(8,nullptr),"a stand the scene does not have"))return 1;
        order.stands.clear();
        order.ticket=3;order.parts={{1,2}};order.subject[12]=3.;order.subject[13]=1.;
        send(encode_photo_order(order));tick();
        if(!check(answered(3,&with),"no picture with a subject") || !check(with!=plain,"the subject is not in the picture"))return 1;
        order.ticket=4;order.parts.clear();
        send(encode_photo_order(order));tick();
        if(!check(answered(4,&again),"no picture after removal") || !check(again==plain,"the removed subject left its mark"))return 1;
        order.ticket=5;order.width=order.height=0;
        send(encode_photo_order(order));tick();
        if(!check(answered(5,nullptr),"a set-up-only order"))return 1;
        send(std::vector<double>(4,1.));tick();
        if(!check(pins.outputs[raster_photo_pin].empty(),"a bad order was answered"))return 1;
        const std::uint64_t panel_shape[]{2,4,4};
        std::vector<std::uint8_t> panel(32,255);
        for (std::size_t i = 0; i < 4; ++i) panel[i*4+1]=panel[i*4+2]=0;       // its top half red, its lower half white
        const auto panel_token=nodus_tensor_create(NODUS_DTYPE_U8,3,panel_shape);
        nodus_tensor_write(panel_token,0,panel.data(),panel.size());
        pins.send(raster_panel_pin,panel_token);
        pins.access.connected=[](void*,int pin) -> int32_t { return pin==raster_terminal_frame; };
        pins.available[raster_terminal_frame]=true;
        order.ticket=6;order.width=320;order.height=180;
        send(encode_photo_order(order));tick();
        const auto mirror=pins.take<TerminalGlass>(raster_terminal_frame);
        std::vector<std::uint8_t> copy(panel.size());
        const bool mirrored=mirror.feed==raster_panel_pin && mirror.image==panel_token &&
            nodus_tensor_read(mirror.image,0,copy.data(),copy.size())==std::int64_t(copy.size()) && copy==panel;
        nodus_tensor_destroy(mirror.image);
        if(!check(mirrored,"terminal did not receive the glass pixels"))return 1;
        tick();
        if(!check(pins.outputs[raster_terminal_frame].empty(),"unchanged terminal picture sent twice"))return 1;
        std::vector<std::uint8_t> lit;
        if(!check(answered(6,&lit),"no picture of a panel"))return 1;
        if (argc > 2) {
            std::ofstream dump(std::string(argv[2])+".panel.ppm",std::ios::binary);
            dump << "P6 320 180 255\n";
            dump.write(reinterpret_cast<const char*>(lit.data()),std::streamsize(lit.size()));
        }
        std::array<int,2> red{},white{};                                        // how many pixels, and the sum of their rows
        for (int y = 0; y < 180; ++y) for (int x = 0; x < 320; ++x) {
            const auto* p=&lit[std::size_t(y*320+x)*3];
            if(!std::memcmp(p,&plain[std::size_t(y*320+x)*3],3))continue;
            if(p[0]>150 && p[1]<60) { ++red[0];red[1]+=y; } else if(p[0]>150 && p[1]>150) { ++white[0];white[1]+=y; }
        }
        if(!check(red[0]>100 && white[0]>100 && red[1]/red[0]<white[1]/white[0],"the panel's picture is not on its glass"))return 1;
        order.ticket=7;order.width=2048;order.height=1024;
        const auto begun=std::chrono::steady_clock::now();
        send(encode_photo_order(order));
        int parts=0;                                                            // the mixer gives it its 25 ms at a time
        do { tick();++parts; } while(pins.outputs[raster_photo_pin].empty() && parts<400);
        if(!check(parts>1,"a large picture was taken in one go"))return 1;
        const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begun).count();
        if(!check(answered(7,&large),"no large picture"))return 1;
        std::printf("ok   phong_raster photo: subject in and out, 2048x1024 of the small scene in %.0f ms, %d parts\n",ms,parts);

        // The live draw: with the subject it differs, and after it is removed it is the draw from before.
        Raster live;
        std::string why;
        if(!live.open("",why)) { std::printf("FAIL live subject: %s\n",why.c_str()); return 1; }
        live.load_studio(package.string(),small);
        auto& target=live.prepare(live.feed_target(0,1),320,180,GL_RGBA8);
        DrawRequest request;
        request.target=&target;request.width=320;request.height=180;request.eye=order.eye;request.direction=order.direction;
        request.fov=55.;request.feed=0;request.changed=true;request.fallback_samples=4;
        const auto drawn=[&]() {
            live.studio()->draw(request);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));   // live point shadows wait for casters to settle
            live.studio()->draw(request);
            return live.read8(target);
        };
        const auto before=drawn();
        request.changed=false;
        PhotoOrder subject=order;
        subject.parts={{1,2}};
        live.studio()->set_subject(subject);
        const auto shown=drawn();
        live.studio()->set_subject(order);
        const auto removed=drawn();
        if(!check(shown!=before,"the live draw lacks the subject") || !check(removed==before,"the live draw after removal differs"))return 1;
        std::puts("ok   phong_raster live subject");
    }

    // Everything the row's ports bring, on the same package: the sky and clouds, the lens, live point shadows, the wall
    // projector, the screens, the key lamps and the mesh updates. Each must draw without an OpenGL error, and the sky
    // must be in the picture where the room is not.
    using namespace studio::machines;
    Raster raster;
    std::string why;
    if (!raster.open("",why)) { std::printf("FAIL full draw: %s\n",why.c_str()); return 1; }
    try {
        PhongRasterScene extended = scene;
        extended.property +=
            "minimum -6 0 -6\nmaximum 6 6 6\nphong_led 1\nlight_mesh_center 0 1 0 3\n"
            "emissive_light 2 2 1 1 .8 .6 3 \"Lamp\" \"Hall\"\n"
            "grouped_emissive_light 0 3 0 1 1 1 5 \"Lamps\" \"All\"\n"
            "monitor 0 64 36 0 1 -3 1 0 0 0 1 0 0 0 1\n"
            "monitor_roster 32 18 0 1 -3 1 0 0 0 1 0 0 0 1\n"
            "light_profile_display 0 64 36 1 1 -3 1 0 0 0 1 0 0 0 1\n"
            "lab_tv 0 64 36 2 1 -3 1 0 0 0 1 0 0 0 1\n"
            "hdr_monitor linear 0 64 36 3 1 -3 1 0 0 0 1 0 0 0 1\n"
            "hdr_monitor hdr 0 64 36 4 1 -3 1 0 0 0 1 0 0 0 1\n"
            "blueprint_screen 0 64 36 5 1 -3 1 0 0 0 1 0 0 0 1\n"
            "wall_projector 64 36 0 3 -5 0 1.5 -1 1.5 .85\n";
        // The package may already declare the screens; a second declaration is refused, so only the missing ones are added.
        for (const char* key : {"monitor ","monitor_roster ","light_profile_display ","lab_tv ","hdr_monitor linear ","hdr_monitor hdr ",
                                "blueprint_screen ","wall_projector "}) {
            if (scene.property.find(std::string("\n")+key) == std::string::npos && scene.property.rfind(key,0) != 0) continue;
            const auto at = extended.property.rfind(std::string("\n")+key);
            if (at == std::string::npos) continue;
            extended.property.erase(at+1,extended.property.find('\n',at+1)-at);
        }
        raster.load_studio(package.string(),extended);
        auto* studio = raster.studio();
        constexpr int w = 320, h = 180;
        auto& target = raster.prepare(raster.feed_target(0,1),w,h,GL_RGBA8);
        DrawRequest request;
        request.target = &target; request.width = w; request.height = h;
        // Outdoors, above the scene's highest point and back from its far edge, looking a little down across it: the top
        // of the frame is sky, the rest the scene, wherever the house's rooms are.
        const auto& bounds = studio->scene();
        request.eye = {.5*(bounds.minimum[0]+bounds.maximum[0]),bounds.maximum[1]+3.,bounds.maximum[2]+8.};
        request.direction = {0.,-.25,-1.}; request.fov = 55.;
        request.feed = 0; request.changed = true; request.fallback_samples = 4;
        request.plan.present = true;
        request.plan.visible.assign(studio->scene().placements.size(),1.);
        request.plan.revision = 1.;
        studio->draw(request);
        const auto before = raster.read8(target);
        auto& in = studio->inputs();
        in.sky_texture = std::make_shared<SkyTexture>();
        auto& sky_texture = *in.sky_texture;
        sky_texture.revision = 1.;
        for (int r = 0; r < SkyTexture::height; ++r) for (int c = 0; c < SkyTexture::width; ++c) {
            sky_texture.rgb[r][c][0] = .3f+.4f*float(r)/SkyTexture::height; sky_texture.rgb[r][c][1] = .5f; sky_texture.rgb[r][c][2] = .9f;
        }
        sky_texture.irradiance_up[0] = .3f; sky_texture.irradiance_up[1] = .4f; sky_texture.irradiance_up[2] = .6f;
        sky_texture.irradiance_down[0] = sky_texture.irradiance_down[1] = sky_texture.irradiance_down[2] = .1f;
        in.clouds = std::make_shared<CloudTexture>();
        in.clouds->revision = 1.;
        for (auto& row : in.clouds->texel) for (auto& texel : row) { texel[0] = .4f; texel[1] = .3f; texel[2] = .7f; }
        in.clouds->sky_through = .7f; in.clouds->sun_scattered = .2f;
        SkyState sky{};
        sky.revision = 1.; sky.sun[0] = .3; sky.sun[1] = .8; sky.sun[2] = .5;
        sky.light[0] = -.3; sky.light[1] = -.8; sky.light[2] = -.5; sky.light_intensity = 1.;
        sky.moon[1] = -1.;
        in.sky = sky;
        in.lanes[0] = {0.,1.,true,4,false};
        in.have_lanes = true;
        for (std::size_t i = 0; i < in.digits.size(); ++i) in.digits[i] = int(i%10);
        std::vector<std::uint8_t> frame(64*36*4,200);
        for (const auto which : {Screen::projector,Screen::lab_tv,Screen::console_overlay,Screen::blueprint,Screen::light_profile,
                                 Screen::hdr_linear,Screen::hdr_display}) studio->set_screen(which,frame.data(),64,36);
        studio->set_screen(Screen::console_roster,frame.data(),32,18);
        const std::vector<float> patch(6*3,.5f);
        studio->update_mesh(0,3,1,patch.data());
        in.lamps["probe"] = {1.,1.,0.,0.};
        request.plan.has_optics = true;
        request.plan.optics = {50.,4.,2.8,.036,.024,.0517,.009,1.};
        request.plan.revision = 2.;
        studio->draw(request);
        const auto after = raster.read8(target);
        std::size_t sky_top = 0, changed = 0;
        for (int x = 0; x < w; ++x) {
            const auto* a = &after[std::size_t(x)*4];
            const auto* b = &before[std::size_t(x)*4];
            if (std::abs(int(a[0])-int(b[0]))+std::abs(int(a[1])-int(b[1]))+std::abs(int(a[2])-int(b[2])) > 30) ++sky_top;
        }
        for (std::size_t i = 0; i < before.size(); ++i) if (before[i] != after[i]) ++changed;
        const bool full = sky_top > std::size_t(w)/2 && changed > before.size()/10;
        std::printf("%s phong_raster full: sky replaces the clear colour on %zu of %d top pixels, %zu bytes differ with sky, lens, shadows, screens\n",
                    full ? "ok  " : "FAIL",sky_top,w,changed);
        if (!full) return 1;

        // The frame's levels (phong_level_steps), at the size a feed has: how long each draws, and what of the picture it
        // changes. A stripped frame must be quicker at the last level, the whole one after it must be the picture it was,
        // and the sun's shadow of what moved while shadows were dropped must be in the next whole frame. One drawn smaller must
        // lie where the one before it did: moved four pixels any way, it fits worse.
        {
            constexpr int lw = 1280, lh = 720, rounds = 24;
            auto& wide = raster.prepare(raster.feed_target(0,3),lw,lh,GL_RGBA8);
            request.target = &wide; request.width = lw; request.height = lh; request.changed = false;
            std::array<std::vector<double>,phong_levels+1> ms;
            std::array<std::vector<std::uint8_t>,phong_levels+1> shown;
            const auto at_level = [&](std::uint64_t level) {
                request.level = level;
                const auto begun = std::chrono::steady_clock::now();
                studio->draw(request);   // it waits for the card
                return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begun).count();
            };
            // What settles after a change (the lamps' shadow pictures wait 150 ms) settles first.
            for (const auto until = std::chrono::steady_clock::now()+std::chrono::seconds(1); std::chrono::steady_clock::now() < until;)
                for (std::uint64_t k = 0; k <= phong_levels; ++k) at_level(k);
            for (int round = 0; round < rounds; ++round)
                for (std::uint64_t k = 0; k <= phong_levels; ++k) {
                    ms[k].push_back(at_level(k));
                    if (!round) shown[k] = raster.read8(wide);
                }
            bool good = true;
            for (std::uint64_t k = 0; k <= phong_levels; ++k) {
                std::ranges::sort(ms[k]);
                std::size_t other = 0, worst = 0;
                double apart = 0.;
                for (std::size_t i = 0; i < shown[k].size(); i += 4) {
                    std::size_t most = 0;
                    for (int c = 0; c < 3; ++c) {
                        const auto d = std::size_t(std::abs(int(shown[k][i+std::size_t(c)])-int(shown[0][i+std::size_t(c)])));
                        most = std::max(most,d);
                        apart += double(d);
                    }
                    other += most > 2;
                    worst = std::max(worst,most);
                }
                std::printf("     phong_raster level %d (drops %s%s; %d x %d drawn): median %.3f ms of %d draws, least %.3f; %.2f%% of pixels differ from "
                            "the whole frame by more than 2 of 255, mean %.3f, most %zu\n",int(k),k > 1 ? "also " : "",
                            !k ? "nothing" : *phong_level_steps[k-1].drops ? phong_level_steps[k-1].drops : "pixels",
                            int(std::lround(lw*(k ? phong_level_steps[k-1].size : 1.))),
                            int(std::lround(lh*(k ? phong_level_steps[k-1].size : 1.))),ms[k][ms[k].size()/2],rounds,ms[k].front(),
                            100.*double(other)/double(lw*lh),apart/double(3*lw*lh),worst);
                if (argc > 2) {
                    const auto bmp = bmp_of8(shown[k],lw,lh);
                    std::ofstream picture_file(std::string(argv[2])+".level"+std::to_string(k)+".bmp",std::ios::binary);
                    picture_file.write(reinterpret_cast<const char*>(bmp.data()),std::streamsize(bmp.size()));
                }
                if (k > 1 && phong_level_steps[k-1].size < phong_level_steps[k-2].size) {
                    const auto fit = [&](int dx, int dy) {
                        double sum = 0.;
                        for (int y = 4; y < lh-4; ++y)
                            for (int x = 4; x < lw-4; ++x)
                                for (std::size_t c = 0; c < 3; ++c)
                                    sum += std::abs(int(shown[k][std::size_t(y*lw+x)*4+c])-int(shown[k-1][std::size_t((y+dy)*lw+x+dx)*4+c]));
                        return sum/(3.*(lw-8)*(lh-8));
                    };
                    const double in_place = fit(0,0), moved = std::min({fit(4,0),fit(-4,0),fit(0,4),fit(0,-4)});
                    std::printf("     it is %.3f from the level before it, and %.3f moved four pixels\n",in_place,moved);
                    if (!(in_place < moved)) { std::printf("FAIL phong_raster level %d is not where the level before it is\n",int(k)); good = false; }
                }
                if (k && !other) { std::printf("FAIL phong_raster level %d changed nothing: it drops nothing\n",int(k)); good = false; }
            }
            if (!(ms[phong_levels][rounds/2] < ms[0][rounds/2])) { std::puts("FAIL phong_raster: the last level is no quicker than the whole frame"); good = false; }
            at_level(0);
            if (raster.read8(wide) != shown[0]) { std::puts("FAIL phong_raster: a whole frame after stripped ones is not the picture it was"); good = false; }
            if (studio->can_skip_live_sky_occlusion()) {
                request.changed = true;
                const auto lamp_passes = studio->lamp_shadow_passes();
                at_level(3);
                const auto fast = raster.read8(wide);
                const auto saved_lane = in.lanes[0];
                in.lanes[0].shader = phong_shader_base;
                in.lanes[0].full_shadows = false;
                at_level(2);
                if (raster.read8(wide) != fast || studio->lamp_shadow_passes() != lamp_passes) {
                    std::puts("FAIL phong_raster: level 3 must draw Base with unshadowed lamps");
                    good = false;
                }
                in.lanes[0] = saved_lane;
                for (const auto level : {4u,5u,6u}) {
                    const auto sky_before = studio->sky_shadow_draws();
                    at_level(level);
                    if (studio->shadow_passes() != 1 || studio->sky_shadow_draws() != sky_before+1) {
                        std::printf("FAIL phong_raster: level %u must draw only the sky shadow map\n",level);
                        good = false;
                    }
                }
                const auto opaque_sky = raster.read8(wide);
                const auto sky_before = studio->sky_shadow_draws();
                at_level(7);
                if (studio->shadow_passes() != 0 || studio->sky_shadow_draws() != sky_before) {
                    std::puts("FAIL phong_raster: level 7 must skip all shadow maps");
                    good = false;
                }
                request.changed = false;
                at_level(6);
                if (studio->shadow_passes() != 1 || studio->sky_shadow_draws() != sky_before+1 ||
                    raster.read8(wide) != opaque_sky) {
                    std::puts("FAIL phong_raster: level 6 must restore sky occlusion after level 7");
                    good = false;
                }
            } else {
                std::puts("skip Phong shadow order: package needs the live lamp shader's sky occlusion switch");
            }
            // The sun turns while shadows are dropped.
            in.sky->light[0] = .5; in.sky->light[2] = .3;
            at_level(phong_levels);
            at_level(0);
            const auto owed = raster.read8(wide);
            request.changed = true;   // everything drawn afresh
            at_level(0);
            if (raster.read8(wide) != owed) { std::puts("FAIL phong_raster: a shadow dropped with a stripped frame was not drawn in the next whole one"); good = false; }
            std::printf("%s phong_raster levels: %d of them\n",good ? "ok  " : "FAIL",int(phong_levels));
            if (!good) return 1;
        }
        return 0;
    } catch (const std::exception& e) {
        std::printf("FAIL full draw: %s\n",e.what());
        return 1;
    }
}

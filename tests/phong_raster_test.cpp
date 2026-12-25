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
    if(argc==4&&std::string_view(argv[1])=="--geometry-only")return geometry_only(argv[2],argv[3]);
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

        // The frame's levels (phong_level_drops), at the size a feed has: how long each draws, and what of the picture it
        // changes. A stripped frame must be quicker at the last level, the whole one after it must be the picture it was,
        // and the sun's shadow of what moved while shadows were dropped must be in the next whole frame.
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
                std::printf("     phong_raster level %d (drops %s%s): median %.3f ms of %d draws, least %.3f; %.2f%% of pixels differ from "
                            "the whole frame by more than 2 of 255, mean %.3f, most %zu\n",int(k),k > 1 ? "also " : "",
                            k ? phong_level_drops[k-1] : "nothing",ms[k][ms[k].size()/2],rounds,ms[k].front(),
                            100.*double(other)/double(lw*lh),apart/double(3*lw*lh),worst);
                if (argc > 2) {
                    const auto bmp = bmp_of8(shown[k],lw,lh);
                    std::ofstream picture_file(std::string(argv[2])+".level"+std::to_string(k)+".bmp",std::ios::binary);
                    picture_file.write(reinterpret_cast<const char*>(bmp.data()),std::streamsize(bmp.size()));
                }
                if (k && !other) { std::printf("FAIL phong_raster level %d changed nothing: it drops nothing\n",int(k)); good = false; }
            }
            if (!(ms[phong_levels][rounds/2] < ms[0][rounds/2])) { std::puts("FAIL phong_raster: the last level is no quicker than the whole frame"); good = false; }
            at_level(0);
            if (raster.read8(wide) != shown[0]) { std::puts("FAIL phong_raster: a whole frame after stripped ones is not the picture it was"); good = false; }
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

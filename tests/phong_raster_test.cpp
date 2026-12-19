// phong_raster_test: the Phong raster row draws one frame headless, on a context of its own, and the picture has the scene
// in it (not only the clear colour). Skips (exit 77) when this machine opens no OpenGL 4.3 context.
// With a packaged scene (argument 1, or the house export's game folder when it exists): studio.vert.glsl, studio.frag.glsl,
// studio-property.sdl.txt, geometry.f32, pbr/phong/enamel/texstack.f32, drawn by the Studio path, and the picture must be a lit
// scene: pixels that are not the clear colour, and varying.
#include "house/phong_raster.cpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>

int main(int argc, char** argv) {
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
    return lit_scene ? 0 : 1;
}

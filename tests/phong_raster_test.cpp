// phong_raster_test: the Phong raster row draws one frame headless, on a context of its own, and the picture has the scene
// in it (not only the clear colour). Skips (exit 77) when this machine opens no OpenGL 4.3 context.
#include "house/phong_raster.cpp"

#include <cstdio>

int main() {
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
    return ok ? 0 : 1;
}

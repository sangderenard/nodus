// phong_still: render a single studio-property.sdl.txt + geometry.f32 still via Marble Studio's native OpenGL 4.3
// phong_raster_draw_one (studio.vert.glsl + studio.frag.glsl) and exposed_bytes tone mapping.
//
// Usage:
//   phong_still <shaders_and_tables_dir> <scene_dir> <out.bmp> <width> <height>
//               <ex> <ey> <ez> <tx> <ty> <tz> [fov_deg=40] [ev=0.0] [shader=0]
#include "house/phong_raster.cpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {
std::vector<std::uint8_t> read_file_bytes(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), {});
}

bool write_bmp24(const std::filesystem::path& path, int width, int height, const std::vector<std::uint8_t>& rgb_top_first) {
    const int row_stride = (width * 3 + 3) & ~3;
    const std::uint32_t pixel_bytes = std::uint32_t(row_stride) * std::uint32_t(height);
    const std::uint32_t file_bytes = 54u + pixel_bytes;
    std::uint8_t hdr[54]{};
    hdr[0] = 'B'; hdr[1] = 'M';
    auto u32 = [&](int off, std::uint32_t v) {
        hdr[off + 0] = std::uint8_t(v & 0xFF);
        hdr[off + 1] = std::uint8_t((v >> 8) & 0xFF);
        hdr[off + 2] = std::uint8_t((v >> 16) & 0xFF);
        hdr[off + 3] = std::uint8_t((v >> 24) & 0xFF);
    };
    auto u16 = [&](int off, std::uint16_t v) {
        hdr[off + 0] = std::uint8_t(v & 0xFF);
        hdr[off + 1] = std::uint8_t((v >> 8) & 0xFF);
    };
    u32(2, file_bytes);
    u32(10, 54u);
    u32(14, 40u);
    u32(18, std::uint32_t(width));
    u32(22, std::uint32_t(height));
    u16(26, 1u);
    u16(28, 24u);
    u32(34, pixel_bytes);

    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));
    std::vector<std::uint8_t> row(std::size_t(row_stride), 0);
    for (int y = height - 1; y >= 0; --y) {
        const std::uint8_t* src = rgb_top_first.data() + std::size_t(y) * std::size_t(width) * 3;
        for (int x = 0; x < width; ++x) {
            row[std::size_t(x) * 3 + 0] = src[std::size_t(x) * 3 + 2];
            row[std::size_t(x) * 3 + 1] = src[std::size_t(x) * 3 + 1];
            row[std::size_t(x) * 3 + 2] = src[std::size_t(x) * 3 + 0];
        }
        out.write(reinterpret_cast<const char*>(row.data()), row_stride);
    }
    return bool(out);
}
} // namespace

int main(int argc, char** argv) {
    if (argc < 12) {
        std::fprintf(stderr, "Usage: phong_still <shaders_dir> <scene_dir> <out.bmp> <w> <h> <ex> <ey> <ez> <tx> <ty> <tz> [fov] [ev] [shader]\n");
        return 2;
    }
    namespace fs = std::filesystem;
    const fs::path shaders_dir = argv[1];
    const fs::path scene_dir = argv[2];
    const fs::path out_path = argv[3];
    const int width = std::atoi(argv[4]);
    const int height = std::atoi(argv[5]);
    const double ex = std::atof(argv[6]), ey = std::atof(argv[7]), ez = std::atof(argv[8]);
    const double tx = std::atof(argv[9]), ty = std::atof(argv[10]), tz = std::atof(argv[11]);
    const double fov = argc > 12 ? std::atof(argv[12]) : 40.0;
    const double ev = argc > 13 ? std::atof(argv[13]) : 0.0;
    const int shader = argc > 14 ? std::atoi(argv[14]) : 0;

    studio::machines::PhongRasterScene scene;
    const auto prop = read_file_bytes(scene_dir / "studio-property.sdl.txt");
    if (prop.empty()) { std::fprintf(stderr, "Missing %s\n", (scene_dir / "studio-property.sdl.txt").string().c_str()); return 1; }
    scene.property.assign(prop.begin(), prop.end());
    scene.mesh = read_file_bytes(scene_dir / "geometry.f32");
    if (scene.mesh.empty()) { std::fprintf(stderr, "Missing %s\n", (scene_dir / "geometry.f32").string().c_str()); return 1; }
    for (const char* name : {"pbr", "phong", "enamel", "texstack"}) {
        const std::string fname = std::string(name) + ".f32";
        auto bytes = read_file_bytes(scene_dir / fname);
        if (bytes.empty()) bytes = read_file_bytes(shaders_dir / fname);
        if (bytes.empty()) { std::fprintf(stderr, "Missing material table %s\n", fname.c_str()); return 1; }
        scene.materials[name] = std::move(bytes);
    }

    studio::machines::PhongRasterSettings settings;
    settings.shaders = shaders_dir.string();
    settings.samples = 4;

    double dx = tx - ex, dy = ty - ey, dz = tz - ez;
    const double len = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (len < 1e-9) { std::fprintf(stderr, "Degenerate camera view\n"); return 1; }
    dx /= len; dy /= len; dz /= len;

    studio::machines::PhongRasterView view;
    view.eye[0] = ex; view.eye[1] = ey; view.eye[2] = ez;
    view.direction[0] = dx; view.direction[1] = dy; view.direction[2] = dz;
    view.fov = fov;
    view.exposure = 1.0;
    view.shader = shader;
    view.full_shadows = true;

    std::string error;
    const auto pixels = studio::machines::phong_raster_draw_one(settings, width, height, view, &error, &scene);
    if (pixels.empty()) {
        std::fprintf(stderr, "phong_raster_draw_one failed: %s\n", error.c_str());
        return 1;
    }

    std::vector<std::uint8_t> rgb;
    if (shader == 0) {
        rgb = studio::machines::exposed_bytes(pixels, width, height, ev, 3);
    } else {
        rgb.resize(std::size_t(width) * std::size_t(height) * 3);
        for (int y = 0; y < height; ++y) {
            const int sy = height - 1 - y;
            for (int x = 0; x < width; ++x) {
                const float* p = &pixels[(std::size_t(sy) * std::size_t(width) + std::size_t(x)) * 4];
                auto clamp8 = [](float v) {
                    const float c = v < 0.f ? 0.f : (v > 1.f ? 1.f : v);
                    return std::uint8_t(std::lround(c * 255.f));
                };
                std::uint8_t* dst = &rgb[(std::size_t(y) * std::size_t(width) + std::size_t(x)) * 3];
                dst[0] = clamp8(p[0]);
                dst[1] = clamp8(p[1]);
                dst[2] = clamp8(p[2]);
            }
        }
    }

    if (!write_bmp24(out_path, width, height, rgb)) {
        std::fprintf(stderr, "Failed writing %s\n", out_path.string().c_str());
        return 1;
    }
    std::printf("wrote %s (%dx%d, shader=%d, ev=%.2f)\n", out_path.string().c_str(), width, height, shader, ev);
    return 0;
}

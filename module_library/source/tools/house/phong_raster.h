#pragma once
// The Phong raster row ("phong_raster"): the PHONG_GL draw as a catalogue row. It owns its own offscreen OpenGL context
// (a hidden window's), its framebuffers and textures, and draws the house with the Studio shaders (studio.vert.glsl and
// studio.frag.glsl of the package, read when the row loads its settings).
// Everything it draws arrives on its row ports; it holds no pointer to the host or to the tensor state library:
//   port 5 (inputs mirror in): the Phong resolve chip's input packets, the same packets it writes to the library (U8
//     tensor: 12 request words {op, card, 1, address, ...}, then the payload); op 8 stores the payload at `address`: the
//     frame request {width, height, redraw, exposure} at addresses.frame, the camera's view packets at addresses.view + k
//     (slot 0 = count, then the packet, phong_view_packet.h), the slime geometry at addresses.slime, the inventory image's
//     mesh handle at addresses.image, the walker's poses at addresses.state + phong_state_poses.
//   port 6 (scene in): the property text (U8 tensor, the file "studio-property.txt"'s lines: sun, material, vertices,
//     instance, mesh_detail, emissive_light), port 7 (mesh in): geometry.f32 (U8 tensor, six floats a vertex), ports 8..12
//     (material tables in): pbr, phong, enamel, texstack (U8 tensors of float32 rows) and inventory-materials (the text
//     catalogue, lines of "name" id). The newest of each replaces the last; the scene is drawn once the property text, the
//     mesh and the four tables are all in.
//   a work ticket on the stack, U64[4] {card, address, work id, generation} (the library's dispatch to a worker), is a
//     frame job (address = addresses.frame), a slime job (addresses.slime) or an image job (addresses.image). The receipt
//     U64[9] goes back on the stack as the shader job's does. Until a scene is in the row shows its last good state.
//   a still order on the stack, a U8 tensor of "key value" lines (width, height, exposure), is an HDR still: the row draws
//     it at that resolution and pushes the image as BMP file bytes (a U8 tensor) for the save row, and sends the 640x360
//     scene-linear preview on row port 4 (HdrStillPreview).
//   a still order with "projection panorama", "eye x y z", and a 2:1 width/height captures six square perspectives
//     in the Studio scene, stitches their linear pixels, and applies one HDR normalization to the surround image.
// Frames leave on row ports 0..3, one per video feed (player, studio, map, slime), as pixels: one token each, the handle of
// a U8 tensor [height, width, 4] (RGBA, top row first), so the video matrix, the VCR and the antenna transmitter carry the
// picture itself.
// Row ports: 0..3 video out (feeds 0..3), 4 still preview out, 5 inputs mirror in, 6 scene in, 7 mesh in, 8..12 material tables in,
// then (each a token = a tensor handle, the newest kept): 13 sky texture (SkyTexture, U8), 14 cloud texture (CloudTexture, U8),
// 15 sky state (SkyState, U8) - the heavens' 'to Phong' pins; 16 wall projector frame, 17 Lab TV frame, 18 console overlay,
// 19 console roster, 22 blueprint frame, 23 light profile frame, 24 linear HDR monitor frame, 25 HDR monitor frame (U8 [h,w,4] or
// [h,w,3], top row first); 20 console view (F64[6]: crop x y w h, inset x y, the shader's uniforms), 21 map player pixel (F64[2]);
// 26 key lamps (text lines: "key" active r g b), 27 transfer throws (text lines: "panel" position), 28 mesh updates (u32 first,
// u32 vertices, u64 revision, then six floats a vertex: the sheets, panel mounts and curtain frames), 29 curtain samples (F64 a
// curtain: the sample of its pose track). Ports 30..32 are the camera board's filtered answers (shadow caster masks,
// light influence mask, geometry group names: held as sent), 33 light levels (text lines: "group" level, house power's branch volts over
// 120, scaling that group's Light gain), 34 light sources (text lines: "profile" "group", Light's own list; the scene's derived list is
// used only until it arrives). The camera feeds read view slot feed+1 and draw at the request's size; video_width and
// video_height are not used by them.
// Settings (magic 'HPRR', version 4): the Phong addresses and glyphs (PhongSettings), the built-in room's geometry file
// (float32 position + normal, six floats a vertex; empty: the row's built-in test room, drawn only when no scene is in), the
// shaders' folder, the still's default size, the video feeds' size, the multisample count, the slime's material, the
// preview panorama and whether its paired VCR records carry the environment used for the draw.
#include "house/phong_board.h"
#include "house/slime_frame.h"
#include "row_settings.h"
#include "render_mixer.h"
#include <cstdint>
#include <cstring>
#include <map>
#include <utility>
#include <string>
#include <vector>

namespace studio::machines {
struct PhongRasterSettings {
    PhongSettings phong;
    std::string geometry;
    std::string shaders;                                   // the folder holding studio.vert.glsl and studio.frag.glsl
    std::uint32_t still_width{640}, still_height{360};
    std::uint32_t video_width{1280}, video_height{720};    // the feeds' size
    std::uint32_t samples{4};                              // multisampling of the live feeds (0: none)
    std::int32_t slime_material{-1};                       // the slime's Phong material (earth_wire_green's)
    bool preview_panorama{};                              // coarse spherical first pass, preserving the full HDR still lane
    std::uint8_t record_environment{};                     // paired VCR exposure records carry the draw's heavens
    RenderMixer mixer{render_mixer};                      // who draws first, and how much at a time
    std::string render_package_identity;                  // retained authored assets used by the file rows
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        const auto version=mixer!=render_mixer?6u:render_package_identity.empty()?4u:5u;
        if (!house::open_settings(w,house::magic("HPRR"),version)) return false;
        std::vector<std::uint8_t> base;
        // The Phong settings are their own record; its bytes lead, sized.
        struct Sink final : OutputArchive {
            std::vector<std::uint8_t>& bytes;
            explicit Sink(std::vector<std::uint8_t>& b) : bytes(b) {}
            bool write(const void* p, std::size_t n) override {
                bytes.insert(bytes.end(),static_cast<const std::uint8_t*>(p),static_cast<const std::uint8_t*>(p)+n);
                return true;
            }
        } sink{base};
        if (!phong.serialize(sink)) return false;
        w(base)(geometry)(shaders)(still_width)(still_height)(video_width)(video_height)(samples)(slime_material)(preview_panorama)(record_environment);
        if(version>=5)w(render_package_identity);
        if(version>=6)for(const auto& job:mixer)w(job.priority)(job.part_ms)(job.still_s);
        return w.ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t magic{},version{};
        if (!r(magic)(version).ok || magic!=house::magic("HPRR") || version<2 || version>6) return false;
        std::vector<std::uint8_t> base;
        PhongRasterSettings s;
        r(base)(s.geometry)(s.shaders)(s.still_width)(s.still_height)(s.video_width)(s.video_height)(s.samples)(s.slime_material);
        if(version>=3)r(s.preview_panorama);
        if(version>=4)r(s.record_environment);
        if(version>=5)r(s.render_package_identity);
        if(version>=6)for(auto& job:s.mixer)r(job.priority)(job.part_ms)(job.still_s);
        if (!r.ok || s.still_width < 1 || s.still_height < 1 || s.still_width > 8192 || s.still_height > 8192 ||
            s.video_width < 1 || s.video_height < 1 || s.video_width > 8192 || s.video_height > 8192 || s.samples > 16 ||
            s.record_environment>2 || (version==5 && s.render_package_identity.size()!=64) ||
            (version>=6 && ((!s.render_package_identity.empty() && s.render_package_identity.size()!=64) || !valid(s.mixer)))) return false;
        struct Source final : InputArchive {
            const std::vector<std::uint8_t>& bytes;
            std::size_t at{};
            explicit Source(const std::vector<std::uint8_t>& b) : bytes(b) {}
            bool read(void* p, std::size_t n) override {
                if (at+n > bytes.size()) return false;
                std::memcpy(p,bytes.data()+at,n);
                at += n;
                return true;
            }
        } source{base};
        if (!s.phong.deserialize(source)) return false;
        *this = std::move(s);
        return true;
    }
};

// The picture of one draw: the camera and the exposure.
// shader: a PhongShader (phong_board.h). Marble Studio Phong gives the scene-linear picture; another gives the picture
// a live feed set to it shows, where the shader folder carries the live shaders, and Marble Studio Phong's where not.
struct PhongRasterView { double eye[3]{0.,1.5,5.}, direction[3]{0.,0.,-1.}, fov{50.}, exposure{1.}; int shader{}, marks{}; bool full_shadows{}; };

// What the row's scene ports bring, for a host or a test that draws one frame itself.
struct PhongRasterScene {
    std::string property;                                        // port 6
    std::vector<std::uint8_t> mesh;                              // port 7
    std::map<std::string,std::vector<std::uint8_t>> materials;   // ports 8..12: pbr, phong, enamel, texstack, inventory-materials
};
// Draws one frame headless on a context of its own and returns its RGBA float pixels (width*height*4, bottom row first),
// or empty when no context opens. With a scene (and the settings' shaders folder) it is the Studio draw, in scene-linear
// light; without, the built-in room. For the still, the test and the host's checks; the row draws the same way.
std::vector<float> phong_raster_draw_one(const PhongRasterSettings& settings, int width, int height, const PhongRasterView& view,
                                         std::string* error = nullptr, const PhongRasterScene* scene = nullptr);
ITool* make_phong_raster();
} // namespace studio::machines

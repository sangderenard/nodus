#pragma once
// The Phong raster row ("phong_raster"): the PHONG_GL draw as a catalogue row. It owns its own offscreen OpenGL context
// (a hidden SDL window's), its framebuffers and textures, and draws what the Phong board orders:
//   a work ticket on the stack, U64[4] {card, address, work id, generation} (the library's dispatch to a worker), is a
//     frame job (address = addresses.frame), a slime job (addresses.slime) or an image job (addresses.image). Its inputs
//     are read from the tensor state library under the ticket, where the Phong rows put them (phong_board.h): the frame
//     request {width, height, redraw, exposure} at addresses.frame, the camera's view packets at addresses.view + k
//     (slot 0 = count, then the packet, phong_view_packet.h), the slime geometry at addresses.slime. The receipt U64[9]
//     goes back on the stack as the shader job's does.
//   a still order on the stack, a U8 tensor of "key value" lines (width, height, exposure), is an HDR still: the row draws
//     it at that resolution and pushes the image as BMP file bytes (a U8 tensor) for the save row, and sends the 640x360
//     scene-linear preview on row port 4 (HdrStillPreview).
// Frames leave on row ports 0..3, one per video feed (player, studio, map, slime), as VideoSignal packets whose texture is
// a name in this row's own context.
// Row ports: 0..3 video out (feeds 0..3), 4 still preview out.
// Settings (magic 'HPRR', version 1): the Phong addresses and glyphs (PhongSettings), the package's geometry file
// (float32 position + normal, six floats a vertex; empty: the row's built-in test room) and the still's default size.
#include "house/phong_board.h"
#include "house/slime_frame.h"
#include "row_settings.h"
#include <cstdint>
#include <cstring>
#include <utility>
#include <string>
#include <vector>

namespace nodus::gpu { class TensorStateLibraryTool; }

namespace studio::machines {
struct PhongRasterSettings {
    PhongSettings phong;
    std::string geometry;
    std::uint32_t still_width{640}, still_height{360};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w,house::magic("HPRR"),1)) return false;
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
        w(base)(geometry)(still_width)(still_height);
        return w.ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        if (!house::open_settings(r,house::magic("HPRR"),1)) return false;
        std::vector<std::uint8_t> base;
        PhongRasterSettings s;
        r(base)(s.geometry)(s.still_width)(s.still_height);
        if (!r.ok || s.still_width < 1 || s.still_height < 1 || s.still_width > 8192 || s.still_height > 8192) return false;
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
struct PhongRasterView { double eye[3]{0.,1.5,5.}, direction[3]{0.,0.,-1.}, fov{50.}, exposure{1.}; };

class PhongRasterRow;   // the row's drawing, for a host or a test that draws one frame itself
// The host gives the row the tensor state library it reads its tickets' inputs from (the row refuses tickets without one).
void bind_phong_raster_library(nodus::gpu::TensorStateLibraryTool* library);
// Draws one frame headless on a context of its own and returns its RGBA float pixels (width*height*4, bottom row first),
// or empty when no context opens. For the still, the test and the host's checks; the row draws the same way.
std::vector<float> phong_raster_draw_one(const PhongRasterSettings& settings, int width, int height, const PhongRasterView& view,
                                         std::string* error = nullptr);
ITool* make_phong_raster();
} // namespace studio::machines

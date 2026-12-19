#pragma once
// A small software canvas the display rows draw their pictures on: an RGBA8 image, top row first, with filled boxes,
// lines, discs and text (stb_easy_font's strokes, scaled). A finished picture leaves a row as a pixel frame: the handle of a
// U8 [height, width, 4] tensor (pixel_frame.h). No shell, no window, no library beyond the tensor substrate.
#include "common/tensors/abstraction/tensor_abi.h"
#include "stb_easy_font.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace studio::machines {
struct PixelColor { std::uint8_t r{}, g{}, b{}, a{255}; };
struct PixelCanvas {
    int width{}, height{};
    std::vector<std::uint8_t> rgba;
    PixelCanvas() = default;
    PixelCanvas(int w, int h) : width(w), height(h), rgba(std::size_t(std::max(0,w))*std::size_t(std::max(0,h))*4,0) {}
    void clear(PixelColor c) { for (std::size_t i = 0; i < rgba.size(); i += 4) put(i,c); }
    void plot(int x, int y, PixelColor c) {
        if (x >= 0 && y >= 0 && x < width && y < height) put((std::size_t(y)*std::size_t(width)+std::size_t(x))*4,c);
    }
    void box(float x, float y, float w, float h, PixelColor c) {
        const int x0 = std::max(0,int(std::floor(x))), y0 = std::max(0,int(std::floor(y)));
        const int x1 = std::min(width,int(std::ceil(x+w))), y1 = std::min(height,int(std::ceil(y+h)));
        for (int j = y0; j < y1; ++j) for (int i = x0; i < x1; ++i) put((std::size_t(j)*std::size_t(width)+std::size_t(i))*4,c);
    }
    void line(float x0, float y0, float x1, float y1, PixelColor c) {
        const float steps = std::max(1.f,std::max(std::fabs(x1-x0),std::fabs(y1-y0)));
        for (int i = 0; i <= int(steps); ++i) {
            const float t = float(i)/steps;
            plot(int(std::lround(x0+(x1-x0)*t)),int(std::lround(y0+(y1-y0)*t)),c);
        }
    }
    void disc(float x, float y, int radius, PixelColor c) {
        for (int dy = -radius; dy <= radius; ++dy) {
            const auto dx = std::floor(std::sqrt(double(radius*radius-dy*dy)));
            for (int dxi = -int(dx); dxi <= int(dx); ++dxi) plot(int(std::lround(x))+dxi,int(std::lround(y))+dy,c);
        }
    }
    // The text's width at scale 1 (stb_easy_font's), so a box can be sized to a label.
    static float text_width(const std::string& text) {
        std::string copy = text;
        return float(stb_easy_font_width(copy.data()));
    }
    void text(float x, float y, const std::string& text, float scale, PixelColor c) {
        if (text.empty()) return;
        std::string copy = text;
        std::vector<char> quads(std::max<std::size_t>(512,copy.size()*400));
        unsigned char color[4]{255,255,255,255};
        const int count = stb_easy_font_print(0.f,0.f,copy.data(),color,quads.data(),int(quads.size()));
        for (int q = 0; q < count; ++q) {
            float lo[2]{1e30f,1e30f}, hi[2]{-1e30f,-1e30f};
            for (int v = 0; v < 4; ++v) {
                float p[2];
                std::memcpy(p,quads.data()+std::size_t(q*4+v)*16,sizeof(p));
                for (int k = 0; k < 2; ++k) { lo[k] = std::min(lo[k],p[k]); hi[k] = std::max(hi[k],p[k]); }
            }
            box(x+lo[0]*scale,y+lo[1]*scale,std::max(1.f,(hi[0]-lo[0])*scale),std::max(1.f,(hi[1]-lo[1])*scale),c);
        }
    }
    // The picture as a pixel frame (0 when it cannot be made). The caller owns the handle.
    std::uint64_t frame() const {
        const std::uint64_t shape[3]{std::uint64_t(height),std::uint64_t(width),4};
        const auto id = nodus_tensor_create(NODUS_DTYPE_U8,3,shape);
        if (id && nodus_tensor_write(id,0,rgba.data(),std::int64_t(rgba.size())) != std::int64_t(rgba.size())) {
            nodus_tensor_destroy(id);
            return 0;
        }
        return id;
    }
private:
    void put(std::size_t at, PixelColor c) { rgba[at] = c.r; rgba[at+1] = c.g; rgba[at+2] = c.b; rgba[at+3] = c.a; }
};
} // namespace studio::machines

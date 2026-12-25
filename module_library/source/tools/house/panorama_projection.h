#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <thread>
#include <vector>

namespace studio::machines::panorama {
using Direction = std::array<double,3>;
// Codes and film law are those of Marble Studio's marble_projection.js and Spectral's
// STUDIO_PROJECTION_CODES. Take the pupil as the origin, right/up/forward as the view axes.
enum class Projection : int { rectilinear, equidistant, equisolid, stereographic, orthographic };
inline constexpr double player_gate_mm=24.,player_focal_mm=20.,player_focal_min_mm=8.,player_focal_max_mm=50.;
inline std::optional<double> field_angle(Projection projection,double radius) {
    if(!std::isfinite(radius)||radius<0.)return {};
    switch(projection) {
    case Projection::rectilinear:return std::atan(radius);
    case Projection::equidistant:if(radius<=std::numbers::pi)return radius;break;
    case Projection::equisolid:if(radius<=2.)return 2.*std::asin(radius*.5);break;
    case Projection::stereographic:return 2.*std::atan(radius*.5);
    case Projection::orthographic:if(radius<=1.)return std::asin(radius);break;
    }
    return {};
}
inline std::optional<Direction> film_ray(Projection projection,double focal_mm,double film_x,double film_y) {
    const auto radius=std::hypot(film_x,film_y);
    if(!std::isfinite(focal_mm)||focal_mm<=0.)return {};
    const auto theta=field_angle(projection,radius/focal_mm);
    if(!theta)return {};
    const auto scale=radius>0.?std::sin(*theta)/radius:0.;
    return Direction{film_x*scale,film_y*scale,std::cos(*theta)};
}
// The directional envelope for one rectilinear render. Paths reaching the back
// hemisphere require the existing cube/sphere capture instead.
inline std::optional<double> perspective_field(Projection projection,double focal_mm,double aspect) {
    const auto half=player_gate_mm*.5,radius=std::hypot(half*aspect,half);
    const auto theta=field_angle(projection,radius/focal_mm);
    if(!theta||*theta>=std::numbers::pi/2)return {};
    return 2.*std::atan(std::tan(*theta)*half/radius)*180./std::numbers::pi;
}
struct Face { Direction forward, up, right; };

// The same right/up axes used by the Studio perspective view. Pole faces
// have explicit up axes, avoiding the world-up singularity.
inline constexpr std::array<Face,6> faces{{
    {{ 0, 0, 1},{0,1,0},{-1,0,0}},
    {{-1, 0, 0},{0,1,0},{ 0,0,-1}},
    {{ 0, 0,-1},{0,1,0},{ 1,0,0}},
    {{ 1, 0, 0},{0,1,0},{ 0,0,1}},
    {{ 0, 1, 0},{0,0,1},{ 1,0,0}},
    {{ 0,-1, 0},{0,0,-1},{1,0,0}},
}};
inline constexpr double field_of_view=92.; // small perspective overlap for bilinear edge sampling

inline double dot(const Direction& a,const Direction& b) {
    return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];
}

// Pixel at the centre of the panorama points north (+Z in the property
// frame); longitude increases clockwise. As with the raster, row zero is
// the bottom of the image.
inline Direction ray(int x,int y,int width,int height) {
    const double longitude=(2.*(x+.5)/width-1.)*std::numbers::pi;
    const double latitude=((y+.5)/height-.5)*std::numbers::pi;
    const double horizontal=std::cos(latitude);
    return {-std::sin(longitude)*horizontal,std::sin(latitude),std::cos(longitude)*horizontal};
}

inline std::vector<float> stitch(const std::array<std::vector<float>,6>& images,int side,int width,int height) {
    if (side<1 || width<2 || height<1 || width!=2*height ||
        std::ranges::any_of(images,[&](const auto& image){return image.size()!=std::size_t(side)*side*4;}))
        throw std::runtime_error("Invalid panorama faces");
    std::vector<float> result(std::size_t(width)*height*4);
    const double tangent=std::tan(field_of_view*std::numbers::pi/360.);
    // Each line of the sphere is its own: they are shared among a few cores, so the raster is held for less.
    const auto lines=[&](int first,int step) {
      for (int y=first;y<height;y+=step) for (int x=0;x<width;++x) {
        const auto direction=ray(x,y,width,height);
        std::size_t selected=0;
        for (std::size_t i=1;i<faces.size();++i)
            if (dot(direction,faces[i].forward)>dot(direction,faces[selected].forward)) selected=i;
        const auto& face=faces[selected];
        const double depth=dot(direction,face.forward)*tangent;
        const double u=std::clamp((dot(direction,face.right)/depth+1.)*.5*side-.5,0.,double(side-1));
        const double v=std::clamp((dot(direction,face.up)/depth+1.)*.5*side-.5,0.,double(side-1));
        const int x0=int(u),y0=int(v),x1=std::min(x0+1,side-1),y1=std::min(y0+1,side-1);
        const auto& pixels=images[selected];
        const auto pixel=[&](int sx,int sy,int c){return pixels[(std::size_t(sy)*side+sx)*4+c];};
        for (int c=0;c<4;++c) {
            const double lower=std::lerp(pixel(x0,y0,c),pixel(x1,y0,c),u-x0);
            const double upper=std::lerp(pixel(x0,y1,c),pixel(x1,y1,c),u-x0);
            result[(std::size_t(y)*width+x)*4+c]=float(std::lerp(lower,upper,v-y0));
        }
      }
    };
    const int shares=std::clamp(int(std::thread::hardware_concurrency())/2,1,6);
    {
        std::vector<std::jthread> others;
        for (int share=1;share<shares;++share) others.emplace_back(lines,share,shares);
        lines(0,shares);
    }
    return result;
}
} // namespace studio::machines::panorama

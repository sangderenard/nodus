#pragma once
// The raster's native view matrices and the Camera Rack's conservative view
// sphere test. Browser presentation uses these same definitions on an exact
// retained pose instead of constructing a second scene filter.
#include "pose_change.h"
#include <array>
#include <cmath>
#include <numbers>

namespace studio::machines {
using StudioViewVector=std::array<double,3>;
using StudioViewMatrix=std::array<float,16>;
inline double studio_view_dot(const StudioViewVector& a,const StudioViewVector& b) {
    return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];
}
inline StudioViewVector studio_view_cross(const StudioViewVector& a,const StudioViewVector& b) {
    return {a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]};
}
inline StudioViewVector studio_view_unit(const StudioViewVector& v) {
    const auto length=std::sqrt(studio_view_dot(v,v));
    const auto scale=length>0.?1./length:1.;
    return {v[0]*scale,v[1]*scale,v[2]*scale};
}
inline StudioViewMatrix studio_view_look(const double eye[3],const double dir[3]) {
    const auto n=std::sqrt(dir[0]*dir[0]+dir[1]*dir[1]+dir[2]*dir[2]);
    const StudioViewVector f=n>1e-12?StudioViewVector{dir[0]/n,dir[1]/n,dir[2]/n}:StudioViewVector{0.,0.,-1.};
    const auto side=std::sqrt(f[2]*f[2]+f[0]*f[0]);
    StudioViewVector s=side>1e-12?StudioViewVector{-f[2]/side,0.,f[0]/side}:StudioViewVector{0.,0.,-1.};
    if(std::abs(f[1])>.9999)s={1.,0.,0.};
    const auto u=studio_view_cross(s,f);
    StudioViewMatrix m{};
    const double rows[3][3]{{s[0],s[1],s[2]},{u[0],u[1],u[2]},{-f[0],-f[1],-f[2]}};
    for(int row=0;row<3;++row) {
        for(int c=0;c<3;++c)m[std::size_t(c*4+row)]=float(rows[row][c]);
        m[std::size_t(12+row)]=-float(rows[row][0]*eye[0]+rows[row][1]*eye[1]+rows[row][2]*eye[2]);
    }
    m[15]=1.f;return m;
}
inline StudioViewMatrix studio_view_perspective(double aspect,double fov,double near_plane=.05,double far_plane=200.) {
    const double f=1./std::tan(fov*std::numbers::pi/360.);
    StudioViewMatrix m{};m[0]=float(f/aspect);m[5]=float(f);
    m[10]=float((far_plane+near_plane)/(near_plane-far_plane));m[11]=-1.f;m[14]=float(2.*far_plane*near_plane/(near_plane-far_plane));return m;
}
struct StudioViewFrustum {
    StudioViewVector eye{},forward{},right{},up{};
    double tx{},ty{},edge_x{},edge_y{};
    StudioViewFrustum(const StudioViewVector& origin,const StudioViewVector& direction,double fov,double aspect)
        :eye(origin),forward(direction),right(studio_view_unit(studio_view_cross(forward,{0.,1.,0.}))),up(studio_view_cross(right,forward)) {
        ty=std::tan(fov*std::numbers::pi/360.);tx=ty*aspect;edge_x=std::hypot(1.,tx);edge_y=std::hypot(1.,ty);
    }
    bool intersects(const StudioViewVector& center,double radius) const {
        const StudioViewVector delta{center[0]-eye[0],center[1]-eye[1],center[2]-eye[2]};
        const auto z=studio_view_dot(delta,forward);
        // Existing Camera Rack clip planes and conservative sphere tests.
        return z+radius>=.055 && z-radius<=175. &&
            std::abs(studio_view_dot(delta,right))<=z*tx+radius*edge_x &&
            std::abs(studio_view_dot(delta,up))<=z*ty+radius*edge_y;
    }
};
inline StudioViewVector studio_view_transformed(const StudioViewMatrix& m,const StudioViewVector& v,double w) {
    StudioViewVector out{};
    for(int a=0;a<3;++a)out[a]=m[a]*v[0]+m[a+4]*v[1]+m[a+8]*v[2]+m[a+12]*w;
    return out;
}
inline double studio_view_radius_scale(const StudioViewMatrix& m) {
    const StudioViewVector cols[]{{m[0],m[1],m[2]},{m[4],m[5],m[6]},{m[8],m[9],m[10]}};
    double bound=0.;for(const auto& a:cols){double row=0.;for(const auto& b:cols)row+=std::abs(studio_view_dot(a,b));bound=std::max(bound,row);}
    return std::sqrt(bound);
}
}

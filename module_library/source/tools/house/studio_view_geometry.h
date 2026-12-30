#pragma once
// The raster's native view matrices and the Camera Rack's conservative view
// sphere test. Browser presentation uses these same definitions on an exact
// retained pose instead of constructing a second scene filter.
#include "pose_change.h"
#include <array>
#include <algorithm>
#include <limits>
#include <span>
#include <vector>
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
    // straight up or down: +X, made square to the view
    if(std::abs(f[1])>.9999)s=studio_view_unit({1.-f[0]*f[0],-f[0]*f[1],-f[0]*f[2]});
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
template<class Center>
inline std::vector<std::size_t> studio_view_occluded(std::span<const double> bounds,std::span<const double> boxes,
    std::span<const double> pose,std::span<const double> visible,Center center_for,std::span<const double> lens,double& covered_depth) {
    const auto add=[](const StudioViewVector& a,const StudioViewVector& b){return StudioViewVector{a[0]+b[0],a[1]+b[1],a[2]+b[2]};};
    const auto sub=[](const StudioViewVector& a,const StudioViewVector& b){return StudioViewVector{a[0]-b[0],a[1]-b[1],a[2]-b[2]};};
    const auto scale=[](const StudioViewVector& a,double k){return StudioViewVector{a[0]*k,a[1]*k,a[2]*k};};
    struct Face {
        StudioViewVector outward;
        double depth;
        std::array<StudioViewVector,4> sides;
    };
    // Keep a margin for the GPU's float transforms and depth tests.
    constexpr double margin = .001;
    const StudioViewVector eye{pose[0],pose[1],pose[2]}, forward{pose[3],pose[4],pose[5]};
    std::vector<Face> faces;
    // A closed view can be covered by several faces together. Intersect each
    // face cone with the top and bottom rays of the viewport. Convexity proves
    // every ray between them, without sampling across a narrow gap.
    struct Strip { double left,right,depth; };
    std::vector<Strip> strips;
    const auto right=studio_view_unit(studio_view_cross(forward,{0.,1.,0.})),up=studio_view_cross(right,forward);
    const double ty=std::tan(lens[0]*std::numbers::pi/360.),tx=ty*lens[1];
    for (std::size_t offset=0; offset<boxes.size(); offset+=12) {
        const auto box = boxes.subspan(offset,12);
        const auto center = sub(StudioViewVector{box[0],box[1],box[2]},eye);
        const StudioViewVector axes[]{{box[3],box[4],box[5]}, {box[6],box[7],box[8]}, {box[9],box[10],box[11]}};
        for (int axis=0; axis<3; ++axis) for (double sign : {-1.,1.}) {
            const auto normal = studio_view_unit(scale(studio_view_cross(axes[(axis+1)%3],axes[(axis+2)%3]),sign));
            const auto face = add(center,scale(axes[axis],sign));
            const auto depth = -studio_view_dot(normal,face);
            if (depth <= margin) continue;
            const auto& u = axes[(axis+1)%3];
            const auto& v = axes[(axis+2)%3];
            const std::array<StudioViewVector,4> corners{sub(sub(face,u),v),sub(add(face,u),v),add(add(face,u),v),add(sub(face,u),v)};
            if (std::any_of(corners.begin(),corners.end(),[&](const StudioViewVector& corner) {
                const auto distance = studio_view_dot(corner,forward);
                return distance < .055+margin || distance > 175.-margin;
            })) continue;
            Face planes{normal,depth,{}};
            for (std::size_t edge=0; edge<corners.size(); ++edge) {
                const auto side = studio_view_unit(studio_view_cross(corners[edge],corners[(edge+1)%4]));
                planes.sides[edge] = studio_view_dot(side,face) < 0 ? scale(side,-1.) : side;
            }
            faces.push_back(planes);
            double zmin=175.,zmax=0.;
            for (const auto& corner : corners) {
                zmin=std::min(zmin,studio_view_dot(corner,forward));
                zmax=std::max(zmax,studio_view_dot(corner,forward));
            }
            Strip span{-tx,tx,zmax};
            for (const auto& side : planes.sides) {
                const double slope=studio_view_dot(side,right);
                const double limit=margin/zmin+ty*std::abs(studio_view_dot(side,up))-studio_view_dot(side,forward);
                if (slope>0.) span.left=std::max(span.left,limit/slope);
                else if (slope<0.) span.right=std::min(span.right,limit/slope);
                else if (limit>0.) { span.left=span.right; break; }
            }
            if (span.left<span.right) strips.push_back(span);
        }
    }
    std::sort(strips.begin(),strips.end(),[](auto a,auto b){return a.depth<b.depth;});
    covered_depth=std::numeric_limits<double>::infinity();
    double edge=-tx;
    for (std::size_t n=0;n<strips.size();++n) {
        if (strips[n].left>edge || strips[n].right<=edge) continue;
        // A newly bridged gap can connect previously disjoint, nearer strips.
        double previous;
        do {
            previous=edge;
            for (std::size_t k=0;k<=n;++k) if (strips[k].left<=edge) edge=std::max(edge,strips[k].right);
        } while (edge>previous);
        if (edge>=tx) { covered_depth=strips[n].depth; break; }
    }
    std::vector<std::size_t> hidden;
    for (std::size_t i=0; i<visible.size(); ++i) {
        const auto instance = bounds.subspan(5*i,5);
        if (!visible[i] || instance[4] > 0.) continue;
        const auto center = sub(center_for(instance),eye);
        const auto radius = instance[3]+margin;
        if (studio_view_dot(center,forward)-radius>covered_depth || std::any_of(faces.begin(),faces.end(),[&](const Face& face) {
            return studio_view_dot(face.outward,center) <= -face.depth-radius &&
                   std::all_of(face.sides.begin(),face.sides.end(),
                               [&](const StudioViewVector& side) { return studio_view_dot(side,center) >= radius; });
        })) hidden.push_back(i);
    }
    return hidden;
}

}

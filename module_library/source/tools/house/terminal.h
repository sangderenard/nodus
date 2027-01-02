#pragma once
// The terminal is a device of a machine. It has a live surface, a keyboard and
// a pointer. The window manager and application consume the same layout.
#include "nodus_shell_contract.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include <limits>
#include "row_settings.h"
#include "inventory.h"
#include "photo_order.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace studio::machines {
struct TerminalWidget {
    std::string id, kind, label, destination;
    std::array<double,4> bounds{};
    bool contains(double x,double y) const {
        return x>=bounds[0] && y>=bounds[1] && x<bounds[0]+bounds[2] && y<bounds[1]+bounds[3];
    }
};
struct TerminalScreen {
    std::string glass;
    int feed{-1};                          // the monitor's actual raster input
    std::array<double,3> center{},right{},up{};
    std::array<double,2> half{};
    std::vector<TerminalWidget> widgets;
    bool valid() const {
        const bool panel=feed>=raster_panel_pin && feed<raster_panel_pin+raster_panel_count;
        if (glass.empty() || (!panel && !(feed>=16 && feed<=19) && !(feed>=22 && feed<=25)) ||
            widgets.empty() || widgets.size()>128) return false;
        for (const auto& v : {center,right,up}) for(double x:v) if(!std::isfinite(x)) return false;
        for(double x:half) if(!std::isfinite(x) || x<=0.) return false;
        int surfaces=0;
        for (const auto& w:widgets) {
            const auto [x,y,width,height]=w.bounds;
            if (w.id.empty() || !(x>=0. && y>=0. && width>0. && height>0. && x+width<=1. && y+height<=1.)) return false;
            if (w.kind=="surface") ++surfaces;
            else if (w.kind=="action") { if(w.destination.empty()) return false; }
            else if(w.kind!="text") return false;
        }
        return surfaces==1;
    }
    // Intersect the player's use ray with the front of the actual panel.
    std::optional<double> hit(const InventoryPickupRay& ray) const {
        const auto dot=[](const auto& a,const auto& b){return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];};
        const std::array<double,3> normal{right[1]*up[2]-right[2]*up[1],right[2]*up[0]-right[0]*up[2],right[0]*up[1]-right[1]*up[0]};
        const double toward=-dot(normal,ray.direction);
        if (!(toward>0.)) return {};
        auto p=ray.eye;
        for(int i=0;i<3;++i) p[i]-=center[i];
        const double distance=dot(normal,p)/toward;
        if (!(distance>0. && distance<=ray.reach)) return {};
        for(int i=0;i<3;++i) p[i]+=distance*ray.direction[i];
        if(std::abs(dot(p,right))<=half[0] && std::abs(dot(p,up))<=half[1]) return distance;
        return {};
    }
};
struct TerminalSettings {
    std::vector<TerminalScreen> screens;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if(!house::open_settings(w,house::magic("TWIN"),1))return false;
        w(std::uint64_t(screens.size()));
        for(const auto& s:screens) {
            w(s.glass)(s.feed)(s.center)(s.right)(s.up)(s.half)(std::uint64_t(s.widgets.size()));
            for(const auto& item:s.widgets)w(item.id)(item.kind)(item.label)(item.destination)(item.bounds);
        }
        return w.ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint64_t count{},entries{};
        if(!house::open_settings(r,house::magic("TWIN"),1) || !r(count).ok || !count || count>raster_panel_count+8)return false;
        TerminalSettings next;
        for(std::uint64_t i=0;i<count;++i) {
            auto& s=next.screens.emplace_back();
            if(!r(s.glass)(s.feed)(s.center)(s.right)(s.up)(s.half)(entries).ok || entries>128)return false;
            for(std::uint64_t j=0;j<entries;++j) {
                auto& item=s.widgets.emplace_back();
                if(!r(item.id)(item.kind)(item.label)(item.destination)(item.bounds).ok)return false;
            }
            if(!s.valid())return false;
        }
        *this=std::move(next);
        return true;
    }
    int aimed(const InventoryPickupRay& ray) const {
        double nearest=std::numeric_limits<double>::infinity();
        int result=-1;
        for(std::size_t i=0;i<screens.size();++i)
            if(auto d=screens[i].hit(ray);d && *d<nearest){nearest=*d;result=int(i);}
        return result;
    }
};
// No remote command strings. A widget is resolved against the installed
// application's own layout. A zero session releases all held devices.
struct TerminalFocus {
    std::uint64_t session{};
    std::int32_t feed{-1};
    bool operator==(const TerminalFocus&) const = default;
};
struct TerminalInput {
    std::uint64_t session{};
    std::int32_t screen{-1},activate{-1};
    NodusShellInputV2 input{};
    double x{},y{},wheel{};  // normalized application coordinates, then wheel notches
};
struct TerminalDelivery {
    TerminalInput event{};
    std::array<char,128> action{};
};
// The feed and focus generation travel with each pixel update. Two identical
// sized monitors can never display one another's late frames.
struct TerminalUpdate {
    std::uint64_t session{};
    std::int32_t feed{-1};
    std::uint32_t width{},height{},reserved{};
};
// Local, lossless cable. The switch takes ownership of the original pixel
// tensor after the renderer reads it. Only the selected feed crosses TCP.
struct TerminalGlass { std::uint64_t image{}; std::int32_t feed{-1},reserved{}; };
inline constexpr int raster_terminal_frame=raster_studio_image_pin+1;
inline constexpr std::size_t terminal_limit=64u*1024u*1024u;
inline std::uint64_t terminal_picture(TerminalFocus focus,int w,int h,const std::vector<std::uint8_t>& rgba) {
    if(!focus.session || w<1 || h<1 || rgba.size()>terminal_limit-sizeof(TerminalUpdate) ||
       rgba.size()!=std::uint64_t(w)*h*4)return 0;
    const TerminalUpdate update{focus.session,focus.feed,std::uint32_t(w),std::uint32_t(h)};
    const std::uint64_t size=sizeof(update)+rgba.size();
    auto id=nodus_tensor_create(NODUS_DTYPE_U8,1,&size);
    if(!id || nodus_tensor_write(id,0,&update,sizeof(update))!=sizeof(update) ||
       nodus_tensor_write(id,sizeof(update),rgba.data(),rgba.size())!=std::int64_t(rgba.size())) {
        if(id)nodus_tensor_destroy(id);
        return 0;
    }
    return id;
}
} // namespace studio::machines

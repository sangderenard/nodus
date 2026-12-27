#pragma once
// Walking everywhere (path_work.h): what is asked for, and how the four rows are set. For whoever lays or feeds them.
#include "pather.h"

namespace studio::navigation::paths {
enum What : std::uint32_t { map_nodes=1, object_sides=2, floor_grid=4, listed_places=8 };
// A job. Map nodes, object sides and listed places are walked from and to; the floor's grid is walked to.
// Listed places come beforehand on their own pin: float64 [n,3], x, floor height, z.
struct Job { std::uint64_t ticket{}; double grid{.25}; std::uint32_t what{map_nodes|object_sides|floor_grid},reserved{}; };
struct Written { std::uint64_t ticket{},orders{},starts{},destinations{}; };    // after a job's last order
static_assert(sizeof(Job)==24&&sizeof(Written)==32);

struct PathOrdersSettings {
    std::string list;                 // UTF-8 path of the list; empty: jobs come on the pin only
    std::string pictures;             // the folder path_picture draws in
    Card card;
    // What this map is always to have been walked for, at `standing.grid`; its ticket is the map's own, made as the row loads.
    // It is walked when path_sum says that it holds another job's pictures, or none. what 0: nothing is.
    Job standing{0,.25,0};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("PORD"),2)&&w(list)(pictures)(standing.grid)(standing.what).ok&&card.serialize(out);
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        return house::open_settings(r,house::magic("PORD"),2)&&r(list)(pictures)(standing.grid)(standing.what).ok&&
            standing.grid>=.1&&standing.grid<=10.&&card.deserialize(in);
    }
};
struct PathFloodSettings {
    std::uint32_t threads{};          // 0: a quarter of the processors
    bool serialize(OutputArchive& out) const {house::Writer w{out};return house::open_settings(w,house::magic("PFLD"),1)&&w(threads).ok;}
    bool deserialize(InputArchive& in) {house::Reader r{in};return house::open_settings(r,house::magic("PFLD"),1)&&r(threads).ok&&threads<=256;}
};
struct PathSumSettings {              // followed by that many pictures
    std::uint64_t ticket{};
    std::uint32_t pictures{};
    bool serialize(OutputArchive& out) const {house::Writer w{out};return house::open_settings(w,house::magic("PSUM"),1)&&w(ticket)(pictures).ok;}
    bool deserialize(InputArchive& in) {house::Reader r{in};return house::open_settings(r,house::magic("PSUM"),1)&&r(ticket)(pictures).ok&&pictures<=4096;}
};
struct PathPlacesSettings {
    double near_{1.},far_{3.},soften{.25};      // metres
    std::uint32_t most{400};
    bool denser{};
    bool serialize(OutputArchive& out) const {house::Writer w{out};return house::open_settings(w,house::magic("PPLC"),denser?2:1)&&w(near_)(far_)(soften)(most).ok;}
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t tag{},version{};
        if(!r(tag)(version).ok || tag!=house::magic("PPLC") || version<1 || version>2)return false;
        denser=version==2;
        return r(near_)(far_)(soften)(most).ok&&near_>=.2&&far_>=near_&&far_<=50.&&soften>=.05&&soften<=5.&&most;
    }
};
struct PathPictureSettings {
    std::string folder;               // UTF-8
    bool serialize(OutputArchive& out) const {house::Writer w{out};return house::open_settings(w,house::magic("PPIC"),1)&&w(folder).ok;}
    bool deserialize(InputArchive& in) {house::Reader r{in};return house::open_settings(r,house::magic("PPIC"),1)&&r(folder).ok;}
};
}

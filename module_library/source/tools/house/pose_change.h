#pragma once
// A pose the house puts over the walker's pose table: the draw's pose extras (the old resolved_poses). Each owner of the
// state that moves a part (the inventory: parts in a hand or off their seat; a tone generator: its display's segments;
// the map console: its seek knob; a control panel: its knobs) publishes the set of pose changes it holds as one U8 tensor
// of PoseChange records on an output pin of its own row, and cables it to a port of the Phong raster row (36 inventory
// parts, 37 tone glyphs, 38 the monitor's knob, 39 the light panels' knobs). The newest set from a port replaces that
// port's last; the raster lays every port's set over the walker's poses, in port order.
#include "common/tensors/abstraction/tensor_abi.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace studio::machines {
enum : std::uint32_t { pose_replace = 0, pose_multiply = 1 };   // the pose becomes `matrix`, or its pose times `matrix`
struct PoseChange {
    std::uint32_t pose{}, mode{};
    std::array<float,16> matrix{};   // column order, as the scene's poses
    bool operator==(const PoseChange&) const = default;
};
static_assert(sizeof(PoseChange) == 72);

// The visibility plan and the raster must compose the same column-major transforms.
inline std::array<float,16> pose_product(const std::array<float,16>& a,const std::array<float,16>& b) {
    std::array<float,16> r{};
    for (int c=0;c<4;++c) for (int row=0;row<4;++row)
        for (int k=0;k<4;++k) r[c*4+row]+=a[k*4+row]*b[c*4+k];
    return r;
}
inline void apply_pose_changes(std::vector<std::array<float,16>>& poses,const std::vector<PoseChange>& changes) {
    for (const auto& change : changes) if (change.pose<poses.size()) {
        auto& pose=poses[change.pose];
        pose=change.mode==pose_multiply ? pose_product(pose,change.matrix) : change.matrix;
    }
}

// The matrix that hides a part (the old `hidden`: zero, w = 1).
inline std::array<float,16> pose_hidden() { std::array<float,16> m{}; m[15] = 1.f; return m; }

// The old rigid(axis, angle, pivot, moved_pivot): a turn of `angle` radians about the unit `axis` through `pivot`, the pivot
// then at `moved`. Column order.
inline std::array<float,16> pose_rigid(const std::array<double,3>& axis, double angle, const std::array<double,3>& pivot,
                                       const std::array<double,3>& moved) {
    const double n = std::sqrt(axis[0]*axis[0]+axis[1]*axis[1]+axis[2]*axis[2]);
    const double x = n > 1e-12 ? axis[0]/n : 0., y = n > 1e-12 ? axis[1]/n : 1., z = n > 1e-12 ? axis[2]/n : 0.;
    const double c = std::cos(angle), s = std::sin(angle), t = 1.-c;
    const double r[3][3]{{t*x*x+c,t*x*y-s*z,t*x*z+s*y},{t*x*y+s*z,t*y*y+c,t*y*z-s*x},{t*x*z-s*y,t*y*z+s*x,t*z*z+c}};
    std::array<float,16> m{};
    for (int col = 0; col < 3; ++col)
        for (int row = 0; row < 3; ++row) m[std::size_t(col*4+row)] = float(r[row][col]);
    for (int row = 0; row < 3; ++row)
        m[std::size_t(12+row)] = float(moved[std::size_t(row)]-(r[row][0]*pivot[0]+r[row][1]*pivot[1]+r[row][2]*pivot[2]));
    m[15] = 1.f;
    return m;
}

// A set of changes as a tensor (0 when it cannot be made); the caller owns the handle.
// An empty set leaves as one record for no pose (pose_none), so a set that became empty still replaces the last.
inline constexpr std::uint32_t pose_none = ~std::uint32_t{};
inline std::uint64_t pose_changes_tensor(std::vector<PoseChange> changes) {
    if (changes.empty()) changes.push_back(PoseChange{pose_none,pose_replace,{}});
    const std::uint64_t shape[1]{changes.size()*sizeof(PoseChange)};
    const auto id = nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
    if (id && nodus_tensor_write(id,0,changes.data(),std::int64_t(shape[0])) != std::int64_t(shape[0])) {
        nodus_tensor_destroy(id);
        return 0;
    }
    return id;
}
} // namespace studio::machines

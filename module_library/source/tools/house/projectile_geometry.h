#pragma once

#include "projectile_flight.h"
#include "data_dish.h"

#include <optional>
#include <span>

namespace studio::machines {

// The scene's physical part identity is shared across all of its placements.
// The exact placement index remains available for the Material Library.
struct PosedProjectileTriangle {
    std::uint64_t part{};
    std::uint32_t instance{};
    std::array<ShotVector,3> vertices{};
    ShotVector normal{};  // The mean of the posed vertex normals, as in RayMesh.
};

struct ProjectileRayColumns {
    std::vector<double> v0,e1,e2;
    ShotVector origin{},direction{};
    double t_min{};
    std::size_t count{};
};

// Owns one query and its correlation through the authored ray-column chip.
// Each tile contains a contiguous portion of actual posed triangles. The
// unused tail is degenerate padding and is never considered a scene hit.
// The chip's returned t and mask are the sole source of intersection results.
class PosedProjectileRay {
public:
    PosedProjectileRay(ProjectileGeometryQuery query,std::size_t width,double t_min);
    bool valid() const noexcept{return valid_;}
    bool pending() const noexcept{return !pending_.empty();}
    const ProjectileRayColumns& columns() const noexcept{return columns_;}
    bool prepare(std::span<const PosedProjectileTriangle> triangles);
    bool accept(std::span<const double> distances,std::span<const std::uint8_t> mask);
    ProjectileGeometryResult finish() const;

private:
    struct Hit {
        double distance{};
        std::uint64_t part{};
        std::uint32_t instance{};
        ShotVector normal{};
        bool entering{};
    };
    ProjectileGeometryQuery query_;
    ProjectileRayColumns columns_;
    double distance_{};
    std::size_t width_{};
    bool valid_{};
    std::vector<PosedProjectileTriangle> pending_;
    std::vector<Hit> hits_;
};

// Each placement comes from the same package instance and mesh_detail rows
// that the raster consumes. The physical-part number is supplied by the
// package's authored identity table. Bounds are supplied by the Blueprint.
struct ProjectilePlacement {
    std::uint32_t first{},vertices{},detail_first{},detail_vertices{},pose{},instance{};
    std::uint64_t part{};
    GeometryPose transform{};
};

struct ProjectileGeometrySettings {
    std::string geometry_log;
    ArchivedRenderPackageIdentity package{};
    std::vector<ProjectilePlacement> placements;
    std::uint32_t tile_width{};
    double t_min{};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HPGM"),1) &&
            w(geometry_log)(package)(placements)(tile_width)(t_min).ok;
    }
};

// Select and pose only the triangles needed by the ray. The mesh handle is
// the Blueprint's static CPU-file geometry input, and the archive supplies
// exact source-stream revisions of poses and changed mesh ranges.
class ArchivedProjectileScene {
public:
    ArchivedProjectileScene(const std::filesystem::path& log,
        const ArchivedRenderPackageIdentity& package,std::uint64_t mesh,
        std::span<const ProjectilePlacement> placements,std::span<const double> bounds,
        const ProjectileGeometryQuery& query);
    bool valid() const noexcept{return valid_;}
    bool complete() const noexcept{return placement_==placements_.size() && !remaining_;}
    // At most one bounded tile of physical triangles. An empty successful
    // result may simply mean this slice of placement candidates was culled.
    std::optional<std::vector<PosedProjectileTriangle>> next(
        std::size_t triangle_limit,std::size_t placement_limit);
private:
    bool begin_placement();
    bool read_vertices(std::uint32_t first,std::span<float> vertices);
    bool ray_may_cross(std::size_t placement,const GeometryPose& pose) const;

    std::span<const ProjectilePlacement> placements_;
    std::span<const double> bounds_;
    ProjectileGeometryQuery query_;
    ShotVector direction_{};
    std::uint64_t mesh_{},mesh_bytes_{};
    std::map<std::uint32_t,GeometryPose> poses_;
    std::map<std::uint32_t,GeometrySliceHeader> changed_;
    std::vector<ArchivedGeometryMeshRange> ranges_;
    std::vector<std::pair<std::uint64_t,std::uint64_t>> changed_ranges_;
    std::ifstream archive_;
    std::size_t placement_{};
    std::uint32_t first_{},remaining_{};
    GeometryPose model_{};
    bool valid_{};
};

ITool* make_projectile_geometry();

} // namespace studio::machines

#pragma once

#include "canvas_hook.h"
#include "row_settings.h"

#include <cstdint>
#include <array>
#include <vector>

namespace studio::machines {
struct CableJackPress {
    std::uint64_t actor{};
    std::uint32_t jack{}, reserved{};
};

// A fitted socket's machine contact and the normal that occupies it while unplugged.
struct BenchCableJack {
    std::int32_t module{}, contact{};
    std::int32_t normal{}, normal_contact{};
    std::uint8_t output{}, occupied{};
};

struct BenchCableMesh {
    std::uint32_t first{}, capacity{};
    std::array<double, 3> origin{};
};

struct BenchCableStockSettings {
    std::int64_t item{};  // inventory custody identity, counting from one
    std::uint32_t remaining{};
    std::vector<BenchCableJack> jacks;
    std::vector<std::array<double, 6>> poses;
    std::vector<BenchCableMesh> meshes;
    double lead_m{}, spool_m{};
    std::int64_t crimper{};
    std::uint32_t ends{}, installed{};
    std::vector<double> cut_lengths_m;
    std::vector<std::uint8_t> laid_meshes;
    std::vector<std::int32_t> plug_poses;
    std::vector<std::uint8_t> attached;
    std::vector<std::array<std::uint32_t,2>> prewired;
    std::uint32_t next_prewired{};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("BCST"), meshes.empty() ? 1 : plug_poses.empty() ? 2 : 3) || !w(item)(remaining)(jacks).ok)
            return false;
        if (meshes.empty()) return true;
        if (!w(poses)(meshes)(lead_m)(spool_m)(crimper)(ends)(installed)(cut_lengths_m)(laid_meshes).ok) return false;
        return plug_poses.empty() || w(plug_poses)(attached)(prewired)(next_prewired).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint32_t magic{}, version{};
        if (!r(magic)(version).ok || magic != house::magic("BCST") || version < 1 || version > 3 ||
            !r(item)(remaining)(jacks).ok || item < 1 || jacks.size() > 256) return false;
        if (version == 1) return true;
        if (!r(poses)(meshes)(lead_m)(spool_m)(crimper)(ends)(installed)(cut_lengths_m)(laid_meshes).ok ||
            poses.size()!=jacks.size() || installed>meshes.size() || installed!=cut_lengths_m.size() ||
            !(lead_m>0. && spool_m>=0. && crimper>0)) return false;
        if (version==2) return true;
        if (!r(plug_poses)(attached)(prewired)(next_prewired).ok || plug_poses.size()!=jacks.size() ||
            attached.size()!=jacks.size() || next_prewired>prewired.size()) return false;
        for (const auto& pair : prewired) if (pair[0]>=jacks.size() || pair[1]>=jacks.size()) return false;
        return true;
    }
};
}

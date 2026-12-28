#pragma once
// The settings of a law worker (module_library/source/tools/law_worker.cpp): the compiled laws this instance is willing
// to run for whoever is cabled to it. An order can only name one of these by its program id; it never carries code.
//
// Levels. A program's record may list levels: the same law stripped for speed, each another compiled law of the same
// library. Level 0 is the whole law (`entry`); levels[k - 1] is level k, and a higher level is stripped further. A level
// reads some of the program's inputs and writes some of its outputs, named by their place in the program's lists; an
// order cut to a level carries only those inputs, and an output the level does not write keeps what it held.
#include "tool_api.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace nodus::work {

struct LawBuffer { int32_t dtype = 0; std::vector<uint64_t> shape; };   // a NODUS_DTYPE_*

// `entry` is given the listed inputs and then the listed outputs, in the order listed, each laid out as the program
// declares that buffer.
struct LawLevel {
    static constexpr uint32_t kMost = 64;   // the most levels a program lists
    std::string entry;
    std::vector<uint32_t> inputs, outputs;  // places in the program's inputs and outputs
    // Every place is one of the program's and is named once, and something is written.
    bool fits(size_t program_inputs, size_t program_outputs) const {
        const auto places = [](const std::vector<uint32_t>& all, size_t most) {
            for (size_t i = 0; i < all.size(); ++i) {
                if (all[i] >= most) return false;
                for (size_t j = 0; j < i; ++j) if (all[j] == all[i]) return false;
            }
            return true;
        };
        return !outputs.empty() && places(inputs, program_inputs) && places(outputs, program_outputs);
    }
};

// `void entry(void** buffers, int32_t* extents)`: the inputs, then the outputs, each laid out as declared here.
struct LawProgram {
    uint64_t id = 0;
    std::string library, entry;
    std::vector<LawBuffer> inputs, outputs;
    bool concurrent = false;      // the library keeps no state between calls, so it may run on several threads at once
    std::vector<LawLevel> levels; // levels[k - 1] is level k; an order of level 0 runs `entry`
};

struct LawWorkerSettings {
    static constexpr uint32_t kMagic = 0x31574C4Eu, kMostThreads = 256, kMostPending = 65536;   // "NLW1"
    uint32_t threads = 0;         // 0: one for each processor of this machine
    uint32_t pending = 64;        // orders held here; the rest wait on their cable
    std::vector<LawProgram> programs;
    std::vector<uint32_t> load_meter_poses;  // ascending thresholds across the fitted LED ladder

    // Version 2 adds each program's levels. Settings that list no level are written as version 1, the bytes they always were.
    bool serialize(OutputArchive& out) const {
        const auto u32 = [&](uint32_t v) { return out.write(&v, sizeof(v)); };
        const auto u64 = [&](uint64_t v) { return out.write(&v, sizeof(v)); };
        const auto str = [&](const std::string& v) { return u32(uint32_t(v.size())) && (v.empty() || out.write(v.data(), v.size())); };
        const auto buffers = [&](const std::vector<LawBuffer>& all) {
            if (!u32(uint32_t(all.size()))) return false;
            for (const auto& b : all) {
                if (!u32(uint32_t(b.dtype)) || !u32(uint32_t(b.shape.size()))) return false;
                for (auto n : b.shape) if (!u64(n)) return false;
            }
            return true;
        };
        const auto places = [&](const std::vector<uint32_t>& all) {
            if (!u32(uint32_t(all.size()))) return false;
            for (auto place : all) if (!u32(place)) return false;
            return true;
        };
        const uint32_t version = !load_meter_poses.empty() ? 3 :
            std::any_of(programs.begin(), programs.end(), [](const LawProgram& p) { return !p.levels.empty(); }) ? 2 : 1;
        if (!u32(kMagic) || !u32(version) || !u32(threads) || !u32(pending) || !u32(uint32_t(programs.size()))) return false;
        for (const auto& p : programs) {
            if (!u64(p.id) || !str(p.library) || !str(p.entry) || !u32(p.concurrent) || !buffers(p.inputs) || !buffers(p.outputs)) return false;
            if (version < 2) continue;
            if (!u32(uint32_t(p.levels.size()))) return false;
            for (const auto& l : p.levels) if (!str(l.entry) || !places(l.inputs) || !places(l.outputs)) return false;
        }
        return version < 3 || places(load_meter_poses);
    }
    bool deserialize(InputArchive& in) {
        const auto u32 = [&](uint32_t& v) { return in.read(&v, sizeof(v)); };
        const auto u64 = [&](uint64_t& v) { return in.read(&v, sizeof(v)); };
        const auto str = [&](std::string& v) {
            uint32_t n = 0;
            if (!u32(n) || n > 4096) return false;
            v.resize(n);
            return !n || in.read(v.data(), n);
        };
        const auto buffers = [&](std::vector<LawBuffer>& all) {
            uint32_t n = 0;
            if (!u32(n) || n > 1024) return false;
            all.resize(n);
            for (auto& b : all) {
                uint32_t dtype = 0, rank = 0;
                if (!u32(dtype) || !u32(rank) || rank > 8) return false;
                b.dtype = int32_t(dtype);
                b.shape.resize(rank);
                for (auto& s : b.shape) if (!u64(s) || !s) return false;
            }
            return true;
        };
        const auto places = [&](std::vector<uint32_t>& all) {
            uint32_t n = 0;
            if (!u32(n) || n > 1024) return false;
            all.resize(n);
            for (auto& place : all) if (!u32(place)) return false;
            return true;
        };
        LawWorkerSettings read;
        uint32_t magic = 0, version = 0, count = 0;
        if (!u32(magic) || magic != kMagic || !u32(version) || version < 1 || version > 3 || !u32(read.threads) || !u32(read.pending) ||
            !u32(count) || read.threads > kMostThreads || !read.pending || read.pending > kMostPending || count > 4096) return false;
        read.programs.resize(count);
        for (auto& p : read.programs) {
            uint32_t concurrent = 0;
            if (!u64(p.id) || !p.id || !str(p.library) || !str(p.entry) || !u32(concurrent) || !buffers(p.inputs) || !buffers(p.outputs)) return false;
            p.concurrent = concurrent != 0;
            if (version < 2) continue;
            uint32_t levels = 0;
            if (!u32(levels) || levels > LawLevel::kMost) return false;
            p.levels.resize(levels);
            for (auto& l : p.levels)
                if (!str(l.entry) || l.entry.empty() || !places(l.inputs) || !places(l.outputs) || !l.fits(p.inputs.size(), p.outputs.size())) return false;
        }
        if (version >= 3) {
            if (!places(read.load_meter_poses) || read.load_meter_poses.empty() || read.load_meter_poses.size() > 32)
                return false;
            auto poses = read.load_meter_poses;
            std::sort(poses.begin(), poses.end());
            if (!poses.front() || std::adjacent_find(poses.begin(), poses.end()) != poses.end()) return false;
            if (read.programs.empty() || std::any_of(read.programs.begin(), read.programs.end(), [](const LawProgram& p) {
                    return p.inputs.empty() || p.inputs.front().shape.empty(); })) return false;
        }
        *this = std::move(read);
        return true;
    }
};

}  // namespace nodus::work

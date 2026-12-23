#pragma once
// The settings of a law worker (module_library/source/tools/law_worker.cpp): the compiled laws this instance is willing
// to run for whoever is cabled to it. An order can only name one of these by its program id; it never carries code.
#include "tool_api.h"

#include <cstdint>
#include <string>
#include <vector>

namespace nodus::work {

struct LawBuffer { int32_t dtype = 0; std::vector<uint64_t> shape; };   // a NODUS_DTYPE_*

// `void entry(void** buffers, int32_t* extents)`: the inputs, then the outputs, each laid out as declared here.
struct LawProgram {
    uint64_t id = 0;
    std::string library, entry;
    std::vector<LawBuffer> inputs, outputs;
    bool concurrent = false;      // the library keeps no state between calls, so it may run on several threads at once
};

struct LawWorkerSettings {
    static constexpr uint32_t kMagic = 0x31574C4Eu, kMostThreads = 256, kMostPending = 65536;   // "NLW1"
    uint32_t threads = 0;         // 0: one for each processor of this machine
    uint32_t pending = 64;        // orders held here; the rest wait on their cable
    std::vector<LawProgram> programs;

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
        if (!u32(kMagic) || !u32(1) || !u32(threads) || !u32(pending) || !u32(uint32_t(programs.size()))) return false;
        for (const auto& p : programs)
            if (!u64(p.id) || !str(p.library) || !str(p.entry) || !u32(p.concurrent) || !buffers(p.inputs) || !buffers(p.outputs)) return false;
        return true;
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
        LawWorkerSettings read;
        uint32_t magic = 0, version = 0, count = 0;
        if (!u32(magic) || magic != kMagic || !u32(version) || version != 1 || !u32(read.threads) || !u32(read.pending) ||
            !u32(count) || read.threads > kMostThreads || !read.pending || read.pending > kMostPending || count > 4096) return false;
        read.programs.resize(count);
        for (auto& p : read.programs) {
            uint32_t concurrent = 0;
            if (!u64(p.id) || !p.id || !str(p.library) || !str(p.entry) || !u32(concurrent) || !buffers(p.inputs) || !buffers(p.outputs)) return false;
            p.concurrent = concurrent != 0;
        }
        *this = std::move(read);
        return true;
    }
};

}  // namespace nodus::work

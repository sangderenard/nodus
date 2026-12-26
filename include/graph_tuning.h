#pragma once
// One Nodus instance tunes another over a link. Core Nodus: nothing here knows what a canvas is for.
//
// The tuner is a canvas of its own (tools/graph_solve): it dials the instance it is to tune, or is dialled by it. Once they are
// linked it asks for the full kit, which is that instance's state and every row library it runs; it lays the kit in a child
// instance of its own, searches there, puts what it found on the running graph in turns that undo themselves, sends its findings,
// and shuts the child down.
//
// The instance to be tuned lets it in with one row, nodus.tune.offer (module_library/source/tools/tune_offer.cpp), on a link that is
// for this alone (nodus_headless_offer_tuning). What comes in on the link are hook requests (canvas_hook.h), and the row hands
// on only these, each looked at first:
//   MeterEdges, TimingSnapshot   the graph's readings
//   SetGraphPolicy               its settings; a change only on trial, of run modes, delays, batches and threads of tables. It
//                                may be confirmed only where the owner said a finding may be kept
//   FuseGroup (original tables)  request that the graph run its original tables before timing or copying
//   InstanceKit                  the full kit
//   Hold                         standing still for a while, so that the child has the machine to itself. The graph decides: never,
//                                whenever it is asked, or when the program in it says so on the canvas port "<link>.may_hold"
//   Findings                     what the tuner found, as text; kept with the row and put on the port "<link>.findings"
// Everything else is refused. Without the row nothing is let in at all.
//
// A hold is a lease. It ends when the tuner gives it back, when the program takes its word back, when it has lasted as long as
// the owner allows, and by itself a few seconds after the tuner was last heard: one that died leaves nothing standing still.
#include "canvas_hook.h"

#include <cstdint>
#include <cstdio>
#include <string>

namespace nodus::graph_tuning {

inline constexpr uint32_t kKitMagic = 0x314B544Eu;               // "NTK1": the state as it travels
inline constexpr uint64_t kPartBytes = uint64_t(1) << 20;        // of a kit, in one answer
inline constexpr int32_t kLongestLease = 30;                     // seconds a hold lasts after it was last asked for
inline constexpr int32_t kOriginalTables = 9;                    // FuseGroup: inspect (-1), release (0), or lease (seconds)
inline constexpr int32_t kLongestTrial = 1200;                   // ticks
inline constexpr const char* kStateName = "state";               // the kit's first piece; the others are row libraries

// Whether the graph may be asked to stand still.
enum class MayHold : uint32_t { never = 0, whenever_asked = 1, program_says = 2 };

// A row library runs on the kind of machine it was built for, and what is measured on another kind says nothing about this one.
inline std::string platform() {
#if defined(_WIN32)
    std::string p = "windows";
#elif defined(__APPLE__)
    std::string p = "macos";
#else
    std::string p = "linux";
#endif
#if defined(_M_ARM64) || defined(__aarch64__)
    return p + " arm64";
#else
    return p + " x64";
#endif
}

// What a piece is known by: that it arrived whole, and that it is here since the last time. The link is signed, so this is no
// guard against its peer, and a row needs no library of the system's for it.
inline std::string piece_hash(const uint8_t* data, size_t n) {
    uint64_t a = 0xCBF29CE484222325u, b = 0x9E3779B97F4A7C15u ^ n;
    for (size_t i = 0; i < n; ++i) {
        a = (a ^ data[i]) * 0x100000001B3u;
        b = (b + data[i] + 1) * 0xD6E8FEB86659FD93u;
        b ^= b >> 32;
    }
    char out[33];
    std::snprintf(out, sizeof(out), "%016llx%016llx", static_cast<unsigned long long>(a), static_cast<unsigned long long>(b));
    return out;
}

}  // namespace nodus::graph_tuning

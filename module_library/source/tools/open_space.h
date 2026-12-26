#pragma once
// Sound in open space, as signals on cables: a source sends what it sounds like and where it stands, a microphone works
// out what reaches it. Nothing here knows of the mixture as a whole.
#include "house/row_settings.h"

#include <array>
#include <cstdint>

namespace space {
constexpr double kRate = 7680;            // samples a second: 128 of them are one sixtieth
constexpr int kHop = 128, kFrame = 512;   // samples in a packet, and in the frame the demixing works on
constexpr double kSpeed = 343;            // metres a second
using Place = std::array<float, 2>;       // metres

struct Sound {                            // one cable packet
    std::uint64_t at = 0;                 // its first sample's number
    Place place{};                        // where it sounds
    std::array<float, kHop> samples{};
};

enum Kind : std::uint32_t { voice = 0, shaker = 1 };
struct SourceSettings { std::uint32_t kind = voice; float pitch = 120, rate = 3, period_us = 16667; Place place{}; std::uint64_t seed = 1; };
// The source as it stands: what it was set to, the number of its next sample, and where its sound had got to.
struct SourceState {
    SourceSettings set;
    std::uint64_t at = 0, random = 0;
    double phase = 0, bend = 0, loud = 0, target = 0, low = 600, high = 1500, low_to = 600, high_to = 1500, left = 0, last = 0;
    std::uint32_t sounding = 0, spare = 0;
};
constexpr std::uint32_t kSourceTag = house::magic("SPSO"), kMicTag = house::magic("SPMI"), kListenerTag = house::magic("SPLI");
constexpr int kMicSources = 4, kPast = 512;                            // the past a microphone keeps is 22 m of air
struct MicState { Place place{}; std::uint32_t sources = 1; std::array<std::array<float, kPast>, kMicSources> past{}; };

// What the listener found, over the last five seconds each time: how far the source stands above everything else in it,
// in dB, for the microphone as it is and for what came out of the demixing (matched one to one, best sum).
struct Score { double seconds = 0; std::array<float, 3> before{}, after{}; std::array<std::uint32_t, 3> output{}; };
struct Heard {
    std::uint64_t packets = 0, gaps = 0;  // of the demixing's outputs; a gap is a packet whose number is not the next
    double late_ms = 0;                   // how long after the sound itself they came, the last five seconds' mean
};
}  // namespace space

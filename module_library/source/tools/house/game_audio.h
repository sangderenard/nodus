#pragma once
// The game's sound path: the speaker devices and the machine that ties to the shell's audio out. Built in the machine
// target: neither row sees the shell or SDL; each reads only its pins.
//
// THE BLOCK FORMAT on every wire after a speaker, and on the shell's canvas port "shell.audio": one 8-byte token, the
// handle of an F32 tensor [frames, 2] (interleaved left, right), 48000 Hz, samples -1..1. A source's block (an F64 or
// F32 tensor [frames]) is the electrical signal a speaker is driven with. The row that CONSUMES a handle owns it and
// destroys it; a row whose publish is refused destroys what it made.
#include "row_settings.h"

#include <cstdint>

struct ITool;

namespace studio::machines {
inline constexpr double game_audio_rate_hz = 48000.;
inline constexpr std::int32_t game_audio_channels = 2;

// The row "game_speaker": one speaker device. Pin 0 (in) is the signal it is driven with, pin 1 (out) the sound it
// makes: gain and pan applied (equal power; pan -1 left .. +1 right), as stereo blocks. Settings (magic 'HSPK', v1):
// gain, pan.
struct GameSpeakerSettings {
    double gain{1.}, pan{0.};
    house::Writer& write(house::Writer& w) const { return w(gain)(pan); }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HSPK"), 1) && write(w).ok;
    }
};
ITool* make_game_speaker();

// The row "game_audio_out": the machine tied to the shell's audio out. Pins 0..speakers-1 (in) are the speakers'
// sounds, pin `speakers` (out) is the mix, to the canvas port "shell.audio" (the only machine on it). Each turn it
// takes one block from every speaker that has one and sums them (a speaker with none is silent), clipped to -1..1;
// the block is as long as the longest. Without a spatial sim in between, this is the plain mix. A mix the port
// cannot take is dropped, so latency stays bounded by the port's slots. Settings (magic 'HAOT', v1): speakers.
struct GameAudioOutSettings {
    std::int32_t speakers{1};
    house::Writer& write(house::Writer& w) const { return w(speakers); }
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HAOT"), 1) && write(w).ok;
    }
};
ITool* make_game_audio_out();
}  // namespace studio::machines

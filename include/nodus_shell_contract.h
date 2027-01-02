// nodus_shell_contract.h -- what any shell gives a Nodus core: a few canvas ports with fixed names and records.
//
// A shell is a bridge to the operating system and nothing else. It never steps the graph, never lays an edge, and
// never reads or writes a machine. It finds these canvas ports wherever they are declared in the canvas tree (a
// machine that takes a system service declares the port on its own canvas and draws its own edge to it), publishes
// what the system reports on the IN ports, and drains the OUT ports to the system. Every name and record here is
// about the system, not about any one graph: a game, a lab bench and a synthesiser use the same ports.
//
// Each port is declared at most once in a tree. A port nobody declared is a service nobody takes: the shell skips it.
#pragma once

#include "nodus_headless_abi.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

// IN: the input devices once a frame, as the system reports them.
inline constexpr char nodus_shell_input[] = "shell.input";
// IN: the same device sample plus captured mouse-button press counts. The older input
// record is retained for saved canvases whose fixed-width edge predates button events.
inline constexpr char nodus_shell_input_v2[] = "shell.input.v2";
// IN: signed vertical wheel motion in device notches, since the last accepted record.
inline constexpr char nodus_shell_wheel[] = "shell.wheel";
// IN: the window: its drawable size, whether it has focus and is visible, the display's refresh.
inline constexpr char nodus_shell_display_info[] = "shell.display_info";
// OUT: frames for the window, each the 8-byte handle of a U8 [height, width, 4] RGBA tensor (top row first). The shell
// takes the handles off the port, shows the newest, and destroys every one it took: a handle it pulled is the shell's.
inline constexpr char nodus_shell_display[] = "shell.display";
// OUT: an optional centered display pointer. The graph supplies its color and opacity; the shell presents it
// over the display while the system pointer is captured. The shell does not determine what the pointer is over.
inline constexpr char nodus_shell_pointer[] = "shell.pointer";
// OUT: an application owns keyboard focus, including Escape. On release return the OS pointer.
inline constexpr char nodus_shell_keyboard_focus[] = "shell.keyboard_focus"; // int32_t
// OUT: sound for the sound card, each block the 8-byte handle of an F32 tensor [frames, 2] (interleaved left, right),
// 48000 Hz, samples -1..1. The shell takes the handles off the port, plays them in order, and destroys every one it
// took. It keeps the card's queue short by dropping what it cannot play soon, never by waiting on the graph.
inline constexpr char nodus_shell_audio[] = "shell.audio";
inline constexpr std::uint32_t nodus_shell_audio_rate_hz = 48000;
inline constexpr std::uint32_t nodus_shell_audio_channels = 2;
// OUT: when what the graph shows comes from another program: 1 while that program is connected, 0 while it is not (an
// int32, sent when it changes). The shell keeps the last frame up, says so, and offers no input until it is back.
inline constexpr char nodus_shell_link[] = "shell.link";
// IN: the wall clock, once a frame.
inline constexpr char nodus_shell_clock[] = "shell.clock";
// IN: the graphics adapter the shell opened, once.
inline constexpr char nodus_shell_gpu[] = "shell.gpu";
// IN: how long the shell's last present and the device's last work took.
inline constexpr char nodus_shell_timing[] = "shell.timing";

extern "C" {

// One gamepad: present (0/1), sticks -1..1, triggers 0..1, buttons held one bit each (SDL gamepad button order).
struct NodusShellPad {
    double present, left_x, left_y, right_x, right_y, left_trigger, right_trigger, buttons;
};
// The input devices: keys held one bit per USB HID scancode 0..511; mouse motion since the last record in counts and
// whether the shell holds the pointer captured; the first two gamepads.
struct NodusShellInput {
    std::uint64_t keys[8];
    double mouse_dx, mouse_dy, mouse_captured;
    NodusShellPad pads[2];
};
struct NodusShellInputV2 {
    NodusShellInput devices;       // mouse_captured: 0 free, 1 captured, 3 captured with primary held
    std::uint64_t mouse_presses[5]; // SDL mouse buttons 1..5 since the last accepted sample
};

struct NodusShellDisplayInfo {
    std::uint32_t width, height;   // drawable pixels
    std::uint32_t focused, visible;
    double refresh_hz;             // 0 when unknown
};

struct NodusShellPointer {
    std::uint8_t rgba[4];
};

// A frame for the window: a texture of the shell's graphics device, its size, and the frame's own sequence.
struct NodusShellFrame {
    std::uint64_t sequence;
    std::uint32_t texture, width, height, source;
};

struct NodusShellClock {
    std::int64_t unix_ns;      // wall time since 1970-01-01 UTC
    std::uint64_t monotonic_ns;
};

struct NodusShellGpu {
    char adapter[120];         // the adapter's name as the system reports it, NUL-terminated
    std::uint32_t vendor, device;
};

// Seconds each; -1 when the shell did not measure it.
struct NodusShellTiming {
    double present_s, device_s, frame_s, reserved;
};

}  // extern "C"

namespace nodus::shell {

inline constexpr double captured_with_primary = 3.0;

// Where a contract port is: the canvas declaring it. Null when no canvas of the tree declares it.
inline NodusHeadlessGraph* find_port(NodusHeadlessGraph* tree, const char* name) {
    if (!tree) return nullptr;
    std::vector<NodusHeadlessGraph*> open{tree};
    char seen[128];
    while (!open.empty()) {
        auto* g = open.back();
        open.pop_back();
        const int32_t ports = nodus_headless_canvas_port_count(g);
        for (int32_t i = 0; i < ports; ++i)
            if (nodus_headless_canvas_port_at(g, i, seen, sizeof(seen), nullptr, nullptr, nullptr) &&
                std::strcmp(seen, name) == 0)
                return g;
        const int32_t modules = nodus_headless_get_module_count(g);
        for (int32_t m = 0; m < modules; ++m) {
            const int32_t rows = nodus_headless_get_module_row_count(g, m);
            for (int32_t r = 0; r < rows; ++r)
                if (auto* nested = nodus_headless_row_canvas(g, m, r); nested && nested != g) open.push_back(nested);
        }
    }
    return nullptr;
}

// What every host of a graph gives it before a step: the time. `ran` is how long this host has run it.
inline void give_clock(NodusHeadlessGraph* port, std::int64_t unix_ns, std::uint64_t ran_ns) {
    if (!port) return;
    const NodusShellClock clock{unix_ns, ran_ns};
    nodus_headless_canvas_port_publish(port, nodus_shell_clock, &clock, sizeof(clock));
}

}  // namespace nodus::shell

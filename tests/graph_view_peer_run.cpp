// A device peer canvas run without a window, against the running house: this program is only its shell. It puts input on
// the shell's ports and takes frames off them, while the canvas runs on its own clock.
//   graph_view_peer_run <peer.canvas> <picture folder> <action>...
//   key:<scancode>  to:<x>,<y>  click  right  type:<letters>  wait:<seconds>  shot:<name> (binary PPM)
#include "nodus_shell_contract.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    auto* g = nodus_headless_create();
    if (!g || !nodus_headless_load_file(g, argv[1])) { std::fprintf(stderr, "cannot load %s\n", argv[1]); return 1; }
    std::uint64_t frame = 0;
    int frames = 0;
    bool closed = false;
    const auto shell = [&](NodusShellInputV2 input) {
        const NodusShellDisplayInfo info{1280, 720, 1, 1, 60.};
        nodus_headless_canvas_port_publish(g, nodus_shell_display_info, &info, sizeof(info));
        input.devices.mouse_captured = 1;
        for (int i = 0; !nodus_headless_canvas_port_publish(g, nodus_shell_input_v2, &input, sizeof(input)) && i < 4000; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            closed = i == 3999;
        }
        std::uint64_t handle = 0;
        std::size_t size = 0;
        while (nodus_headless_canvas_port_consume(g, nodus_shell_display, &handle, sizeof(handle), &size) && size == sizeof(handle)) {
            if (frame) nodus_tensor_destroy(frame);
            frame = handle;
            ++frames;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    };
    const auto key = [&](int code) {
        NodusShellInputV2 i{};
        i.devices.keys[code >> 6] = 1ull << (code & 63);
        shell(i); shell(i); shell({});
    };
    if (!nodus_headless_clock_start(g, 1. / 60, .1)) { std::fprintf(stderr, "the canvas's clock did not start\n"); return 1; }
    for (int a = 3; a < argc && !closed; ++a) {
        const std::string text = argv[a], act = text.substr(0, text.find(':')), rest = text.size() > act.size() ? text.substr(act.size() + 1) : "";
        NodusShellInputV2 i{};
        if (act == "key") key(std::atoi(rest.c_str()));
        else if (act == "type") for (char c : rest) key(4 + c - 'a');
        else if (act == "click") { i.mouse_presses[0] = 1; shell(i); }
        else if (act == "right") { i.mouse_presses[2] = 1; shell(i); }
        else if (act == "to") {
            i.devices.mouse_dx = i.devices.mouse_dy = -9000;
            shell(i);
            i.devices.mouse_dx = std::atof(rest.c_str()); i.devices.mouse_dy = std::atof(rest.substr(rest.find(',') + 1).c_str());
            shell(i);
        } else if (act == "wait") {
            const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(std::atof(rest.c_str()));
            while (std::chrono::steady_clock::now() < until && !closed) shell({});
        } else if (act == "shot") {
            NodusTensorDesc d{};
            if (!frame || nodus_tensor_describe(frame, &d) != NODUS_OK || d.rank != 3) { std::printf("%s: no frame yet\n", rest.c_str()); continue; }
            std::vector<std::uint8_t> p(std::size_t(d.shape[0] * d.shape[1] * d.shape[2]));
            nodus_tensor_read(frame, 0, p.data(), p.size());
            std::FILE* f = std::fopen((std::string(argv[2]) + "/" + rest + ".ppm").c_str(), "wb");
            if (!f) return 1;
            std::fprintf(f, "P6\n%d %d\n255\n", int(d.shape[1]), int(d.shape[0]));
            for (std::size_t k = 0; k + 2 < p.size(); k += std::size_t(d.shape[2])) std::fwrite(&p[k], 1, 3, f);
            std::fclose(f);
            std::printf("%s: %dx%d, %d frames so far\n", rest.c_str(), int(d.shape[1]), int(d.shape[0]), frames);
        }
    }
    if (closed) std::fprintf(stderr, "the canvas stopped taking input\n");
    nodus_headless_clock_stop(g);
    if (frame) nodus_tensor_destroy(frame);
    nodus_headless_destroy(g);
    return closed;
}

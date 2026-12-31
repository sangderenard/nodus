// Export a machine canvas with the original contracts of its internal tree wires.
#include "nodus_headless_abi.h"

#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

namespace {
using Graph = std::unique_ptr<NodusHeadlessGraph, decltype(&nodus_headless_destroy)>;

void require(bool result, const std::string& error) {
    if (!result) throw std::runtime_error(error);
}

Graph load(const char* path) {
    Graph graph(nodus_headless_create(), nodus_headless_destroy);
    require(graph && nodus_headless_load_file(graph.get(), path), std::string("Cannot load ") + path);
    return graph;
}

bool inside(NodusHeadlessGraph* canvas, NodusHeadlessGraph* owner) {
    for (auto* at = canvas; at; at = nodus_headless_canvas_parent(at, nullptr, nullptr))
        if (at == owner) return true;
    return false;
}

std::string place(NodusHeadlessGraph* canvas, int module) {
    char identity[1024]{};
    require(nodus_headless_module_identity(canvas, module, identity, sizeof(identity)) > 0,
            "An object boundary has an unnamed table");
    return "@" + std::string(identity);
}

void install_wire(NodusHeadlessGraph* tree, NodusHeadlessGraph* from, int fm, int fc,
                  NodusHeadlessGraph* to, int tm, int tc, NodusCableContract contract) {
    char error[512]{};
    const int copy = nodus_headless_connect_across(from, fm, fc, to, tm, tc, "", &contract.fifo,
                                                   error, sizeof(error));
    const bool plugged = contract.plugged != 0;
    contract.plugged = 1;
    require(copy >= 0 && nodus_headless_set_wire_contract(tree, copy, &contract) &&
            (plugged || nodus_headless_set_wire_plugged(tree, copy, 0)),
            std::string("Cannot restore the saved cable contract: ") + error);
}

void expose_boundary(NodusHeadlessGraph* capsule, NodusHeadlessGraph* canvas, int module, int contact,
                     const std::string& name, bool output, NodusCableContract contract) {
    // A canvas port moves through its holder's own port on the next canvas.
    // A direct tree wire has no canvas edge for the holder to publish on.
    contract.plugged = 1;
    for (;;) {
        const int port = nodus_headless_declare_canvas_port(canvas, name.c_str(),
            output ? GP_CANVAS_PORT_OUT : GP_CANVAS_PORT_IN, 1);
        const int root = nodus_headless_canvas_root_module(canvas);
        require(port >= 0 && root >= 0, "Cannot declare " + name);
        const auto ends = output ? GP_CanvasEdgeDesc{module, contact, root, port}
                                 : GP_CanvasEdgeDesc{root, port, module, contact};
        const int edge = nodus_headless_add_edge(canvas, &ends, 0);
        require(edge >= 0 && nodus_headless_set_edge_contract(canvas, edge, &contract),
                "Cannot wire " + name + " to its canvas port");
        if (canvas == capsule) return;

        int holder = -1, row = -1;
        auto* parent = nodus_headless_canvas_parent(canvas, &holder, &row);
        require(parent && nodus_headless_row_canvas(parent, holder, row) == canvas,
                "Cannot find the holder of " + name);
        const auto ref = "#" + std::to_string(holder) + "." + std::to_string(row) + ":" + name;
        char error[256]{};
        require(gp_canvas_resolve_port_ref(nodus_headless_canvas_context(parent), ref.c_str(), output,
                                          &module, &contact, error, sizeof(error)),
                "Cannot resolve " + ref + ": " + error);
        canvas = parent;
    }
}

void export_capsule(const char* source, const char* owner, const char* scratch, const char* destination) {
    require(!std::filesystem::exists(scratch) && !std::filesystem::exists(destination),
            "The scratch and destination canvases must be new");
    auto original = load(source);
    NodusHeadlessGraph* parent = nullptr;
    const int holder = nodus_headless_find_place(original.get(), owner, &parent);
    require(holder >= 0 && parent, "The map does not contain that object holder");
    NodusHeadlessGraph* subtree = nullptr;
    const int32_t rows = nodus_headless_get_module_row_count(parent, holder);
    require(rows >= 0, "Cannot list the object's rows");
    for (int32_t row = 0; row < rows; ++row) {
        if (auto* held = nodus_headless_row_canvas(parent, holder, row)) {
            require(!subtree, "The holder owns several canvases. Select the object that owns one canvas.");
            subtree = held;
        }
    }
    require(subtree && nodus_headless_save_file(subtree, scratch), "Cannot export the held canvas");
    auto result = load(scratch);
    int internal = 0, external = 0;
    for (int wire = 0; wire < nodus_headless_wire_count(original.get()); ++wire) {
        NodusHeadlessGraph* from = nullptr;
        NodusHeadlessGraph* to = nullptr;
        int fm = -1, fc = -1, tm = -1, tc = -1;
        if (!nodus_headless_wire_ends(original.get(), wire, &from, &fm, &fc, &to, &tm, &tc)) continue;
        const bool has_from = inside(from, subtree), has_to = inside(to, subtree);
        if (!has_from && !has_to) continue;
        const auto from_name = place(from, fm);
        const auto to_name = place(to, tm);
        NodusCableContract contract{};
        require(nodus_headless_get_wire_contract(original.get(), wire, &contract), "Cannot read an object wire contract");
        if (!has_from || !has_to) {
            const auto port_name = "boundary_" + std::to_string(++external);
            NodusHeadlessGraph* end = nullptr;
            const int module = nodus_headless_find_place(result.get(), (has_from ? from_name : to_name).c_str(), &end);
            require(module >= 0 && end, "Cannot locate an object boundary socket");
            expose_boundary(result.get(), end, module, has_from ? fc : tc, port_name, has_from, contract);
            std::cout << port_name << ' ' << from_name << ':' << fc << " > " << to_name << ':' << tc << '\n';
            continue;
        }
        fm = nodus_headless_find_place(result.get(), from_name.c_str(), &from);
        tm = nodus_headless_find_place(result.get(), to_name.c_str(), &to);
        require(fm >= 0 && tm >= 0, "An object wire endpoint did not survive the canvas export");
        install_wire(result.get(), from, fm, fc, to, tm, tc, contract);
        ++internal;
    }
    require(nodus_headless_save_file(result.get(), destination), "Cannot save the portable machine canvas");
    std::cout << "Saved " << internal << " internal wires; " << external << " external boundaries\n";
}
}

int main(int argc, char** argv) {
    if (argc != 5) {
        std::cerr << "Usage: nodus_export_capsule MAP @OBJECT SCRATCH_CANVAS OUTPUT_CANVAS\n";
        return 2;
    }
    try {
        export_capsule(argv[1], argv[2], argv[3], argv[4]);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

// nodus_house_build <scene file> <package folder> <module library root> <out canvas>
// See house_build.h.
#include "house_build.h"
#include "../../tests/headless_rows.h"
#include "exec_row_registry.h"
#include "tool_registry.h"
#include "house/hdr_board.h"
#include <filesystem>
#include <cstdlib>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>

namespace house_build {

namespace {
constexpr char kEmptyCanvas[] = "CANVAS V4\n1280 720 48\nOFFSET 0 0\n";
constexpr char kCanvasRow[] = "canvas_row";

Bytes nested_canvas(const std::string& contents) {
    MemoryOutputArchive out;
    const std::uint32_t header[] = {0x3152434E, 1};   // "NCR1" v1
    const std::uint64_t size = contents.size();
    out.write(header, sizeof(header));
    out.write(&size, sizeof(size));
    out.write(contents.data(), contents.size());
    return out.bytes;
}
}  // namespace

std::vector<std::istringstream> HouseBuild::lines_of(const std::string& key) const {
    std::vector<std::istringstream> out;
    auto [a, b] = lines.equal_range(key);
    for (; a != b; ++a) out.emplace_back(a->second);
    return out;
}

std::string HouseBuild::raster_board() const {
    std::string raster;
    bool phong = false;
    for (auto& line : lines_of("map_compute_board")) {
        std::string name, tool;
        line >> std::quoted(name) >> std::quoted(tool);
        phong = phong || tool.find("phong") != std::string::npos;
        if (raster.empty() && tool == "nodus.volunteer.work") raster = name;
    }
    return phong ? raster : std::string{};
}

int HouseBuild::table(NodusHeadlessGraph* canvas, const std::string& name) {
    GP_CanvasModuleDesc desc{};
    const auto index = nodus_headless_get_module_count(canvas);
    desc.x = 28 + 450 * (index % 2);
    desc.y = 112 + 350 * (index / 2);
    desc.w = 420;
    desc.h = 320;
    std::snprintf(desc.label, sizeof(desc.label), "%s", name.c_str());
    const auto t = nodus_headless_add_module(canvas, &desc);
    if (t < 0 || !nodus_headless_set_module_identity(canvas, t, name.c_str()) ||
        !nodus_headless_set_module_stack_contract(canvas, t, 1))
        throw std::runtime_error("Cannot lay the table " + name);
    return t;
}

NodusHeadlessGraph* HouseBuild::machine(NodusHeadlessGraph* parent, const std::string& name, int* out_table,
                                        int* out_row, const std::string& canvas_text) {
    NodusHeadlessGraph* holder_canvas = nullptr;
    if (top) {
        const int found = nodus_headless_find_place(top, ("@" + name).c_str(), &holder_canvas);
        if (found >= 0 && holder_canvas) {
            const int rows = nodus_headless_get_module_row_count(holder_canvas, found);
            for (int r = 0; r < rows; ++r)
                if (auto* child = nodus_headless_row_canvas(holder_canvas, found, r)) {
                    if (out_table) *out_table = found;
                    if (out_row) *out_row = r;
                    return child;
                }
            throw std::runtime_error("The table " + name + " is laid already and is not a machine");
        }
    }
    const int holder = table(parent, name);
    const int r = row(parent, holder, kCanvasRow, nested_canvas(canvas_text.empty() ? kEmptyCanvas : canvas_text));
    auto* child = nodus_headless_row_canvas(parent, holder, r);
    if (!child) throw std::runtime_error("Missing the canvas of " + name);
    if (out_table) *out_table = holder;
    if (out_row) *out_row = r;
    return child;
}

int HouseBuild::row(NodusHeadlessGraph* canvas, int t, const std::string& name, const Bytes& settings) {
    auto& id = tool_ids[name];
    if (id.empty()) id = headless_rows::build_named(name.c_str(), library);
    if (id.empty()) throw std::runtime_error("The catalogue row " + name + " did not build");
    const int r = nodus_headless_bind_plugin_tool(canvas, t, id.c_str());
    if (r < 0) throw std::runtime_error("Cannot put the row " + name + " in its table");
    if (!settings.empty() && !nodus_headless_set_row_state(canvas, t, r, settings.data(), settings.size()))
        throw std::runtime_error("The row " + name + " refused its settings");
    return r;
}

void HouseBuild::table_class(NodusHeadlessGraph* canvas, int t, const std::string& class_text) {
    std::string text = class_text;
    std::erase(text, '\r');  // class files from the package carry Windows line ends
    if (!nodus_headless_set_module_class(canvas, t, text.c_str()))
        throw std::runtime_error("A table refused its class");
}

namespace {
template <class T> void put(Bytes& b, const T& v) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
    b.insert(b.end(), p, p + sizeof(T));
}
}  // namespace

Bytes latch_settings(std::uint32_t mode, double on_volts, double off_volts, std::uint32_t good_turns) {
    if (mode > 3 || !(on_volts > off_volts) || off_volts < 0) throw std::runtime_error("Invalid power latch settings");
    Bytes b;   // power_latch.cpp: 'NPWL' v1, mode, on, off, good turns, latched, was on, good count, supply
    put(b, 0x4C57504Eu); put(b, 1u); put(b, mode); put(b, on_volts); put(b, off_volts); put(b, good_turns);
    put(b, 0u); put(b, 0u); put(b, 0u); put(b, 0.0);
    return b;
}

int HouseBuild::flow(NodusHeadlessGraph* canvas, int t, const std::string& kind, const std::string& condition,
                     std::uint32_t expect) {
    Bytes b;   // flow_row.h: 'NFLW' v1, condition, expect, case, loop, commits (none)
    put(b, 0x574C464Eu); put(b, 1u); put(b, std::uint32_t(condition.size()));
    b.insert(b.end(), condition.begin(), condition.end());
    put(b, expect); put(b, 0.0); put(b, 0u); put(b, 0u); put(b, 0u);
    return row(canvas, t, kind, b);
}

int HouseBuild::power_board(NodusHeadlessGraph* canvas, int t, const Bytes& latch,
                            const std::vector<std::pair<std::string, Bytes>>& bios) {
    row(canvas, t, "power_latch", latch);
    flow(canvas, t, "flow_break", "powered", 0);
    flow(canvas, t, "flow_if", "boot", 1);
    for (const auto& [name, settings] : bios) row(canvas, t, name, settings);
    return flow(canvas, t, "flow_end") + 1;
}

namespace {
// A cable end "<place>.<row>:<port>" names its row by index or '*'; the builder names it by its tool's id. This turns the
// tool id into the row's index in the table at <place> (the first row of that tool), so the cable can be laid.
std::string numbered_end(NodusHeadlessGraph* top, const std::map<std::string, std::string>& tool_ids, const std::string& end) {
    const auto at = end.find('@');
    const auto colon = end.rfind(':');
    const auto dot = colon == std::string::npos ? std::string::npos : end.rfind('.', colon);
    if (at == std::string::npos || dot == std::string::npos) return end;
    const std::string row_text = end.substr(dot + 1, colon - dot - 1);
    if (row_text.empty() || row_text == "*" || row_text == "stack" ||
        row_text.find_first_not_of("0123456789") == std::string::npos)
        return end;
    NodusHeadlessGraph* canvas = nullptr;
    const int table = nodus_headless_find_place(top, end.substr(at + 1, dot - at - 1).c_str(), &canvas);
    if (table < 0 || !canvas) return end;
    const int rows = nodus_headless_get_module_row_count(canvas, table);
    for (int row = 0; row < rows; ++row) {
        GP_CanvasModuleRowInfo info{};
        char id[512]{};
        // A row's id is its loaded tool's id; the builder names it by its catalogue name, which maps to that id.
        const auto loaded = tool_ids.find(row_text);
        if (nodus_headless_get_module_row(canvas, table, row, &info, id, sizeof(id)) &&
            (row_text == id || (loaded != tool_ids.end() && loaded->second == id)))
            return end.substr(0, dot + 1) + std::to_string(row) + end.substr(colon);
    }
    return end;
}
}  // namespace

void HouseBuild::cable(const std::string& pair, const std::string& contract) {
    int kind = 0;
    char error[512] = {};
    std::string laid = pair;
    const auto split = pair.find(" > ");
    if (split != std::string::npos)
        laid = numbered_end(top, tool_ids, pair.substr(0, split)) + " > " + numbered_end(top, tool_ids, pair.substr(split + 3));
    if (nodus_headless_lay_cable(top, laid.c_str(), contract.c_str(), &kind, error, sizeof(error)) < 0 && kind != 2)
        throw std::runtime_error("Cannot lay the cable " + pair + ": " + error);
}

}  // namespace house_build

int main(int argc, char** argv) {
    using namespace house_build;
    if (argc != 5) {
        std::fprintf(stderr, "usage: nodus_house_build <scene file> <package folder> <module library root> <out canvas>\n");
        return 2;
    }
    try {
        HouseBuild h;
        h.package = argv[2];
        h.library = argv[3];
        std::ifstream scene(argv[1]);
        if (!scene) throw std::runtime_error(std::string("Cannot read ") + argv[1]);
        for (std::string line; std::getline(scene, line);) {
            std::istringstream s(line);
            std::string key;
            if (!(s >> key)) continue;
            std::string rest;
            std::getline(s >> std::ws, rest);
            h.lines.emplace(key, rest);
            h.ordered.emplace_back(key, rest);
        }
        // The system calls the house's rows name are the host's exec rows (NODUS_EXEC_ROWS); the builder declares
        // them the way the game shell does, so the rows that name them can be laid. The still save's program is the
        // nodus_still_save beside this builder; the shell declares its own copy when it loads the canvas.
        {
            namespace fs = std::filesystem;
            const fs::path out_dir = fs::absolute(fs::path(argv[4])).parent_path();
            const fs::path here = fs::absolute(fs::path(argv[0])).parent_path();
            const fs::path program = here / "nodus_still_save.exe";
            const fs::path stills = out_dir / "stills";
            std::error_code error;
            fs::create_directories(stills, error);
            if (!fs::is_regular_file(program)) throw std::runtime_error("Missing " + program.string() + ": the still save row cannot be declared");
            const fs::path declared = out_dir / "exec-rows.txt";
            { std::ofstream out(declared, std::ios::binary | std::ios::trunc);
              out << studio::machines::still_save_declaration(program.generic_string(), stills.generic_string()); }
            _putenv_s("NODUS_EXEC_CORE_ROOTS", out_dir.string().c_str());
            _putenv_s("NODUS_EXEC_WORK_ROOTS", stills.string().c_str());
            std::string report;
            if (nodus::exec::register_declared_rows(declared.string(), tool_registry_global(), report) < 1)
                throw std::runtime_error("The still save row was not registered: " + report);
        }
        h.top = nodus_headless_create();
        if (!h.top) throw std::runtime_error("Cannot make the map");
        build_machines(h);
        build_compute(h);
        build_power(h);
        build_outdoors(h);
        build_timing(h);
        build_walk(h);
        build_offices(h);
        build_objects(h);
        build_fabricators(h);
        build_records(h);
        build_outdoors_cards(h);
        build_cables(h);
        if (!nodus_headless_save_file(h.top, argv[4])) throw std::runtime_error(std::string("Cannot save ") + argv[4]);
        nodus_headless_destroy(h.top);
        std::printf("house laid and saved: %s\n", argv[4]);
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "house build refused: %s\n", e.what());
        return 1;
    }
}

// build_compute: lays the compute rack and everything the old code hung off it (see house_build.h).
//
//   map_compute_*            the Laboratory compute rack: the tensor state library, its workers (the compiled spring law
//                            on the CPU, the spring and ray shaders on each GPU), HDR, Light and Light Controls, the
//                            Phong board, the tensor mint and the optical fibers between them
//   map_video_*              the video matrix, its feeds, the Lab TV and the Lab VCR receiver
//   map_slime_*, map_dt_*    the DT rack: Slime Core, Slime Geometry, DT System, the DT rack's video mixer
//   map_view_*               the view rack: geometry index, pose output, Player Camera, Geometry Filter
//   map_learning, map_tone*  the learning rack and the tone generators (machine tables)
//   map_resident_*           the Resident rack, the avatar projector and the SpeakToMe bridge
//   map_projectile_*         the garage's placed projectile controller and compiled batch law boards
//
// Every table carries its power board first (house_build.h). A machine's start prep is its BIOS: nothing here has any
// that a row settings cannot hold (the rack's mint is sized by its saved size, a row's initial pins are settings).
//
// What could not be laid, and why, is printed on stderr as "house build note:" and reported to the lead.
#include "house_build.h"
#include "house/render_package_archive.h"
#include "house/archive_library_session.h"
#include "house/archive_job_binding.h"
#include "house/archive_gl_replay_dispatch.h"
#include "house/archive_refinement_candidates.h"
#include "house/panorama_places.h"

#include "house/avatar_projector.h"
#include "house/avatar_circulation.h"
#include "house/avatar_policy.h"
#include "house/chicken_flock.h"
#include "house/plants.h"
#include "house/phosphor_screen.h"
#include "house/bench_cable_stock.h"
#include "house/board_controls.h"
#include "house/walk_world.h"
#include "house/camera_rack.h"
#include "house/field_init.h"
#include "house/file_source.h"
#include "house/hdr_board.h"
#include "house/light_board.h"
#include "house/phong_board.h"
#include "house/phong_raster.h"
#include "house/rest_rows.h"
#include "house/vcr_capture.h"
#include "exec_row.h"
#include "house/slime_core.h"
#include "house/slime_law_port.h"
#include "house/slime_rows.h"
#include "house/tone_sample_clock.h"
#include "house/game_audio.h"
#include "house/video_switch.h"
#include "house/still_spool.h"
#include "house/photo_order.h"
#include "house/material_library.h"
#include "house/projectile_geometry.h"
#include "house/projectile_terminal.h"
#include "stack_fan_settings.h"
#include "tensor_mint_settings.h"

#include "cpu_fabric_dispatch_tool.h"
#include "gpu_shader_job_tool.h"
#include "gpu_work_row_tool.h"
#include "machine_table.h"
#include "nodus_shell_contract.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "python_row_workflow.h"
#include "tensor_state_library_tool.h"
#include "turing_product_adopter.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cmath>
#include <fstream>
#include <filesystem>
#include <iomanip>
#include <optional>
#include <set>
#include "port_empty.h"
#include <sstream>

namespace house_build {
namespace {

using namespace studio::machines;
namespace gpu = nodus::gpu;

// ---- the numbers the old code kept -------------------------------------------------------------------------------
constexpr std::uint64_t spring_program = 1, spring_batch = 64, spring_card = 7;
constexpr std::uint64_t ray_bvh_program = 0xc4c823b095706d0cull;
constexpr std::uint64_t phong_program = 0x50484f4e475f474cull;
constexpr std::array<std::size_t, 9> ray_bvh_words{86, 93, 24, 10, 1, 16, 32 * 12, 2, 8};
constexpr std::uint64_t phong_card = 8, phong_frame = 1000, phong_image = 1020, phong_slime = 1040, phong_view = 1060,
                        phong_screens = 1080, phong_state_base = 1100, phong_panorama = 1120, phong_objects_base = 2000;
constexpr char empty_canvas_text[] = "CANVAS V4\n1280 720 48\nOFFSET 0 0\n";

// ---- small helpers -----------------------------------------------------------------------------------------------
void note(const std::string& text) { std::fprintf(stderr, "house build note: %s\n", text.c_str()); }

std::string q(std::istringstream& s) {
    std::string v;
    s >> std::quoted(v);
    return v;
}

int pin(int row, int p = 0) { return GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE + p; }

NodusHeadlessFifoConfig bytes_fifo(std::size_t bytes, int slots, bool latest = false) {
    return {static_cast<std::int32_t>(bytes), slots, latest ? slots : 0, -1, 2, 0, 0};
}
NodusHeadlessFifoConfig tensor_fifo(int slots, bool latest = false) {
    return {8, slots, latest ? slots : 0, nodus_headless_abstract_tensor_type_id(), 2, 16, 0};
}

int edge(NodusHeadlessGraph* g, int a, int ac, int b, int bc, const NodusHeadlessFifoConfig& f, bool on_change = false) {
    const GP_CanvasEdgeDesc e{a, ac, b, bc};
    const int i = nodus_headless_add_edge(g, &e, 0);
    if (i < 0 || !nodus_headless_configure_edge_fifo(g, i, &f) || (on_change && !nodus_headless_set_edge_on_change(g, i, 1)))
        throw std::runtime_error("Cannot lay the edge " + std::to_string(a) + "." + std::to_string(ac) + " > " +
                                 std::to_string(b) + "." + std::to_string(bc));
    return i;
}

int declare(NodusHeadlessGraph* g, const std::string& name, bool input) {
    const int c = nodus_headless_declare_canvas_port(g, name.c_str(), input ? 1 : 0, 1);
    if (c < 0) throw std::runtime_error("Cannot declare the canvas port " + name);
    return c;
}
int root_of(NodusHeadlessGraph* g) { return nodus_headless_canvas_root_module(g); }

// Parent canvas rows expose named boundary ports in declaration order,
// excluding native hooks and the ring's stack contacts.
int parent_port_index(NodusHeadlessGraph* g,const std::string& wanted) {
    int index=0;
    for (int ordinal=0;ordinal<nodus_headless_canvas_port_count(g);++ordinal) {
        char name[128]{};
        int direction{};
        if (!nodus_headless_canvas_port_at(g,ordinal,name,sizeof(name),&direction,nullptr,nullptr)) continue;
        if (direction==2 || std::string_view(name)=="ring_in" || std::string_view(name)=="ring_out") continue;
        if (wanted==name) return index;
        ++index;
    }
    throw std::runtime_error("Cannot find parent port "+wanted);
}

// A canvas port in, wired to a contact of a table.
int port_in(NodusHeadlessGraph* g, const std::string& name, int table, int contact, const NodusHeadlessFifoConfig& f,
             bool on_change = false) {
    const auto boundary=declare(g,name,true);
    edge(g,root_of(g),boundary,table,contact,f,on_change);
    return parent_port_index(g,name);
}
// A contact of a table, wired out to a canvas port.
int port_out(NodusHeadlessGraph* g, int table, int contact, const std::string& name, const NodusHeadlessFifoConfig& f) {
    const auto boundary=declare(g,name,false);
    edge(g,table,contact,root_of(g),boundary,f);
    return parent_port_index(g,name);
}

std::string with_power(std::string text) {
    if (text.find("field powered ") != std::string::npos) return text;
    const auto at = text.find("class ");
    const auto end = at == std::string::npos ? at : text.find('\n', at);
    if (end == std::string::npos) throw std::runtime_error("A table class has no class line");
    text.insert(end + 1, kPowerBoardFields);
    return text;
}
std::string cls(const std::string& name, const std::string& fields = {}) {
    return "nodus.table-class.v1\nclass " + name + "\n" + kPowerBoardFields + fields;
}

std::string read_text(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}
std::vector<std::uint32_t> read_spirv(const std::filesystem::path& file) {
    const auto b = read_text(file);
    if (b.empty() || b.size() % 4) throw std::runtime_error("Malformed compute SPIR-V " + file.string());
    std::vector<std::uint32_t> w(b.size() / 4);
    std::memcpy(w.data(), b.data(), b.size());
    return w;
}

// A canvas of this identity wherever the tree has it, else a new machine in `parent`.
NodusHeadlessGraph* canvas_at(HouseBuild& h, NodusHeadlessGraph* parent, const std::string& name) {
    NodusHeadlessGraph* held = nullptr;
    const int module = nodus_headless_find_place(h.top, ("@" + name).c_str(), &held);
    if (module >= 0 && held) {
        if (auto* inner = nodus_headless_row_canvas(held, module, 0)) return inner;
    }
    return h.machine(parent, name);
}
// A table of this identity on a canvas, else nullptr.
int table_at(HouseBuild& h, const std::string& name, NodusHeadlessGraph** out_canvas) {
    return nodus_headless_find_place(h.top, ("@" + name).c_str(), out_canvas);
}

// ---- tables with their power board, one shot -----------------------------------------------------------------------
struct Row {
    std::string tool;
    Bytes settings;
};
struct Layout {
    int inputs = 0, outputs = 0;
    std::vector<Row> bios, work;
    std::vector<Row> dark;            // rows that run without power too, above the break: they read `powered` themselves
    std::optional<bool> rocker;       // on the mains behind a rear rocker, which starts closed or open; none: always on
    bool switched_supply = false;   // supplied by a rear rocker on another table
    bool power_before_input = false;
};
void fitted_compute_power(HouseBuild& h, const std::string& board, Layout& spec) {
    if (const auto circuit = rocker_circuit(h, board)) {
        spec.switched_supply = true;
        spec.power_before_input = true;
        if (circuit->tables.front() == board) spec.rocker = circuit->closed;
    }
}
// The power latch of a compute board: always on (the rack's boards are fed from the rack itself).
Bytes board_latch() { return latch_settings(3, 1., 0., 1); }

void load_tool(HouseBuild& h, const std::string& name) {
    if (!h.tool_ids[name].empty()) return;
    auto* scratch = nodus_headless_create();
    h.row(scratch, h.table(scratch, "scratch"), name);
    nodus_headless_destroy(scratch);
}
// A flow row's settings, as HouseBuild::flow writes them.
Bytes flow_settings(HouseBuild& h, const std::string& kind, const std::string& condition = {}, std::uint32_t expect = 1) {
    auto* scratch = nodus_headless_create();
    const int t = h.table(scratch, "scratch");
    const int r = h.flow(scratch, t, kind, condition, expect);
    std::size_t size = 0;
    nodus_headless_get_row_state(scratch, t, r, nullptr, 0, &size);
    Bytes b(size);
    if (!size || !nodus_headless_get_row_state(scratch, t, r, b.data(), b.size(), &size))
        throw std::runtime_error("Cannot read a flow row's settings");
    nodus_headless_destroy(scratch);
    return b;
}
Row flow(HouseBuild& h, const std::string& kind, const std::string& condition = {}, std::uint32_t expect = 1) {
    return {kind, flow_settings(h, kind, condition, expect)};
}
// A row of a catalogue row that carries its settings in a tool class with serialize().
template <class T> Row row_of(const std::string& tool, const T& settings) { return {tool, house_build::saved(settings)}; }

// Lays the power board and work rows, with optional stack inputs and outputs.
// Powered Blank compute boards put the input after BIOS so a dark board leaves jobs in the FIFO.
// Returns the row index of the first work row.
int lay(HouseBuild& h, NodusHeadlessGraph* g, int table, const Layout& spec) {
    std::vector<Row> rows;
    if (spec.rocker) rows.push_back({"power_switch", switch_settings(*spec.rocker)});
    rows.push_back({"power_latch", spec.rocker || spec.switched_supply ? on_mains() : board_latch()});
    for (const auto& r : spec.dark) rows.push_back(r);
    rows.push_back(flow(h, "flow_break", "powered", 0));
    rows.push_back(flow(h, "flow_if", "boot", 1));
    for (const auto& r : spec.bios) rows.push_back(r);
    rows.push_back(flow(h, "flow_end"));
    const auto work_start = rows.size();
    for (const auto& r : spec.work) rows.push_back(r);
    std::vector<std::string> ids;
    ids.reserve(rows.size());
    for (const auto& r : rows) {
        load_tool(h, r.tool);
        ids.push_back(h.tool_ids[r.tool]);
    }
    std::vector<GP_CanvasModuleRowDesc> descs;
    const auto input_at = spec.power_before_input ? work_start : std::size_t{0};
    for (std::size_t i = 0; i <= ids.size(); ++i) {
        if (spec.inputs && i == input_at) descs.push_back({0, 0, spec.inputs, 0, nullptr});
        if (i < ids.size()) descs.push_back({1, 0, 0, 1, ids[i].c_str()});
    }
    if (spec.outputs) descs.push_back({2, 0, spec.outputs, 0, nullptr});
    if (!nodus_headless_set_module_rows(g, table, descs.data(), static_cast<int>(descs.size())) ||
        !nodus_headless_set_module_stack_contract(g, table, 1))
        throw std::runtime_error("Cannot lay the rows of a table");
    const int base = spec.inputs ? 1 : 0;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const int row = static_cast<int>(i) + (i >= input_at ? base : 0);
        if (!rows[i].settings.empty() &&
            !nodus_headless_set_row_state(g, table, row, rows[i].settings.data(), rows[i].settings.size()))
            throw std::runtime_error("The row " + rows[i].tool + " refused its settings");
    }
    if (!spec.dark.empty())
        return (spec.power_before_input ? 0 : base) + (spec.rocker ? 2 : 1);
    return base + static_cast<int>(work_start);
}

// A table (class, rows) on a canvas.
int board(HouseBuild& h, NodusHeadlessGraph* g, const std::string& name, const std::string& class_text, const Layout& spec,
          int* first = nullptr) {
    const int t = h.table(g, name);
    h.table_class(g, t, class_text);
    const int f = lay(h, g, t, spec);
    if (first) *first = f;
    return t;
}

// ---- law rows ------------------------------------------------------------------------------------------------------
// An object-mode CPU law row: inputs then outputs are the table's fields `columns`; the sampled buffers hold steps*batch.
Row law_row(const std::string& id, const std::string& dll, const std::string& entry, std::uint32_t steps,
            const std::vector<std::string>& input_fields, const std::vector<bool>& input_sampled,
            const std::vector<std::string>& output_fields, std::uint64_t batch = 1) {
    gpu::CpuLawSettings law;
    law.id = id;
    law.dll = dll;
    law.entry = entry;
    law.batch = batch;
    law.steps = steps;
    law.program_id = 1;
    law.layout = {};
    law.layout.kind = gpu::CpuLawLayout::Kind::Law;
    std::uint32_t buffer = 0;
    for (std::size_t i = 0; i < input_fields.size(); ++i, ++buffer) {
        law.layout.inputs.push_back(buffer);
        law.columns.push_back(input_fields[i]);
        if (input_sampled[i]) law.layout.per_sample.push_back(buffer);
    }
    for (const auto& field : output_fields) {
        law.layout.outputs.push_back(buffer++);
        law.columns.push_back(field);
        law.layout.per_sample.push_back(buffer - 1);
    }
    if (!law.layout.valid()) throw std::runtime_error("The law layout of " + id + " is not valid");
    gpu::CpuFabricDispatchTool tool;
    if (!tool.configure(law)) throw std::runtime_error("The law row " + id + " refused its settings");
    return {"cpu_fabric_dispatch", house_build::saved(tool)};
}

// A tool by registry id that this process can bind (a host-declared exec row is registered only when the host declared it).
bool tool_exists(HouseBuild& h, const std::string& id) {
    if (!h.tool_ids[id].empty()) return true;
    auto* scratch = nodus_headless_create();
    const bool found = nodus_headless_bind_plugin_tool(scratch, h.table(scratch, "scratch"), id.c_str()) >= 0;
    nodus_headless_destroy(scratch);
    if (found) h.tool_ids[id] = id;
    return found;
}

// ---- what the declarations say ---------------------------------------------------------------------------------------
struct Link {
    std::string from, to, output, input, plug;
    int slots = 0;
};
struct LightAdjustable {
    std::string name;
    double low{}, high{}, initial{}, step{};
};
struct Compute {
    std::string cable_worker;
    nodus::work::LawWorkerSettings cable_laws;
    std::string rack, cpu_library, spring_shader, ray_shader;
    std::vector<std::pair<std::string, std::string>> boards;   // placement, tool
    std::map<std::string, int> workers;                        // placement -> GPU device
    int order_ports = 0;
    std::vector<Link> links;
    std::optional<Link> phong_work;
    std::array<int, 10> glyphs{};
    // Light
    bool has_light = false, has_panel = false;
    std::string light_ip, light_library, light_entry, light_ethernet;
    int light_loopback = 0;
    std::uint32_t map_seed = 0;
    std::vector<std::string> thermal_inputs;
    std::string panel_identity, panel_chamber, panel_library, panel_entry;
    int panel_slots = 0;
    std::vector<std::string> panel_inputs;
    std::vector<LightAdjustable> knobs;
};

Compute read_compute(HouseBuild& h) {
    Compute c;
    c.cable_laws.threads = 1;
    c.cable_laws.pending = 4;
    for (auto& s : h.lines_of("map_compute_cable_kernel")) {
        const auto name = q(s);
        std::uint64_t width{};
        s >> width;
        auto binary = q(s);
        if (!width || width > 1'000'000 || name.empty() || binary.empty() ||
            (!c.cable_worker.empty() && name != c.cable_worker))
            throw std::runtime_error("Invalid cable law worker");
        c.cable_worker = name;
        nodus::work::LawProgram law;
        law.id = 0x4341424c00000000ull | width;
        for (const auto& prev : c.cable_laws.programs)
            if (prev.id == law.id) throw std::runtime_error("Duplicate cable law width");
        law.library = h.packaged(binary).string();
        law.entry = "cable_projection";
        law.inputs = {{NODUS_DTYPE_F64,{width,3}}, {NODUS_DTYPE_F64,{width,1}},
                      {NODUS_DTYPE_F64,{width,1}}, {NODUS_DTYPE_F64,{width,1}}, {NODUS_DTYPE_F64,{3,1}}};
        law.outputs = {{NODUS_DTYPE_F64,{width,3}}};
        c.cable_laws.programs.push_back(std::move(law));
    }
    for (auto& s : h.lines_of("map_compute_cable_meter"))
        for (std::uint32_t pose; s >> pose;) c.cable_laws.load_meter_poses.push_back(pose);
    if (c.cable_worker.empty() != c.cable_laws.load_meter_poses.empty() ||
        (!c.cable_worker.empty() && c.cable_laws.load_meter_poses.size() != 12))
        throw std::runtime_error("The cable worker and its twelve meter poses must be fitted together");
    for (auto& s : h.lines_of("map_compute_rack")) c.rack = q(s);
    for (auto& s : h.lines_of("map_compute_board")) {
        auto board = q(s);
        c.boards.emplace_back(board, q(s));
    }
    for (auto& s : h.lines_of("map_compute_worker")) {
        auto board = q(s);
        int device = -1;
        s >> device;
        c.workers.emplace(board, device);
    }
    for (auto& s : h.lines_of("map_compute_orders")) s >> c.order_ports;
    for (auto& s : h.lines_of("map_compute_link")) {
        Link l;
        l.from = q(s);
        l.to = q(s);
        s >> l.slots;
        c.links.push_back(l);
    }
    for (auto& s : h.lines_of("map_compute_fiber")) {
        Link l;
        l.from = q(s);
        l.to = q(s);
        s >> l.slots;
        l.output = q(s);
        l.input = q(s);
        s >> std::ws;
        if (!s.eof()) l.plug = q(s);
        c.links.push_back(l);
    }
    for (auto& s : h.lines_of("map_compute_spring")) {
        c.cpu_library = q(s);
        c.spring_shader = q(s);
    }
    for (auto& s : h.lines_of("map_compute_ray_bvh")) c.ray_shader = q(s);
    for (auto& s : h.lines_of("map_compute_phong_work")) {
        Link l;
        l.from = q(s);
        l.to = q(s);
        s >> l.slots;
        c.phong_work = l;
    }
    for (auto& s : h.lines_of("map_compute_phong_glyphs")) for (auto& g : c.glyphs) s >> g;
    for (auto& s : h.lines_of("map_compute_light")) {
        c.has_light = true;
        c.light_ethernet = q(s);
        c.light_ip = q(s);
        s >> c.light_loopback >> c.map_seed;
        c.light_library = q(s);
        c.light_entry = q(s);
        for (std::string name; s >> name;) c.thermal_inputs.push_back(name);
    }
    for (auto& s : h.lines_of("map_compute_light_panel")) {
        c.has_panel = true;
        c.panel_identity = q(s);
        c.panel_chamber = q(s);
        s >> c.panel_slots;
        c.panel_library = q(s);
        c.panel_entry = q(s);
        for (int i = 0; i < 19; ++i) {
            c.panel_inputs.emplace_back();
            s >> c.panel_inputs.back();
        }
    }
    for (auto& s : h.lines_of("map_compute_light_adjustable")) {
        LightAdjustable k;
        k.name = q(s);
        s >> k.low >> k.high >> k.initial >> k.step;
        c.knobs.push_back(k);
    }
    return c;
}

// ---- table classes ------------------------------------------------------------------------------------------------
std::string light_class(std::size_t sources) {
    std::string fields = "field dt float64 1\nfield adjustments float64 8\nfield phase float64 1\n"
        "field temperature float64 48\nfield optical_load float64 1\nfield hull float64 3\nfield hold int64 1\n"
        "field jobs int64 1\nfield route int64 1\nfield light_limit int64 1\nfield exposure_limit int64 1\n"
        "field thermal_neighbors float64 48\nfield thermal_load float64 48\nfield thermal_radius float64 48\n"
        "field thermal_next float64 48\nfield thermal_dt float64 1\nfield thermal_diffusion float64 1\n"
        "field thermal_cooling float64 1\nfield thermal_ready float64 1\nfield light_changed float64 1\n"
        "field light_mix_due float64 1\nfield light_reply int64 4\n";
    if (sources) fields += "field source_selection int64 5\nfield source_mix float64 " + std::to_string(3 * sources) +
        "\nfield branch_light_gain float64 " + std::to_string(sources) +
        "\nfield emitter_light_gain float64 " + std::to_string(sources) + "\n";
    return cls("Light", fields);
}
std::string panel_class() {
    std::string fields = "field dt float64 1\nfield position float64 8\nfield servo_channel float64 8\n"
        "field servo_next float64 8\nfield servo_dt float64 1\nfield servo_ready float64 1\nfield panel_changed float64 1\n";
    for (int i = 1; i <= 8; ++i)
        fields += "field servo_lane_" + std::to_string(i) + "_channel float64 1\nfield servo_lane_" + std::to_string(i) +
                  "_value float64 1\n";
    return cls("LightPanel", fields);
}
const std::string hdr_class = cls("ExposureNormalizer",
    "field camera_ev float64 1\nfield trim_ev float64 1\nfield trim_position float64 1\nfield peak float64 1\n"
    "field scale float64 1\nfield manual int64 1\nfield capture int64 1\n");
const std::string phong_class = cls("PhongStack",
    "field camera_revision int64 1\nfield frames int64 1\nfield view float64 9\n"
    "field profile float64 6\nfield digit_mask int64 30\n"
    "field ev float64 1\nfield coverage int64 1\nfield softness float64 1\nfield aa int64 1\n"
    "field bounce float64 1\nfield redraw int64 1\nfield lane int64 1\nfield lanes float64 32\nfield knobs float64 10\n"
    "field shader int64 1\nfield layers int64 1\nfield marks int64 1\nfield manual_quality int64 1\n"
    "field auto_rule float64 5\nfield auto_frames float64 256\nfield auto_state float64 20\nfield auto_fast int64 4\n");

// The law's field for a Light thermal input name.
std::string thermal_field(const std::string& name) {
    if (name == "temperature") return "temperature";
    if (name == "neighbors") return "thermal_neighbors";
    if (name == "load") return "thermal_load";
    if (name == "radius") return "thermal_radius";
    if (name == "dt") return "thermal_dt";
    if (name == "diffusion_gain") return "thermal_diffusion";
    if (name == "cooling_gain") return "thermal_cooling";
    throw std::runtime_error("Light's thermal law has an input " + name);
}
std::string servo_field(const std::string& name) {
    if (name == "dt") return "servo_dt";
    if (name == "chan_position") return "servo_channel";
    if (name == "position") return "position";
    if (name.starts_with("lane_")) return "servo_" + name;   // lane_i_channel / lane_i_value
    throw std::runtime_error("Light Controls' servo law has an input " + name);
}

// ---- the compute rack -----------------------------------------------------------------------------------------------
struct Rack {
    NodusHeadlessGraph* canvas = nullptr;
    std::map<std::string, int> table;       // placement -> table
    int library = -1, library_row = -1, lib_inputs = 0;
    int phong = -1, phong_scene = -1, phong_resolve = -1, phong_dvi = -1;
    std::string phong_name;                 // the Phong renderer's placement
    int light = -1, light_in = -1, light_out = -1;
    int matrix_holder = -1, matrix_row = -1;
    int raster = -1, raster_row = -1;       // the Phong raster row on the first GPU worker board
    std::optional<ArchiveLibrarySessionSettings> archive;
    std::string archive_workspace,archive_dispatch;
};

bool is_phong(const std::string& tool) { return tool.find("phong") != std::string::npos; }

gpu::GpuShaderJobContract spring_contract(HouseBuild& h, const Compute& c) {
    gpu::GpuShaderJobContract s;
    s.id = "nodus.shader.spring";
    s.program_id = spring_program;
    s.local_size_x = 64;
    s.maximum_invocations = spring_batch;
    s.spirv = read_spirv(h.packaged(c.spring_shader));
    s.minimum_binding_bytes.assign(27, sizeof(double) * spring_batch);
    s.minimum_binding_bytes.back() = sizeof(std::uint32_t);
    s.writable.assign(27, 0);
    s.writable[24] = s.writable[25] = 1;
    return s;
}
gpu::GpuShaderJobContract ray_contract(HouseBuild& h, const Compute& c) {
    gpu::GpuShaderJobContract r;
    r.id = "nodus.shader.spectral.coupled_t1";
    r.program_id = ray_bvh_program;
    r.spirv = read_spirv(h.packaged(c.ray_shader));
    r.local_size_x = 64;
    r.maximum_invocations = 1;
    r.writable = {0, 1, 1, 0, 0, 0, 0, 0, 0};
    for (const auto words : ray_bvh_words) r.minimum_binding_bytes.push_back(words * sizeof(std::uint32_t));
    return r;
}

// The Phong board's settings (the library addresses, its workers, the glyphs), and the raster row's, which carry the same.
PhongSettings phong_settings(const Compute& c) {
    PhongSettings settings;
    settings.addresses = PhongAddresses{phong_card, phong_frame, phong_image, phong_slime, phong_view, phong_screens,
                                        512ull << 20, phong_state_base, phong_objects_base};
    // This house installs the live raster on its first graphics worker.
    // A target is compatible only if the corresponding work row is actually placed.
    for (const auto& [name, tool] : c.boards) {
        if (tool != "nodus.volunteer.work") continue;
        settings.addresses.devices.emplace_back(std::uint64_t(c.workers.at(name))+1,std::string{});
        break;
    }
    settings.addresses.library_select=true;
    settings.addresses.program = phong_program;
    settings.addresses.panorama = phong_panorama;
    settings.glyphs = c.glyphs;
    return settings;
}
PhongRasterSettings raster_settings(HouseBuild& h, const Compute& c) {
    PhongRasterSettings settings;
    for (auto& line : h.lines_of("map_render_job")) {
        std::string name;
        RenderShare share;
        if (!(line >> std::quoted(name) >> share.priority >> share.part_ms >> share.still_s)) throw std::runtime_error("Invalid render job "+name);
        const auto job = std::ranges::find(render_jobs, name);
        if (job == render_jobs.end()) throw std::runtime_error("The renderer has no job called "+name);
        settings.mixer[std::size_t(job-render_jobs.begin())] = share;
    }
    if (!valid(settings.mixer)) throw std::runtime_error("Invalid render job");
    settings.preview_panorama=h.has("map_video_lab_vcr");
    settings.record_environment=settings.preview_panorama?(h.has("map_data_dish")?2:1):0;
    settings.phong = phong_settings(c);
    // The Studio shaders are files of the package, read when the row loads; the scene itself arrives on the row's ports
    // (phong_scene_files, below), the draw's inputs on its mirror port. The slime's material is the catalogue's
    // earth_wire_green.
    if(settings.record_environment==2 && h.render_package.empty()) {
        const auto retained=retain_render_package(h.package,h.home/"geometry-log");
        h.render_package=retained.directory;
        h.render_package_identity=retained.identity;
    }
    settings.render_package_identity=h.render_package_identity;
    const auto package=h.render_package.empty()?h.package:h.render_package;
    settings.shaders = package.lexically_normal().string();
    std::ifstream catalogue(package/"inventory-materials.txt");
    std::string name;
    int material{};
    while (catalogue >> std::quoted(name) >> material)
        if (name == "earth_wire_green") settings.slime_material = material;
    return settings;
}

Rack lay_compute_rack(HouseBuild& h, const Compute& c, Rack* out_unused = nullptr) {
    (void)out_unused;
    Rack rack;
    rack.canvas = canvas_at(h, h.house, c.rack);
    auto* R = rack.canvas;

    // The workers the library has a dispatch port for: the CPU first (as the old session sorted its targets), then GPUs.
    std::map<std::string, std::uint64_t> worker_target;
    std::vector<std::uint64_t> active;
    if (c.order_ports) {
        std::set<std::uint64_t> placed;
        for (const auto& [name, tool] : c.boards) {
            if (tool != "nodus.volunteer.work.cpu" && tool != "nodus.volunteer.work") continue;
            const std::uint64_t target = tool == "nodus.volunteer.work.cpu" ? gpu::TensorStateLibraryTool::kCpuTarget
                                                                            : std::uint64_t(c.workers.at(name)) + 1;
            if (!placed.insert(target).second) throw std::runtime_error("Two worker boards target the same processor");
            worker_target.emplace(name, target);
            active.push_back(target);
        }
    }
    constexpr auto cable_target = gpu::TensorStateLibraryTool::kLawTargetBase;
    if (!c.cable_worker.empty()) {
        if (!c.order_ports) throw std::runtime_error("The cable worker needs tensor library order ports");
        active.push_back(cable_target);
    }
    const bool spring = !c.cpu_library.empty(), ray = !c.ray_shader.empty();
    bool has_phong = false;
    for (const auto& [name, tool] : c.boards) { (void)name; has_phong = has_phong || is_phong(tool); }

    if(c.order_ports && has_phong && h.has("map_video_lab_vcr") && h.has("map_data_dish")) {
        const auto graphics=phong_settings(c).addresses.devices;
        if(!graphics.empty() && graphics.front().first<=3) {
            ArchiveLibrarySessionSettings settings;
            settings.workspace.archive=(h.home/"vcr").generic_string();
            settings.workspace.card=9;settings.workspace.process=1;settings.workspace.base=5000;
            settings.workspace.ram_quota=384ull<<20;
                for(const auto target:active)if(target && target<=3)settings.candidate_targets.push_back(target);
            settings.limits={384ull<<20,384ull<<20,4};
            settings.program=0x415243485f474cull;
            settings.workspace.program=settings.program;
            settings.workspace.program_gpu_quota=384ull<<20;
            settings.policy=gpu::ProtectedContextPolicy::VerifiedDefaultDc;
            settings.job=c.rack+".archive.job";
            settings.dispatch=c.rack+".archive.dispatch";
            settings.browser=BrowserPreviewHostSettings{"",studio_browser_preview_prefix,
                h.package.generic_string(),studio_browser_preview_port,
                studio_browser_preview_target,studio_browser_preview_card,studio_browser_preview_program};
            settings.browser->archive=settings.workspace.archive;
            settings.browser->live_controls=h.has("map_occupancy")&&h.has("map_avatar_pose")&&h.has("map_walk_board")&&h.has("map_joystick_reader")&&h.pather_installed();
            active.push_back(settings.browser->target);
            rack.archive=std::move(settings);
        }
    }
    // Each board is a table on the rack's canvas.
    std::map<std::string, int> output_contact;   // placement -> the contact a link leaves from
    std::map<std::string, int> input_count;
    int panel_out = -1, cable_row = -1, cable_reply = -1;
    struct MonitorBoard { int table, row, layer; };
    std::vector<MonitorBoard> monitors;
    struct StillRaster { int table, row, hdr, order; };
    std::vector<StillRaster> still_rasters;
    for (const auto& [name, tool] : c.boards) {
        Layout spec;
        fitted_compute_power(h, name, spec);
        std::vector<std::string> jobs;   // per work row of spec.work: the job it holds, if it is a work row
        int first = 0, t = -1;
        if (tool == "nodus.volunteer.library") {
            spec.inputs = c.order_ports ? c.order_ports + static_cast<int>(active.size()) -
                                          int(!c.cable_worker.empty()) : c.phong_work ? 3 : 2;
            spec.outputs = c.order_ports ? 0 : 1;
            gpu::TensorStateLibraryTool library(rack.archive&&rack.archive->browser&&rack.archive->browser->live_controls?1152ull<<20:1024ull<<20);
            library.configure_worker_ports(active);
            std::map<std::uint64_t,std::vector<std::uint64_t>> targets;
            for (const auto& [worker,worker_tool] : c.boards) {
                if (worker_tool=="nodus.volunteer.work") {
                    const auto target=std::uint64_t(c.workers.at(worker))+1;
                    if (spring) targets[spring_program].push_back(target);
                    if (ray) targets[ray_bvh_program].push_back(target);
                } else if (worker_tool=="nodus.volunteer.work.cpu" && spring) {
                    targets[spring_program].push_back(gpu::TensorStateLibraryTool::kCpuTarget);
                }
            }
            if (has_phong) {
                const auto graphics=phong_settings(c).addresses.devices;
                if (graphics.empty()) throw std::runtime_error("The Phong board has no installed graphics worker");
                for (std::uint64_t job=0;job<phong_job_still;++job)
                    targets.emplace(phong_program+job,std::vector<std::uint64_t>{graphics.front().first});
            }
            if(rack.archive)targets.emplace(rack.archive->program,rack.archive->candidate_targets);
            if(rack.archive && rack.archive->browser)
                targets.emplace(rack.archive->browser->program,std::vector<std::uint64_t>{rack.archive->browser->target});
            if (!c.cable_worker.empty()) {
                std::vector<gpu::TensorStateLibraryTool::Law> laws;
                for (const auto& law : c.cable_laws.programs) {
                    laws.push_back({law.id,law.inputs,law.outputs,{}});
                    targets.emplace(law.id,std::vector<std::uint64_t>{cable_target});
                }
                if (!library.configure_laws(std::move(laws)))
                    throw std::runtime_error("The tensor library rejected the cable laws");
            }
            library.configure_program_targets(std::move(targets));
            if (has_phong) {
                // Both live projections use the frame program. Separate capture jobs use full quality.
                const auto frame_program=phong_program+phong_job_frame;
                if (!library.configure_program_levels({{frame_program,phong_levels}}))
                    throw std::runtime_error("The library refused the Phong frame's levels");
                auto target=h.lines_of("map_phong_target_fps");
                double fps=30.;
                if (!target.empty() && (target.size()!=1 || !(target.front()>>fps) ||
                    !(target.front()>>std::ws).eof() || !std::isfinite(fps) || fps<0. ||
                    (fps!=0. && (fps<1./3600. || fps>1.e9))))
                    throw std::runtime_error("Expected one map_phong_target_fps in [1/3600, 1e9], or 0 to disable");
                const auto deadline=fps==0. ? 0ull : std::uint64_t(std::llround(1.e9/fps));
                if (!library.set_budget(frame_program,deadline))
                    throw std::runtime_error("The library refused the Phong frame's deadline");
            }
            // Its order ports (order_0 ..): every order waiting on one is taken each pass, before the stack.
            std::vector<std::string> orders;
            for (int i = 0; i < c.order_ports; ++i) orders.push_back("order_" + std::to_string(i));
            const auto cable_receipt = [&] {
                if (c.cable_worker.empty()) return;
                cable_reply = int(orders.size());
                orders.push_back("cable_law_receipt");
            };
            if(rack.archive) {
                orders.insert(orders.end(),{"archive_allocate","archive_replay","archive_render"});
                if(rack.archive->browser)orders.push_back("browser_preview");
                cable_receipt();
                library.configure_order_ports(orders);
                std::map<std::size_t,std::string> replies{{std::size_t(c.order_ports),"archive_allocated"},
                    {std::size_t(c.order_ports+1),"archive_replayed"},{std::size_t(c.order_ports+2),"archive_rendered"}};
                if(rack.archive->browser)replies.emplace(std::size_t(c.order_ports+3),"browser_preview_settled");
                if(!library.configure_order_replies(std::move(replies)))
                    throw std::runtime_error("Cannot place independent archive settlement ports");
                rack.archive->library_settings=house_build::saved(library);
                spec.work.push_back(row_of("archive_library_session",*rack.archive));
            } else {
                cable_receipt();
                library.configure_order_ports(orders);
                spec.work.push_back(row_of("tensor_state_library",library));
            }
            t = board(h, R, name, cls("VolunteerLibrary"), spec, &first);
            rack.library = t;
            rack.library_row = first;
            rack.lib_inputs = spec.inputs;
            output_contact[name] = spec.inputs;
            input_count[name] = spec.inputs;
        } else if (tool == "nodus.volunteer.work.cpu" || tool == "nodus.volunteer.work") {
            spec.inputs = 1;
            spec.outputs = 1;
            if (tool == "nodus.volunteer.work.cpu") {
                if (spring) {
                    gpu::CpuLawSettings law;
                    law.dll = h.packaged(c.cpu_library).string();
                    law.entry = "spring_network_step_batched__tick";
                    law.batch = spring_batch;
                    law.program_id = spring_program;
                    gpu::CpuFabricDispatchTool tool_row;
                    if (!tool_row.configure(law)) throw std::runtime_error("The spring law refused its settings");
                    spec.work.push_back({"cpu_fabric_dispatch", house_build::saved(tool_row)});
                }
            } else {
                // Each job sits in a work row for this device and its programs, as the volunteer cycle lays a work
                // board: the work row takes its slots from the library's batch and writes the receipts back into it.
                const auto device = static_cast<std::size_t>(c.workers.at(name));
                const auto work = [&](const std::string& tool, const Bytes& settings, std::uint64_t program,
                                      std::uint64_t programs,bool assigned=false) {
                    load_tool(h, tool);
                    load_tool(h, "gpu_work_row");
                    gpu::GpuWorkRowTool row;
                    if (!row.configure(h.tool_ids.at(tool), settings, device + 1, program, programs, 4,assigned))
                        throw std::runtime_error("The work row refused its job " + tool);
                    spec.work.push_back({"gpu_work_row", house_build::saved(row)});
                    jobs.resize(spec.work.size());
                    jobs.back() = tool;
                };
                for (int which = 0; which < 2; ++which) {
                    if (!(which ? ray : spring)) continue;
                    gpu::GpuShaderJobTool job;
                    const auto contract = which ? ray_contract(h, c) : spring_contract(h, c);
                    job.configure(device, contract);
                    work("gpu_shader_job", house_build::saved(job), contract.program_id, 1);
                }
                // The Phong draw: the raster row owns this device's OpenGL context and takes the Phong board's tickets
                // (its frame, slime and image programs); in its work row it runs in the board's pass, with its ports.
                if (has_phong && rack.raster < 0)
                    work("phong_raster", house_build::saved(raster_settings(h,c)), phong_program, phong_job_still);
                if(rack.archive && std::find(rack.archive->candidate_targets.begin(),rack.archive->candidate_targets.end(),device+1)!=rack.archive->candidate_targets.end())
                    work("archive_gl_replay_job",house_build::saved(ArchiveJobBinding{rack.archive->job}),
                         rack.archive->program,1,true);
            }
            t = board(h, R, name, cls("VolunteerWorker"), spec, &first);
            for (std::size_t i = 0; i < jobs.size(); ++i)
                if (!jobs[i].empty()) h.job_rows[{R, t, jobs[i]}] = first + static_cast<int>(i);
            if (tool == "nodus.volunteer.work" && has_phong && rack.raster < 0) {
                rack.raster = t;
                rack.raster_row = h.job_rows.at({R,t,"phong_raster"});
            }
            output_contact[name] = 1;
            input_count[name] = 1;
        } else if (tool == "nodus.law.worker" && name == c.cable_worker) {
            spec.work.push_back(row_of("law_worker", c.cable_laws));
            t = board(h, R, name, cls("CableKernelWorker"), spec, &first);
            cable_row = first;
            if (!nodus_headless_set_module_empty_input(R, t, 1))
                throw std::runtime_error("Cannot schedule the cable worker's return and load meter");
        } else if (tool == "nodus.studio.hdr") {
            spec.work.push_back({"hdr_normalizer", {}});
            auto photos = board_photos(h, name, [](const std::string& field) {
                return field=="trim_ev" || field=="manual";
            });
            for (auto& state : photos.states) if (state.kind==BoardPhotoState::position) {
                state.field.fill(0);
                std::ranges::copy(std::string_view("trim_position"),state.field.begin());
            }
            if (!photos.states.empty()) spec.work.push_back(row_of("board_controls", photos));
            t = board(h, R, name, hdr_class, spec, &first);
            // The camera's scene-linear image and the shell's ports.
            port_in(R, "hdr_linear", t, pin(first, 0), tensor_fifo(2));
            port_in(R, "hdr_exposure", t, pin(first, 6), bytes_fifo(sizeof(HdrExposure), 4));
            port_in(R, "hdr_controls", t, pin(first, 7), bytes_fifo(sizeof(HdrControl), 16));
            port_out(R, t, pin(first, 8), "hdr_result", bytes_fifo(sizeof(HdrResult), 1, true));
            port_out(R, t, pin(first, 9), "hdr_state", bytes_fifo(sizeof(HdrState), 1, true));
            port_in(R, "hdr_still_preview", t, pin(first, 10), bytes_fifo(sizeof(HdrStillPreview), 2));
            port_out(R, t, pin(first, 11), "hdr_still_events", bytes_fifo(sizeof(HdrStillEvent), 8));
            port_in(R, "hdr_capture", t, pin(first, 5), bytes_fifo(sizeof(std::uint64_t), 2));
            // The still capture's own table: the order contact, the still render, the still save, the receipt contact
            // (hdr_board.h). The render is the Phong raster row's still job (still_render_row), a row of the graph; the
            // save is the one system call, the exec row the host declares (still_save_row, NODUS_EXEC_ROWS). A row the
            // build cannot bind is left out and printed as a note; the table then holds the contacts and the rows that bind.
            Layout still;
            fitted_compute_power(h, name + " Still capture", still);
            still.work.push_back(row_of("still_contact", StillContactSettings{0}));
            const bool render = tool_exists(h, still_render_row);
            const bool save = tool_exists(h, still_save_row);
            if (render) still.work.push_back(row_of(still_render_row, raster_settings(h,c)));
            if (save) still.work.push_back({still_save_row, {}});
            still.work.push_back(row_of("still_contact", StillContactSettings{1}));
            const int receipt_at = int(still.work.size()) - 1;
            int still_first = 0;
            const int process = board(h, R, name + " Still capture", cls("StillCapture"), still, &still_first);
            // When a renderer is installed, the order passes through its scene board below.
            if (!render) edge(R, t, pin(first, 3), process, pin(still_first, 0), tensor_fifo(2));
            edge(R, process, pin(still_first + receipt_at, 0), t, pin(first, 4), tensor_fifo(2));
            // The still render's preview (the raster row's port 4, the row after the order contact) to the board's pin 10.
            if (render) {
                edge(R, process, pin(still_first + 1, 4), t, pin(first, 10), bytes_fifo(sizeof(HdrStillPreview), 2));
                still_rasters.push_back({process, still_first + 1, t, pin(first,3)});
            }
            if (!render)
                note(name + ": the still render (" + still_render_row + ", the Phong raster row's still job) is not in this build; "
                            "its Still capture table lays no render row");
            if (!save)
                note(name + ": the still save (" + still_save_row + ") is not declared to this build (NODUS_EXEC_ROWS names no "
                            "such row; hdr_board.h still_save_declaration is its block); its Still capture table lays no save row");
            output_contact[name] = 0;
            input_count[name] = 0;
        } else if (tool == "nodus.studio.hdr.linear_monitor" || tool == "nodus.studio.hdr.hdr_monitor") {
            spec.work.push_back({"hdr_monitor", {}});
            t = board(h, R, name, cls("HdrMonitor"), spec, &first);
            // This monitor's screen: its frame goes to the Phong raster row, which draws it (layer 0 the linear monitor, port
            // 24; 1 the HDR monitor, port 25), cabled once the raster board is laid, below.
            const int layer = tool == "nodus.studio.hdr.linear_monitor" ? 0 : 1;
            monitors.push_back({t, first, layer});
            output_contact[name] = 0;
            input_count[name] = 0;
        } else if (tool == "nodus.studio.light") {
            if (!c.has_light) throw std::runtime_error("A Light board with no Light declaration");
            LightConfig config;
            config.map_seed = c.map_seed;
            unsigned a{}, b{}, cc{}, d{};
            if (std::sscanf(c.light_ip.c_str(), "%u.%u.%u.%u", &a, &b, &cc, &d) != 4 || (a | b | cc | d) > 255)
                throw std::runtime_error("Invalid Light Ethernet address");
            config.ethernet_address = (std::int64_t(a) << 24) | (std::int64_t(b) << 16) | (std::int64_t(cc) << 8) | d;
            config.scene_limits = 5;       // 16 32 64 100 and the source budget
            config.exposure_limits = 7;    // 1 4 8 16 32 64 100
            // The Light profile display's picture is the property file's panel (light_profile_display: material, width, height, ...).
            for (auto& display : h.lines_of("light_profile_display")) {
                int material{};
                display >> material >> config.profile_width >> config.profile_height;
                if (!display) throw std::runtime_error("Invalid Light profile display");
            }
            // Keep one directory entry for each authored profile and fixture
            // scope. The raster still receives each individual emissive piece.
            for (auto& source : h.lines_of("emissive_light")) {
                double value{};
                for (int i=0;i<7;++i) source >> value;
                std::string profile,group;
                source >> std::quoted(profile) >> std::quoted(group);
                if (!source) throw std::runtime_error("Invalid emissive source directory entry");
                if (!profile.empty() && !group.empty()) config.sources.emplace_back(profile,group);
            }
            std::ranges::sort(config.sources);
            config.sources.erase(std::unique(config.sources.begin(),config.sources.end()),config.sources.end());
            for (const auto& [profile,group] : config.sources) {
                config.source_lists[0].push_back(profile);
                config.source_lists[1].push_back(group);
            }
            for (auto& list : config.source_lists) {
                std::ranges::sort(list);
                list.erase(std::unique(list.begin(),list.end()),list.end());
            }
            std::vector<std::string> inputs = c.thermal_inputs;
            std::vector<std::string> fields;
            std::vector<bool> sampled;
            for (const auto& name_in : inputs) {
                fields.push_back(thermal_field(name_in));
                sampled.push_back(name_in == "temperature" || name_in == "neighbors" || name_in == "load" || name_in == "radius");
            }
            spec.work.push_back(row_of("light_in", config));
            spec.work.push_back(flow(h, "flow_if", "thermal_ready", 1));
            spec.work.push_back(law_row("nodus.law.light.thermal", h.packaged(c.light_library).string(), c.light_entry, 48,
                                        fields, sampled, {"thermal_next"}));
            spec.work.push_back(flow(h, "flow_end"));
            spec.work.push_back(row_of("light_out", config));
            const auto fields_of_light = light_class(config.sources.size());
            auto photos = board_photos(h, name, [&](const std::string& field) {
                return (field == "rate" && c.has_panel && c.knobs.size() > light_slot_rate &&
                        c.knobs[light_slot_rate].name == field) ||
                       fields_of_light.find("field " + field + " int64 1\n") != std::string::npos;
            });
            for (std::size_t i = 0; i < photos.states.size(); ++i) {
                if (std::string_view(photos.states[i].field.data()) != "rate") continue;
                const auto& rate = c.knobs[light_slot_rate];
                photos.measurement(i, "adjustments", light_slot_rate, rate.low, rate.high);
            }
            if (!photos.states.empty()) spec.work.push_back(row_of("board_controls", photos));
            t = board(h, R, name, fields_of_light, spec, &first);
            rack.light = t;
            rack.light_in = first;
            rack.light_out = first + 4;
            output_contact[name] = 0;
            input_count[name] = 0;
            // The shell's and the panel's wires.
            port_in(R, "light_ray_in", t, pin(first, 0), tensor_fifo(4));
            port_in(R, "light_rate", t, pin(first, 5), bytes_fifo(sizeof(double), 2));
            port_in(R, "light_hold", t, pin(first, 6), bytes_fifo(sizeof(std::uint8_t), 2));
            port_in(R, "light_link", t, pin(first, 7), bytes_fifo(sizeof(std::uint8_t), 2));
            port_in(R, "light_seed", t, pin(first, 8), bytes_fifo(sizeof(std::uint32_t), 2));
            port_in(R, "light_limits", t, pin(first, 9), bytes_fifo(sizeof(LightLimitControl), 2));
            port_out(R, t, pin(rack.light_out, 0), "light_state", bytes_fifo(sizeof(LightState), 1, true));
            port_out(R, t, pin(rack.light_out, 1), "light_mix", bytes_fifo(8, 8));
        } else if (tool == "nodus.studio.light.panel") {
            if (!c.has_panel || c.knobs.size() != 8) throw std::runtime_error("Light Controls needs its eight adjustments");
            LightPanelConfig config;
            for (std::size_t i = 0; i < 8; ++i)
                config.knobs[i] = {c.knobs[i].low, c.knobs[i].high, c.knobs[i].initial, c.knobs[i].step};
            std::vector<std::string> fields;
            std::vector<bool> sampled;
            for (const auto& name_in : c.panel_inputs) {
                fields.push_back(servo_field(name_in));
                sampled.push_back(name_in == "chan_position" || name_in == "position");
            }
            spec.work.push_back(row_of("light_panel_in", config));
            spec.work.push_back(flow(h, "flow_if", "servo_ready", 1));
            spec.work.push_back(law_row("nodus.law.light.servo", h.packaged(c.panel_library).string(), c.panel_entry, 8,
                                        fields, sampled, {"servo_next"}));
            spec.work.push_back(flow(h, "flow_end"));
            // The DB-25 leaves the output driver. Photographic readback can follow it.
            const int driver = static_cast<int>(spec.work.size());
            spec.work.push_back(row_of("light_panel_out", config));
            auto photos = board_photos(h, name, [&](const std::string& field) {
                return std::ranges::find(c.knobs, field, &LightAdjustable::name) != c.knobs.end();
            });
            for (auto& state : photos.states) {
                const auto at = std::ranges::find(c.knobs, std::string(state.field.data()), &LightAdjustable::name);
                if (state.kind!=BoardPhotoState::position || at==c.knobs.end())
                    throw std::runtime_error("Unknown light panel position");
                state.visual.key = int(at-c.knobs.begin());
                state.field.fill(0);
                std::ranges::copy(std::string_view("position"),state.field.begin());
            }
            if (!photos.states.empty()) spec.work.push_back(row_of("board_controls", photos));
            t = board(h, R, name, panel_class(), spec, &first);
            const int output = first + driver;
            if (name == c.panel_identity) panel_out = output;
            output_contact[name] = 0;
            input_count[name] = 0;
            port_in(R, "light_automation", t, pin(first, 0), bytes_fifo(sizeof(LightServoLanes), 4));
            for (int i = 0; i < 8; ++i)
                port_in(R, "light_panel_" + c.knobs[std::size_t(i)].name, t, pin(first, 1 + i), bytes_fifo(sizeof(double), 2));
            static constexpr const char* commands[]{"source_select", "source_adjust", "source_falloff", "source_priority",
                                                    "source_group", "source_all"};
            for (int i = 0; i < 6; ++i)
                port_in(R, commands[i], t, pin(output, 2 + i), bytes_fifo(sizeof(std::int64_t), 2));
            port_out(R, t, pin(output, 1), "light_panel_positions", bytes_fifo(sizeof(LightKnobs), 1, true));
        } else if (is_phong(tool)) {
            PhongSettings settings = phong_settings(c);
            settings.scene_inputs=h.has("map_material_library") ? 3u : 6u;
            if(rack.archive)settings.refinement_archive=rack.archive->workspace.archive;
            for (const auto* row_name : phong_row_names) spec.work.push_back(row_of(row_name, settings));
            if (!h.lines_of("map_slime_core").empty()) spec.work.push_back({"slime_dvi", {}});
            auto photos = board_photos(h, name, [](const std::string& field) {
                return phong_class.find("field " + field + " int64 1\n") != std::string::npos ||
                       phong_class.find("field " + field + " float64 1\n") != std::string::npos;
            });
            for (auto& state : photos.states) if (state.kind==BoardPhotoState::position) {
                const auto at = std::ranges::find(phong_actions, std::string(state.field.data()));
                if (at==phong_actions.end() || at-phong_actions.begin()>=phong_manual_quality)
                    throw std::runtime_error("Unknown Phong servo position");
                state.visual.key = int(at-phong_actions.begin());
                state.field.fill(0);
                std::ranges::copy(std::string_view("knobs"),state.field.begin());
            }
            if (!photos.states.empty()) spec.work.push_back(row_of("board_controls", photos));
            t = board(h, R, name, phong_class, spec, &first);
            rack.phong = t;
            rack.phong_name = name;
            rack.phong_scene = first;
            rack.phong_resolve = first + 2;
            if (!h.lines_of("map_slime_core").empty()) rack.phong_dvi = first + 4;
            output_contact[name] = 0;
            input_count[name] = 0;
            const int scene = first, shade = first + 1, resolve = first + 2, panel = first + 3;
            // The shell's adapter report picks the board's worker; the panel's and the resolve chip's ports.
            port_in(R, nodus_shell_gpu, t, pin(resolve, 8), bytes_fifo(sizeof(NodusShellGpu), 2));
            port_out(R, t, pin(resolve, 10), "phong_work_state", bytes_fifo(sizeof(PhongWorkState), 1, true));
            port_in(R, "phong_controls", t, pin(panel, 1), bytes_fifo(sizeof(PhongControl), 16));
            if (!h.has("map_data_dish")) port_out(R, t, pin(panel, 2), "phong_panel", bytes_fifo(sizeof(PhongPanelState), 1, true));
            port_out(R, t, pin(scene, 3), "phong_importance", bytes_fifo(8, 4));
            const NodusHeadlessFifoConfig trace{8, 4, 0, nodus_headless_abstract_tensor_type_id(), 2, 16, 0};
            edge(R, t, pin(scene, 2), t, pin(shade, 0), trace);
            edge(R, t, pin(shade, 1), t, pin(resolve, 5), trace);
            edge(R, t, pin(panel, 3), t, pin(resolve, phong_state_pin + phong_state_panel), trace, true);
            edge(R, t, pin(scene, 4), t, pin(resolve, phong_state_pin + phong_state_importance), trace, true);
            port_in(R, "phong_image_2", t, pin(resolve, 1), bytes_fifo(8, 8));
            port_in(R, "phong_image_3", t, pin(resolve, 2), bytes_fifo(8, 8));
            port_in(R, "phong_capture", t, pin(resolve, 3), bytes_fifo(sizeof(PhongRequest), 4));
            note(name + ": the Phong render jobs (frame, slime, image) are the board's orders on the tensor state "
                        "library's worker ports; the phong_raster row on the first GPU worker board draws them");
            note(name + ": the panel's room clock (pin 4 of phong_panel) is the house clock's cable, laid by build_timing");
        } else {
            throw std::runtime_error("Unknown compute board tool " + tool);
        }
        rack.table[name] = t;
    }

    // Light's DB-25 to its chamber, and its lighting to the Phong board.
    if (c.has_panel) {
        const auto panel = rack.table.find(c.panel_identity), chamber = rack.table.find(c.panel_chamber);
        if (panel == rack.table.end() || panel_out < 0 || chamber == rack.table.end() || chamber->second != rack.light)
            throw std::runtime_error("Light Controls' DB-25 cable is missing its chamber");
        edge(R, panel->second, pin(panel_out, 0), rack.light, pin(rack.light_in, 4), bytes_fifo(sizeof(LightPanelOut), std::max(1, c.panel_slots)));
    }
    if (rack.library >= 0 && rack.phong >= 0) {
        edge(R, rack.library, pin(rack.library_row, 2 + static_cast<int>(active.size())), rack.phong, pin(rack.phong_resolve, 9),
             bytes_fifo(sizeof(PhongSettled), 64));
    }
    if (rack.phong >= 0 && rack.light >= 0)
        edge(R, rack.light, pin(rack.light_out, 2), rack.phong,
             pin(rack.phong_resolve, phong_state_pin + phong_state_lighting),
             NodusHeadlessFifoConfig{8, 2, 2, nodus_headless_abstract_tensor_type_id(), 2, 16, 0});

    // Profiling follows the existing order, work and receipt generations without adding a control wire.
    // The Phong raster row's inputs are on its own ports, never the library's: the resolve chip's mirror of the render job's
    // inputs, and the scene's files, read once as the rack comes on (a board of file rows, one wire to each scene port).
    // Every raster row has its own scene (a handle goes to one consumer), so the HDR stills' raster rows get a board of
    // file rows of their own. With a material library on the rack the five tables come from the library instead.
    const bool material_library = h.has("map_material_library");
    const auto lay_scene_files = [&](const std::string& label, int raster_table, int raster_row, const StillRaster* still=nullptr) {
        const char* const files[]{"studio-property.sdl.txt","geometry.f32","pbr.f32","phong.f32","enamel.f32","texstack.f32",
                                  "inventory-materials.txt"};
        const int file_count = material_library ? 2 : 7;
        Layout scene_files;
        for (int k = 0; k < file_count; ++k) {
            const char* file = files[k];
            const auto path = ((h.render_package.empty()?h.package:h.render_package)/file).u8string();
            scene_files.work.push_back(row_of("file_source",FileSourceSettings{std::string(path.begin(),path.end())}));
        }
        // The first HDR order wakes this board, including its power-on BIOS. Later
        // orders simply pass through the two contacts. The renderer can still take
        // changes from the material library independently of the file board.
        if (still) {
            scene_files.work.push_back(row_of("still_contact", StillContactSettings{0}));
            scene_files.work.push_back(row_of("still_contact", StillContactSettings{1}));
        }
        int scene_first = 0;
        const int scene_table = board(h, R, label, cls("PhongSceneFiles"), scene_files, &scene_first);
        if (still) {
            const int order=pin(scene_first+file_count,0);
            edge(R,still->hdr,still->order,scene_table,order,tensor_fifo(2));
            edge(R,scene_table,pin(scene_first+file_count+1,0),raster_table,pin(raster_row-1,0),tensor_fifo(2));
            if (!nodus_headless_set_port_empty(R,scene_table,order,nodus::kPortEmptyWait))
                throw std::runtime_error("Cannot defer the HDR files until an order");
        }
        // The saved power latch may already be on when a new renderer starts.
        // Each file row delivers once to this session, retrying a busy port.
        for (int k = 0; k < file_count; ++k) {
            edge(R, scene_table, pin(scene_first + k, 0), raster_table, pin(raster_row, 6 + k), tensor_fifo(2));
            if (!still && k<6) edge(R,scene_table,pin(scene_first+k,1),rack.phong,
                                    pin(rack.phong_resolve,phong_delivery_pin+k),bytes_fifo(1,1));
        }
    };
    if (rack.raster >= 0 && rack.phong >= 0) {
        edge(R, rack.phong, pin(rack.phong_resolve, phong_mirror_pin), rack.raster, pin(rack.raster_row, 5), tensor_fifo(512));
        // The feeds' frame times, raster row to the panel chip (the row after the resolve chip): its display and
        // the SHADER switch's AUTO.
        edge(R, rack.raster, pin(rack.raster_row, raster_profile_pin), rack.phong, pin(rack.phong_resolve + 1, 0),
             bytes_fifo(sizeof(PhongProfile), 16, true));   // the newest: a board that is not turning holds no frame back
        lay_scene_files("Phong scene files", rack.raster, rack.raster_row);
    }
    for (std::size_t k = 0; k < still_rasters.size(); ++k)
        lay_scene_files("Still scene files " + std::to_string(k), still_rasters[k].table, still_rasters[k].row, &still_rasters[k]);
    // The material library (house/material_library.h): its board's rows behind its power board. The library's file and
    // the package's seven file sources precede load, define, assign, wear, query and publish. It publishes
    // the material tables and the instance materials to every raster (its ports 8..12 and 40).
    for (auto& line : h.lines_of("map_material_library")) {
        const auto placement = q(line);
        std::vector<std::string> chips;
        for (std::string chip; line >> std::quoted(chip);) chips.push_back(chip);
        const std::vector<std::string> rows{"matlib_file","matlib_load","matlib_define","matlib_assign","matlib_wear",
                                            "matlib_query","matlib_publish"};
        if (chips != rows) throw std::runtime_error(placement + ": the material library board's chips are not its rows");
        std::vector<std::pair<int,int>> rasters;
        if (rack.raster >= 0) rasters.emplace_back(rack.raster, rack.raster_row);
        for (const auto& still : still_rasters) rasters.emplace_back(still.table, still.row);
        if (rasters.empty()) throw std::runtime_error(placement + ": a material library with no raster to draw with it");
        // the shape: the package's own files
        const char* const files[]{"pbr.f32","phong.f32","enamel.f32","texstack.f32","inventory-materials.txt",
                                  "material-library.txt","material-assignments.bin"};
        std::uintmax_t sizes[7]{};
        const auto material_package=h.render_package.empty()?h.package:h.render_package;
        for (int k = 0; k < 7; ++k) sizes[k] = std::filesystem::file_size(material_package/files[k]);
        const auto listed = read_text(material_package/"material-library.txt");
        studio::machines::MatlibShape shape;
        shape.materials = std::size_t(std::count(listed.begin(), listed.end(), '\n')) + 256;   // room for new materials
        shape.assignments = std::size_t(sizes[6] / studio::machines::matlib_assignment_file_bytes);
        shape.render_records = std::size_t(sizes[0] / 4 / 16);
        if (!shape.render_records) throw std::runtime_error(placement + ": the package's pbr table is empty");
        for (int k = 0; k < 4; ++k) shape.stride[k] = std::uint32_t(sizes[k] / 4 / shape.render_records);
        shape.catalogue_bytes = std::size_t(sizes[4]) + 4096;
        Layout spec;
        fitted_compute_power(h, placement, spec);
        spec.bios.push_back(row_of("matlib_file", studio::machines::MatlibFileSettings{}));
        for (const char* file : files) {
            const auto path = (material_package/file).u8string();
            spec.work.push_back(row_of("file_source", FileSourceSettings{std::string(path.begin(), path.end())}));
        }
        spec.work.push_back(row_of("matlib_load", studio::machines::MatlibNoSettings{house::magic("MLOD")}));
        spec.work.push_back(row_of("matlib_define", studio::machines::MatlibNoSettings{house::magic("MDEF")}));
        spec.work.push_back(row_of("matlib_assign", studio::machines::MatlibNoSettings{house::magic("MASG")}));
        spec.work.push_back(row_of("matlib_wear", studio::machines::MatlibNoSettings{house::magic("MWEA")}));
        spec.work.push_back(row_of("matlib_query", studio::machines::MatlibNoSettings{house::magic("MQRY")}));
        spec.work.push_back(row_of("matlib_publish", studio::machines::MatlibPublishSettings{std::uint32_t(rasters.size())}));
        const auto timing = timing_product(h);
        const auto class_text = studio::machines::matlib_class_text(shape);
        int first = 0;
        const int t = board(h, R, placement, timing.empty() ? class_text : timed_class(h, timing, class_text), spec, &first);
        if (!timing.empty()) lay_timing_card(h, R, t, timing);
        const int load=first+7;
        for (int k=0;k<7;++k) edge(R,t,pin(first+k,0),t,pin(load,k),tensor_fifo(2));
        const int publish = load + 5;
        if (rack.phong>=0 && rack.raster>=0)
            edge(R,t,pin(publish,int(6*rasters.size())),rack.phong,pin(rack.phong_resolve,phong_delivery_pin+2),bytes_fifo(1,1));
        for (std::size_t c = 0; c < rasters.size(); ++c) {
            const int base = int(6 * c);
            for (int k = 0; k < 5; ++k)
                edge(R, t, pin(publish, base + k), rasters[c].first, pin(rasters[c].second, 8 + k), tensor_fifo(2));
            edge(R, t, pin(publish, base + 5), rasters[c].first, pin(rasters[c].second, 40), tensor_fifo(2));
        }
    }
    // Light's sources (the list its mix is read against, raster port 34) and its profile display's picture (port 23).
    if (rack.raster >= 0 && rack.light >= 0) {
        edge(R, rack.light, pin(rack.light_out, 3), rack.raster, pin(rack.raster_row, 34), tensor_fifo(2));
        edge(R, rack.light, pin(rack.light_out, 4), rack.raster, pin(rack.raster_row, 23), tensor_fifo(2));
    }
    // The exposure rack's monitors: each one's screen is the picture the raster draws on its monitor (ports 24 and 25).
    if (rack.raster >= 0)
        for (const auto& monitor : monitors)
            edge(R, monitor.table, pin(monitor.row, 1), rack.raster, pin(rack.raster_row, 24 + monitor.layer), tensor_fifo(2));

    if(rack.archive && rack.library>=0 && rack.phong>=0) {
        const auto& settings=*rack.archive;
        rack.archive_workspace=c.rack+"/Archive workspace";
        const auto replay_name=c.rack+"/Archive replay";
        rack.archive_dispatch=c.rack+"/Archive render";
        Layout workspace_layout,replay_layout,dispatch_layout;
        workspace_layout.work.push_back(row_of("archive_workspace",settings.workspace));
        replay_layout.work.push_back(row_of("archive_replay",ArchiveReplaySettings{settings.workspace.archive,true,true}));
        ArchiveGlReplayDispatchSettings dispatch{settings.workspace.card,settings.workspace.process,settings.workspace.event_address(),
            sizeof(ArchiveReplayEventHeader)+sizeof(ArchiveReplayTerminal),settings.program,1ull<<56,(1ull<<57)-1,settings.dispatch};
        dispatch_layout.work.push_back(row_of("archive_gl_replay_dispatch",dispatch));
        int workspace_row=-1,replay_row=-1,dispatch_row=-1;
        const auto workspace=board(h,R,rack.archive_workspace,cls("ArchiveWorkspace"),workspace_layout,&workspace_row);
        const auto replay=board(h,R,replay_name,cls("ArchiveReplay"),replay_layout,&replay_row);
        const auto render=board(h,R,rack.archive_dispatch,cls("ArchiveRender"),dispatch_layout,&dispatch_row);
        const auto order_pin=[&](int lane){return pin(rack.library_row,3+int(active.size())+c.order_ports+lane);};
        const auto receipt_pin=[&](int lane){return pin(rack.library_row,3+int(active.size())+c.order_ports+3+int(bool(settings.browser))+lane);};
        edge(R,rack.phong,pin(rack.phong_resolve,phong_refinement_source_pin),workspace,pin(workspace_row,0),bytes_fifo(sizeof(ArchiveRefinementSource),1));
        edge(R,workspace,pin(workspace_row,3),replay,pin(replay_row,0),bytes_fifo(sizeof(ArchiveReplayOrder),1));
        edge(R,replay,pin(replay_row,3),render,pin(dispatch_row,0),tensor_fifo(2));
        edge(R,render,pin(dispatch_row,3),workspace,pin(workspace_row,4),bytes_fifo(sizeof(ArchiveReplayTerminal),1));
        const std::array<std::pair<int,int>,3> lanes{{{workspace,workspace_row},{replay,replay_row},{render,dispatch_row}}};
        for(std::size_t lane=0;lane<lanes.size();++lane) {
            const auto [table,row]=lanes[lane];
            edge(R,table,pin(row,1),rack.library,order_pin(int(lane)),tensor_fifo(1));
            edge(R,rack.library,receipt_pin(int(lane)),table,pin(row,2),bytes_fifo(sizeof(gpu::TensorStateLibraryTool::Settled),1));
            if(!nodus_headless_set_module_exec_mode(R,table,0) ||
               !nodus_headless_set_module_empty_input(R,table,1) ||
               !nodus_headless_set_port_empty(R,table,pin(row,0),nodus::kPortEmptySkip) ||
               !nodus_headless_set_port_empty(R,table,pin(row,2),nodus::kPortEmptySkip))
                throw std::runtime_error("Cannot schedule the deferred archive row");
        }
        if(!nodus_headless_set_port_empty(R,workspace,pin(workspace_row,4),nodus::kPortEmptySkip) ||
           !nodus_headless_set_port_empty(R,workspace,pin(workspace_row,6),nodus::kPortEmptySkip))
            throw std::runtime_error("Cannot schedule archive source completion");
        if(settings.browser) {
            Layout worker_layout,source_layout;worker_layout.inputs=worker_layout.outputs=1;
            worker_layout.work.push_back(row_of("browser_phong_preview_host",ArchiveJobBinding{settings.job+".browser",settings.browser->live_controls}));
            source_layout.work.push_back(row_of("browser_phong_preview_source",ArchiveJobBinding{settings.job+".browser.source",settings.browser->live_controls}));
            int worker_row=-1,source_row=-1;
            const auto worker=board(h,R,c.rack+"/Browser preview worker",cls("BrowserPreviewWorker"),worker_layout,&worker_row);
            const auto source=board(h,R,c.rack+"/Browser preview source",cls("BrowserPreviewSource"),source_layout,&source_row);
            // The new target is appended to the existing worker ports. It is
            // never eligible until the native host accepts a qualified peer.
            edge(R,rack.library,pin(rack.library_row,2+int(active.size())-1),worker,0,tensor_fifo(2));
            edge(R,worker,1,rack.library,c.order_ports+int(worker_target.size()),tensor_fifo(2));
            edge(R,worker,pin(worker_row,2),source,pin(source_row,0),bytes_fifo(settings.browser->live_controls?sizeof(BrowserLiveJoin):sizeof(BrowserPreviewJoin),1));
            if(settings.browser->live_controls)edge(R,worker,pin(worker_row,3),source,pin(source_row,8),bytes_fifo(sizeof(BrowserPreviewJoin),2));
            edge(R,source,pin(source_row,1),rack.library,order_pin(3),tensor_fifo(1));
            edge(R,rack.library,receipt_pin(3),source,pin(source_row,2),bytes_fifo(sizeof(gpu::TensorStateLibraryTool::Settled),1));
            for(const auto [table,row]:std::array<std::pair<int,int>,2>{{{worker,worker_row},{source,source_row}}}) {
                if(!nodus_headless_set_module_exec_mode(R,table,0) || !nodus_headless_set_module_empty_input(R,table,1) ||
                   !nodus_headless_set_port_empty(R,table,pin(row,0),nodus::kPortEmptySkip))throw std::runtime_error("Cannot schedule browser preview lane");
            }
            if(!nodus_headless_set_port_empty(R,worker,0,nodus::kPortEmptySkip) ||
               !nodus_headless_set_port_empty(R,source,pin(source_row,2),nodus::kPortEmptySkip) ||
               !nodus_headless_set_port_empty(R,source,pin(source_row,4),nodus::kPortEmptySkip))
                throw std::runtime_error("Cannot schedule browser preview inputs");
            if(settings.browser->live_controls)for(int p:{6,7,8})
                if(!nodus_headless_set_port_empty(R,source,pin(source_row,p),nodus::kPortEmptySkip))throw std::runtime_error("Cannot schedule browser live camera inputs");
        }
    }
    // The optical fibers: dispatch and return between the library and each worker, the orders into the library, and the
    // HDR monitors' fibers.
    std::set<std::string> dispatched, returned;
    bool phong_connected = false, light_connected = false;
    for (const auto& link : c.links) {
        const auto from = rack.table.at(link.from), to = rack.table.at(link.to);
        const bool from_hdr = rack.table.count(link.from) && link.output != "" &&
                              (link.output == "accumulator" || link.output == "hdr");
        if (from_hdr) {
            // The normalizer's accumulator (monitor 0) and hdr (monitor 1) outputs to each monitor's image input.
            const int layer = link.output == "accumulator" ? 0 : 1;
            const int normalizer_first = nodus_headless_get_module_row_count(R, from) == 0 ? 0 : 4;
            (void)normalizer_first;
            edge(R, from, pin(4, layer + 1), to, pin(4, 0), tensor_fifo(std::max(2, link.slots)));
            continue;
        }
        if (c.order_ports) {
            // The library row's order port k: after its blank and spent ports, one port per worker, and settled.
            const auto order_pin = [&](int k) { return pin(rack.library_row, 3 + int(active.size()) + k); };
            const auto label = [](std::uint64_t target) {
                return target == gpu::TensorStateLibraryTool::kCpuTarget ? std::string("cpu_0") : "gpu_" + std::to_string(target - 1);
            };
            if (cable_row >= 0 && link.to == c.cable_worker && from == rack.library &&
                link.output == "law_0_work" && link.input == "work" && dispatched.insert(link.to).second) {
                auto at = std::find(active.begin(),active.end(),cable_target) - active.begin();
                edge(R, from, pin(rack.library_row,2+int(at)), to, pin(cable_row,0), tensor_fifo(link.slots));
                if (!nodus_headless_set_port_empty(R,to,pin(cable_row,0),nodus::kPortEmptySkip))
                    throw std::runtime_error("Cannot schedule cable work arrivals");
            } else if (cable_row >= 0 && link.from == c.cable_worker && to == rack.library &&
                       link.output == "completed" && link.input == "law_0_completed" &&
                       returned.insert(link.from).second) {
                edge(R,from,pin(cable_row,1),to,order_pin(cable_reply),tensor_fifo(link.slots));
            } else if (from == rack.library) {
                const auto target = worker_target.at(link.to);
                if (link.output != label(target) + "_work" || link.input != "work" || !dispatched.insert(link.to).second)
                    throw std::runtime_error("Invalid library-to-worker optical port");
                const auto at = std::find(active.begin(), active.end(), target) - active.begin();
                edge(R, from, pin(rack.library_row, 2 + int(at)), to, 0, tensor_fifo(link.slots));
            } else if (to == rack.library && worker_target.count(link.from)) {
                const auto worker = worker_target.find(link.from);
                if (link.output != "completed" || link.input != label(worker->second) + "_completed" ||
                    !returned.insert(link.from).second)
                    throw std::runtime_error("Invalid worker-to-library optical port");
                edge(R, from, output_contact.at(link.from), to,
                     c.order_ports + int(std::distance(worker_target.begin(), worker)), tensor_fifo(link.slots));
            } else if (to == rack.library && from == rack.phong && link.output == "gpu_work" && link.input == "order_0" &&
                       !phong_connected) {
                edge(R, from, pin(rack.phong_resolve - 2 + 2, 0), to, order_pin(0), tensor_fifo(link.slots));
                phong_connected = true;
            } else if (to == rack.library && from == rack.light && link.output == "ray_work" && link.input == "order_2" &&
                       !light_connected) {
                edge(R, from, pin(rack.light_in, 1), to, order_pin(2), tensor_fifo(link.slots));
                light_connected = true;
            } else {
                throw std::runtime_error("Unrecognized compute rack fiber " + link.from + " > " + link.to);
            }
            continue;
        }
        edge(R, from, output_contact.at(link.from), to, input_count.at(link.to) > 1 ? 1 : 0, tensor_fifo(link.slots));
    }
    if (!c.cable_worker.empty()) {
        if (cable_row < 0 || cable_reply < 0 || !dispatched.count(c.cable_worker) ||
            !returned.count(c.cable_worker) || rack.raster < 0)
            throw std::runtime_error("The fitted cable worker needs both fibers and a meter pose receiver");
        const auto sink = pin(rack.raster_row,raster_cable_meter_pin);
        edge(R,rack.table.at(c.cable_worker),pin(cable_row,2),rack.raster,sink,tensor_fifo(2));
        if (!nodus_headless_set_port_empty(R,rack.raster,sink,nodus::kPortEmptySkip))
            throw std::runtime_error("Cannot wire cable load LED poses");
    }
    if (c.phong_work) {
        const auto source = rack.table.at(c.phong_work->from), target = rack.table.at(c.phong_work->to);
        if (source != rack.phong || target != rack.library)
            throw std::runtime_error("The Phong job cable does not end at the tensor library");
        edge(R, source, pin(rack.phong_resolve, 0), target, 2, tensor_fifo(c.phong_work->slots));
    }

    // The library's open inputs, as the rack's own ports.
    if ((spring || ray) && rack.library >= 0) {
        const auto buffering = tensor_fifo(4);
        auto expose = [&](const std::string& name, int contact) {
            if (!nodus_headless_declare_input_port_ex(R, name.c_str(), rack.library, contact, &buffering))
                throw std::runtime_error("Cannot expose the rack's " + name + " input");
        };
        expose("work", c.order_ports ? 1 : 0);
        for (int i = 2; i < c.order_ports; ++i)
            if (!(light_connected && i == 2)) expose("order_" + std::to_string(i), i);
    }

    // The stock tensor mint lends the U64[8,12] containers of the volunteer cycle, sized by its own saved size.
    if (rack.library >= 0 && (spring || ray || rack.raster >= 0)) {
        Layout mint_rows;
        MintSettings mint{14, 2, {8, 12, 0, 0}, 4};
        mint_rows.inputs = 6;
        mint_rows.work.push_back(row_of("tensor_mint", mint));
        int mint_first = 0;
        const int mint_table = board(h, R, "Tensor mint", cls("TensorMint"), mint_rows, &mint_first);
        const auto join = [&](int a, int ac, int b, int bc) { edge(R, a, ac, b, bc, tensor_fifo(4)); };
        join(mint_table, pin(mint_first, 2), rack.library, pin(rack.library_row, 0));        // blank0 > blank
        join(rack.library, pin(rack.library_row, 1), mint_table, pin(mint_first, 0));        // spent > returned
        note("Tensor mint: the old boot pushed its six size numbers on the rack's ports; here the mint row's saved size "
             "(U64[8,12], depth 4) is that size");
        rack.table["Tensor mint"] = mint_table;
    }
    // The library and its workers run Free. What makes each ready is its ports' empty settings (port_empty.h), the
    // reading port's end of each cable. Orders and completions wake the library. The mint keeps its blank FIFO
    // full whether there is work or not. Require that supply for dispatch, but never wake on supply alone.
    // A worker runs for its work (any), or for a rack camera that holds its shutter (build_offices.cpp, any too);
    // the rest of its ports are independent (skip).
    if (rack.library >= 0 && c.order_ports) {
        std::set<int> workers;
        for (const auto& [name, target] : worker_target) workers.insert(rack.table.at(name));
        const int edges = nodus_headless_get_edge_count(R);
        for (int i = 0; i < edges; ++i) {
            GP_CanvasEdgeDesc e{};
            std::int32_t type_id = 0;
            if (!nodus_headless_get_edge(R, i, &e, &type_id)) continue;
            // A worker needs its work (its Input row, contact 0); the rows it holds read their own ports, each
            // independent of the others (the raster's views, frame orders, sky).
            const int setting = e.b_module == rack.library
                                    ? (e.b_contact_idx == pin(rack.library_row, 0) ? nodus::kPortEmptyWait : nodus::kPortEmptyAny)
                                : workers.count(e.b_module) ? (e.b_contact_idx == 0 ? nodus::kPortEmptyAny : nodus::kPortEmptySkip)
                                                            : -1;
            if (setting >= 0 && !nodus_headless_set_port_empty(R, e.b_module, e.b_contact_idx, setting))
                throw std::runtime_error("Cannot set the empty setting of a cable into the tensor library or a worker");
        }
        // The library's Input rows also take the rack's own input ports (work, order_k) from outside this canvas: no
        // cable in here ends at them, and they are as independent as its orders.
        for (int contact = 0; contact < rack.lib_inputs; ++contact)
            if (!nodus_headless_set_port_empty(R, rack.library, contact, nodus::kPortEmptyAny))
                throw std::runtime_error("Cannot set the empty setting of a tensor library input");
        for (const int t : workers)
            if (!nodus_headless_set_module_exec_mode(R, t, 3)) throw std::runtime_error("Cannot run a GPU worker Free");
        if (!nodus_headless_set_module_exec_mode(R, rack.library, 3))
            throw std::runtime_error("Cannot run the tensor library Free");
    }
    return rack;
}

// ---- chips, files and machines every part below lays ------------------------------------------------------------------
std::filesystem::path house_rows() {
    return std::filesystem::path(NODUS_REPO_ROOT) / "module_library" / "source" / "tools" / "house";
}
std::string owner_of(const std::string& identity) {
    const auto at = identity.rfind('/');
    return at == std::string::npos ? identity : identity.substr(0, at);
}

// A Python chip from its NODUSPYROW descriptor (nodus_headless_deploy_python_row, target "best"): its tool id, which a
// table binds like any row. A deployed chip is a loaded tool already, so the table's laying never builds it from the
// catalogue.
std::string deploy_chip(HouseBuild& h, const std::filesystem::path& descriptor, const std::filesystem::path& library,
                        const std::string& what, bool native_required = false) {
    static std::map<std::pair<std::string, bool>, std::string> deployed;
    auto& id = deployed[{descriptor.string(), native_required}];
    if (!id.empty()) return id;
    GP_PythonRowDeploymentReport report{};
    char tool[1024]{};
    if (!nodus_headless_deploy_python_row(descriptor.string().c_str(), "best", nullptr, nullptr, nullptr, nullptr,
                                          NODUS_REPO_ROOT, library.string().c_str(), &report, tool, sizeof(tool), nullptr, 0,
                                          nullptr, 0))
        throw std::runtime_error("Cannot deploy the Python chip of " + what + " from " + descriptor.string());
    if (native_required && !report.built_ahead)
        throw std::runtime_error(what + " needs a qualified native row build for " + descriptor.string());
    id = tool;
    h.tool_ids[id] = id;
    return id;
}

// ---- the video matrix and its feeds ---------------------------------------------------------------------------------
// The matrix's canvas ports are the names the house's cables name (window_video, slime_video, ...).
constexpr const char* video_inputs[]{"player_video", "studio_video", "map_video", "slime_video"};
constexpr const char* video_outputs[]{"window_video", "projector_video", "tv_video"};
constexpr const char* video_controls[]{"shell_selector", "projector_selector", "tv_selector"};
// A frame on a video wire is pixels: one 8-byte token, the handle of a U8 [h,w,4] RGBA tensor. Its fifos drop nothing
// (a "latest" fifo would drop a handle unfreed), so every video edge is a plain tensor fifo.

struct Matrix {
    NodusHeadlessGraph* canvas = nullptr;
    int holder = -1, row = -1, table = -1, chip = -1, sources = 0, sinks = 0;
    int input(int feed) const { return feed; }
    int output(int sink) const { return sources + sink; }
};

// A feed buffer: a machine that holds one lossless double buffer, frame_in to frame_out across its boundary.
void lay_feed(NodusHeadlessGraph* canvas, int slots) {
    const int in = declare(canvas, "frame_in", true), out = declare(canvas, "frame_out", false);
    edge(canvas, root_of(canvas), in, root_of(canvas), out, tensor_fifo(std::max(2, slots)));
}

// A video matrix machine: its switch table, its feed buffers (machines of its own), and its ports in the old order:
// a feed in per source, a frame out per sink, a selector in per sink, then the TV's seat, the cable orders and the status.
Matrix lay_matrix(HouseBuild& h, NodusHeadlessGraph* parent, const std::string& name, bool relay, int sinks,
                  const std::vector<std::string>& feeds, int slots) {
    Matrix m;
    m.sources = static_cast<int>(feeds.size());
    m.sinks = sinks;
    m.canvas = h.machine(parent, name, &m.holder, &m.row);
    studio::machines::VideoSwitchConfig config;
    config.sources = m.sources;
    config.sinks = sinks;
    config.dt_relay = relay;
    config.tv_wireless=!relay && sinks>2 && h.has("map_av_dish") && h.has("map_antenna_driver");
    for (int sink = 1; sink < sinks; ++sink) config.selection[sink] = m.sources;   // the projector and the TV start off
    Layout spec;
    spec.work.push_back(row_of("video_switch", config));
    int first = 0;
    // The switch board is its own matrix's: "<matrix>/Video matrix board" (the house has more than one matrix).
    const auto matrix_board = name + "/Video matrix board";
    const auto poses = board_photos(h, matrix_board, [sinks](const std::string& field) {
        return field=="shell_source" || (sinks>1 && field=="projector_source") || (sinks>2 && field=="tv_source");
    });
    if (!poses.states.empty()) spec.work.push_back(row_of("board_controls", poses));
    m.table = board(h, m.canvas, matrix_board, cls("VideoMatrix",
        "field shell_source int64 1\nfield projector_source int64 1\nfield tv_source int64 1\n"), spec, &first);
    m.chip = first;
    const auto frame = tensor_fifo(std::max(2, slots));
    for (int f = 0; f < m.sources; ++f) {
        int feed_table = -1, feed_row = -1;
        auto* feed = h.machine(m.canvas, feeds[static_cast<std::size_t>(f)], &feed_table, &feed_row);
        lay_feed(feed, slots);
        port_in(m.canvas, video_inputs[f], feed_table, pin(feed_row, 0), frame);
        edge(m.canvas, feed_table, pin(feed_row, 1), m.table, pin(m.chip, f), frame);
    }
    for (int sink = 0; sink < sinks; ++sink) port_out(m.canvas, m.table, pin(m.chip, m.sources + sink), video_outputs[sink], frame);
    for (int sink = 0; sink < sinks; ++sink)
        port_in(m.canvas, video_controls[sink], m.table, pin(m.chip, m.sources + sinks + sink), bytes_fifo(sizeof(std::int64_t), 4));
    const int controls = m.sources + 2 * sinks;
    port_in(m.canvas, "tv_dvi_seated", m.table, pin(m.chip, controls), bytes_fifo(1, 4));
    port_in(m.canvas, "video_cables", m.table, pin(m.chip, controls + 1),
            bytes_fifo(sizeof(studio::machines::VideoCableOrder), 8));
    port_out(m.canvas, m.table, pin(m.chip, controls + 2), "video_status", bytes_fifo(sizeof(studio::machines::VideoSwitchStatus), 1, true));
    return m;
}

// A receiver machine (the Lab TV, the Lab VCR): its boundary takes the DVI frame in. A receiver with a screen holds the
// newest frame on a "pixel_hold" row and passes it out on its "screen" port: the Lab TV's, which the raster draws.
struct Receiver { int holder = -1, row = -1; };
bool lay_recorder_mains(HouseBuild& h, NodusHeadlessGraph* recorder, const std::string& name) {
    const auto circuit = rocker_circuit(h, name + " mains");
    if (!circuit) return false;
    // The switch must still see presses when the DVI or capture queues stop moving.
    Layout mains;
    mains.rocker = circuit->closed;
    board(h, recorder, name + " mains", cls("VcrMains"), mains);
    return true;
}

Receiver lay_receiver(HouseBuild& h, NodusHeadlessGraph* parent, const std::string& name, bool screen = false) {
    Receiver r;
    auto* canvas = h.machine(parent, name, &r.holder, &r.row);
    if (!screen) {
        lay_recorder_mains(h, canvas, name);
        declare(canvas, "dvi_in", true);
        return r;
    }
    Layout spec;
    // The panel is dark without power, so its row runs above the break: it shows black when the supply goes.
    spec.dark.push_back({"pixel_hold", {}});
    if (const auto circuit = rocker_circuit(h, name + " screen input")) spec.rocker = circuit->closed;
    int first = 0;
    const int table = board(h, canvas, name + " screen input", cls("ScreenInput"), spec, &first);
    port_in(canvas, "dvi_in", table, pin(first, 0), tensor_fifo(2));
    port_out(canvas, table, pin(first, 1), "screen", tensor_fifo(2));
    return r;
}

// The file write row's saved state (module_library/source/tools/file_write.cpp): magic "NFW1", version 1, the folder.
house_build::Bytes file_write_state(const std::filesystem::path& folder) {
    const auto u = folder.generic_u8string();
    const std::string f(u.begin(), u.end());
    MemoryOutputArchive out;
    const std::uint32_t head[3]{0x3157464Eu, 1u, std::uint32_t(f.size())};
    if (!out.write(head, sizeof(head)) || !out.write(f.data(), f.size())) throw std::runtime_error("file write settings did not write");
    return out.bytes;
}

// The Phong renderer's still spool board (map_compute_still_spool: the machine and its programmed row chips in stack order,
// engine_toy house_compute.STILL_SPOOL_CHIPS): a board of the machine with its power board, BIOS and timing card. Its RJ45
// serves PUT /stills/spool and GET /stills/result (requester 0, HAL, is cabled with HAL); its data cables to the matrix's
// switch take the ordered feed's frame; Nodus's file write row saves each still into the house's stills folder.
constexpr int still_requesters = 1;
void lay_still_spool(HouseBuild& h, NodusHeadlessGraph* parent, const std::string& switch_place) {
    using namespace studio::machines;
    for (auto& line : h.lines_of("map_compute_still_spool")) {
        const auto machine = q(line);
        const StillSpoolSettings settings{still_requesters};
        std::error_code error;
        std::filesystem::create_directories(h.home / "stills", error);
        Layout spec;
        for (std::string chip; line >> std::quoted(chip);) {
            if (chip == "still_spool" || chip == "still_result") spec.work.push_back(row_of(chip, settings));
            else if (chip == "tensor_clone") spec.work.push_back(row_of(chip, TensorCloneSettings{1}));
            else if (chip == "file_write") spec.work.push_back({chip, file_write_state(h.home / "stills")});
            else if (chip == "frame_bmp") spec.work.push_back({chip, {}});
            else throw std::runtime_error(machine + ": the still spool board has an unknown chip " + chip);
        }
        if (spec.work.size() != 5) throw std::runtime_error(machine + ": the still spool board needs its five chips");
        const auto timing = timing_product(h);
        const auto class_text = timing.empty() ? cls("PhongStillSpool") : timed_class(h, timing, cls("PhongStillSpool"));
        int first = 0;
        const int t = board(h, parent, machine + "/still_spool", class_text, spec, &first);
        if (!timing.empty()) lay_timing_card(h, parent, t, timing);
        edge(parent, t, pin(first, still_requesters + 2), t, pin(first + 4, 0), bytes_fifo(sizeof(StillPending), 8));
        const auto place = "@" + h.identity(parent, t);
        h.cable(place + ".*:mixer_order > @" + switch_place + ".*:still_order", "bytes 8 slots 4");
        h.cable("@" + switch_place + ".*:still > " + place + ".*:mixer_still", "bytes 8 slots 2 type abstract-tensor dtype 16");
    }
}

void lay_video(HouseBuild& h, const Rack* rack) {
    NodusHeadlessGraph* parent = rack && rack->canvas ? rack->canvas : h.house;
    std::string console, slime_buffer;
    for (auto& s : h.lines_of("map_video_console_buffer")) console = q(s);
    for (auto& s : h.lines_of("map_video_slime_buffer")) slime_buffer = q(s);
    const bool tv = h.has("map_video_lab_tv");
    for (auto& s : h.lines_of("map_video_matrix")) {
        const auto board_name = q(s), feed0 = q(s), feed1 = q(s);
        int slots = 2;
        s >> slots;
        std::vector<std::string> feeds{feed0, feed1};
        if (!console.empty()) feeds.push_back(console);
        if (!slime_buffer.empty()) {
            if (console.empty()) throw std::runtime_error("Missing intermediate video matrix input");
            feeds.push_back(slime_buffer);
        }
        const auto matrix = lay_matrix(h, parent, board_name, false, tv ? 3 : 2, feeds, slots);
        if (rack && rack->phong >= 0) {
            const int controls = matrix.sources + 2 * matrix.sinks;
            if (rack->raster>=0) {
                using namespace studio::machines;
                const auto counts=bytes_fifo(sizeof(CameraFrames),1,true);
                edge(parent,rack->raster,pin(rack->raster_row,raster_sent_pin),rack->phong,
                     pin(rack->phong_resolve,phong_sent_pin),counts);
                h.cable("@"+board_name+"/Video matrix board.video_switch:camera ready > @"+
                        rack->phong_name+".phong_resolve:camera ready",
                        "bytes "+std::to_string(sizeof(CameraFrames))+" slots 1 keep 1");
                if (!nodus_headless_set_port_empty(matrix.canvas,matrix.table,pin(matrix.chip,matrix.sources),nodus::kPortEmptyWait))
                    throw std::runtime_error("Cannot require space on the window output");
            }
            port_out(matrix.canvas, matrix.table, pin(matrix.chip, controls + 6), "phong_routing", tensor_fifo(2));
            edge(parent, matrix.holder, pin(matrix.row, controls + 3), rack->phong,
                 pin(rack->phong_resolve, studio::machines::phong_state_pin + studio::machines::phong_state_routing),
                 tensor_fifo(2));
        }
        // The Lab TV and the Lab VCR, and what reaches them: the matrix's TV output, the Phong board's DVI jacks.
        for (auto& t : h.lines_of("map_video_lab_tv")) {
            const auto name=q(t);
            const auto receiver = lay_receiver(h, parent, name, true);
            // The radio transmitter is laid by the offices stage; its two
            // cables are connected there after both endpoint tables exist.
            if(!h.has("map_av_dish") || !h.has("map_antenna_driver"))
                edge(parent, matrix.holder, pin(matrix.row, matrix.output(2)), receiver.holder, pin(receiver.row, 0),
                        tensor_fifo(2));
            // The Lab TV's picture (its screen input's out) is the raster's port 17.
            if (rack && rack->raster >= 0) {
                edge(parent, receiver.holder, pin(receiver.row, 1), rack->raster, pin(rack->raster_row, 17), tensor_fifo(2));
                if (!nodus_headless_set_port_empty(parent,rack->raster,pin(rack->raster_row,17),nodus::kPortEmptySkip))
                    throw std::runtime_error("Cannot set the Lab TV feedback port on the GPU worker");
            }
        }
        bool player_recording_path=false;
        for (auto& t : h.lines_of("map_video_lab_vcr")) {
            const auto name=q(t);
            if (!rack || rack->raster<0) { lay_receiver(h,parent,name); continue; }
            if (player_recording_path) throw std::runtime_error("The player DVI has two VCRs");
            int holder=-1, row=-1;
            auto* recorder=h.machine(parent,name,&holder,&row);
            const bool switched_supply = lay_recorder_mains(h, recorder, name);
            Layout tap_layout;
            tap_layout.switched_supply = switched_supply;
            const bool archive_geometry=h.has("map_data_dish");
            tap_layout.work.push_back(row_of("vcr_tap",studio::machines::VcrTapSettings{std::uint8_t(archive_geometry?3:2)}));
            int tap_pin=-1;
            const auto tap=board(h,recorder,name+"/DVI",cls("VcrDvi"),tap_layout,&tap_pin);
            Layout capture_layout;
            capture_layout.switched_supply = switched_supply;
            auto ffmpeg=std::filesystem::u8path(nodus::exec::process_environment("NODUS_VCR_FFMPEG"));
            if (ffmpeg.empty()) {
#ifdef _WIN32
                ffmpeg=std::filesystem::u8path(nodus::exec::process_environment("SystemRoot"))/"System32"/"ffmpeg.exe";
#else
                ffmpeg="/usr/bin/ffmpeg";
#endif
            }
            if (!std::filesystem::is_regular_file(ffmpeg))
                throw std::runtime_error("The VCR needs a declared FFmpeg executable (NODUS_VCR_FFMPEG)");
            capture_layout.work.push_back(row_of("vcr_capture",studio::machines::VcrSettings{
                (h.home/"vcr").generic_string(),ffmpeg.generic_string(),std::uint8_t(archive_geometry?2:1),bool(rack->archive)}));
            int capture_pin=-1;
            const auto photos=board_photos(h,name+"/Capture",[](const std::string& field){return field=="codec";});
            if (!photos.states.empty()) capture_layout.work.push_back(row_of("board_controls",photos));
            const auto capture=board(h,recorder,name+"/Capture",cls("VcrCapture","field codec int64 1\n"),capture_layout,&capture_pin);
            if(rack->archive) {
                Layout candidates;
                candidates.switched_supply = switched_supply;
                ArchiveRefinementCandidateSettings settings{rack->archive->workspace.archive,1,0,2048,1024,true};
                candidates.work.push_back(row_of("archive_refinement_candidates",settings));
                int candidate_row=-1;
                const auto candidate_name=name+"/Refinement";
                const auto candidate=board(h,recorder,candidate_name,cls("ArchiveRefinement"),candidates,&candidate_row);
                if(!nodus_headless_set_module_exec_mode(recorder,candidate,0) ||
                   !nodus_headless_set_module_empty_input(recorder,candidate,1) ||
                   !nodus_headless_set_port_empty(recorder,candidate,pin(candidate_row,0),nodus::kPortEmptySkip))
                    throw std::runtime_error("Cannot schedule idle archive candidates");
                constexpr const char* lanes[]{"user-near refinement","backbone refinement","slice refinement"};
                for(const auto* lane:lanes)
                    h.cable("@"+candidate_name+".archive_refinement_candidates:"+lane+" > @"+rack->phong_name+
                            ".phong_resolve:"+lane,"bytes "+std::to_string(sizeof(ArchiveRefinementRequest))+" slots 2 keep 0 empty skip");
                h.cable("@"+rack->archive_dispatch+".archive_gl_replay_dispatch:archive panorama variant > @"+name+
                        "/Capture.vcr_capture:retained panorama variant","bytes "+std::to_string(sizeof(PanoramaVariantFrame))+" slots 1 keep 0 empty skip");
                h.cable("@"+name+"/Capture.vcr_capture:variant receipt > @"+rack->archive_workspace+
                        ".archive_workspace:variant receipt","bytes "+std::to_string(sizeof(PanoramaVariantReceipt))+" slots 1 keep 0 empty skip");
            }
            Layout session_layout;
            session_layout.switched_supply = switched_supply;
            session_layout.work.push_back(row_of("remote_session",studio::machines::VcrSettings{(h.home/"vcr").generic_string()}));
            int session_pin=-1;
            const auto session=board(h,recorder,name+"/Remote decision",cls("RemoteDecision"),session_layout,&session_pin);
            // The map's places, pictured whenever no journey is on: the list beside the takes says which, and without
            // one the row has nothing to ask for.
            Layout places_layout;
            places_layout.switched_supply = switched_supply;
            PanoramaPlacesSettings place_settings{
                (h.home/"vcr"/"places"/"places.txt").generic_string(),(h.home/"vcr").generic_string()};
            if(auto heavens=h.lines_of("map_heavens");!heavens.empty()) {
                std::string law;
                VaneSettings vane;
                heavens.front()>>std::quoted(law)>>vane.heading_deg>>vane.latitude_deg>>vane.longitude_deg;
                if(!heavens.front() || !std::isfinite(vane.longitude_deg) || std::abs(vane.longitude_deg)>180.)
                    throw std::runtime_error("Invalid longitude for the panorama clock");
                place_settings.timed=true;
                place_settings.longitude_minutes=int(std::lround(vane.longitude_deg*4.));
            }
            places_layout.work.push_back(row_of("panorama_places",place_settings));
            int places_pin=-1;
            const auto places=board(h,recorder,name+"/Places",cls("PanoramaPlaces"),places_layout,&places_pin);
            edge(recorder,places,pin(places_pin,0),session,pin(session_pin,19),bytes_fifo(sizeof(PanoramaRequest),1));
            edge(recorder,session,pin(session_pin,20),places,pin(places_pin,1),bytes_fifo(sizeof(PanoramaReceipt),1));
            if(place_settings.timed) {
                h.cable("@"+rack->phong_name+".phong_resolve:panorama deferred > @"+name+"/Remote decision.remote_session:panorama deferred",
                        "bytes "+std::to_string(sizeof(PanoramaReceipt))+" slots 1 empty skip");
            }
            if(!nodus_headless_set_module_exec_mode(recorder,places,0) ||
               !nodus_headless_set_module_empty_input(recorder,places,1) ||
               !nodus_headless_set_port_empty(recorder,places,pin(places_pin,1),nodus::kPortEmptySkip) ||
               !nodus_headless_set_port_empty(recorder,session,pin(session_pin,19),nodus::kPortEmptySkip))
                throw std::runtime_error("Cannot schedule the map's places");
            Layout clock_layout;
            clock_layout.switched_supply = switched_supply;
            clock_layout.work.push_back({"timing_system_clock",{}});
            int clock_pin=-1;
            const auto clock=board(h,recorder,name+"/Decision clock",cls("DecisionClock"),clock_layout,&clock_pin);
            const auto dvi_in=port_in(recorder,"dvi_in",tap,pin(tap_pin,0),tensor_fifo(2));

            if(!h.has("map_data_dish")) {
                port_in(recorder,"remote_decision",session,pin(session_pin,0),bytes_fifo(sizeof(studio::navigation::JourneyRequest),4));
                port_out(recorder,session,pin(session_pin,5),"remote_result",bytes_fifo(sizeof(studio::machines::RemoteDecisionResult),4));
            }
            edge(recorder,tap,pin(tap_pin,3),capture,pin(capture_pin,0),bytes_fifo(archive_geometry?sizeof(VcrGeometryOrder):sizeof(VcrExposureOrder),4));
            edge(recorder,session,pin(session_pin,3),tap,pin(tap_pin,1),bytes_fifo(sizeof(studio::machines::VcrOrder),4));
            edge(recorder,capture,pin(capture_pin,1),session,pin(session_pin,1),bytes_fifo(sizeof(studio::machines::VcrReceipt),4));
            edge(recorder,capture,pin(capture_pin,3),session,pin(session_pin,9),bytes_fifo(sizeof(PanoramaReceipt),1));
            const auto panorama_request=bytes_fifo(sizeof(PanoramaRequest),1);
            const auto panorama_image=bytes_fifo(archive_geometry?sizeof(PanoramaGeometryFrame):sizeof(PanoramaExposureFrame),1);
            const auto panorama_request_port=port_out(recorder,session,pin(session_pin,8),"panorama_request",panorama_request);
            const auto panorama_image_port=port_in(recorder,"panorama_image",capture,pin(capture_pin,2),panorama_image);
            edge(parent,holder,pin(row,panorama_request_port),rack->phong,pin(rack->phong_resolve,phong_panorama_pin),panorama_request);
            edge(parent,rack->raster,pin(rack->raster_row,studio::navigation::raster_signs+1),holder,pin(row,panorama_image_port),panorama_image);
            const auto recorded_pose=bytes_fifo(archive_geometry?sizeof(RecordedGeometryExposure):sizeof(RecordedExposure),2);
            const auto pose_port=port_in(recorder,"recorded_camera_pose",tap,pin(tap_pin,4),recorded_pose);
            edge(parent,rack->raster,pin(rack->raster_row,raster_recorded_pose_pin),holder,pin(row,pose_port),recorded_pose);
            if(!h.has("map_data_dish"))port_out(recorder,session,pin(session_pin,10),"recording_progress",bytes_fifo(sizeof(VcrReceipt),1,true));
            if(!h.has("map_data_dish"))port_in(recorder,"backbone_decision",session,pin(session_pin,11),bytes_fifo(sizeof(studio::navigation::JourneyRequest),4));
            edge(recorder,clock,pin(clock_pin,0),session,pin(session_pin,6),bytes_fifo(sizeof(double),1, true));
            for (const auto contact:{pin(tap_pin,0),pin(tap_pin,1),pin(tap_pin,4)})
                if (!nodus_headless_set_port_empty(recorder,tap,contact,nodus::kPortEmptyAny))
                    throw std::runtime_error("Cannot set VCR DVI readiness");
            for (int pin_index:{1,2,6,9,12,15})
                if (!nodus_headless_set_port_empty(recorder,session,pin(session_pin,pin_index),nodus::kPortEmptyAny))
                    throw std::runtime_error("Cannot set remote decision readiness");
            if (!nodus_headless_set_port_empty(recorder,session,pin(session_pin,0),nodus::kPortEmptySkip) ||
                !nodus_headless_set_port_empty(recorder,session,pin(session_pin,11),nodus::kPortEmptySkip))
                throw std::runtime_error("Cannot defer waiting remote decisions");
            if (!nodus_headless_set_module_exec_mode(recorder,tap,3) ||
                !nodus_headless_set_module_exec_mode(recorder,capture,3) ||
                !nodus_headless_set_module_exec_mode(recorder,session,3))
                throw std::runtime_error("Cannot schedule VCR Free");
            edge(parent,rack->raster,pin(rack->raster_row,raster_bake_video_pin),holder,pin(row,dvi_in),tensor_fifo(2));
            player_recording_path=true;
        }
        // The Phong raster row's camera, studio and map feeds to the matrix's first three sources. The slime feed (3) keeps
        // its DVI row (below): the raster row's slime frames reach it through the Phong board.
        if (rack && rack->raster >= 0)
            for (int feed = 0; feed < 3 && feed < matrix.sources; ++feed)
                edge(parent, rack->raster, pin(rack->raster_row, feed), matrix.holder, pin(matrix.row, matrix.input(feed)),
                     tensor_fifo(2));
        // The ceiling projector's picture (the matrix's projector output) is the raster's port 16.
        if (rack && rack->raster >= 0 && matrix.sinks > 1) {
            edge(parent, matrix.holder, pin(matrix.row, matrix.output(1)), rack->raster, pin(rack->raster_row, 16), tensor_fifo(2));
            // A display feedback signal cannot be a prerequisite of the first frame that supplies it.
            if (!nodus_headless_set_port_empty(parent,rack->raster,pin(rack->raster_row,16),nodus::kPortEmptySkip))
                throw std::runtime_error("Cannot set the projector feedback port on the GPU worker");
        }
        // The Phong renderer's still spool board, its data cables to this switch.
        lay_still_spool(h, parent, h.identity(matrix.canvas, matrix.table));
        // The slime's DVI from the Phong board's DVI row to the matrix's slime feed.
        if (rack && rack->phong_dvi >= 0 && matrix.sources == 4)
            edge(parent, rack->phong, pin(rack->phong_dvi, 1), matrix.holder, pin(matrix.row, matrix.input(3)),
                 tensor_fifo(2));
    }
    if (!h.has("map_video_matrix"))
        for (const char* key : {"map_video_lab_tv", "map_video_lab_vcr"})
            for (auto& s : h.lines_of(key)) lay_receiver(h, parent, q(s));
}

// ---- Slime Core, Slime Geometry, DT System and the DT rack's mixer ------------------------------------------------------------
struct SlimeDeclaration {
    std::string core, geometry, library, entry, batch_library, batch_entry, law_table, law_program;
    std::vector<std::string> order, batch_order;
    std::string dt_identity, dt_table, dt_program, rack, mixer, buffers[2];
    int local_clock = 0;
    struct Fiber { std::string plug; int slots = 0, delay = 0; bool declared = false; };
    std::array<Fiber, 4> fibers{};
    std::array<studio::machines::SlimeDial, studio::machines::slime_dials.size()> dials{};
};

SlimeDeclaration read_slime(HouseBuild& h) {
    SlimeDeclaration d;
    for (auto& s : h.lines_of("map_slime_core")) {
        d.core = q(s);
        d.geometry = q(s);
        d.library = q(s);
        d.entry = q(s);
        for (std::string pin_name; s >> pin_name;) d.order.push_back(pin_name);
        if (d.order.size() != studio::machines::slime_original_ports && d.order.size() != studio::machines::slime_ports.size())
            throw std::runtime_error("Invalid Slime LLVM socket pin count");
    }
    for (auto& s : h.lines_of("map_slime_particles")) {
        unsigned count = 0;
        d.batch_library = q(s);
        d.batch_entry = q(s);
        s >> count;
        for (std::string pin_name; s >> pin_name;) d.batch_order.push_back(pin_name);
        if (count != SLIME_PARTICLE_COUNT || d.batch_order.size() != studio::machines::slime_ports.size())
            throw std::runtime_error("Invalid Slime particle card ABI");
    }
    for (auto& s : h.lines_of("map_slime_dt_board")) {
        d.law_table = q(s);
        d.law_program = q(s);
    }
    for (auto& s : h.lines_of("map_dt_system")) {
        d.dt_identity = q(s);
        d.dt_table = q(s);
        d.dt_program = q(s);
        s >> d.local_clock;
    }
    for (auto& s : h.lines_of("map_dt_video")) {
        d.rack = q(s);
        d.mixer = q(s);
        d.buffers[0] = q(s);
        d.buffers[1] = q(s);
        // The geometry's video to the rack's mixer: the DVI jacket this line names is the Slime's lane 1.
        auto& video = d.fibers[1];
        video.plug = q(s);
        video.slots = 2;
        video.declared = !video.plug.empty();
    }
    for (auto& s : h.lines_of("map_slime_fiber")) {
        std::size_t lane = 0;
        s >> lane;
        if (lane >= d.fibers.size()) throw std::runtime_error("Invalid Slime fiber lane");
        auto& f = d.fibers[lane];
        f.plug = q(s);
        s >> f.slots >> f.delay;
        f.declared = true;
    }
    for (auto& s : h.lines_of("map_slime_dial")) {
        const auto name = q(s);
        const auto at = std::ranges::find(studio::machines::slime_dials, name);
        if (at == studio::machines::slime_dials.end()) throw std::runtime_error("Unknown Slime Core dial " + name);
        auto& dial = d.dials[static_cast<std::size_t>(at - studio::machines::slime_dials.begin())];
        s >> dial.value >> dial.low >> dial.high >> dial.step;
        if (!s || dial.installed || !(dial.low <= dial.value && dial.value <= dial.high && dial.high > dial.low && dial.step > 0.))
            throw std::runtime_error("Invalid Slime Core dial " + name);
        dial.installed = true;
    }
    return d;
}

// The width of a field of a class text ("field <name> <storage> <width>"); 0 when the class has no such field.
std::uint64_t class_field_width(const std::string& text, const std::string& name) {
    std::istringstream lines(text);
    for (std::string line; std::getline(lines, line);) {
        std::istringstream words(line);
        std::string tag, field, storage;
        std::uint64_t width = 0;
        if (words >> tag >> field >> storage >> width && tag == "field" && field == name) return width;
    }
    return 0;
}

// The scalar or particle law as a CPU law row: the law's buffers are its ports in the declared order, which the CPU law
// row passes as its inputs then its outputs, so the declared order must be the inputs first.
// `steps` > 1 serves that many lanes by serial steps, step k reading and writing element k of each column that is that
// wide (a narrower column, the scalar reset_vx, is one value every step writes): a scalar law's entry answers one lane.
Row ordered_law_row(const std::string& id, const std::string& dll, const std::string& entry,
                    const std::vector<std::string>& order, const std::map<std::string, std::string>& bind,
                    std::uint32_t steps = 1, const std::string& class_text = {}) {
    constexpr std::array outputs{"dvx_dt", "dfill_dt", "dvy_dt", "floor_y", "break_length", "drop_radius", "reset_x", "reset_y",
                                 "reset_vx", "reset_vy", "reset_fill", "drop_vx", "drop_vy"};
    gpu::CpuLawSettings law;
    law.id = id;
    law.dll = dll;
    law.entry = entry;
    law.batch = 1;   // the law walks its own lanes (the particle law) or answers one lane a step (the scalar law)
    law.steps = steps;
    law.program_id = 1;
    law.layout = {};
    law.layout.kind = gpu::CpuLawLayout::Kind::Law;
    bool seen_output = false;
    std::uint32_t buffer = 0;
    for (const auto& pin_name : order) {
        const bool out = std::ranges::find(outputs, pin_name) != outputs.end();
        if (!out && seen_output) throw std::runtime_error(id + ": the law's ports are not its inputs and then its outputs");
        seen_output = seen_output || out;
        const auto field = bind.find(pin_name);
        if (field == bind.end()) throw std::runtime_error(id + ": the law table binds no field for " + pin_name);
        (out ? law.layout.outputs : law.layout.inputs).push_back(buffer);
        if (steps > 1 && class_field_width(class_text, field->second) >= steps) law.layout.per_sample.push_back(buffer);
        ++buffer;
        law.columns.push_back(field->second);
    }
    if (!law.layout.valid()) throw std::runtime_error("The law layout of " + id + " is not valid");
    gpu::CpuFabricDispatchTool tool;
    if (!tool.configure(law)) throw std::runtime_error("The law row " + id + " refused its settings");
    return {"cpu_fabric_dispatch", house_build::saved(tool)};
}

std::string with_guards(std::string text, std::initializer_list<const char*> guards) {
    if (text.empty() || text.back() != '\n') text += '\n';
    for (const auto* g : guards) text += std::string("field ") + g + " int64 1\n";
    return text;
}

void lay_slime(HouseBuild& h, const Rack* rack) {
    const auto d = read_slime(h);
    if (d.core.empty()) {
        if (!d.dt_identity.empty() || !d.rack.empty()) throw std::runtime_error("A DT rack with no Slime Core");
        return;
    }
    if (d.rack.empty() || d.mixer.empty()) throw std::runtime_error("The DT rack and its video mixer are required");
    if (d.geometry.empty() || d.dt_identity.empty() || d.law_table.empty())
        throw std::runtime_error("Incomplete Slime Core / Geometry / DT System assembly");
    const std::size_t dial_count = !d.batch_library.empty() ? d.dials.size()
        : d.order.size() == studio::machines::slime_ports.size() ? studio::machines::slime_scene_dial
                                                                  : studio::machines::slime_original_dials;
    for (std::size_t i = 0; i < dial_count; ++i)
        if (!d.dials[i].installed) throw std::runtime_error("The Slime Core dial " + std::string(studio::machines::slime_dials[i]) + " is not declared");

    // The DT rack: a machine in its room (the room timing's), holding the three boards and the mixer.
    NodusHeadlessGraph* parent = h.house;
    for (auto& s : h.lines_of("map_room_timing")) {
        q(s);
        q(s);
        parent = canvas_at(h, h.house, q(s));
    }
    auto* R = canvas_at(h, parent, d.rack);

    // The law table and the dt table the compiler printed: their classes, and which field each law port is.
    nodus::machine::MachineTable law_design, dt_design;
    std::string error;
    if (!nodus::machine::read_machine_table(h.packaged(d.law_table).string(), law_design, &error))
        throw std::runtime_error("Cannot read the Slime law table " + d.law_table + ": " + error);
    if (!nodus::machine::read_machine_table(h.packaged(d.dt_table).string(), dt_design, &error))
        throw std::runtime_error("Cannot read the DT table " + d.dt_table + ": " + error);
    const auto law_stage = std::ranges::find(law_design.stages, std::string("slime-law"), &nodus::machine::LawStage::name);
    if (law_stage == law_design.stages.end()) throw std::runtime_error("Missing Slime law socket");

    // The chips: the integrator's RK4 stage (state, rk_x, rk_d, rk_acc, lanes, rk_stage, step_s -> state, rk_x, rk_acc,
    // rk_stage, rk_done, rk_law, law_run, batch_law_run, peak_speed) and the dt policy.
    const auto integrator = deploy_chip(h, house_rows() / "slime_integrator.pyrow", h.library, "the Slime Core");
    const auto policy = deploy_chip(h, house_rows() / "dt_policy.pyrow", h.library, "the DT System");

    // Slime Core: flow_loop | slime_core | flow_break done | flow_if chip_run | RK4 stage | flow_end |
    //   flow_if rk_law | feed | flow_end | flow_if law_run | scalar law | flow_end | [flow_if batch_law_run | particle law |
    //   flow_end] | flow_if rk_law | take | flow_end | flow_end(loop)
    // The law's columns are as wide as the class says (the strand and its drops, or the particle cloud); the integrator's
    // packed buffers are byte fields as wide as its state and controls (5 and 12 rows of the class's lanes).
    const auto state_bytes = class_field_width(law_design.class_text, "state");
    if (!state_bytes) throw std::runtime_error("The Slime law table has no state field");
    const auto lane_count = static_cast<std::uint32_t>(state_bytes / (5 * sizeof(double)));
    studio::machines::SlimeCoreSettings core_settings;
    core_settings.dials = d.dials;
    core_settings.order = d.order;
    core_settings.batch_order = d.batch_order;
    // The core reads the law's columns for its own ports; the law's derivative pins it does not read (dx_dt, dy_dt)
    // are carried by the RK4 take port below, not by the core.
    for (const auto& [pin, field] : law_stage->bind)
        if (std::ranges::find(studio::machines::slime_ports, pin) != studio::machines::slime_ports.end())
            core_settings.law_bind.emplace(pin, field);
    // The strand law answers one lane a step, so it is given a step for each lane of the strand scene (the strand and
    // its drops, which is the table's width when there is no particle card).
    const std::uint32_t scalar_lanes = static_cast<std::uint32_t>(studio::machines::SlimeGeometry::drops) + 1;
    // The law port: the stage point and the controls into the law's input columns, the law's derivative columns into
    // the stage's derivative buffer. A pin the seated law does not have is not linked (the original law has no event
    // pins); x and y move at the velocities where the law gives no dx_dt, dy_dt.
    const auto has_pin = [&](const char* pin) {
        return std::ranges::find(d.order, std::string(pin)) != d.order.end() && law_stage->bind.contains(pin);
    };
    const auto column = [&](const char* pin) { return law_stage->bind.at(pin); };
    studio::machines::SlimeLawPortSettings feed, take;
    take.take = true;
    constexpr std::array state_pins{"x", "y", "vx", "vy", "fill"};
    constexpr std::array control_pins{"size", "length", "pointer_x", "pointer_y", "held", "drop", "break_margin",
                                      "drop_scale", "drop_carry", "reset_scale", "reset_kick", "refill_after_break"};
    for (std::uint32_t i = 0; i < state_pins.size(); ++i)
        if (has_pin(state_pins[i])) feed.links.push_back({"rk_x", i, column(state_pins[i])});
    for (std::uint32_t i = 0; i < control_pins.size(); ++i)
        if (has_pin(control_pins[i])) feed.links.push_back({"controls", i, column(control_pins[i])});
    const auto derivative = [&](const char* own, const char* velocity) {
        return has_pin(own) ? column(own) : column(velocity);
    };
    for (const char* pin : {"vx", "vy", "dvx_dt", "dvy_dt", "dfill_dt"})
        if (!has_pin(pin)) throw std::runtime_error(std::string("The Slime law has no pin ") + pin);
    take.links.push_back({"rk_d", 0, derivative("dx_dt", "vx")});
    take.links.push_back({"rk_d", 1, derivative("dy_dt", "vy")});
    take.links.push_back({"rk_d", 2, column("dvx_dt")});
    take.links.push_back({"rk_d", 3, column("dvy_dt")});
    take.links.push_back({"rk_d", 4, column("dfill_dt")});
    Layout core_spec;
    core_spec.work.push_back(flow(h, "flow_loop"));
    core_spec.work.push_back(row_of("slime_core", core_settings));
    core_spec.work.push_back(flow(h, "flow_break", "slime_core_done", 1));
    core_spec.work.push_back(flow(h, "flow_if", "chip_run", 1));
    core_spec.work.push_back({integrator, {}});
    core_spec.work.push_back(flow(h, "flow_end"));
    core_spec.work.push_back(flow(h, "flow_if", "rk_law", 1));
    core_spec.work.push_back(row_of("slime_law_port", feed));
    core_spec.work.push_back(flow(h, "flow_end"));
    core_spec.work.push_back(flow(h, "flow_if", "law_run", 1));
    core_spec.work.push_back(ordered_law_row("nodus.law.slime.scalar", h.packaged(d.library).string(), d.entry, d.order,
                                             law_stage->bind, std::min(scalar_lanes, lane_count), law_design.class_text));
    core_spec.work.push_back(flow(h, "flow_end"));
    if (!d.batch_library.empty()) {
        core_spec.work.push_back(flow(h, "flow_if", "batch_law_run", 1));
        core_spec.work.push_back(ordered_law_row("nodus.law.slime.particles", h.packaged(d.batch_library).string(),
                                                 d.batch_entry, d.batch_order, law_stage->bind));
        core_spec.work.push_back(flow(h, "flow_end"));
    }
    core_spec.work.push_back(flow(h, "flow_if", "rk_law", 1));
    core_spec.work.push_back(row_of("slime_law_port", take));
    core_spec.work.push_back(flow(h, "flow_end"));
    core_spec.work.push_back(flow(h, "flow_end"));
    int core_first = 0;
    auto core_class = with_guards(with_power(law_design.class_text),
                                  {"chip_run", "law_run", "batch_law_run", "slime_core_done", "lanes", "rk_stage", "rk_done", "rk_law"});
    // The stage buffers: the point the law is asked at, the derivatives it answered, and the stage sums, each one state wide.
    for (const char* buffer : {"rk_x", "rk_d", "rk_acc"}) core_class += std::string("field ") + buffer + " uint8 " + std::to_string(state_bytes) + "\n";
    const int core = board(h, R, d.core, core_class, core_spec, &core_first);
    const int core_row = core_first + 1;

    // Slime Geometry: slime_geometry | slime_scene | slime_video (stateless: they read only their pins).
    Layout geometry_spec;
    geometry_spec.work.push_back({"slime_geometry", {}});
    geometry_spec.work.push_back({"slime_scene", {}});
    geometry_spec.work.push_back({"slime_video", {}});
    int geometry_first = 0;
    const int geometry = board(h, R, d.geometry, cls("SlimeGeometry"), geometry_spec, &geometry_first);
    const int geometry_row = geometry_first, scene_row = geometry_first + 1, video_row = geometry_first + 2;

    // DT System: flow_loop | dt_system | flow_break done | flow_if chip_run | policy | flow_end | flow_end(loop)
    using studio::machines::slime_limit_dial;
    using studio::machines::slime_window_dial;
    const auto nominal = [&](const char* field, std::size_t dial) {
        const auto found = dt_design.values.find(field);
        if (found == dt_design.values.end() || !std::isfinite(found->second) || found->second <= 0. ||
            std::abs(d.dials[dial].value - found->second) > 1.e-12)
            throw std::runtime_error(std::string("DT board and faceplate defaults differ: ") + field);
        return found->second;
    };
    studio::machines::DtSystemSettings dt_settings;
    dt_settings.window = nominal("window_s", slime_window_dial);
    dt_settings.limit = nominal("step_limit_s", slime_limit_dial);
    dt_settings.window_range = {d.dials[slime_window_dial].low, d.dials[slime_window_dial].high, d.dials[slime_window_dial].step};
    dt_settings.limit_range = {d.dials[slime_limit_dial].low, d.dials[slime_limit_dial].high, d.dials[slime_limit_dial].step};
    Layout dt_spec;
    dt_spec.work.push_back(flow(h, "flow_loop"));
    dt_spec.work.push_back(row_of("dt_system", dt_settings));
    dt_spec.work.push_back(flow(h, "flow_break", "dt_system_done", 1));
    dt_spec.work.push_back(flow(h, "flow_if", "chip_run", 1));
    dt_spec.work.push_back({policy, {}});
    dt_spec.work.push_back(flow(h, "flow_end"));
    dt_spec.work.push_back(flow(h, "flow_end"));
    int dt_first = 0;
    const int dt = board(h, R, d.dt_identity, with_guards(with_power(dt_design.class_text), {"chip_run", "dt_system_done"}), dt_spec, &dt_first);
    const int dt_row = dt_first + 1;

    // The DT rack's video mixer: two feeds in, one frame out (every frame leaves on the slime feed).
    const auto mixer = lay_matrix(h, R, d.mixer, true, 1, {d.buffers[0], d.buffers[1]}, 2);

    // The rack's ports and the wires between its boards.
    using namespace studio::machines;
    const auto fiber = [&](std::size_t lane, std::size_t bytes, bool latest) {
        const auto& f = d.fibers[lane];
        if (!f.declared || f.slots < 2) throw std::runtime_error("Missing placed Slime optical fiber");
        return bytes ? bytes_fifo(bytes, f.slots, latest) : tensor_fifo(f.slots, latest);
    };
    const auto lay_fiber = [&](std::size_t lane, int from, int from_contact, int to, int to_contact, std::size_t bytes, bool latest) {
        const int e = edge(R, from, from_contact, to, to_contact, fiber(lane, bytes, latest));
        if (d.fibers[lane].delay > 0 && !nodus_headless_set_edge_delay(R, e, d.fibers[lane].delay))
            throw std::runtime_error("Cannot delay the Slime fiber");
    };
    port_in(R, "slime_command", core, pin(core_row, 0), bytes_fifo(sizeof(SlimeCommand), 8));
    port_in(R, "slime_frame", geometry, pin(video_row, 0), tensor_fifo(8));
    port_out(R, geometry, pin(scene_row, 2), "slime_geometry", bytes_fifo(sizeof(SlimeGeometry), 1, true));
    port_out(R, core, pin(core_row, 5), "slime_status", bytes_fifo(sizeof(SlimeCoreStatus), 1, true));
    port_out(R, dt, pin(dt_row, 5), "dt_status", bytes_fifo(sizeof(DtStatus), 1, true));
    port_in(R, "slime_card", core, pin(core_row, 4), bytes_fifo(sizeof(SlimeCard), 4));
    port_in(R, "dt_command", dt, pin(dt_row, 0), bytes_fifo(sizeof(SlimeCommand), 8));
    lay_fiber(0, core, pin(core_row, 1), geometry, pin(geometry_row, 0), sizeof(SlimeState), true);
    edge(R, geometry, pin(geometry_row, 1), geometry, pin(scene_row, 0), bytes_fifo(sizeof(SlimeGeometry), 2, true));
    lay_fiber(1, geometry, pin(video_row, 1), mixer.holder, pin(mixer.row, mixer.input(0)), 0, false);   // 0 bytes: a tensor fiber
    lay_fiber(2, dt, pin(dt_row, 1), core, pin(core_row, 2), sizeof(LawStep), false);
    lay_fiber(3, core, pin(core_row, 3), dt, pin(dt_row, 2), sizeof(LawMetrics), false);
    note("Slime/DT: the integrator is slime_dt_chip.py stage, one RK4 stage a pass of the Slime Core's table loop, the law "
         "row between two stages and slime_law_port rows carrying the lanes into and out of the law's columns. The DT "
         "System's room turn and clock pins (3, 4) are the house clock's cables.");
    if (rack && rack->phong_dvi < 0) note("The slime's DVI row is not on the Phong board, so the matrix's slime feed has no source");
}

// ---- the view rack ---------------------------------------------------------------------------------------------------------
std::vector<double> read_doubles(const std::filesystem::path& file, std::size_t limit_bytes, bool* present = nullptr) {
    std::ifstream in(file, std::ios::binary | std::ios::ate);
    if (present) *present = bool(in);
    if (!in) return {};
    const auto bytes = static_cast<std::streamoff>(in.tellg());
    if (bytes < 0 || bytes % static_cast<std::streamoff>(sizeof(double)) || static_cast<std::size_t>(bytes) > limit_bytes)
        throw std::runtime_error("Invalid " + file.filename().string());
    std::vector<double> values(static_cast<std::size_t>(bytes) / sizeof(double));
    in.seekg(0);
    if (bytes && !in.read(reinterpret_cast<char*>(values.data()), bytes)) throw std::runtime_error("Cannot read " + file.filename().string());
    return values;
}

// What the view rack's boards were built with, read from the package: the Blueprint's geometry index, mesh layout, solid
// faces and groups, the camera's optics and its heads. Each becomes the row's settings.
struct ViewSetup {
    studio::machines::RackDeskSettings desk;
    studio::machines::CameraRackSetup camera;
    std::vector<std::string> head_boards;
    bool has_layout = false;
};

ViewSetup read_view_setup(HouseBuild& h, bool has_phong) {
    using namespace studio::machines;
    ViewSetup v;
    const auto folder = h.package;
    auto bounds = read_doubles(folder / "blueprint-geometry-bounds.f64", 1u << 27);
    if (bounds.empty() || bounds.size() % 5) throw std::runtime_error("Blueprint geometry index is missing or invalid");
    const auto instances = bounds.size() / 5;
    v.camera.instances = instances;
    if(h.pather_installed()) {
        // The geometry backup carries only the physical box and possible
        // authored face transforms. It is independent of the visible view.
        std::set<std::uint32_t> poses;
        for(auto& row:h.lines_of("box")) {
            int pose{},surface{};
            if(row>>pose>>surface && pose>0&&!surface)poses.insert(std::uint32_t(pose));
        }
        // A cell of the pond's ground is written as a floor and stands in the way as a box (build_walk's ground_soil).
        for(auto& row:h.lines_of("pond_terrain_cell"))
            if(int pose{};row>>pose && pose>0)poses.insert(std::uint32_t(pose));
        for(auto& row:h.lines_of("inventory_part")) {
            (void)q(row);(void)q(row);int pose{},tool{};
            if(row>>pose>>tool && pose>0&&!tool)poses.insert(std::uint32_t(pose));
        }
        v.camera.navigation_pose_ids.assign(poses.begin(),poses.end());
    }
    // The geometry groups: each one's identity and labels, which are on by default, and each instance's group.
    if (std::ifstream index(folder / "blueprint-geometry-groups.txt"); index) {
        std::ifstream settings(folder / "blueprint-geometry-excluded-labels.txt");
        std::vector<std::string> excluded;
        for (std::string label; settings >> std::quoted(label);) excluded.push_back(std::move(label));
        for (std::string line; std::getline(index, line);) {
            std::istringstream row(line);
            std::string identity;
            if (!(row >> std::quoted(identity))) throw std::runtime_error("Invalid Blueprint geometry group");
            std::vector<std::string> labels;
            for (std::string label; row >> std::quoted(label);) labels.push_back(std::move(label));
            v.camera.group_defaults.push_back(std::none_of(labels.begin(), labels.end(), [&](const auto& label) {
                return std::ranges::find(excluded, label) != excluded.end();
            }));
            v.camera.group_names.push_back(identity);
        }
        std::vector<double> members(instances);
        std::ifstream data(folder / "blueprint-geometry-group-members.f64", std::ios::binary);
        if (v.camera.group_defaults.empty() ||
            !data.read(reinterpret_cast<char*>(members.data()), std::streamsize(members.size() * sizeof(double))) || data.peek() != EOF)
            throw std::runtime_error("Invalid Blueprint geometry group membership");
        for (const double value : members) {
            if (!std::isfinite(value) || value < 0 || value >= double(v.camera.group_defaults.size()) || std::floor(value) != value)
                throw std::runtime_error("Geometry group membership addresses an unknown group");
            v.camera.group_members.push_back(static_cast<std::size_t>(value));
        }
    }
    // The mesh layout (instances x 18 values, then its tag) means the filter carries the sampled visibility chip.
    std::vector<double> layout;
    if (std::ifstream source(folder / "blueprint-geometry-layout.f64", std::ios::binary); source) {
        layout.resize(instances * 18);
        if (!source.read(reinterpret_cast<char*>(layout.data()), std::streamsize(layout.size() * sizeof(double))) || source.peek() != EOF)
            throw std::runtime_error("Blueprint mesh layout differs from the geometry index");
        // A mesh bound alone cannot establish opacity or solidity. Match the raster's placements
        // in file order. Only fixed and hinged opaque meshes may be tested for full solid faces.
        std::set<int> hinges, independent;
        for (auto& row : h.lines_of("hinge")) { int id{}; if (row >> id) hinges.insert(id); }
        // The inventory's pose set is also fed to the camera. Knobs and live cloth
        // have independent raster inputs, so their rest bounds cannot reject them.
        for (const char* key : {"monitor_knob_pose","light_panel_pose"})
            for (auto& row : h.lines_of(key)) { int id{}; if (row >> id) independent.insert(id); }
        std::set<std::size_t> cloth;
        std::size_t placed=0;
        for (const auto& [key,record] : h.ordered) {
            if (key=="instance") ++placed;
            else if (key=="curtain" && placed) cloth.insert(placed-1);
        }
        std::size_t i = 0;
        auto [it,end] = h.lines.equal_range("instance");
        for (; it != end && i < instances; ++it,++i) {
            std::istringstream row(it->second);
            int first{},count{},material{},pose{},opaque{};
            if (!(row >> first >> count >> material >> pose >> opaque) ||
                first!=layout[18*i] || count!=layout[18*i+1] || pose!=layout[18*i+4] || material!=layout[18*i+5])
                throw std::runtime_error("Blueprint layout differs from the raster placements");
            int flags = pose>0 && !independent.contains(pose) && !cloth.contains(i) ? rack_rigid_pose : 0;
            if (cloth.contains(i)) flags |= rack_live_mesh;
            if (opaque && count==36 && !layout[18*i+3] && !cloth.contains(i) && (!pose || hinges.contains(pose))) flags |= rack_solid_candidate;
            layout.push_back(double(flags));
        }
        if (i && i!=instances) throw std::runtime_error("Incomplete Blueprint placement list");
        // Keep the package's full registered light order. The live raster can
        // fold its surviving pieces back into the package's grouped lights.
        const auto registered=h.lines_of("emissive_light");
        if (i && !registered.empty() && !v.camera.group_members.empty()) {
            std::ifstream materials(folder/"pbr.f32",std::ios::binary);
            std::vector<bool> emitting;
            std::array<float,16> pbr{};
            while (materials.read(reinterpret_cast<char*>(pbr.data()),sizeof(pbr)))
                emitting.push_back(pbr[8]>0 || pbr[9]>0 || pbr[10]>0);
            if (emitting.empty() || materials.gcount()) throw std::runtime_error("Invalid PBR emission table");
            std::map<std::string,std::vector<std::size_t>> members;
            for (std::size_t j=0;j<instances;++j) {
                const auto material=std::size_t(layout[18*j+5]);
                if (material>=emitting.size()) throw std::runtime_error("Missing placement material");
                if (emitting[material]) members[v.camera.group_names[v.camera.group_members[j]]].push_back(j);
            }
            for (auto& row : h.lines_of("emissive_light")) {
                double x,y,z,r,g,b,power;
                std::string profile,group;
                if (!(row>>x>>y>>z>>r>>g>>b>>power)) throw std::runtime_error("Invalid registered mesh light");
                row>>std::quoted(profile)>>std::quoted(group);
                const auto& sources=members[group];
                layout.insert(layout.end(),{x,y,z,double(sources.size())});
                layout.insert(layout.end(),sources.begin(),sources.end());
            }
            layout.insert(layout.end(),{double(registered.size()),emissive_layout_packet});
        } else layout.push_back(i ? indexed_layout_packet : -2.);
        v.has_layout = true;
    }
    // The solid faces follow the index.
    {
        bool present = false;
        const auto solid = read_doubles(folder / "blueprint-geometry-occluders.f64", 1u << 24, &present);
        if (present) {
            if (solid.size() % 12) throw std::runtime_error("Invalid Blueprint solid faces");
            bounds.insert(bounds.end(), solid.begin(), solid.end());
        }
    }
    if (std::ifstream input(folder / "camera-optics.txt"); input) {
        std::string header;
        input >> header;
        if (header != "studio-camera-optics-v1") throw std::runtime_error("Invalid Studio camera optics package");
        std::size_t profiles = 1;
        for (int& extent : v.camera.optics_shape) {
            if (!(input >> extent) || extent < 2 || extent > 32) throw std::runtime_error("Invalid installed camera selector range");
            profiles *= std::size_t(extent);
        }
        v.camera.optics_profiles.resize(profiles);
        for (auto& row : v.camera.optics_profiles) {
            if (!(input >> row.focal_mm >> row.focus_m >> row.f_number >> row.gate_width >> row.gate_height >> row.image_distance >>
                           row.pupil_radius >> row.film_irradiance) ||
                row.focus_m <= 0 || row.gate_width <= 0 || row.gate_height <= 0 || row.image_distance <= 0 || row.pupil_radius <= 0 ||
                row.film_irradiance <= 0)
                throw std::runtime_error("Invalid installed Studio lens and back profile");
        }
    }
    if (std::ifstream input(folder / "camera-heads.txt"); input)
        for (std::string owner, board_name; input >> std::quoted(owner) >> std::quoted(board_name);) {
            std::array<double, 6> pose{};
            if (!(input >> pose[0] >> pose[1] >> pose[2] >> pose[3] >> pose[4] >> pose[5]) ||
                std::abs(pose[3] * pose[3] + pose[4] * pose[4] + pose[5] * pose[5] - 1.) > 1e-4)
                throw std::runtime_error("Invalid placed Studio camera head");
            v.camera.heads.push_back(pose);
            v.head_boards.push_back(board_name);
        }
    v.camera.sampled_visibility = v.has_layout;
    v.camera.has_phong = has_phong;
    // The fitted lens: the scene camera's field of view, planned over every light source the house draws (the sun, the
    // Blueprint wall projector, each emissive light), as the scene counts them.
    {
        auto cameras = h.lines_of("camera");
        double eye[3]{}, target[3]{}, fov = 0.;
        if (cameras.size() != 1 || !(cameras[0] >> eye[0] >> eye[1] >> eye[2] >> target[0] >> target[1] >> target[2] >> fov) ||
            !(fov > 0. && fov < 180.))
            throw std::runtime_error("The scene has no valid camera line for the Player Camera's lens");
        v.camera.lens_fov = fov;
        v.camera.lamps = h.lines_of("sun").size() + h.lines_of("wall_projector").size() + h.lines_of("emissive_light").size();
        v.camera.video_feeds = h.has("map_video_matrix");
        v.camera.ordered_video = v.camera.video_feeds && h.has("map_video_lab_vcr");
        v.camera.independent_bake = v.camera.ordered_video;
    }
    v.desk.instances = instances;
    v.desk.bounds = std::move(bounds);
    v.desk.layout = std::move(layout);
    return v;
}

void lay_view(HouseBuild& h, const Rack& rack) {
    using namespace studio::machines;
    auto lines = h.lines_of("map_view_rack");
    if (lines.empty()) return;
    const auto camera_board = q(lines[0]), filter_board = q(lines[0]);
    if (filter_board.empty()) return;
    auto blueprint = h.lines_of("map_blueprint");
    auto walk = h.lines_of("map_walk_board");
    auto machine_line = h.lines_of("map_machine");
    if (blueprint.empty() || walk.empty() || machine_line.empty())
        throw std::runtime_error("The view rack needs the house's Blueprint, Walk / Collide board and map machine");
    const auto desk_owner = owner_of(q(blueprint[0]));
    const auto walk_owner = owner_of(q(walk[0]));
    const auto setup = read_view_setup(h, rack.phong >= 0 && rack.phong_scene >= 0);
    const auto instances = setup.desk.instances;

    auto* desk = h.machine(h.house, desk_owner);
    auto* walker = h.machine(h.house, walk_owner);
    auto* camera = h.machine(h.house, owner_of(camera_board));
    auto* filter = h.machine(h.house, owner_of(filter_board));
    const auto fault = [](NodusHeadlessGraph* g, int table, int contact, const char* name) {
        port_out(g, table, contact, name, tensor_fifo(2));
    };

    // The Blueprint's geometry index: its rows publish the bounds, the backup and the mesh layout.
    {
        Layout spec;
        spec.work.push_back(row_of("rack_desk", setup.desk));
        int first = 0;
        const int t = board(h, desk, desk_owner + "/geometry_index", cls("RackDesk"), spec, &first);
        fault(desk, t, pin(first, 2), "rack_fault_desk");
    }
    // The Walk / Collide pose output.
    {
        Layout spec;
        spec.work.push_back(row_of("rack_pose", RackPoseSettings{instances}));
        int first = 0;
        const int t = board(h, walker, walk_owner + "/pose_output", cls("RackPose"), spec, &first);
        port_out(walker, t, pin(first, 4), "rack_pose_revision", bytes_fifo(sizeof(std::uint64_t), 8));
        fault(walker, t, pin(first, 5), "rack_fault_pose");
    }
    // The Player Camera and its heads.
    int camera_table = -1, camera_row = -1;
    {
        Layout spec;
        if (const auto circuit = rocker_circuit(h, camera_board)) spec.rocker = circuit->closed;
        spec.work.push_back(row_of("rack_camera", setup.camera));
        const auto poses = board_photos(h, camera_board, [](const std::string& field) {
            return field=="lens" || field=="focus" || field=="iris" || field=="back" || field=="finder" || field=="mesh_detail";
        });
        if (!poses.states.empty()) spec.work.push_back(row_of("board_controls", poses));
        int first = 0;
        camera_table = board(h, camera, camera_board, cls("PlayerCamera",
            "field lens int64 1\nfield focus int64 1\nfield iris int64 1\nfield back int64 1\nfield finder int64 1\nfield mesh_detail int64 1\n"
            "field fov float64 1\nfield aspect float64 1\nfield exposure float64 1\n"
            "field tile_x float64 1\nfield tile_y float64 1\nfield light float64 1\n"), spec, &first);
        camera_row = first;
        // The orders in (pin 13) are the Phong raster row's, by cable, when the house has one: it asks for its shadow casters and
        // its light influence and reads the answers on pins 20 and 21.
        if (h.raster_board().empty()) port_in(camera, "rack_camera_order", camera_table, pin(first, 13), tensor_fifo(64));
        port_out(camera, camera_table, pin(first, 14), "rack_camera_status", tensor_fifo(8));
        port_out(camera, camera_table, pin(first, 15), "rack_camera_planned", tensor_fifo(8));
        port_out(camera, camera_table, pin(first, 16), "rack_camera_replies", tensor_fifo(16));
        fault(camera, camera_table, pin(first, 19), "rack_fault_camera");
        // The window the camera serves: the shell's display info.
        if(!h.has("map_native_head_peer")) {
            const int link = declare(camera, nodus_shell_display_info, true);
            edge(camera, root_of(camera), link, camera_table, pin(first, 10),
                 bytes_fifo(sizeof(NodusShellDisplayInfo), 1, true));
        }
    }
    if (setup.camera.independent_bake) {
        const auto from="@"+camera_board+".rack_camera:phong_bake";
        h.cable(from+" > @"+rack.phong_name+".phong_scene:bake_view",
                "bytes 8 slots 2 keep 0 type abstract-tensor dtype 16 empty any");
    }
    if (const auto raster = h.raster_board(); !raster.empty()) {
        // The camera's filtered answers to the Phong raster row, and the raster's orders to the camera.
        const std::string from = "@" + camera_board + ".rack_camera:", to = "@" + raster + ".phong_raster:";
        const char* const frames = "bytes 8 slots 2 type abstract-tensor dtype 16 empty skip";
        h.cable(from + "20 > " + to + "30", frames);
        h.cable(from + "21 > " + to + "31", frames);
        h.cable(from + "22 > " + to + "32", frames);
        h.cable(to + "35 > " + from + "13", "bytes 8 slots 64 type abstract-tensor dtype 16");
    }
    // A creature view is a head of the camera whose own board says where it looks (build_creature_view).
    std::set<std::string> steered;
    for (auto& line : h.lines_of("map_creature_view")) {
        std::string rack, name;
        line >> std::quoted(rack) >> std::quoted(name);
        steered.insert(name);
    }
    for (std::size_t i = 0; i < setup.camera.heads.size(); ++i) {
        if (steered.contains(setup.head_boards[i])) continue;
        // A head's placed pose is its table's starting field (the BIOS's field_init): eye, forward, its index.
        const auto& p = setup.camera.heads[i];
        const std::vector<double> pose{p[0], p[1], p[2], p[3], p[4], p[5], double(i)};
        FieldInitSettings init;
        init.set("pose", pose);
        Layout spec;
        spec.bios.push_back(row_of("field_init", init));
        spec.work.push_back({"camera_head", {}});
        int first = 0;
        auto* head = h.place_parent(setup.head_boards[i]);
        const int t = board(h, head, setup.head_boards[i], cls("StudioCameraHead", "field pose float64 7\n"), spec, &first);
        const auto fifo = tensor_fifo(4);
        char why[512]{};
        if (nodus_headless_connect_across(head,t,pin(first,0),camera,camera_table,pin(camera_row,4),
                                           setup.head_boards[i].c_str(),&fifo,why,sizeof(why))<0)
            throw std::runtime_error("Cannot connect the studio camera head: "+std::string(why));
    }
    // The Geometry Filter: the filter row, and (when the mesh layout is packaged) the sampled visibility chip on its own
    // board: Input (the chip's six arguments) | power board | the chip | Output (its mask). The chip's board waits until
    // every one of its six inputs holds a packet (the table's empty-input policy), so it runs only on a whole sample; the
    // filter sends the six on its pins 17-22 in one turn and takes the mask on pin 16. The chip's board runs Free: a
    // Python sample takes longer than a tick, and nothing waits on it (the frustum plan stands until the mask comes).
    int filter_table = -1, filter_row = 0;
    {
        Layout filter_spec;
        const auto circuit = rocker_circuit(h, filter_board);
        if (circuit) filter_spec.rocker = circuit->closed;
        filter_spec.work.push_back(row_of("rack_filter", RackFilterSettings{instances, setup.has_layout ? h.package.string() : std::string{}}));
        filter_table = board(h, filter, filter_board, cls("GeometryFilter"), filter_spec, &filter_row);
        for (auto& mode : h.lines_of("map_table_mode")) {
            if (q(mode)!=filter_board || !q(mode).empty() || q(mode)!="free") continue;
            for (int input : {0,1,2,5,7,8,11,12,13,16})
                if (!nodus_headless_set_port_empty(filter,filter_table,pin(filter_row,input),nodus::kPortEmptyAny))
                    throw std::runtime_error("Cannot set Geometry Filter input readiness");
            if (!nodus_headless_set_module_exec_mode(filter,filter_table,3))
                throw std::runtime_error("Cannot run the Geometry Filter Free");
        }
        port_in(filter, "rack_filter_order", filter_table, pin(filter_row, 12), tensor_fifo(16));
        // Its mesh (pin 13, "mesh") is a cable from the Blueprint's mesh fan, laid with the Blueprint (build_offices).
        port_out(filter, filter_table, pin(filter_row, 15), "rack_filter_status", tensor_fifo(4));
        fault(filter, filter_table, pin(filter_row, 23), "rack_fault_filter");
        if (setup.has_layout) {
            Layout chip_spec;
            chip_spec.inputs = 6;
            chip_spec.outputs = 1;
            chip_spec.switched_supply = circuit.has_value();
            chip_spec.power_before_input = chip_spec.switched_supply;
            chip_spec.work.push_back({deploy_chip(h, house_rows() / "rack_sampled_visibility.pyrow", h.library, "the Geometry Filter"), {}});
            const int chip_table = board(h, filter, filter_board + " visibility chip", cls("GeometryFilterChip"), chip_spec);
            if (!nodus_headless_set_module_empty_input(filter, chip_table, 1) ||
                !nodus_headless_set_module_exec_mode(filter, chip_table, 3))
                throw std::runtime_error("Cannot set the Geometry Filter chip's board to wait for its sample and run Free");
            for (int k = 0; k < 6; ++k) {
                edge(filter, filter_table, pin(filter_row, 17 + k), chip_table, k, tensor_fifo(2));
                if (!nodus_headless_set_port_empty(filter,chip_table,k,nodus::kPortEmptyWait))
                    throw std::runtime_error("Cannot set a Geometry Filter sample input to wait");
            }
            edge(filter, chip_table, chip_spec.inputs, filter_table, pin(filter_row, 16), tensor_fifo(2));
        }
    }
    // The emissive importance table: input row | the emissive sphere chip (a Turing product) | output row.
    {
        const auto product = h.packaged("emissive-importance");
        const auto receipt = product / "nodus-row-tool-product.receipt";
        if (std::filesystem::exists(receipt)) {
            char tool[512]{}, source[4096]{};
            GP_TuringProductAdoptionReport adoption{};
            if (!gp_turing_product_loaded_tool(receipt.string().c_str(), tool, sizeof(tool)) &&
                !gp_turing_product_adopt_and_load(receipt.string().c_str(), NODUS_REPO_ROOT, h.built(product).string().c_str(), &adoption, tool,
                                                  sizeof(tool), source, sizeof(source)))
                throw std::runtime_error("Cannot adopt the Geometry Filter's emissive sphere chip");
            h.tool_ids[tool] = tool;
            std::string fields;
            for (const auto* field : importance_fields) fields += std::string("field ") + field + " float64 " + std::to_string(emissive_batch) + "\n";
            fields += importance_batch_fields;
            Layout spec;
            spec.switched_supply = rocker_circuit(h, "Emissive importance").has_value();
            spec.work.push_back({"rack_importance_in", {}});
            spec.work.push_back({tool, {}});
            spec.work.push_back({"rack_importance_out", {}});
            int first = 0;
            const int t = board(h, filter, "Emissive importance", cls("EmissiveImportance", fields), spec, &first);
            const int in = first, out = first + 2;
            edge(filter, filter_table, pin(filter_row, 6), t, pin(in, 0), tensor_fifo(4));
            const int reply = edge(filter, t, pin(out, 0), filter_table, pin(filter_row, 5), tensor_fifo(4));
            if (!nodus_headless_set_edge_delay(filter, reply, 1)) throw std::runtime_error("Cannot configure the emissive chip's return FIFO");
            edge(filter, filter_table, pin(filter_row, 14), t, pin(out, 1), tensor_fifo(4));
            port_in(filter, "rack_importance_emitters", t, pin(in, 1), tensor_fifo(2));
            fault(filter, t, pin(in, 2), "rack_fault_importance_in");
            fault(filter, t, pin(out, 2), "rack_fault_importance_out");
        } else {
            note("The view rack's emissive importance product (emissive-importance/nodus-row-tool-product.receipt) is not packaged: "
                 "no importance table is laid");
        }
    }
    note("The view rack's fibers (map_view_fiber lines: geometry_bounds, camera_view, ...) are the house's map_cable lines, laid by build_cables; "
         "the rooms the filter's group-room proximity orders carry (blueprint-geometry-rooms.txt) are the shell's orders, not settings");
}

// ---- the learning rack and the tone generators (machine tables) ---------------------------------------------------------
struct Kinds {
    std::map<std::string, nodus::machine::MachineTable> designs;
    std::set<std::string> registered;
};
const nodus::machine::MachineTable& design_of(HouseBuild& h, Kinds& kinds, const std::string& product, const std::string& what) {
    auto found = kinds.designs.find(product);
    if (found != kinds.designs.end()) return found->second;
    nodus::machine::MachineTable design;
    std::string error;
    if (!nodus::machine::read_machine_table(h.packaged(product).string(), design, &error)) throw std::runtime_error(what + ": " + error);
    return kinds.designs.emplace(product, std::move(design)).first->second;
}
// Machine-table rows live in the process registry, once per kind.
void register_kind(Kinds& kinds, const std::string& product, const nodus::machine::MachineTable& design, const std::string& what) {
    if (!kinds.registered.insert(product).second) return;
    std::string error;
    if (!nodus::machine::register_machine_rows(design, &error)) throw std::runtime_error(what + ": " + error);
}

// A machine table on a canvas under its identity: its table, its empty-input policy.
int add_table_machine(NodusHeadlessGraph* top, NodusHeadlessGraph* canvas, const nodus::machine::MachineTable& design,
                      const std::string& identity) {
    std::string error;
    const int module = nodus::machine::add_machine_table(canvas, design, identity, {}, &error);
    if (module < 0 || !nodus_headless_set_module_empty_input(canvas, module, 1))
        throw std::runtime_error("Cannot mount " + identity + ": " + error);
    // The table's identity, unless its machine already answers to it (a card with no owner part in its name).
    NodusHeadlessGraph* held = nullptr;
    if (nodus_headless_find_place(top, ("@" + identity).c_str(), &held) < 0) nodus_headless_set_module_identity(canvas, module, identity.c_str());
    return module;
}

AvatarCirculationSettings avatar_circulation_settings(HouseBuild& h);

void lay_projectile_boards(HouseBuild& h) {
    const auto bytes=[&](const std::string& file) {
        const auto text=read_text(h.packaged(file));
        if (text.empty()) throw std::runtime_error("Missing projectile board settings "+file);
        return Bytes(text.begin(),text.end());
    };
    for (auto& row:h.lines_of("map_projectile_trigger_board")) {
        const auto placement=q(row), settings=q(row);
        if (!row || placement.empty() || settings.empty()) throw std::runtime_error("Invalid projectile trigger board");
        Layout spec;
        spec.work.push_back(Row{"projectile_trigger",bytes(settings)});
        board(h,h.place_parent(placement),placement,cls("ProjectileTrigger"),spec);
    }
    std::map<std::pair<std::string,std::uint64_t>,Row> kernels;
    for (auto& row:h.lines_of("map_projectile_kernel")) {
        const auto name=q(row);
        gpu::CpuLawSettings law;
        row>>law.batch;
        law.dll=h.packaged(q(row)).string(); law.entry=q(row);
        law.id="nodus.machine."+name+".b"+std::to_string(law.batch);
        law.steps=1; law.layout={}; law.layout.kind=gpu::CpuLawLayout::Kind::Law;
        const auto columns=[&](std::vector<std::uint32_t>& target) {
            std::uint32_t count{}; row>>count;
            if (!row || count>256) throw std::runtime_error("Invalid projectile law column list");
            while (count--) {
                const auto id=std::uint32_t(law.columns.size());
                law.columns.push_back(q(row)); target.push_back(id); law.layout.per_sample.push_back(id);
            }
        };
        columns(law.layout.inputs); columns(law.layout.outputs);
        std::uint32_t aliases{}; row>>aliases;
        if (!row || aliases>256) throw std::runtime_error("Invalid projectile law passthrough");
        while (aliases--) {const auto dest=q(row),src=q(row);law.passthrough.emplace_back(dest,src);}
        if (!row || !law.layout.valid() || !law.batch) throw std::runtime_error("Invalid projectile compiled law "+name);
        gpu::CpuFabricDispatchTool tool;
        if (!tool.configure(law) || !kernels.emplace(std::make_pair(name,law.batch),row_of("cpu_fabric_dispatch",tool)).second)
            throw std::runtime_error("Projectile compiled law refused "+name);
    }
    for (auto& row:h.lines_of("map_projectile_law_board")) {
        const auto placement=q(row), kind=q(row), law=q(row);
        std::uint64_t batch{}; row>>batch;
        const auto class_file=q(row), settings=q(row);
        if (!row || batch<2 || !kernels.contains({law,1}) || !kernels.contains({law,batch}))
            throw std::runtime_error("Missing scalar or batch projectile law "+law);
        Layout spec;
        const auto adapter=bytes(settings);
        studio::machines::FieldInitSettings computed;
        computed.set_one("batch_computed",std::int64_t(1));
        spec.work.push_back(Row{"projectile_"+kind+"_in",adapter});
        spec.work.push_back(flow(h,"flow_if","batch_ready",1));
        spec.work.push_back(flow(h,"flow_if","batch_many",0));
        spec.work.push_back(kernels.at({law,1}));
        spec.work.push_back(flow(h,"flow_end"));
        spec.work.push_back(flow(h,"flow_if","batch_many",1));
        spec.work.push_back(kernels.at({law,batch}));
        spec.work.push_back(flow(h,"flow_end"));
        spec.work.push_back(row_of("field_init",computed));
        spec.work.push_back(flow(h,"flow_end"));
        spec.work.push_back(Row{"projectile_"+kind+"_out",adapter});
        board(h,h.place_parent(placement),placement,with_power(read_text(h.packaged(class_file))),spec);
    }
    auto rays=h.lines_of("map_projectile_ray_product");
    if(!rays.empty()) {
        using namespace studio::machines;
        auto triggers=h.lines_of("map_projectile_trigger_board");
        auto flights=h.lines_of("map_projectile_flight_settings");
        if(rays.size()!=1||triggers.size()!=1||flights.size()!=1||
           h.render_package_identity.size()!=64)
            throw std::runtime_error("Projectile posed geometry needs one actual archived package and flight board");
        auto& ray=rays.front();
        const auto receipt=h.packaged(q(ray));
        ProjectileGeometrySettings settings;
        ray>>settings.tile_width>>settings.t_min;
        if(!ray||!settings.tile_width)
            throw std::runtime_error("Invalid projectile ray-row receipt");
        settings.geometry_log=(h.home/"geometry-log").generic_string();
        std::copy(h.render_package_identity.begin(),h.render_package_identity.end(),settings.package.begin());
        std::map<std::string,std::uint64_t> parts;
        std::map<std::uint32_t,std::uint64_t> part_by_instance;
        for(auto& row:h.lines_of("map_projectile_part")) {
            std::uint32_t instance{};
            row>>instance;
            const auto identity=q(row),material=q(row);
            (void)material; // The existing Material Library supplies the instance's certificate.
            if(!row||identity.empty())throw std::runtime_error("Projectile placement has no authored part");
            const auto id=parts.try_emplace(identity,parts.size()+1).first->second;
            if(!part_by_instance.emplace(instance,id).second)
                throw std::runtime_error("Duplicate projectile placement identity");
        }
        for(const auto& [key,text]:h.ordered) {
            if(key=="instance") {
                std::istringstream row(text);
                ProjectilePlacement placement;
                placement.instance=static_cast<std::uint32_t>(settings.placements.size());
                if(const auto part=part_by_instance.find(placement.instance);part!=part_by_instance.end())
                    placement.part=part->second;
                int material{},opaque{};
                std::array<float,3> center{};
                row>>placement.first>>placement.vertices>>material>>placement.pose>>opaque;
                for(auto& value:center)row>>value;
                for(std::size_t axis=0;axis<3;++axis)row>>placement.transform[12+axis];
                for(std::size_t column=0;column<3;++column)
                    for(std::size_t axis=0;axis<3;++axis)row>>placement.transform[4*column+axis];
                placement.transform[15]=1.f;
                if(!row)throw std::runtime_error("Cannot read actual projectile placement frame");
                settings.placements.push_back(placement);
            } else if(key=="mesh_detail"&&!settings.placements.empty()) {
                auto& placement=settings.placements.back();
                std::istringstream row(text);
                if(!(row>>placement.detail_first>>placement.detail_vertices))
                    throw std::runtime_error("Cannot read actual projectile detail geometry");
            }
        }
        if(settings.placements.empty()||(!part_by_instance.empty()&&
           part_by_instance.rbegin()->first>=settings.placements.size()))
            throw std::runtime_error("Projectile part identity does not name an actual placement");
        char tool[512]{},source[4096]{};
        GP_TuringProductAdoptionReport adoption{};
        if(!gp_turing_product_loaded_tool(receipt.string().c_str(),tool,sizeof(tool))&&
           !gp_turing_product_adopt_and_load(receipt.string().c_str(),NODUS_REPO_ROOT,
               h.built(receipt.parent_path()).string().c_str(),&adoption,tool,sizeof(tool),source,sizeof(source)))
            throw std::runtime_error("Cannot adopt actual Turing projectile ray row");
        h.tool_ids[tool]=tool;
        auto& trigger=triggers.front();
        const auto placement=q(trigger);
        auto* parent=h.place_parent(placement);
        const auto poll_receipts=[&](int table,int row,std::initializer_list<int> inputs) {
            if(!nodus_headless_set_module_empty_input(parent,table,1))
                throw std::runtime_error("Cannot poll independent projectile receipts");
            for(const int input:inputs)
                if(!nodus_headless_set_port_empty(parent,table,pin(row,input),nodus::kPortEmptySkip))
                    throw std::runtime_error("Cannot configure independent projectile input");
        };
        const auto geometry_name=placement+" posed geometry";
        Layout geometry;
        geometry.work.push_back(row_of("projectile_geometry",settings));
        int geometry_row{};
        const int geometry_table=board(h,parent,geometry_name,cls("ProjectileGeometry"),geometry,&geometry_row);
        poll_receipts(geometry_table,geometry_row,{0,1,2,9,10});
        Layout chip;
        chip.inputs=6;
        chip.outputs=2;
        chip.work.push_back({tool,{}});
        const int chip_table=board(h,parent,placement+" ray chip",cls("ProjectileRayColumns"),chip);
        if(!nodus_headless_set_module_empty_input(parent,chip_table,1))
            throw std::runtime_error("Cannot set the projectile ray chip to wait for a whole tile");
        for(int k=0;k<6;++k) {
            edge(parent,geometry_table,pin(geometry_row,3+k),chip_table,k,tensor_fifo(2));
            if(!nodus_headless_set_port_empty(parent,chip_table,k,nodus::kPortEmptyWait))
                throw std::runtime_error("Cannot set a projectile ray input to wait");
        }
        for(int k=0;k<2;++k)
            edge(parent,chip_table,chip.inputs+k,geometry_table,pin(geometry_row,9+k),tensor_fifo(2));
        std::vector<FoundRow> desks;
        find_tool_rows(h.top,h.tool_id("rack_desk"),desks);
        if(desks.size()!=1)throw std::runtime_error("Projectile geometry needs the actual Blueprint backup");
        h.cable("@"+h.identity(desks[0].graph,desks[0].table)+".*:projectile backup > @"+
                geometry_name+".*:geometry backup","bytes 8 slots 2 type abstract-tensor dtype 16");
        // The static mesh fan is laid later by the Blueprint office.
        Layout flight;
        auto& flight_file=flights.front();
        flight.work.push_back(Row{"projectile_flight",bytes(q(flight_file))});
        int flight_row{};
        const int flight_table=board(h,parent,placement+" flight",cls("ProjectileFlight"),flight,&flight_row);
        poll_receipts(flight_table,flight_row,{0,1,3,5,7,9});
        auto clocks=h.lines_of("map_projectile_clock_settings");
        if(clocks.size()!=1)throw std::runtime_error("Projectile flight needs one native ballistic clock");
        Layout clock;
        clock.work.push_back(Row{"projectile_clock",bytes(q(clocks.front()))});
        int clock_row{};
        const int clock_table=board(h,parent,placement+" clock",cls("ProjectileClock"),clock,&clock_row);
        poll_receipts(clock_table,clock_row,{0,1});
        edge(parent,flight_table,pin(flight_row,10),clock_table,pin(clock_row,0),
             bytes_fifo(sizeof(ProjectileFlightProgress),8));
        edge(parent,clock_table,pin(clock_row,2),flight_table,pin(flight_row,1),
             bytes_fifo(sizeof(ProjectileFlightTick),8));
        edge(parent,flight_table,pin(flight_row,4),geometry_table,pin(geometry_row,0),
             bytes_fifo(sizeof(ProjectileGeometryQuery),8));
        edge(parent,geometry_table,pin(geometry_row,11),flight_table,pin(flight_row,5),
             bytes_fifo(sizeof(ProjectileGeometryResult),8));
        std::vector<FoundRow> material_queries;
        find_tool_rows(h.top,h.tool_id("matlib_query"),material_queries);
        if(material_queries.size()!=1)
            throw std::runtime_error("Projectile flight needs the actual Material Library query row");
        const auto material_place=h.identity(material_queries[0].graph,material_queries[0].table);
        h.cable("@"+placement+" flight.*:material query > @"+material_place+".*:query order",
                "bytes "+std::to_string(sizeof(MaterialQuery))+" slots 8");
        h.cable("@"+material_place+".*:query answer > @"+placement+" flight.*:material answer",
                "bytes "+std::to_string(sizeof(MaterialAnswer))+" slots 8");
        for(auto& law:h.lines_of("map_projectile_law_board")) {
            const auto law_placement=q(law),kind=q(law);
            if(kind=="trajectory") {
                h.cable("@"+placement+" flight.*:trajectory advance > @"+law_placement+".*:advance",
                        "bytes "+std::to_string(sizeof(FlightAdvance))+" slots 8");
                h.cable("@"+law_placement+".*:segment > @"+placement+" flight.*:trajectory segment",
                        "bytes "+std::to_string(sizeof(FlightSegment))+" slots 8");
            }
        }
        if(h.has("map_projectile_preparation_product")&&h.has("map_projectile_classification_product")) {
            ProjectileTerminalSettings terminal_settings;
            terminal_settings.geometry_log=settings.geometry_log;
            if(h.has("map_avatar_circulation_law"))terminal_settings.anatomy=avatar_circulation_settings(h);
            for(auto& binding:h.lines_of("map_projectile_fluid")) {
                ProjectileFluidBinding fluid;
                if(!(binding>>fluid.instance>>fluid.present>>fluid.density_kg_m3>>fluid.drag>>fluid.pressure_pa)||
                   fluid.instance!=terminal_settings.fluids.size())throw std::runtime_error("Invalid projectile fluid binding");
                terminal_settings.fluids.push_back(fluid);
            }
            if(terminal_settings.fluids.size()!=part_by_instance.size())throw std::runtime_error("Projectile terminal fluid identity is incomplete");
            const auto compiled_chip=[&](const std::string& key,const std::string& name,int inputs,int outputs) {
                auto products=h.lines_of(key);
                if(products.size()!=1)throw std::runtime_error("Expected one certified "+name);
                const auto receipt=h.packaged(q(products.front()));
                char tool_id[512]{},native_source[4096]{};
                GP_TuringProductAdoptionReport report{};
                if(!gp_turing_product_loaded_tool(receipt.string().c_str(),tool_id,sizeof(tool_id))&&
                   !gp_turing_product_adopt_and_load(receipt.string().c_str(),NODUS_REPO_ROOT,
                        h.built(receipt.parent_path()).string().c_str(),&report,tool_id,sizeof(tool_id),native_source,sizeof(native_source)))
                    throw std::runtime_error("Cannot adopt "+name);
                h.tool_ids[tool_id]=tool_id;
                Layout spec;spec.inputs=inputs;spec.outputs=outputs;spec.work.push_back({tool_id,{}});
                const int table=board(h,parent,placement+" "+name,cls("ProjectileTerminalColumns"),spec);
                if(!nodus_headless_set_module_empty_input(parent,table,1))throw std::runtime_error("Cannot configure "+name);
                for(int k=0;k<inputs;++k)
                    if(!nodus_headless_set_port_empty(parent,table,k,nodus::kPortEmptyWait))throw std::runtime_error("Cannot wait for "+name+" input");
                return table;
            };
            Layout terminal;terminal.work.push_back(row_of("projectile_terminal",terminal_settings));
            int terminal_row{};
            const auto terminal_name=placement+" terminal";
            const int terminal_table=board(h,parent,terminal_name,cls("ProjectileTerminal"),terminal,&terminal_row);
            poll_receipts(terminal_table,terminal_row,{0,2,12,13,14,15,16,17,18,19,20,21});
            Layout classifier;classifier.work.push_back(Row{"projectile_classification",{}});
            int classifier_row{};
            const auto classifier_name=placement+" classifier";
            const int classifier_table=board(h,parent,classifier_name,cls("ProjectileClassification"),classifier,&classifier_row);
            poll_receipts(classifier_table,classifier_row,{0,21,22,23,24,25,26,27,28,29,30,31});
            const int prep_table=compiled_chip("map_projectile_preparation_product","preparation chip",6,10);
            const int classify_table=compiled_chip("map_projectile_classification_product","classification chip",19,11);
            for(int k=0;k<6;++k)edge(parent,terminal_table,pin(terminal_row,6+k),prep_table,k,tensor_fifo(2));
            for(int k=0;k<10;++k)edge(parent,prep_table,6+k,terminal_table,pin(terminal_row,12+k),tensor_fifo(2));
            for(int k=0;k<19;++k)edge(parent,classifier_table,pin(classifier_row,2+k),classify_table,k,tensor_fifo(2));
            for(int k=0;k<11;++k)edge(parent,classify_table,19+k,classifier_table,pin(classifier_row,21+k),tensor_fifo(2));
            edge(parent,flight_table,pin(flight_row,8),terminal_table,pin(terminal_row,0),bytes_fifo(sizeof(BoundProjectileImpact),8));
            edge(parent,terminal_table,pin(terminal_row,3),flight_table,pin(flight_row,9),bytes_fifo(sizeof(ProjectileFlightResolution),8));
            edge(parent,classifier_table,pin(classifier_row,1),terminal_table,pin(terminal_row,2),bytes_fifo(sizeof(ClassifiedProjectileImpact),8));
            for(auto& law:h.lines_of("map_projectile_law_board")) {
                const auto law_placement=q(law),kind=q(law);
                if(kind=="impact") {
                    h.cable("@"+terminal_name+".*:impact order > @"+law_placement+".*:impact",
                        "bytes "+std::to_string(sizeof(ImpactRequest))+" slots 8");
                    h.cable("@"+law_placement+".*:candidates > @"+classifier_name+".*:impact candidates",
                        "bytes "+std::to_string(sizeof(ImpactResponse))+" slots 8");
                }
            }
            if(h.has("map_avatar_circulation_law"))
                h.cable("@"+terminal_name+".*:wounds > @clinical_lab/avatar_rack/Circulation.avatar_circulation:wounds",
                    "bytes "+std::to_string(sizeof(AvatarVesselWound))+" slots 32");
            if(h.has("map_projectile_trigger"))
                h.cable("@"+placement+".projectile_trigger:actor shot launch > @"+placement+" flight.*:actor launch",
                    "bytes "+std::to_string(sizeof(ActorShotLaunch))+" slots 64");
        }
    }
    // These are physical computation cards, not a flight integrator. Keep
    // the trigger's game admission cable absent until its native flight and
    // posed geometry owner is declared, so firing cannot consume an item
    // into a disconnected launch.
}

AvatarCirculationSettings avatar_circulation_settings(HouseBuild& h) {
    AvatarCirculationSettings settings;
    auto occupancy=h.lines_of("map_occupancy");
    if(occupancy.size()!=1||!(occupancy.front()>>settings.actors))throw std::runtime_error("Circulation requires actual map actors");
    std::map<std::string,std::uint32_t> regions,nodes;
    const auto region_id=[&](const std::string& name){return regions.try_emplace(name,std::uint32_t(regions.size())).first->second;};
    const auto endpoint=[&](const std::string& name,const std::array<double,3>& point){
        auto [it,inserted]=nodes.try_emplace(name,std::uint32_t(nodes.size()));
        if(inserted)settings.junctions.push_back(point);
        else if(settings.junctions.at(it->second)!=point)throw std::runtime_error("Conflicting circulation junction "+name);
        return it->second;
    };
    for(auto& row:h.lines_of("map_avatar_vessel")) {
        const auto region=q(row),identity=q(row),kind=q(row),from=q(row),to=q(row);
        AvatarVesselLine line;
        std::array<double,3> a{},b{};
        row>>line.diameter_m>>a[0]>>a[1]>>a[2]>>b[0]>>b[1]>>b[2];
        if(!row||region.empty()||identity.empty()||from.empty()||to.empty())throw std::runtime_error("Invalid avatar vessel");
        if(kind=="arterial")line.kind=AvatarVesselLine::arterial;
        else if(kind=="venous")line.kind=AvatarVesselLine::venous;
        else if(kind=="exchange")line.kind=AvatarVesselLine::exchange;
        else if(kind=="pump")line.kind=AvatarVesselLine::pump;
        else throw std::runtime_error("Invalid circulation line kind");
        line.region=region_id(region);line.from=endpoint(from,a);line.to=endpoint(to,b);settings.lines.push_back(line);
    }
    for(auto& row:h.lines_of("map_avatar_vessel_part")) {
        AvatarVesselPart part;
        row>>part.instance>>part.actor>>part.pose;
        const auto region=q(row);
        if(!row||!regions.contains(region))throw std::runtime_error("Invalid circulation body binding");
        part.region=regions.at(region);settings.parts.push_back(part);
    }
    return settings;
}

void lay_avatar_circulation(HouseBuild& h) {
    auto laws=h.lines_of("map_avatar_circulation_law");
    if(laws.empty())return;
    if(laws.size()!=1)throw std::runtime_error("Expected a single circulation law product");
    auto settings=avatar_circulation_settings(h);
    auto& row=laws.front();
    gpu::CpuLawSettings law;
    law.id="nodus.machine.avatar_circulation";law.dll=h.packaged(q(row)).string();law.entry=q(row);
    law.batch=64;law.steps=1;law.layout={};law.layout.kind=gpu::CpuLawLayout::Kind::Law;
    std::string fields="field circulation_ready float64 1\nfield circulation_computed int64 1\n";
    const auto columns=[&](auto expected,std::vector<std::uint32_t>& buffer_ids){
        std::size_t count{};row>>count;
        if(!row||count!=expected.size())throw std::runtime_error("Invalid circulation law columns");
        std::set<std::string> seen;
        for(std::size_t i=0;i<count;++i){
            const auto name=q(row);
            if(std::ranges::find(expected,name)==expected.end()||!seen.insert(name).second)throw std::runtime_error("Invalid circulation law column "+name);
            const auto id=std::uint32_t(law.columns.size());law.columns.push_back(name);buffer_ids.push_back(id);law.layout.per_sample.push_back(id);
            fields+="field "+name+" float64 64\n";
        }
    };
    columns(AvatarCirculationLaw::inputs,law.layout.inputs);columns(AvatarCirculationLaw::outputs,law.layout.outputs);
    gpu::CpuFabricDispatchTool tool;
    if(!law.layout.valid()||!tool.configure(law))throw std::runtime_error("Circulation compiled law refused");
    FieldInitSettings computed;computed.set_one("circulation_computed",std::int64_t(1));
    Layout spec;
    spec.work.push_back(row_of("avatar_circulation",settings));
    spec.work.push_back(flow(h,"flow_if","circulation_ready",1));
    spec.work.push_back(row_of("cpu_fabric_dispatch",tool));
    spec.work.push_back(row_of("field_init",computed));
    spec.work.push_back(flow(h,"flow_end"));
    const std::string name="clinical_lab/avatar_rack/Circulation";
    auto* canvas=h.machine(h.place_parent(name),owner_of(name));
    const int table=board(h,canvas,name,cls("AvatarCirculation",fields),spec);
    if(!nodus_headless_set_module_empty_input(canvas,table,1))throw std::runtime_error("Cannot clock circulation with no new wounds");
}
void lay_avatar_learning(HouseBuild& h,Kinds& kinds) {
    auto declarations=h.lines_of("map_avatar_learning");
    if(declarations.empty())return;
    std::optional<Row> reward_kernel;
    std::string reward_fields;
    auto reward_laws=h.lines_of("map_avatar_reward_law");
    if(!reward_laws.empty()) {
        if(reward_laws.size()!=1)throw std::runtime_error("Avatar learning needs one certified reward law");
        auto& row=reward_laws.front();
        const auto dll=q(row),entry=q(row);
        const auto columns=[&](const auto& expected) {
            std::size_t count{};row>>count;
            if(!row||count!=expected.size())throw std::runtime_error("Invalid avatar reward law column count");
            std::vector<std::string> names;
            for(const auto* name:expected) {
                auto actual=q(row);
                if(actual!=name)throw std::runtime_error("Invalid avatar reward law column "+actual);
                names.push_back(std::move(actual));
            }
            return names;
        };
        const auto inputs=columns(AvatarGameReward::inputs),outputs=columns(AvatarGameReward::outputs);
        if(!row||dll.empty()||entry.empty())throw std::runtime_error("Invalid avatar reward law product");
        reward_kernel=law_row("nodus.machine.avatar_game_reward",h.packaged(dll).string(),entry,1,
                              inputs,std::vector<bool>(inputs.size(),true),outputs);
        reward_fields="field batch_count int64 1\nfield batch_sent int64 1\nfield batch_computed int64 1\n"
                      "field batch_ready float64 1\nfield batch_many float64 1\nfield batch_records uint8 "+
                      std::to_string(sizeof(AvatarRewardRequest))+"\n";
        for(const auto& name:inputs)reward_fields+="field "+name+" float64 1\n";
        for(const auto& name:outputs)reward_fields+="field "+name+" float64 1\n";
    }
    auto walkers=h.lines_of("map_walk_board"),maps=h.lines_of("map_machine");
    if(walkers.size()!=1||maps.size()!=1)throw std::runtime_error("Avatar learning needs the native walker and map");
    for(auto& declaration:declarations) {
        const auto identity=q(declaration),owner=q(declaration),product=q(declaration);
        if(!declaration||identity.empty()||owner.empty()||product.empty())throw std::runtime_error("Invalid avatar learning carrier");
        // The certified chip retains every learned-weight/moment field. Earlier
        // packages without the native reward product keep their inference-only sockets.
        auto design=design_of(h,kinds,product,owner);
        if(nodus::machine::machine_contact(design,"inference_observation")<0||nodus::machine::machine_contact(design,"prediction")<0||
            design.vectors.at("input_weight").size()!=384||design.vectors.at("hidden_bias").size()!=24||
            design.vectors.at("output_weight").size()!=24||design.vectors.at("output_bias").size()!=1)
            throw std::runtime_error(owner+": expected certified 8 x 16 avatar carrier");
        if(!reward_kernel) {
            std::erase_if(design.inputs,[](const auto& socket){return socket.first!="inference_observation";});
            std::erase_if(design.outputs,[](const auto& socket){return socket.first!="prediction";});
        }
        design.values["learning"]=0.;
        register_kind(kinds,product,design,owner);
        auto* canvas=h.machine(h.place_parent(owner),owner_of(owner));
        const auto carrier=add_table_machine(h.top,canvas,design,owner);
        const std::string policy=owner+"/game controls";
        AvatarPolicySettings policy_settings{identity};policy_settings.training=reward_kernel.has_value();
        Layout spec;spec.work.push_back(row_of("avatar_policy",policy_settings));
        spec.rocker=rear_rocker(h,owner_of(owner));
        int first{};
        const int adapter=board(h,canvas,policy,cls("AvatarPolicy"),spec,&first);
        const int inference=nodus::machine::machine_contact(design,"inference_observation");
        const int prediction=nodus::machine::machine_contact(design,"prediction");
        edge(canvas,adapter,pin(first,3),carrier,inference,tensor_fifo(1));
        edge(canvas,carrier,prediction,adapter,pin(first,2),tensor_fifo(1));
        if(!nodus_headless_set_port_empty(canvas,carrier,inference,nodus::kPortEmptyWait))
            throw std::runtime_error("Cannot make avatar inference wait for its observations");
        if(reward_kernel) {
            const auto input=[&](const char* name,int port) {
                const int socket=nodus::machine::machine_contact(design,name);
                if(socket<0)throw std::runtime_error(owner+": missing learning input "+name);
                edge(canvas,adapter,pin(first,port),carrier,socket,tensor_fifo(1));
                if(!nodus_headless_set_port_empty(canvas,carrier,socket,nodus::kPortEmptyWait))
                    throw std::runtime_error("Cannot require avatar training input "+std::string(name));
            };
            input("learning",9);input("training_observation",10);input("training_target",11);
            const std::array<const char*,4> weights{"weight_updates.input_weight","weight_updates.hidden_bias",
                "weight_updates.output_weight","weight_updates.output_bias"};
            for(std::size_t i=0;i<weights.size();++i) {
                const int socket=nodus::machine::machine_contact(design,weights[i]);
                if(socket<0)throw std::runtime_error(owner+": missing learning output "+weights[i]);
                edge(canvas,carrier,socket,adapter,pin(first,12+int(i)),tensor_fifo(1));
            }
            MemoryOutputArchive settings;house::Writer writer{settings};
            if(!house::open_settings(writer,house::magic("HPBA"),1)||!writer(std::uint64_t(1)).ok)
                throw std::runtime_error("Cannot save avatar reward adapter settings");
            FieldInitSettings computed;computed.set_one("batch_computed",std::int64_t(1));
            Layout reward;
            reward.work.push_back({"avatar_reward_in",settings.bytes});
            reward.work.push_back(flow(h,"flow_if","batch_ready",1));
            reward.work.push_back(*reward_kernel);
            reward.work.push_back(row_of("field_init",computed));
            reward.work.push_back(flow(h,"flow_end"));
            reward.work.push_back({"avatar_reward_out",settings.bytes});
            int reward_first{};
            const int reward_table=board(h,canvas,owner+"/reward law",cls("AvatarReward",reward_fields),reward,&reward_first);
            edge(canvas,adapter,pin(first,7),reward_table,pin(reward_first,0),bytes_fifo(sizeof(AvatarRewardRequest),1));
            edge(canvas,reward_table,pin(reward_first+int(reward.work.size())-1,0),adapter,pin(first,8),bytes_fifo(sizeof(AvatarRewardResponse),1));
        }
    }
}

void lay_chicken_flock(HouseBuild& h, Kinds& kinds) {
    auto declarations=h.lines_of("map_chicken_flock");
    if (declarations.empty()) return;
    auto poses=h.lines_of("map_chicken_pose");
    ChickenFlockSettings settings;
    if (declarations.size()!=1 || poses.empty() || !h.has("map_walk_board"))
        throw std::runtime_error("The chicken run needs one carrier, its hen poses and the walker");
    auto& row=declarations.front();
    const auto owner=q(row), product=q(row), python=q(row), schema=q(row);
    int range_open{};
    row>>settings.interval>>range_open>>settings.agents>>settings.origin[0]>>settings.origin[1]>>settings.origin[2];
    if (!row || owner.empty() || product.empty() || python.empty() || schema.empty())
        throw std::runtime_error("Invalid chicken flock declaration");
    settings.pose.resize(poses.size());
    settings.spawn.resize(poses.size());
    for (std::size_t i=0;i<poses.size();++i) {
        poses[i]>>settings.pose[i]>>settings.spawn[i][0]>>settings.spawn[i][1];
        if (!poses[i]) throw std::runtime_error("Invalid hen pose binding");
    }
    if (!settings.valid() || (range_open!=0 && range_open!=1)) throw std::runtime_error("Invalid chicken flock settings");
    auto design=design_of(h,kinds,product,owner);
    std::erase_if(design.inputs,[](const auto& socket){return !socket.first.starts_with("inference_");});
    std::erase_if(design.outputs,[](const auto& socket){return socket.first!="prediction";});
    design.values["learning"]=0.;
    if (design.inputs.size()!=settings.columns.size() || design.outputs.size()!=1)
        throw std::runtime_error("The flock carrier does not expose its observation and topology sockets");
    for (std::size_t i=0;i<settings.columns.size();++i) {
        const auto shape=settings.shape(int(i));
        const auto field="inference_"+std::string(settings.columns[i]);
        if (class_field_width(design.class_text,field)!=shape[0]*shape[1])
            throw std::runtime_error(owner+": batch width does not match "+field);
    }
    if (class_field_width(design.class_text,"prediction")!=settings.agents*3)
        throw std::runtime_error(owner+": action batch does not match the coop population");
    register_kind(kinds,product,design,owner);
    auto* canvas=h.machine(h.place_parent(owner),owner_of(owner));
    const int carrier=add_table_machine(h.top,canvas,design,owner);
    const auto descriptor=h.packaged(python);
    const auto controller=deploy_chip(h,descriptor,h.built(descriptor.parent_path())/"module_library",owner);
    Layout spec;
    FieldInitSettings gate;
    gate.set_one("range_open",double(range_open));
    gate.set_one("hen_count",double(poses.size()));
    gate.set("sky",std::vector<double>{20.,0.});
    spec.bios.push_back(row_of("field_init",gate));
    spec.work={row_of("chicken_flock_in",settings),flow(h,"flow_if","flock_cycle",1),
               {controller,{}},flow(h,"flow_end"),row_of("chicken_flock_out",settings)};
    const auto name=owner+"/flock controls";
    int first{};
    const auto fields=with_power(read_text(h.packaged(schema)))+"\nfield flock_cycle float64 1\n"
        "field flock_send_cursor float64 1\nfield flock_elapsed float64 1\n";
    const int flock=board(h,canvas,name,fields,spec,&first);
    if (!nodus_headless_set_module_empty_input(canvas,flock,1) ||
        !nodus_headless_set_port_empty(canvas,flock,pin(first,1),nodus::kPortEmptySkip))
        throw std::runtime_error("Cannot clock the flock while the carrier loads");
    edge(canvas,carrier,nodus::machine::machine_contact(design,"prediction"),flock,pin(first,0),tensor_fifo(1));
    for (std::size_t i=0;i<settings.columns.size();++i) {
        const int input=nodus::machine::machine_contact(design,"inference_"+std::string(settings.columns[i]));
        if (input<0 || !nodus_headless_set_port_empty(canvas,carrier,input,nodus::kPortEmptyWait))
            throw std::runtime_error("Cannot seat a flock inference socket");
        edge(canvas,flock,pin(first+4,int(i)),carrier,input,tensor_fifo(1));
    }
}

void lay_learning(HouseBuild& h, Kinds& kinds) {
    std::string owner, product;
    for (auto& s : h.lines_of("map_learning")) {
        owner = q(s);
        product = q(s);
        if (owner.empty() || product.empty()) throw std::runtime_error("Invalid learning rack");
    }
    if (product.empty()) return;
    std::vector<std::string> owners{owner};
    for (auto& s : h.lines_of("map_hal_panel")) {
        const auto hal_board = q(s);
        owners.push_back(hal_board.substr(0, hal_board.rfind('.')) + ".card_bus");   // the HAL's policy card, the same product
    }
    const auto& design = design_of(h, kinds, product, owner);
    for (const auto* name : {"learning", "inference_x", "training_x", "training_target", "prediction", "weight_updates.weight",
                             "weight_updates.bias"})
        if (nodus::machine::machine_contact(design, name) < 0) throw std::runtime_error(owner + ": missing " + name);
    if (design.inputs.size() != 4 || design.outputs.size() != 3 || design.vectors.at("weight").size() != 6 ||
        design.vectors.at("bias").size() != 2)
        throw std::runtime_error("Learning rack needs the certified 3x2 carrier");
    register_kind(kinds, product, design, owner);
    const NodusHeadlessFifoConfig fifo{8, 4, 0, nodus_headless_abstract_tensor_type_id(), 2, 16, 0};
    for (const auto& id : owners) {
        auto* graph = h.machine(h.house, owner_of(id));
        const int module = add_table_machine(h.top, graph, design, id);
        for (const auto& [name, field] : design.inputs) {
            (void)field;
            if (!nodus_headless_declare_input_port_ex(graph, name.c_str(), module, nodus::machine::machine_contact(design, name), &fifo))
                throw std::runtime_error("Cannot connect learning input " + name);
        }
        for (const auto& [name, field] : design.outputs) {
            (void)field;
            if (!nodus_headless_declare_output_port_ex(graph, name.c_str(), module, nodus::machine::machine_contact(design, name), &fifo, 1))
                throw std::runtime_error("Cannot connect learning output " + name);
        }
    }
}

void lay_tones(HouseBuild& h, Kinds& kinds) {
    struct Tone { std::string board, product; };
    std::map<std::string, Tone> tones;
    for (auto& s : h.lines_of("map_tone")) {
        const auto owner = q(s);
        const auto board_name = q(s);
        const auto product = q(s);
        if (!s || !tones.emplace(owner, Tone{board_name, product}).second) throw std::runtime_error("Invalid placed tone generator " + owner);
    }
    const NodusHeadlessFifoConfig fifo{8, 4, 0, nodus_headless_abstract_tensor_type_id(), 2, 16, 0};
    std::vector<std::string> speakers;
    for (const auto& [owner, tone] : tones) {
        auto* canvas = h.machine(h.house, owner_of(owner));
        const auto& design = design_of(h, kinds, tone.product, tone.board);
        register_kind(kinds, tone.product, design, tone.board);
        const int module = add_table_machine(h.top, canvas, design, tone.board);
        h.row(canvas, module, "board_controls");   // its knobs and inlets: the last row of its table, as the control desk finds it
        const auto dt = design.values.find("dt");
        if (dt == design.values.end() || !(dt->second > 0.)) throw std::runtime_error(tone.board + ": invalid sample rate");
        const int outputs = static_cast<int>(design.inputs.size());
        if (outputs < 1 || outputs > 8) throw std::runtime_error(tone.board + ": its inputs do not fit its sample clock's mint");

        // The tone's sample clock: a crystal beside it on the rack, clocked by its room's clock (pin 0, the house clock's
        // cable), sends a silent block to every input each block period, the blocks lent by a tensor mint beside it.
        Layout mint_rows;
        MintSettings mint;
        mint.dtype = NODUS_DTYPE_F64;
        mint.rank = 1;
        mint.shape = {static_cast<std::uint64_t>(design.frame), 0, 0, 0};
        mint.depth = 4;
        mint_rows.work.push_back(row_of("tensor_mint", mint));
        int mint_first = 0;
        const int mint_table = board(h, canvas, tone.board + " sample mint", cls("ToneMint"), mint_rows, &mint_first);
        Layout clock_rows;
        clock_rows.work.push_back(row_of("tone_sample_clock",
                                         studio::machines::ToneSampleClockSettings{static_cast<double>(design.frame) * dt->second, outputs}));
        int clock_first = 0;
        const int crystal = board(h, canvas, tone.board + " sample clock", cls("ToneClock"), clock_rows, &clock_first);
        int wire = 0;
        for (const auto& [socket, field] : design.inputs) {
            (void)field;
            edge(canvas, crystal, pin(clock_first, 1 + wire), module, nodus::machine::machine_contact(design, socket), fifo);
            edge(canvas, mint_table, pin(mint_first, 1 + wire), crystal, pin(clock_first, 1 + outputs + wire), fifo);
            ++wire;
        }

        // The game's speaker for this generator: the generator's output wired to the speaker device's signal pin, its sound
        // cabled to the audio out machine below. The sound path is the game audio's: sources -> speakers -> audio out.
        if (std::abs(dt->second * studio::machines::game_audio_rate_hz - 1.) > 1e-9)
            throw std::runtime_error(tone.board + ": its sample rate is not the game audio's " +
                                     std::to_string(static_cast<int>(studio::machines::game_audio_rate_hz)) + " Hz");
        if (design.outputs.empty()) throw std::runtime_error(tone.board + ": no output to drive a speaker");
        Layout speaker_rows;
        speaker_rows.work.push_back(row_of("game_speaker", studio::machines::GameSpeakerSettings{}));
        int speaker_first = 0;
        const std::string speaker_name = tone.board + " speaker";
        const int speaker = board(h, canvas, speaker_name, cls("GameSpeaker"), speaker_rows, &speaker_first);
        edge(canvas, module, nodus::machine::machine_contact(design, design.outputs.front().first), speaker, pin(speaker_first, 0), fifo);
        speakers.push_back(speaker_name);
    }
    // The audio out machine: the only one tied to the shell's audio port. Its row takes each speaker's sound on its own
    // pin (the speakers' cables are the house's visible wires) and puts the mix on the port: F32 [frames, 2], 48000 Hz.
    if (speakers.empty()) return;
    auto* out = h.machine(h.house, "Game audio out");
    Layout out_rows;
    out_rows.work.push_back(row_of("game_audio_out", studio::machines::GameAudioOutSettings{static_cast<std::int32_t>(speakers.size())}));
    int out_first = 0;
    const int out_table = board(h, out, "Game audio out board", cls("GameAudioOut"), out_rows, &out_first);
    if(!h.has("map_native_head_peer"))
        port_out(out, out_table, pin(out_first, static_cast<int>(speakers.size())), nodus_shell_audio, tensor_fifo(4));
    for (std::size_t i = 0; i < speakers.size(); ++i)
        h.cable("@" + speakers[i] + ".*:sound > @Game audio out board.*:speaker " + std::to_string(i),
                "bytes 8 slots 4 type abstract-tensor");
}

// A bench of instruments (map_bench "<machine>" "<bench file>"; Turing tools/build_machine_bench.py): every instrument is a table on
// the machine's canvas with its power board and its settings put in as it comes on, every lead a cable, and one crystal sends each
// socket that nothing is plugged into a silent block every block of the bench's own time. A tube's screen (map_phosphor "<machine>"
// "<instrument>" <settings>) is a table beside it: the instrument's landings in, its light out as a picture.
void lay_bench(HouseBuild& h, const std::string& name, const std::string& file, Kinds& kinds) {
    using namespace nodus::machine;
    MachineBench bench;
    std::string error;
    if (!read_machine_bench(h.packaged(file).string(), bench, &error)) throw std::runtime_error(name + ": " + error);
    if (!bench.places.empty()) throw std::runtime_error(name + ": its instruments stand on one bench, not in places");
    auto* canvas = h.machine(h.house, name);
    const NodusHeadlessFifoConfig fifo{8, 4, 0, nodus_headless_abstract_tensor_type_id(), 2, 16, 0};
    std::map<std::string, int> table;
    std::map<std::string, const MachineTable*> design;
    std::map<std::pair<int,int>, std::pair<int,int>> input_normals, output_normals;
    std::vector<std::pair<int, int>> ending;    // what ends on the bench: every table's used-up blocks, every outlet with nothing in it
    for (const auto& m : bench.machines) {
        auto& kind = bench.kinds.at(m.kind);
        kind.class_text = with_power(kind.class_text);
        register_kind(kinds, m.table_path, kind, name);
        const auto identity = name + "/" + m.placement;
        const int t = add_table_machine(h.top, canvas, kind, identity);
        table[m.placement] = t;
        design[m.placement] = &kind;
        // What it is set to: a saved canvas keeps no field, so its BIOS puts them in each time it comes on.
        FieldInitSettings start;
        auto values = kind.values;
        for (const auto& [field, value] : m.values) values[field] = value;
        const auto width = [&](const std::string& field) {
            std::uint64_t count = 0;
            return nodus_headless_module_object_field(canvas, t, field.c_str(), &count, nullptr) ? std::size_t(count) : 0u;
        };
        for (const auto& [field, value] : values)
            if (const auto count = width(field)) start.set(field, std::vector<double>(count, value));
        for (const auto& [field, list] : kind.vectors)
            if (const auto count = width(field)) start.set(field, std::vector<double>(list.begin(), list.begin() + std::ptrdiff_t(std::min(count, list.size()))));
        const auto rocker = rear_rocker(h, identity + "/chassis");
        std::vector<Row> board;
        if (rocker) board.push_back({"power_switch", switch_settings(*rocker)});
        board.insert(board.end(), {{"power_latch", rocker ? on_mains() : board_latch()},
                                   flow(h, "flow_break", "powered", 0), flow(h, "flow_if", "boot", 1),
                                   row_of("field_init", start), flow(h, "flow_end")});
        const auto photos = board_photos(h, identity, [&](const std::string& field) { return width(field) == 1; });
        if (!photos.states.empty() || std::ranges::any_of(h.lines_of("map_bench_scalar"), [&](auto& control) { return q(control) == identity; }))
            board.push_back(row_of("board_controls",photos));
        int at = 0;    // at the head of the table, before its Input rows: what these leave is not under the law's own results
        for (const auto& r : board) {
            load_tool(h, r.tool);
            char why[256]{};
            if (nodus_headless_insert_row(canvas, t, at, h.tool_ids[r.tool].c_str(), why, sizeof(why)) != at ||
                (!r.settings.empty() && !nodus_headless_set_row_state(canvas, t, at, r.settings.data(), r.settings.size())))
                throw std::runtime_error(identity + ": its power board's " + r.tool + ": " + why);
            ++at;
        }
        ending.push_back({t, pin(h.row(canvas, t, "tensor_returns"), 0)});
        if (!nodus_headless_set_module_exec_mode(canvas, t, 3)) throw std::runtime_error(identity + ": cannot run on its own");
    }
    std::set<std::pair<std::string, std::string>> fed, led;    // sockets with a lead in them
    for (const auto& c : bench.cables) {
        const int from = machine_contact(*design.at(c.from), c.from_socket), to = machine_contact(*design.at(c.to), c.to_socket);
        if (from < 0 || to < 0) throw std::runtime_error(name + ": a lead without its sockets: " + c.from + "/" + c.from_socket + " > " + c.to + "/" + c.to_socket);
        edge(canvas, table.at(c.from), from, table.at(c.to), to, fifo);
        fed.insert({c.to, c.to_socket});
        led.insert({c.from, c.from_socket});
    }
    if (!(bench.rate > 0.)) throw std::runtime_error(name + ": invalid sample rate");
    bool has_clock = false;
    for (const auto& m : bench.machines) {
        const int machine = table.at(m.placement);
        std::vector<int> open;    // sockets with nothing in them
        for (const auto& [socket, field] : design.at(m.placement)->inputs) {
            (void)field;
            const int contact = machine_contact(*design.at(m.placement), socket);
            if (!nodus_headless_set_port_empty(canvas, machine, contact, nodus::kPortEmptyWait)) throw std::runtime_error(name + ": " + socket + " does not wait for its block");
            if (!fed.contains({m.placement, socket})) open.push_back(contact);
        }
        if (open.empty()) continue;
        has_clock = true;
        const auto instrument = name + "/" + m.placement;
        if (open.size() > 64) throw std::runtime_error(instrument + ": too many sockets for its sample clock");
        // Each instrument clocks its own empty inputs. A scope waiting for its
        // first signal must not stop the generator from receiving its blocks.
        Layout clock, crystal;
        clock.work.push_back({"timing_system_clock", {}});
        crystal.work.push_back(row_of("tone_sample_clock", ToneSampleClockSettings{double(bench.frame) / bench.rate, std::int32_t(open.size())}));
        int clock_row = 0, crystal_row = 0;
        const int clock_table = board(h, canvas, instrument + "/clock", cls("BenchClock"), clock, &clock_row);
        const int crystal_table = board(h, canvas, instrument + "/crystal", cls("BenchCrystal"), crystal, &crystal_row);
        edge(canvas, clock_table, pin(clock_row, 0), crystal_table, pin(crystal_row, 0), bytes_fifo(sizeof(double), 2));
        constexpr std::size_t mint_wires = 8;
        for (std::size_t first = 0; first < open.size(); first += mint_wires) {
            MintSettings mint;
            mint.dtype = NODUS_DTYPE_F64;
            mint.rank = 1;
            mint.shape = {bench.frame, 0, 0, 0};
            mint.depth = 4;
            Layout rows;
            rows.work.push_back(row_of("tensor_mint", mint));
            int mint_row = 0;
            const int mint_table = board(h, canvas, instrument + "/silence " + std::to_string(first / mint_wires + 1), cls("BenchSilence"), rows, &mint_row);
            for (std::size_t k = first; k < std::min(open.size(), first + mint_wires); ++k) {
                edge(canvas, crystal_table, pin(crystal_row, 1 + int(k)), machine, open[k], fifo);
                input_normals[{machine, open[k]}] = {crystal_table, pin(crystal_row, 1 + int(k))};
                edge(canvas, mint_table, pin(mint_row, 1 + int(k - first)), crystal_table, pin(crystal_row, 1 + int(open.size() + k)), fifo);
            }
        }
    }
    if (!has_clock) throw std::runtime_error(name + ": no open socket to keep the bench's time");
    for (auto& s : h.lines_of("map_phosphor")) {
        const auto owner = q(s), instrument = q(s), glsl = q(s);
        if (owner != name) continue;
        PhosphorScreenSettings screen;
        s >> screen.span >> screen.texels >> screen.frames >> screen.exposure >> screen.sweep_limit >> screen.graticule >> screen.round;
        screen.texel_call = q(s);
        screen.phosphor_call = q(s);
        std::size_t count = 0;
        s >> count;
        for (std::size_t k = 0; s && k < count && k < 64; ++k) { const auto field = q(s); double value{}; s >> value; screen.parameters.emplace_back(field, value); }
        if (s && !s.eof() && (s >> std::ws) && !s.eof()) {
            const auto shader = read_text(h.packaged(q(s)));
            if (shader.size() < 5 * sizeof(std::uint32_t) || shader.size() % sizeof(std::uint32_t))
                throw std::runtime_error(name + ": invalid scope SPIR-V");
            screen.tensor_shader.resize(shader.size() / sizeof(std::uint32_t));
            std::memcpy(screen.tensor_shader.data(), shader.data(), shader.size());
        }
        screen.functions = read_text(h.packaged(glsl));
        screen.sample_s = 1. / bench.rate;
        if (!s || !screen.valid() || !table.contains(instrument)) throw std::runtime_error(name + ": an invalid screen for " + instrument);
        Layout rows;
        rows.work.push_back(row_of("phosphor_screen", screen));
        int row = 0;
        const auto identity = name + "/" + instrument + " screen";
        const int t = board(h, canvas, identity, cls("PhosphorScreen"), rows, &row);
        if (!nodus_headless_set_module_exec_mode(canvas, t, 3)) throw std::runtime_error(identity + ": cannot run on its own");
        for (int k = 0; k < PhosphorScreenSettings::landings; ++k) {
            const int contact = machine_contact(*design.at(instrument), std::string("screen.") + PhosphorScreenSettings::landing[k]);
            if (contact < 0) throw std::runtime_error(instrument + " lands no " + PhosphorScreenSettings::landing[k]);
            const int landing = pin(row, k);
            edge(canvas, table.at(instrument), contact, t, landing, fifo);
            // The screen holds arrivals across runs and joins the eight columns itself.
            if (!nodus_headless_set_port_empty(canvas, t, landing, nodus::kPortEmptyAny))
                throw std::runtime_error(identity + ": cannot accept staggered phosphor inputs");
            led.insert({instrument, std::string("screen.") + PhosphorScreenSettings::landing[k]});
        }
        // A face is seen as it is now. A bench by itself has nobody behind it: its picture ends here, and is seen on its cable.
        const auto bound = std::ranges::any_of(h.lines_of("panel_screen"), [&](auto& face) {
            std::string glass, source;
            double skipped{};
            face >> std::quoted(glass);
            for (int i = 0; i < 13; ++i) face >> skipped;
            return face >> std::quoted(source) && source == "@" + identity + ".phosphor_screen:picture";
        });
        if (!bound) {
            if (h.house != h.top) port_out(canvas, t, pin(row, PhosphorScreenSettings::picture_pin), "screen", tensor_fifo(2, true));
            else ending.push_back({t, pin(row, PhosphorScreenSettings::picture_pin)});
        }
    }
    // An outlet with nothing in it still gives its signal, so it has a terminator. (An Output row without a cable takes nothing, and
    // the next outlet would send what was meant for it.)
    for (const auto& m : bench.machines)
        for (const auto& [socket, field] : design.at(m.placement)->outputs) {
            (void)field;
            if (!led.contains({m.placement, socket}))
                ending.push_back({table.at(m.placement), machine_contact(*design.at(m.placement), socket)});
        }
    // The terminators: a mint without a size to each, which frees what it is given.
    Layout ends;
    for (std::size_t k = 0; k < ending.size(); ++k) ends.work.push_back({"tensor_mint", {}});
    int end_row = 0;
    const int end_table = board(h, canvas, name + "/terminators", cls("BenchTerminators"), ends, &end_row);
    for (std::size_t k = 0; k < ending.size(); ++k) {
        edge(canvas, ending[k].first, ending[k].second, end_table, pin(end_row + int(k), 0), {8, 32, 0, nodus_headless_abstract_tensor_type_id(), 2, 16, 0});
        output_normals[ending[k]] = {end_table, pin(end_row + int(k), 0)};
    }
    for (auto& declaration : h.lines_of("map_bnc_stock")) {
        if (q(declaration) != name) continue;
        BenchCableStockSettings stock;
        if (!(declaration >> stock.item >> stock.remaining) || stock.item < 1 || !stock.remaining)
            throw std::runtime_error("Invalid stock for " + name);
        std::string descriptor;
        if (declaration >> stock.lead_m) {
            if (!(declaration >> stock.crimper >> stock.spool_m >> stock.ends >> std::quoted(descriptor)))
                throw std::runtime_error("Invalid wire factory stock for " + name);
            for (auto& mesh : h.lines_of("map_bnc_mesh")) {
                BenchCableMesh slot;
                if (!(mesh >> slot.first >> slot.capacity >> slot.origin[0] >> slot.origin[1] >> slot.origin[2]))
                    throw std::runtime_error("Invalid patch lead geometry reservation");
                stock.meshes.push_back(slot);
            }
            if (stock.meshes.empty()) throw std::runtime_error("No live jacket geometry for " + name);
        }
        for (auto& jack : h.lines_of("map_bnc_jack")) {
            if (q(jack) != name) continue;
            const auto placement = q(jack), socket = q(jack), flow = q(jack);
            if (!jack || !design.contains(placement) || (flow != "in" && flow != "out"))
                throw std::runtime_error("Invalid bench socket " + placement + "/" + socket);
            const auto& machine = *design.at(placement);
            const bool output = flow == "out";
            const auto& sockets = output ? machine.outputs : machine.inputs;
            const auto contact = machine_contact(machine, socket);
            if (contact < 0 || !std::ranges::any_of(sockets, [&](const auto& port) { return port.first == socket; }))
                throw std::runtime_error("The fitted socket has no matching machine contact: " + socket);
            const auto module = table.at(placement);
            const auto& normals = output ? output_normals : input_normals;
            const auto normal = normals.find({module,contact});
            stock.jacks.push_back({module, contact, normal == normals.end() ? -1 : normal->second.first,
                                   normal == normals.end() ? -1 : normal->second.second, std::uint8_t(output),
                                   std::uint8_t(normal == normals.end())});
            if (!descriptor.empty()) {
                auto& pose = stock.poses.emplace_back();
                for (auto& coordinate : pose)
                    if (!(jack >> coordinate) || !std::isfinite(coordinate)) throw std::runtime_error("Invalid BNC plug pose");
                int dress{};
                if (jack >> dress) {
                    if (dress<=0) throw std::runtime_error("Invalid BNC plug placement pose");
                    stock.plug_poses.push_back(dress);
                }
            }
        }
        if (stock.jacks.empty()) throw std::runtime_error(name + " has cable stock without sockets");
        if (!stock.plug_poses.empty()) {
            if (stock.plug_poses.size()!=stock.jacks.size()) throw std::runtime_error("Some BNC plugs have no placement pose");
            stock.attached.resize(stock.jacks.size());
            const auto jack_index=[&](const std::string& placement,const std::string& socket,bool output) {
                const int module=table.at(placement), contact=machine_contact(*design.at(placement),socket);
                return std::ranges::find_if(stock.jacks,[&](const auto& jack) {
                    return jack.module==module && jack.contact==contact && bool(jack.output)==output;
                });
            };
            for (const auto& wire : bench.cables) {
                const auto from=jack_index(wire.from,wire.from_socket,true), to=jack_index(wire.to,wire.to_socket,false);
                if (from!=stock.jacks.end() && to!=stock.jacks.end())
                    stock.prewired.push_back({std::uint32_t(from-stock.jacks.begin()),std::uint32_t(to-stock.jacks.begin())});
            }
            if (stock.prewired.size()>stock.meshes.size()) throw std::runtime_error("Missing jacket slots for preconnected BNC leads");
        }
        // The cable and its plugs are passive. Aim and custody arrive from the
        // powered control and inventory machines on their own wires.
        const int patch_table = h.table(canvas, name + "/Cable stock");
        const int patch_row = h.row(canvas, patch_table, "bench_cable_stock", saved(stock));
        if (!stock.plug_poses.empty()) {
            auto walkers=h.lines_of("map_walk_board");
            if (walkers.size()!=1) throw std::runtime_error("The fitted plugs need a walk board");
            h.cable("@"+name+"/Cable stock.bench_cable_stock:fitted plugs > @"+q(walkers.front())+".walk_collide:edits",
                    "bytes "+std::to_string(sizeof(WalkEdit))+" slots 32 empty skip");
        }
        const int hook = nodus_headless_declare_canvas_port(canvas, "bench_patch", GP_CANVAS_PORT_HOOK, 0);
        if (hook < 0) throw std::runtime_error("Cannot declare " + name + "'s patch hook");
        edge(canvas, patch_table, pin(patch_row, 2), root_of(canvas), hook, tensor_fifo(4));
        edge(canvas, root_of(canvas), hook, patch_table, pin(patch_row, 3), tensor_fifo(4));
        const auto arrivals = descriptor.empty() ? nodus::kPortEmptyAny : nodus::kPortEmptySkip;
        for (const int inlet : {0, 1, 3})
            if (!nodus_headless_set_port_empty(canvas, patch_table, pin(patch_row, inlet), arrivals))
                throw std::runtime_error("Cannot clock " + name + "'s cable stock");
        if (!nodus_headless_set_module_empty_input(canvas, patch_table, descriptor.empty()))
            throw std::runtime_error("Cannot run " + name + "'s cable stock");
        if (!descriptor.empty()) {
            auto power = h.lines_of("map_bench_factory_power");
            if (power.size() != 1) throw std::runtime_error("The wire factory needs a power circuit");
            q(power.front()); q(power.front());
            const auto identity = q(power.front());
            if (identity.empty()) throw std::runtime_error("The cable relaxer is missing its wire factory");
            const auto source = h.packaged(descriptor);
            const auto tool = deploy_chip(h, source, source.parent_path() / "wire-factory-modules",
                                          identity + "/Cable relaxer", true);
            auto* factory = h.machine(h.top, identity);
            Layout firmware;
            firmware.inputs = firmware.outputs = 1;
            firmware.rocker = rear_rocker(h, identity).value_or(true);
            firmware.power_before_input = true;
            firmware.work.push_back({tool, {}});
            const auto solver = board(h, factory, identity + "/Cable relaxer", cls("WireFactoryRelaxer"), firmware);
            if (!nodus_headless_set_port_empty(factory, solver, 0, nodus::kPortEmptyWait) ||
                !nodus_headless_set_module_exec_mode(factory, solver, 3))
                throw std::runtime_error("Cannot clock the wire factory's cable relaxer");
            const auto fifo = tensor_fifo(2);
            char why[256]{};
            if (nodus_headless_connect_across(canvas, patch_table, pin(patch_row, 5), factory, solver, 0,
                                             "cable_work", &fifo, why, sizeof(why)) < 0 ||
                nodus_headless_connect_across(factory, solver, 1, canvas, patch_table, pin(patch_row, 6),
                                             "cable_receipt", &fifo, why, sizeof(why)) < 0 ||
                !nodus_headless_set_port_empty(canvas, patch_table, pin(patch_row, 6), nodus::kPortEmptySkip))
                throw std::runtime_error(std::string("Cannot wire the cable relaxer: ") + why);
            const auto raster = h.raster_board();
            if (raster.empty()) throw std::runtime_error("The wire factory needs a live geometry receiver");
            h.cable("@"+name+"/Cable stock.bench_cable_stock:jacket mesh > @"+raster+".phong_raster:28",
                    "bytes 8 slots 4 type abstract-tensor dtype 16 empty skip");
        }
    }
}

// ---- the Resident rack and the SpeakToMe Bridge --------------------------------------------------------------------------------
void lay_resident(HouseBuild& h) {
    std::string resident_board, projector_board, bridge_card;
    std::int64_t bridge_ip = 0;
    int bridge_port = 0;
    for (auto& s : h.lines_of("map_resident_rack")) {
        resident_board = q(s);
        projector_board = q(s);
        bridge_card = q(s);
        if (!(s >> bridge_ip >> bridge_port)) throw std::runtime_error("Invalid placed Resident rack");
    }
    if (resident_board.empty()) return;
    using Order = std::array<double, 6>;
    using Receipt = std::array<double, 8>;
    int resident_table = -1, resident_row = -1;
    auto* resident = h.machine(h.house, resident_board, &resident_table, &resident_row);
    auto* avatar = h.machine(h.house, projector_board);

    // The Avatar Projector: each Resident receipt in, the Resident's body pose out to Walk / Collide.
    {
        Layout spec;
        studio::machines::AvatarProjectorSettings projector;
        auto bodies=h.lines_of("map_avatar_pose");
        if(!bodies.empty()) {
            auto occupancy=h.lines_of("map_occupancy");
            std::size_t capacity{};
            if(occupancy.size()!=1 || !(occupancy.front()>>capacity) || capacity==0 || capacity>4096)
                throw std::runtime_error("Invalid avatar occupant capacity");
            projector.poses.resize(capacity);
            for(auto& body:bodies) {
                std::size_t slot{}; std::int32_t pose{};
                if(!(body>>slot>>pose) || slot>=capacity || pose<=0 || projector.poses[slot])
                    throw std::runtime_error("Invalid authored avatar pose");
                projector.poses[slot]=pose;
            }
            for(auto& body:h.lines_of("map_avatar_guest_pose")) {
                std::size_t slot{},variant{};
                std::int32_t pose{};
                if(!(body>>slot>>variant>>pose) || slot>=capacity || !projector.poses[slot] || variant>=256 || pose<=0)
                    throw std::runtime_error("Invalid authored guest body pose");
                if(projector.guest_poses.size()<(variant+1)*capacity)
                    projector.guest_poses.resize((variant+1)*capacity);
                auto& guest=projector.guest_poses[variant*capacity+slot];
                if(guest)throw std::runtime_error("Duplicate authored guest body pose");
                guest=pose;
            }
            for(std::size_t i=0;i<projector.guest_poses.size();++i)
                if(bool(projector.guest_poses[i])!=bool(projector.poses[i%capacity]))
                    throw std::runtime_error("Incomplete authored guest roster");
            auto ids=projector.poses;
            ids.insert(ids.end(),projector.guest_poses.begin(),projector.guest_poses.end());
            std::ranges::sort(ids);
            if(std::adjacent_find(ids.begin(),ids.end(),[](int a,int b){return a>0 && a==b;})!=ids.end())
                throw std::runtime_error("Avatar bodies must have independent poses");
        }
        spec.work.push_back(row_of("avatar_projector",projector));
        int first = 0;
        const int t = board(h, avatar, "Avatar Projector board", cls("AvatarProjector"), spec, &first);
        port_in(avatar, "pose", t, pin(first, 0), bytes_fifo(sizeof(Receipt), 4));
    }
    // The Resident's own boundary: an order out to Walk / Collide and its receipt back, each past its local pair.
    {
        const int local_order = declare(resident, "local_order", true), order = declare(resident, "order", false);
        const int receipt = declare(resident, "receipt", true), local_receipt = declare(resident, "local_receipt", false);
        edge(resident, root_of(resident), local_order, root_of(resident), order, bytes_fifo(sizeof(Order), 4));
        edge(resident, root_of(resident), receipt, root_of(resident), local_receipt, bytes_fifo(sizeof(Receipt), 4));
    }
    // The SpeakToMe Bridge: its I/O row (an If), the board's Python service, and the End, in Free mode.
    std::string service_board, service_schema, service_descriptor;
    for (auto& s : h.lines_of("map_resident_service")) {
        service_board = q(s);
        service_schema = q(s);
        service_descriptor = q(s);
    }
    if (service_board.empty()) return;
    auto* service = h.machine(h.house, service_board);
    const auto schema = read_text(h.packaged(service_schema));
    if (schema.empty()) throw std::runtime_error("Cannot read the SpeakToMe service schema " + service_schema);
    const auto descriptor = h.packaged(service_descriptor);
    const auto chip = deploy_chip(h, descriptor, h.built(descriptor.parent_path()) / "module_library", "the SpeakToMe Bridge");
    Layout spec;
    spec.work.push_back(row_of("speaktome_bridge_io", studio::machines::SpeakToMeBridgeSettings{bridge_ip, bridge_port}));
    spec.work.push_back({chip, {}});
    spec.work.push_back(flow(h, "flow_end"));
    int first = 0;
    const int t = board(h, service, "SpeakToMe service board", with_power(schema), spec, &first);
    if (!nodus_headless_set_module_exec_mode(service, t, 3)) throw std::runtime_error("Cannot run the SpeakToMe service board in Free mode");
    port_in(service, "request", t, pin(first, 0), tensor_fifo(4));
    port_out(service, t, pin(first, 1), "response", tensor_fifo(4));
    port_out(service, t, pin(first, 2), "route_request", bytes_fifo(sizeof(studio::machines::RestOrder), 4));
    port_in(service, "route_reply", t, pin(first, 3), bytes_fifo(sizeof(studio::machines::RestOrder), 4));
    // The Resident's service pair past its boundary, then the cables to the Bridge, which are the house's (map_cable).
    const int local_request = declare(resident, "local_service_request", true), request = declare(resident, "service_request", false);
    const int response = declare(resident, "service_response", true), local_response = declare(resident, "local_service_response", false);
    edge(resident, root_of(resident), local_request, root_of(resident), request, tensor_fifo(4));
    edge(resident, root_of(resident), response, root_of(resident), local_response, tensor_fifo(4));
    (void)resident_table;
    (void)resident_row;
    note("The Resident's order, receipt, avatar, service and hal cables (map_resident_cable) and the Bridge's work orders to its "
         "RestRoute card are the house's map_cable lines");
}

}  // namespace

void build_compute(HouseBuild& h) {
    Rack rack;
    const Compute compute = read_compute(h);
    const bool laid = !compute.rack.empty();
    if (laid) rack = lay_compute_rack(h, compute);
    lay_video(h, laid ? &rack : nullptr);
    lay_slime(h, laid ? &rack : nullptr);
    lay_view(h, rack);
    lay_avatar_circulation(h);
    lay_projectile_boards(h);
    Kinds kinds;
    lay_learning(h, kinds);
    lay_avatar_learning(h,kinds);
    lay_chicken_flock(h,kinds);
    lay_tones(h, kinds);
    lay_resident(h);
}

// Each planting (map_plants) is an object table whose lanes are its plants' segments: gather, the compiled law, bodies. It stands
// beside the table whose stock its plants follow, or on the map's own canvas.
void build_benches(HouseBuild& h) {
    Kinds kinds;
    for (auto& s : h.lines_of("map_bench")) {
        const auto name = q(s), file = q(s);
        if (!s || name.empty() || file.empty()) throw std::runtime_error("A bench needs its machine's name and its file");
        lay_bench(h, name, file, kinds);
    }
}

void build_plants(HouseBuild& h) {
    std::string dll, entry, walker;
    std::vector<std::string> inputs, outputs;
    for (auto& line : h.lines_of("map_plant_law")) {
        std::size_t in{}, out{};
        line >> std::quoted(dll) >> std::quoted(entry) >> in >> out;
        for (std::string name; inputs.size() + outputs.size() < in + out && line >> std::quoted(name);) (inputs.size() < in ? inputs : outputs).push_back(name);
        if (!line || inputs.size() != in || outputs.size() != out) throw std::runtime_error("Invalid plant law");
    }
    for (auto& line : h.lines_of("map_walk_board")) line >> std::quoted(walker);
    std::map<std::string, PlantSettings> plantings;
    for (auto& line : h.lines_of("map_plant_segment")) {
        // <planting> <plant> <agent>, then the segment: <parent> <stem pose> <leaf pose> <base> <tip> <droop> <vigor> <stem> <leaf>
        std::string owner;
        std::uint64_t plant{};
        std::int64_t agent{};
        PlantSettings::Segment s;
        line >> std::quoted(owner) >> plant >> agent >> s.parent >> s.stem_pose >> s.leaf_pose;
        for (auto* v : {&s.base, &s.tip, &s.droop}) for (double& x : *v) line >> x;
        line >> s.vigor >> s.stem >> s.leaf;
        auto& to = plantings[owner];
        if (line && plant == to.plants.size()) to.plants.push_back({to.segments.size(), 0, agent});
        if (!line || plant + 1 != to.plants.size()) throw std::runtime_error("Invalid plant segment of " + owner);
        ++to.plants.back().count;
        to.segments.push_back(s);
    }
    for (auto& line : h.lines_of("map_plants")) {
        std::string owner, stock;
        line >> std::quoted(owner);
        auto& settings = plantings[owner];
        line >> settings.interval >> settings.days_per_second >> settings.shade >> settings.tended >> std::quoted(stock) >> settings.world >>
            settings.grown >> settings.least >> settings.buried >> settings.yard_z >> settings.yard_drop;
        for (double& x : settings.origin) line >> x;
        if (!line || !settings.valid() || stock.empty() != (settings.world == 0) || dll.empty() || walker.empty())
            throw std::runtime_error("Invalid planting " + owner);
        NodusHeadlessGraph* canvas = h.house;
        if (!stock.empty() && nodus_headless_find_place(h.top, ("@" + stock.substr(0, stock.rfind('.'))).c_str(), &canvas) < 0)
            throw std::runtime_error(owner + ": no stock at " + stock);
        const int table = h.table(canvas, owner);
        h.table_class(canvas, table, "nodus.table-class.v1\nclass Plants\n" + settings.fields());
        h.row(canvas, table, "plant_in", saved(settings));
        h.flow(canvas, table, "flow_if", "plant_cycle", 1);
        const auto law = law_row("nodus.machine.plant_segment", h.packaged(dll).string(), entry, std::uint32_t(settings.size() / PlantSettings::lanes),
                                 inputs, [&] { std::vector<bool> own; for (const auto& n : inputs) own.push_back(n != "dt" && n != "light" && n != "warmth"); return own; }(),
                                 outputs, PlantSettings::lanes);
        h.row(canvas, table, law.tool, law.settings);
        h.flow(canvas, table, "flow_end");
        h.row(canvas, table, "plant_out", saved(settings));
        if (!nodus_headless_set_module_empty_input(canvas, table, 1)) throw std::runtime_error("Cannot clock " + owner);
        if (!stock.empty()) h.cable("@" + stock + " > @" + owner + ".plant_in:world", "bytes 8 slots 2 type abstract-tensor dtype 16 empty skip");
        if (h.has("map_heavens"))
            h.cable("@Heavens.heavens_ephemeris_out:environment state > @" + owner + ".plant_in:environment",
                    "bytes " + std::to_string(sizeof(EnvironmentReading)) + " slots 2 keep 1 empty skip");
        h.cable("@" + owner + ".plant_out:plant poses > @" + walker + ".walk_collide:edits",
                "bytes " + std::to_string(sizeof(WalkEdit)) + " slots 256 empty skip");
    }
}

}  // namespace house_build

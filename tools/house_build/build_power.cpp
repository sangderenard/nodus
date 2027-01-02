// build_power: the estate backbone (map_mv_backbone, map_mv_city, map_mv_serves), the power machine of every building
// (the scene's house_power_* lines), the generator card, the estate plant and the energy controller.
//
// What the shell's boot_estate_backbone, boot_house_power, boot_generator_card, boot_plant and boot_energy_controller
// built in process, laid once as machines (a canvas row holding the machine's own canvas) in the House canvas, each with
// its work table, its class, its power board and its rows; and the cables those boots laid themselves.
//
//   City service        City service work           power board | city_service
//   Estate backbone     Estate backbone work        power board | estate_backbone_in | flow_if backbone_changed |
//                                                   the solve (CPU law row) | flow_end | estate_backbone_out
//   <Building> power    <Building> power work       power board | the house_power_* rows with the law rows between
//                                                   them (the order is house_power_core.cpp's opening comment)
//   <board> machine     <board>                     generator card: power board | timing card | Python chip |
//                                                   generator_link
//   <board> machine     <board>                     dyno cell: power board | timing card | board_controls | Python chip |
//                                                   dyno_readout
//   <board> machine     <board>                     estate plant: power board | timing card | plant_coupling | chip
//   <board> machine     <board>                     energy controller: power board | timing card | energy_link | chip
//
// A board's timing card is board_timing_clock | flow_if sample_present | the card's law | flow_end | board_timing_card;
// the card's starting values are a BIOS field_init row. Nothing here steps anything.
#include "house_build.h"

#include "cpu_fabric_dispatch_tool.h"
#include "machine_table.h"

#include "house/board_timing_card.h"
#include "house/board_controls.h"
#include "house/dyno_readout.h"
#include "house/energy_link.h"
#include "house/estate_backbone.h"
#include "house/field_init.h"
#include "house/generator_link.h"
#include "house/house_power_core.h"
#include "house/plant_coupling.h"

#include <sstream>
#include <algorithm>
#include <cctype>
#include <iomanip>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace house_build {

namespace {
using namespace studio::machines;
using house_power_layout::fields;
using house_power_layout::law_columns;
using Model = HousePowerModel;

// ---- text -------------------------------------------------------------------------------------------------------------
std::string quoted_word(std::istringstream& s) {
    std::string word;
    s >> std::quoted(word);
    return word;
}

// An identity-safe name: no '|', '>', ':' or '@'.
std::string identity_of(std::string name) {
    for (auto& c : name)
        if (c == '|' || c == '>' || c == ':' || c == '@') c = '_';
    return name;
}
std::string class_name(const std::string& name) {
    std::string out;
    for (const auto c : name) out += std::isalnum(static_cast<unsigned char>(c)) ? c : '_';
    return out;
}

// A table class document taken apart: its identity and its field lines in order, by field name.
struct ClassText {
    std::string identity;
    std::vector<std::string> lines;
    std::set<std::string> names;
    static std::string field_name(const std::string& line) {
        std::istringstream s(line);
        std::string key, name;
        s >> key;
        s >> std::ws;
        if (s.peek() == '"') s >> std::quoted(name);
        else s >> name;
        return name;
    }
    void add_line(const std::string& line) {
        const auto name = field_name(line);
        if (names.insert(name).second) lines.push_back(line);
    }
    void add(const std::string& name, const std::string& storage, std::uint64_t count) {
        add_line("field " + name + " " + storage + " " + std::to_string(count ? count : 1));
    }
    void power_board() {
        add("powered", "int64", 1);
        add("boot", "int64", 1);
    }
    void merge(const std::string& text) {
        std::istringstream in(text);
        for (std::string line; std::getline(in, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.rfind("field ", 0) == 0) add_line(line);
        }
    }
    static ClassText parse(const std::string& text, const std::string& fallback) {
        ClassText out;
        out.identity = fallback;
        std::istringstream in(text);
        for (std::string line; std::getline(in, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.rfind("class ", 0) == 0) out.identity = line.substr(6);
        }
        out.merge(text);
        return out;
    }
    std::string str() const {
        std::string out = "nodus.table-class.v1\nclass " + identity + "\n";
        for (const auto& line : lines) out += line + "\n";
        return out;
    }
};

std::string read_text(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot read " + path.string());
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

// A cable's contract text: the packet bytes, its slots, and whether it keeps only the newest (the latest of a boundary).
std::string contract(std::size_t bytes, int slots, bool latest) {
    return "bytes " + std::to_string(bytes) + " slots " + std::to_string(slots) + " keep " +
           std::to_string(latest ? slots : 0) + " type -1 layout 2 dtype 0 backend cpu";
}

// ---- law rows ---------------------------------------------------------------------------------------------------------
std::uint64_t program_counter = 100;   // carried between stages (carry_power)
std::uint64_t next_program() {
    return program_counter++;
}

// The settings of a CPU law row in object mode: one packet of one step over the table's fields `columns`, the first
// `inputs` of them the law's inputs, the rest its outputs.
Bytes law_row(const std::string& id, const std::string& dll, const std::string& entry,
              const std::vector<std::string>& columns, std::size_t inputs,
              const std::vector<std::pair<std::string, std::string>>& passthrough = {}) {
    nodus::gpu::CpuLawSettings law;
    law.id = id;
    law.dll = dll;
    law.entry = entry;
    law.batch = 1;
    law.steps = 1;
    law.program_id = next_program();
    law.layout = {};
    law.layout.kind = nodus::gpu::CpuLawLayout::Kind::Law;
    for (std::size_t k = 0; k < columns.size(); ++k)
        (k < inputs ? law.layout.inputs : law.layout.outputs).push_back(std::uint32_t(k));
    law.columns = columns;
    law.passthrough = passthrough;
    return saved(law);
}

// ---- the machines -------------------------------------------------------------------------------------------------------
// A machine of one work table: its canvas, the table, its class (the power board's fields first) set. rows follow.
struct Seat {
    NodusHeadlessGraph* canvas = nullptr;
    int table = -1, holder = -1, holder_row = -1;
    std::string place;   // "@<identity>": the work table, as a cable names it
};
Seat seat(HouseBuild& h, const std::string& machine_name, const std::string& table_name, const ClassText& cls) {
    Seat s;
    s.canvas = h.machine(h.house, machine_name, &s.holder, &s.holder_row);
    s.table = h.table(s.canvas, table_name);
    h.table_class(s.canvas, s.table, cls.str());
    s.place = "@" + table_name;
    return s;
}

// The machine's own canvas port, taken up by its holder row.
void expose(HouseBuild& h, Seat& s, const std::string& name, bool in, int row, int pin, std::size_t bytes, int slots,
            bool latest) {
    const auto contact = nodus_headless_declare_canvas_port(s.canvas, name.c_str(), in ? 1 : 0, 1);
    const auto root = nodus_headless_canvas_root_module(s.canvas);
    if (contact < 0 || root < 0) throw std::runtime_error("Cannot expose the port " + name);
    const auto inner = GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE + pin;
    const GP_CanvasEdgeDesc ends = in ? GP_CanvasEdgeDesc{root, contact, s.table, inner}
                                      : GP_CanvasEdgeDesc{s.table, inner, root, contact};
    const auto edge = nodus_headless_add_edge(s.canvas, &ends, 0);
    const NodusHeadlessFifoConfig fifo{std::int32_t(bytes), slots, latest ? slots : 0, -1, 2, 0, 0};
    if (edge < 0 || !nodus_headless_configure_edge_fifo(s.canvas, edge, &fifo))
        throw std::runtime_error("Cannot wire the port " + name);
    nodus_headless_row_canvas(h.house, s.holder, s.holder_row);   // the holder row takes up the port declared
}

std::string at(const Seat& s, int row, const std::string& port) { return s.place + "." + std::to_string(row) + ":" + port; }

// What a board's timing card needs (the card's law and the starting values it is set up with), from the packaged room
// timing product (map_room_timing).
struct TimingCard {
    nodus::machine::MachineTable design;
    ClassText fields;
};
const TimingCard& timing_card_design(HouseBuild& h) {
    static std::map<const HouseBuild*, TimingCard> cache;
    auto& card = cache[&h];
    if (!card.design.stages.empty()) return card;
    auto lines = h.lines_of("map_room_timing");
    if (lines.empty()) throw std::runtime_error("A board's timing card needs the house clock (map_room_timing)");
    auto& s = lines.front();
    quoted_word(s);   // the clock board
    quoted_word(s);   // the room card
    quoted_word(s);   // the room
    const auto product = quoted_word(s);
    std::string error;
    if (!nodus::machine::read_machine_table(h.packaged(product).string(), card.design, &error) ||
        card.design.frame != 1 || card.design.stages.size() != 1)
        throw std::runtime_error("Cannot read the room timing card's table: " + error);
    card.fields = ClassText::parse(card.design.class_text, "TimingCard");
    return card;
}

// The columns of the card's law, as fields of the board's table: a bound column is the board's field it names.
std::set<std::string> card_columns(const TimingCard& card) {
    const auto& stage = card.design.stages.front();
    std::set<std::string> columns;
    for (const auto& c : stage.inputs) {
        const auto it = stage.bind.find(c.name);
        columns.insert(it == stage.bind.end() ? c.name : it->second);
    }
    for (const auto& c : stage.outputs) columns.insert(c.name);
    return columns;
}

// A board's timing card, part one: the card's fields join the board's class, and the card's starting values (what its
// law starts from) are a BIOS row, so they are put in the fields each time the board comes on.
void prepare_card(HouseBuild& h, ClassText& cls, std::vector<std::pair<std::string, Bytes>>& bios) {
    const auto& card = timing_card_design(h);
    cls.merge(card.fields.str());
    for (const char* name : {"sample_present", "clock_seconds", "opportunity_index", "run", "elapsed"})
        cls.add(name, "float64", 1);
    const auto columns = card_columns(card);
    FieldInitSettings init;
    for (const auto& [name, value] : card.design.values)
        if (columns.contains(name)) init.set_one<double>(name, value);
    for (const auto& [name, values] : card.design.vectors)
        if (columns.contains(name)) init.set<double>(name, values);
    if (!init.entries.empty()) bios.emplace_back("field_init", saved(init));
}

// Part two, the rows ahead of the board's chip: board_timing_clock | flow_if sample_present | the card's law | flow_end |
// board_timing_card. Returns the clock row, the row whose pin 0 ("room clock") the board's room clock arrives on.
int lay_card(HouseBuild& h, NodusHeadlessGraph* canvas, int table, const std::string& identity,
             const std::string& step_field) {
    const auto& card = timing_card_design(h);
    const auto& stage = card.design.stages.front();
    nodus::gpu::CpuLawSettings law;
    law.id = "nodus.house.board_timing." + identity;
    law.dll = stage.dll;
    law.entry = stage.entry;
    law.batch = stage.batch;
    law.steps = stage.steps;
    law.program_id = next_program();
    law.layout = {};
    law.layout.kind = nodus::gpu::CpuLawLayout::Kind::Law;
    const auto field = [&](const std::string& column) {
        const auto it = stage.bind.find(column);
        return it == stage.bind.end() ? column : it->second;
    };
    for (const auto& c : stage.inputs) {
        law.layout.inputs.push_back(c.buffer);
        law.columns.push_back(field(c.name));
        if (c.role == "sample") law.layout.per_sample.push_back(c.buffer);
    }
    for (const auto& c : stage.outputs) {
        law.layout.outputs.push_back(c.buffer);
        law.columns.push_back(c.name);
        law.layout.per_sample.push_back(c.buffer);
    }
    law.layout.state = stage.state;
    const int clock = h.row(canvas, table, "board_timing_clock");
    h.flow(canvas, table, "flow_if", "sample_present", 1);
    h.row(canvas, table, "cpu_fabric_dispatch", saved(law));
    h.flow(canvas, table, "flow_end");
    h.row(canvas, table, "board_timing_card", saved(BoardTimingCardSettings{step_field}));
    return clock;
}

// A Python chip from its descriptor (nodus_headless_deploy_python_row, target "best"), bound in the table.
int python_chip(HouseBuild& h, NodusHeadlessGraph* canvas, int table, const std::string& descriptor,
                const std::string& board) {
    // A chip is made once: a second card with the same chip binds the tool already deployed.
    static std::map<std::string, std::string> deployed;
    const auto path = h.packaged(descriptor).string();
    auto& tool = deployed[path];
    if (tool.empty()) {
        GP_PythonRowDeploymentReport report{};
        char id[1024]{};
        if (!nodus_headless_deploy_python_row(path.c_str(), "best", nullptr, nullptr, nullptr, nullptr, NODUS_REPO_ROOT,
                                              h.library.string().c_str(), &report, id, sizeof(id), nullptr, 0, nullptr, 0))
            throw std::runtime_error("Cannot deploy the Python chip on " + board);
        tool = id;
    }
    const int row = nodus_headless_bind_plugin_tool(canvas, table, tool.c_str());
    if (row < 0) throw std::runtime_error("Cannot put the Python chip of " + board + " in its table");
    return row;
}

// ---- the estate backbone -----------------------------------------------------------------------------------------------
struct Backbone {
    bool present = false;
    BackbonePackage package;
    std::vector<std::string> boundaries;
    Seat seat;
    int in_row = -1, out_row = -1;
    std::string place(int row, const std::string& port) const { return at(seat, row, port); }
    bool has(const std::string& boundary) const {
        return std::ranges::find(boundaries, boundary) != boundaries.end();
    }
    std::string norton_in(const std::string& boundary) const { return place(in_row, "norton " + boundary); }
    std::string volts_out(const std::string& boundary) const { return place(out_row, "volts " + boundary); }
};

Backbone lay_backbone(HouseBuild& h) {
    Backbone bb;
    auto packages = h.lines_of("map_mv_backbone");
    if (packages.empty()) return bb;
    const auto relative = quoted_word(packages.front());
    const auto path = h.packaged(relative);
    std::string error;
    if (!read_backbone_package(path.string(), bb.package, &error))
        throw std::runtime_error("Cannot read the estate backbone: " + error);
    bb.present = true;
    bb.boundaries = bb.package.boundaries();

    CityServiceSettings city;
    for (auto& s : h.lines_of("map_mv_city"))
        if (!(s >> city.line_kv >> city.short_circuit_mva >> city.x_over_r) || !(city.line_kv > 0.) ||
            !(city.short_circuit_mva > 0.))
            throw std::runtime_error("Invalid city service at the estate's service point");

    // The city at the service point.
    ClassText city_class;
    city_class.identity = "CityService";
    city_class.power_board();
    auto city_seat = seat(h, "City service", "City service work", city_class);
    h.power_board(city_seat.canvas, city_seat.table, latch_settings(3, 1., 0., 0), {});
    const int city_row = h.row(city_seat.canvas, city_seat.table, "city_service", saved(city));

    // The backbone: its package's buffers and the boundaries' nortons are the fields of its table.
    ClassText cls;
    cls.identity = "EstateBackbone";
    cls.power_board();
    cls.add("backbone_changed", "float64", 1);
    cls.add("recloser_open", "float64", 1);
    for (std::size_t k = 0; k < bb.package.buffers.size(); ++k)
        cls.add(bb.package.buffers[k], "float64", std::max<std::size_t>(bb.package.doubles[k], 1));
    for (const auto& boundary : bb.boundaries) {
        if (boundary == "recloser") continue;
        cls.add("norton_" + boundary, "float64", 12);
        cls.add("norton_" + boundary + "_have", "float64", 1);
    }
    bb.seat = seat(h, "Estate 12.47 kV backbone", "Estate backbone work", cls);
    auto* canvas = bb.seat.canvas;
    h.power_board(canvas, bb.seat.table, latch_settings(3, 1., 0., 0), {});
    bb.in_row = h.row(canvas, bb.seat.table, "estate_backbone_in", saved(bb.package));
    h.flow(canvas, bb.seat.table, "flow_if", "backbone_changed", 1);
    // The compiled solve: Y V = I on the real block form, in place over the package's buffers; the last buffer is the
    // law's output, the rest its inputs.
    const auto& pk = bb.package;
    const auto dll = (path.parent_path() / pk.library).string();
    h.row(canvas, bb.seat.table, "cpu_fabric_dispatch",
          law_row("nodus.house.estate_backbone.solve", dll, pk.entry, pk.buffers, pk.buffers.size() - 1));
    h.flow(canvas, bb.seat.table, "flow_end");
    bb.out_row = h.row(canvas, bb.seat.table, "estate_backbone_out", saved(bb.package));

    // The city's Norton on its wire into the backbone's first input: the wire keeps the newest pair.
    h.cable(at(city_seat, city_row, "norton") + " > " + bb.norton_in("city"), contract(sizeof(BoundaryNorton), 2, false));
    return bb;
}

// ---- the power of every building ------------------------------------------------------------------------------------
// The house's records, as the shell read them (HousePower::record).
struct PowerScene {
    Model whole;
    std::map<std::string, std::pair<std::string, std::string>> libraries;   // kernel -> library file, entry
    // kernel -> (output, input): an output its law gives as an input unchanged, with no buffer of its own
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> passthrough;
};

PowerScene read_power(HouseBuild& h) {
    PowerScene scene;
    auto& m = scene.whole;
    if (!h.has("house_power_kernel")) return scene;
    for (auto& s : h.lines_of("house_power_kernel")) {
        std::string id;
        s >> id;
        auto& law = scene.libraries[id];
        s >> std::quoted(law.first) >> std::quoted(law.second);
        (void)m.kernels[id];
    }
    for (auto& s : h.lines_of("house_power_input")) {
        std::string id, name;
        double value{};
        s >> id >> name >> value;
        m.kernels.at(id).inputs.push_back(name);
        m.state.try_emplace(name, value);
    }
    for (auto& s : h.lines_of("house_power_output")) {
        std::string id, name;
        s >> id >> name;
        m.kernels.at(id).outputs.push_back(name);
        m.state.try_emplace(name, 0.);
    }
    for (auto& s : h.lines_of("house_power_passthrough")) {
        std::string id, output, input;
        s >> id >> output >> input;
        if (!m.kernels.contains(id)) throw std::runtime_error("A power passthrough names no kernel: " + id);
        scene.passthrough[id].emplace_back(output, input);
        m.state.try_emplace(output, 0.);
    }
    for (auto& s : h.lines_of("house_power_service")) s >> m.service_rating;
    for (auto& s : h.lines_of("house_power_panel")) {
        std::string id, label;
        s >> id >> std::quoted(label);
        double geometry{};
        for (int k = 0; k < 9; ++k) s >> geometry;   // where the panel is aimed at: the shell's, not the machine's
        auto& panel = m.panels[id];
        panel.label = label;
        s >> panel.rating;
        if (!s) throw std::runtime_error("Invalid house power record house_power_panel");
    }
    for (auto& s : h.lines_of("house_power_direct")) {
        std::string id;
        s >> id;
        m.panels.at(id).service_only = true;
    }
    for (auto& s : h.lines_of("house_power_feeder")) {
        std::string id, label, panel, feed;
        double loop{};
        if (!(s >> std::quoted(id) >> std::quoted(label) >> std::quoted(panel) >> feed >> loop) ||
            (panel.empty() ? (feed != "off" || loop != 0.)
                           : (!m.panels.contains(panel) || m.panels.at(panel).service_only ||
                              (feed != "utility" && feed != "transfer" && feed != "service"))) ||
            !(loop >= 0.) || id.empty() ||
            std::ranges::find(m.feeders, panel, &Model::Feeder::panel) != m.feeders.end() ||
            std::ranges::find(m.feeders, id, &Model::Feeder::id) != m.feeders.end())
            throw std::runtime_error("Invalid generator room feeder " + id);
        Model::Feeder f;
        f.id = id;
        f.label = label;
        f.panel = panel;
        f.source = panel.empty() ? Model::Supply::off : feed == "transfer" ? Model::Supply::battery : Model::Supply::utility;
        f.switched = feed != "service";
        f.loop_ohm = loop;
        s >> std::quoted(f.gauge) >> std::quoted(f.insulation) >> f.length_m;
        m.feeders.push_back(std::move(f));
    }
    for (auto& s : h.lines_of("house_power_branch")) {
        Model::Breaker branch;
        s >> std::quoted(branch.id) >> std::quoted(branch.label) >> branch.panel >> std::quoted(branch.room) >>
            branch.feeder >> branch.rating >> branch.meter_w >> std::quoted(branch.card);
        const bool valid = m.feeders.empty()
            ? (branch.feeder == "transfer" || branch.feeder == "utility")
            : (m.panels.at(branch.panel).service_only && branch.feeder == "utility") ||
                  std::ranges::any_of(m.feeders, [&](const Model::Feeder& f) {
                      return f.id == branch.feeder && f.panel == branch.panel;
                  });
        if (!valid || !m.panels.contains(branch.panel) || !(branch.rating > 0) || !(branch.meter_w >= 0))
            throw std::runtime_error("Invalid house breaker " + branch.id);
        branch.card_w = branch.meter_w;
        m.branches.push_back(std::move(branch));
    }
    for (auto& s : h.lines_of("house_power_gfci")) {
        std::string id, kind;
        s >> std::quoted(id) >> kind;
        const auto branch = std::ranges::find(m.branches, id, &Model::Breaker::id);
        if (branch == m.branches.end() || (kind != "breaker" && kind != "outlet"))
            throw std::runtime_error("Unbound ground-fault protection " + id);
        branch->protection = kind == "outlet" ? Model::Protection::outlet : Model::Protection::breaker;
    }
    for (auto& s : h.lines_of("house_power_light")) {
        std::string name, id;
        s >> std::quoted(name) >> std::quoted(id);
        m.light_branches.emplace(name, id);
    }
    for (auto& s : h.lines_of("house_power_transformer")) {
        Model::Transformer unit;
        s >> std::quoted(unit.id) >> std::quoted(unit.room) >> std::quoted(unit.branch);
        double geometry{};
        for (int k = 0; k < 9; ++k) s >> geometry;
        s >> unit.rated_v >> unit.rated_a >> unit.efficiency >> std::quoted(unit.card);
        if (!s || !(unit.rated_v > 0.) || !(unit.rated_a > 0.) || !(unit.efficiency > 0. && unit.efficiency <= 1.))
            throw std::runtime_error("Invalid transformer " + unit.id);
        m.transformers.push_back(std::move(unit));
    }
    // The rack strips: a rack's parameters and outlets follow its line, in the scene's line order.
    for (const auto& [key, rest] : h.ordered) {
        std::istringstream s(rest);
        if (key == "house_power_rack") {
            auto& rack = m.racks.emplace_back();
            s >> std::quoted(rack.id) >> std::quoted(rack.branch);
        } else if (key == "house_power_rack_parameter" || key == "house_power_rack_outlet") {
            if (m.racks.empty()) throw std::runtime_error(key + " before any house_power_rack");
            auto& rack = m.racks.back();
            if (key == "house_power_rack_parameter") {
                std::string name;
                double value{};
                s >> std::quoted(name) >> value;
                rack.columns.emplace(name, value);
            } else {
                Model::Rack::Outlet outlet;
                s >> outlet.index >> std::quoted(outlet.owner) >> outlet.admittance;
                rack.outlets.push_back(std::move(outlet));
            }
        }
    }
    if (m.kernels.empty()) return scene;
    if (m.branches.empty() || !(m.service_rating > 0)) throw std::runtime_error("Incomplete house power service");
    for (const auto* id : {"start", "transfer", "feeder", "supply", "meter", "room"}) (void)m.kernels.at(id);
    if (!m.transformers.empty()) (void)m.kernels.at("transformer");
    for (const auto& [id, law] : m.kernels)
        if (law.inputs.empty() || law.outputs.empty()) throw std::runtime_error("Invalid house power kernel schema " + id);
    if (!m.racks.empty()) {
        (void)m.kernels.at("rack_strip");
        for (const auto& rack : m.racks)
            if (std::ranges::find(m.branches, rack.branch, &Model::Breaker::id) == m.branches.end())
                throw std::runtime_error("Rack has no room feed: " + rack.id);
    }
    return scene;
}

// One building's share of the house's records (HousePower::partition and ::machine): the whole-house indices of its own,
// in its machine's order. Building 0 is the house.
struct Building {
    std::string id;
    std::vector<int> branches, feeders, transformers, racks;
    std::vector<std::string> panels;
};
std::vector<Building> partition(const Model& m, const std::vector<std::string>& cans) {
    std::vector<Building> buildings(1);
    buildings[0].id = "house";
    for (const auto& id : cans) {
        const auto feeder = std::ranges::find(m.feeders, id, &Model::Feeder::id);
        if (feeder == m.feeders.end() || feeder->switched || feeder->panel.empty())
            throw std::runtime_error("No panel fed from its own can: " + id);
        buildings.push_back(Building{id, {}, {}, {}, {}, {}});
    }
    const auto owner = [&](const std::string& panel) {
        for (std::size_t k = 1; k < buildings.size(); ++k)
            if (std::ranges::find(m.feeders, buildings[k].id, &Model::Feeder::id)->panel == panel) return k;
        return std::size_t{0};
    };
    const auto branch_owner = [&](const std::string& id) {
        const auto branch = std::ranges::find(m.branches, id, &Model::Breaker::id);
        return branch == m.branches.end() ? std::size_t{0} : owner(branch->panel);
    };
    for (std::size_t i = 0; i < m.branches.size(); ++i) buildings[owner(m.branches[i].panel)].branches.push_back(int(i));
    for (std::size_t i = 0; i < m.feeders.size(); ++i)
        buildings[m.feeders[i].panel.empty() ? std::size_t{0} : owner(m.feeders[i].panel)].feeders.push_back(int(i));
    for (std::size_t i = 0; i < m.transformers.size(); ++i)
        buildings[branch_owner(m.transformers[i].branch)].transformers.push_back(int(i));
    for (std::size_t i = 0; i < m.racks.size(); ++i) buildings[branch_owner(m.racks[i].branch)].racks.push_back(int(i));
    for (const auto& [id, panel] : m.panels) {
        (void)panel;
        buildings[owner(id)].panels.push_back(id);
    }
    return buildings;
}
Model machine_of(const Model& whole, const Building& b, bool is_house) {
    Model part = whole;
    part.building = !is_house;
    part.branches.clear();
    part.feeders.clear();
    part.transformers.clear();
    part.racks.clear();
    part.panels.clear();
    for (const auto i : b.branches) part.branches.push_back(whole.branches[std::size_t(i)]);
    for (const auto i : b.feeders) part.feeders.push_back(whole.feeders[std::size_t(i)]);
    for (const auto i : b.transformers) part.transformers.push_back(whole.transformers[std::size_t(i)]);
    for (const auto i : b.racks) part.racks.push_back(whole.racks[std::size_t(i)]);
    for (const auto& id : b.panels) part.panels.emplace(id, whole.panels.at(id));
    return part;
}

// The generator card's seat, for the house power machine's wires to its link row.
struct GeneratorSeat {
    bool present = false;
    Seat seat;
    int link_row = -1;
};

void lay_house_power(HouseBuild& h, const Backbone& bb, const GeneratorSeat& generator) {
    auto scene = read_power(h);
    const auto& whole = scene.whole;
    if (whole.kernels.empty()) return;
    // A transformer is the boundary of every building's power: each building with its own can on the backbone gets its
    // own power machine below it; the house keeps the rest of the records.
    std::map<std::string, std::string, std::less<>> can_of;
    if (bb.present)
        for (auto& s : h.lines_of("map_mv_serves")) {
            const auto transformer = quoted_word(s);
            const auto building = quoted_word(s);
            if (transformer.empty() || building.empty()) throw std::runtime_error("Invalid estate transformer service");
            if (bb.has(transformer)) can_of[building] = transformer;
        }
    std::vector<std::string> own;
    for (const auto& feeder : whole.feeders)
        if (!feeder.switched && !feeder.panel.empty() && can_of.contains(feeder.id)) own.push_back(feeder.id);
    const auto buildings = partition(whole, own);

    // The sheet machines and panel-order server have mains-fed power boards. Their old power
    // connection used their exact rack outlet when present, else the receptacle branch in their room.
    // So has every machine whose rear rocker feeds tables that other stages lay (rocker_circuits).
    std::vector<HousePowerDelivery> board_deliveries;
    const auto deliver = [&](const std::string& board, const std::string& owner) {
        HousePowerDelivery delivery;
        delivery.board=board;
        for (const auto& rack : whole.racks)
            if (std::ranges::find(rack.outlets,owner,&Model::Rack::Outlet::owner)!=rack.outlets.end()) {
                delivery.branch=rack.branch;
                delivery.rack_owner=owner;
                break;
            }
        if (delivery.branch.empty()) {
            const auto room=owner.substr(0,owner.find('/'));
            const auto branch=std::ranges::find(whole.branches,room,&Model::Breaker::room);
            if (branch==whole.branches.end()) throw std::runtime_error("No power receptacle for "+delivery.board);
            delivery.branch=branch->id;
        }
        const auto existing = std::ranges::find(board_deliveries, board, &HousePowerDelivery::board);
        if (existing == board_deliveries.end())
            board_deliveries.push_back(std::move(delivery));
        else if (existing->branch != delivery.branch || existing->rack_owner != delivery.rack_owner)
            throw std::runtime_error("Conflicting mains supplies for " + board);
    };
    for (const char* key : {"map_sheet_motion","map_panel_order","map_assembler_job","map_freight_board","map_hal_panel","map_resident_rack","map_avatar_learning"})
        for (auto& line : h.lines_of(key)) {
            if (std::string_view(key)=="map_avatar_learning") quoted_word(line);   // the player's name, then its carrier
            const auto board=quoted_word(line);
            deliver(board,board.substr(0,board.rfind('/')));
        }
    for (auto& line : h.lines_of("map_dyno_cell")) {
        const auto board = quoted_word(line);
        const auto owner = board.substr(0, board.rfind('/'));
        if (rear_rocker(h, owner).has_value()) deliver(board, owner);
    }
    for (const auto& c : rocker_circuits(h)) deliver(c.board,c.owner);
    for (auto& line : h.lines_of("map_sodium_luminaire")) {
        HousePowerDelivery delivery;
        std::string profile;
        line >> std::quoted(delivery.board) >> std::quoted(profile) >> std::quoted(delivery.branch);
        if (!line || std::ranges::find(whole.branches,delivery.branch,&Model::Breaker::id)==whole.branches.end())
            throw std::runtime_error("No luminaire supply for "+delivery.board);
        board_deliveries.push_back(std::move(delivery));
    }

    for (std::size_t k = 0; k < buildings.size(); ++k) {
        const auto& building = buildings[k];
        const bool is_house = k == 0;
        auto part = machine_of(whole, building, is_house);
        std::vector<HousePowerDelivery> deliveries;
        for (const auto& d : board_deliveries)
            if (std::ranges::find(part.branches,d.branch,&Model::Breaker::id)!=part.branches.end()) deliveries.push_back(d);
        if (deliveries.size()>GP_CANVAS_ROW_PORT_STRIDE-4) throw std::runtime_error(building.id+": too many power outputs");
        // What the machine starts from, as its rows read it (house_power_core.cpp, deserialize).
        part.state["contract_limit_a"] = part.service_rating;
        part.state["gen_rpm"] = 0.;
        auto title = building.id + " power";
        if (title[0] >= 'a' && title[0] <= 'z') title[0] = char(title[0] - 'a' + 'A');
        const auto work = identity_of(title + " work");

        ClassText cls;
        cls.identity = "HousePower_" + class_name(building.id);
        cls.power_board();
        for (const auto& [name, count] : fields(part)) cls.add(name, "float64", count);
        auto s = seat(h, identity_of(title), work, cls);
        auto* canvas = s.canvas;
        const int table = s.table;
        // The machine's own start prep is its first turn (begin(), in house_power_in); nothing to do on coming on.
        h.power_board(canvas, table, latch_settings(3, 1., 0., 0), {});

        const auto structure = saved(HousePowerSettings{part});
        const auto prefix = "nodus.house.power." + class_name(building.id) + ".";
        int detector_rows = 0;
        const auto stage = [&](PowerStage which) {
            return h.row(canvas, table, house_power_layout::stage_names[int(which)], structure);
        };
        const auto law = [&](const std::string& kernel) {
            const auto found = part.kernels.find(kernel);
            if (found == part.kernels.end()) return -1;
            const auto& [library, entry] = scene.libraries.at(kernel);
            auto columns = law_columns(found->second, kernel);
            std::string id = prefix + kernel;
            if (kernel == house_power_layout::detector) id += "." + std::to_string(detector_rows++);
            return h.row(canvas, table, "cpu_fabric_dispatch",
                         law_row(id, h.packaged(library).string(), entry, columns, found->second.inputs.size(),
                                 scene.passthrough.contains(kernel) ? scene.passthrough.at(kernel)
                                                                    : std::vector<std::pair<std::string, std::string>>{}));
        };
        const auto detect = [&] {
            if (!part.kernels.contains(house_power_layout::detector)) return;
            h.flow(canvas, table, "flow_if", "power_detect_pending", 1);
            law(house_power_layout::detector);
            h.flow(canvas, table, "flow_end");
        };

        const int in_row = stage(PowerStage::in);
        detect();
        stage(PowerStage::detect_out);
        h.flow(canvas, table, "flow_if", "power_step_due", 1);
        stage(PowerStage::pre);
        h.flow(canvas, table, "flow_if", "power_house_side", 1);
        law("start");
        law("transfer");
        law("feeder");
        stage(PowerStage::supply_in);
        law("supply");
        stage(PowerStage::supply_out);
        h.flow(canvas, table, "flow_loop");
        stage(PowerStage::transformer_in);
        h.flow(canvas, table, "flow_break", "power_done_transformer", 1);
        law("transformer");
        stage(PowerStage::transformer_out);
        h.flow(canvas, table, "flow_end");
        h.flow(canvas, table, "flow_end");   // power_house_side
        h.flow(canvas, table, "flow_loop");
        stage(PowerStage::branch_in);
        h.flow(canvas, table, "flow_break", "power_done_branch", 1);
        detect();
        stage(PowerStage::branch_room_in);
        law("room");
        stage(PowerStage::branch_out);
        h.flow(canvas, table, "flow_end");
        h.flow(canvas, table, "flow_loop");
        stage(PowerStage::rack_in);
        h.flow(canvas, table, "flow_break", "power_done_rack", 1);
        law("rack_strip");
        stage(PowerStage::rack_out);
        h.flow(canvas, table, "flow_end");
        stage(PowerStage::close);
        h.flow(canvas, table, "flow_if", "power_meter_due", 1);
        law("meter");
        h.flow(canvas, table, "flow_end");
        stage(PowerStage::meter_out);
        h.flow(canvas, table, "flow_end");   // power_step_due
        stage(PowerStage::probe_in);
        detect();
        const int publish_row = h.row(canvas,table,house_power_layout::stage_names[int(PowerStage::publish)],
                                      saved(HousePowerSettings{part,deliveries}));
        // The powered boards are laid later. Their supply wires terminate at these named sockets
        // on the power machine's canvas, and build_offices completes the cables to each latch.
        for (std::size_t i=0;i<deliveries.size();++i)
            expose(h,s,deliveries[i].port(),false,publish_row,4+int(i),sizeof(double),2,true);

        // The game's hands in: the machine's own port "orders", which the shell publishes to.
        expose(h, s, "orders", true, in_row, 2, sizeof(HousePowerOrder), 64, false);

        // Its supply: its transformer's secondary on the estate backbone, and what it draws there back as a Norton.
        const std::string transformer = is_house ? "house-padmount" : can_of.at(building.id);
        if (bb.present) {
            if (!bb.has(transformer)) throw std::runtime_error("The estate backbone has no " + transformer);
            h.cable(bb.volts_out(transformer) + " > " + at(s, in_row, "service volts"),
                    contract(sizeof(BoundaryVolts), 2, true));
            h.cable(at(s, publish_row, "service norton") + " > " + bb.norton_in(transformer),
                    contract(sizeof(BoundaryNorton), 2, true));
        }
        // The house's small generator card on wires: its reading in, the run and demand back to it.
        if (is_house && generator.present) {
            h.cable(at(s, publish_row, "generator request") + " > " + at(generator.seat, generator.link_row, "request"),
                    contract(sizeof(GeneratorLinkRequest), 2, true));
            h.cable(at(generator.seat, generator.link_row, "reading") + " > " + at(s, in_row, "generator reading"),
                    contract(sizeof(GeneratorLinkReading), 2, true));
        }
        // The house's transfer switch blades and lamp-group levels are the Phong raster row's ports 27 and 33.
        if (is_house) {
            const std::string raster = h.raster_board();
            if (!raster.empty()) {
                const std::string frames = "bytes 8 slots 2 type abstract-tensor dtype 16 empty skip";
                h.cable(at(s, publish_row, "transfer throws") + " > @" + raster + ".phong_raster:27", frames);
                std::string light;
                for (auto& row : h.lines_of("map_compute_board")) {
                    std::string name,tool;
                    if (row >> std::quoted(name) >> std::quoted(tool) && tool=="nodus.studio.light") light=name;
                }
                // The renderer or the light board draws by them, and a room's own dimmers (the studio's) work from them.
                h.split("House power work", "house_power_publish", {"light levels"}, 8, true, true);
                const std::string levels = "@House power work.house_power_publish:light levels";
                if (!light.empty())
                    h.cable(levels + " > @" + light + ".light_in:10", frames);
                else h.cable(levels + " > @" + raster + ".phong_raster:33", frames);
            }
        }
    }
}

// ---- the generator card, the plant and the energy controller ----------------------------------------------------------
struct BoardLine {
    std::string board, schema, descriptor;
};
BoardLine read_board(std::istringstream& s, const char* what) {
    BoardLine line;
    s >> std::quoted(line.board) >> std::quoted(line.schema) >> std::quoted(line.descriptor);
    if (!s || line.board.empty()) throw std::runtime_error(std::string("Invalid ") + what);
    return line;
}

GeneratorSeat lay_generator_card(HouseBuild& h) {
    GeneratorSeat out;
    auto lines = h.lines_of("map_generator_card");
    if (lines.empty()) return out;
    const auto card = read_board(lines.front(), "generator card placement");
    auto cls = ClassText::parse(read_text(h.packaged(card.schema)), class_name(card.board));
    cls.power_board();
    std::vector<std::pair<std::string, Bytes>> bios;
    prepare_card(h, cls, bios);
    // The card's own board: the chip's period is its step. Its link row follows the chip.
    auto s = seat(h, identity_of(card.board + " machine"), identity_of(card.board), cls);
    h.power_board(s.canvas, s.table, latch_settings(3, 1., 0., 0), bios);
    lay_card(h, s.canvas, s.table, identity_of(card.board), "period_s");
    python_chip(h, s.canvas, s.table, card.descriptor, card.board);
    out.link_row = h.row(s.canvas, s.table, "generator_link");
    out.seat = s;
    out.present = true;
    return out;
}

// The garage's dyno cell (map_dyno_cell): Engine Sim on the desk console's own card. The console's controls are fields of
// its table: lay_control_desk sends a press to its board_controls row, which holds the field for the chip's one turn.
// The readout row draws the chip's readings; its picture leaves the machine on the port "screen".
void lay_dyno_cell(HouseBuild& h) {
    auto lines = h.lines_of("map_dyno_cell");
    if (lines.empty()) return;
    if (lines.size() != 1) throw std::runtime_error("The house declares more than one dyno cell");
    const auto card = read_board(lines.front(), "dyno cell card placement");
    // The card runs on the crystal fitted to it, as the machine tools' motion boards do.
    const auto timing = crystal_timing_product(h);
    const double crystal = board_crystal(h, card.board);
    if (timing.empty() || !(crystal > 0.))
        throw std::runtime_error(card.board + ": no timing-card product or fitted crystal");
    auto cls = ClassText::parse(timed_class(h, timing, read_text(h.packaged(card.schema))), class_name(card.board));
    cls.power_board();
    auto s = seat(h, identity_of(card.board + " machine"), identity_of(card.board), cls);
    // Use the same accepted settings as the desk monitor. The requested gear
    // can differ from the engaged gear, and a pull owns the controls.
    const std::map<std::string, DynoReading> readings{
        {"target", DynoReading::hold_rpm}, {"load", DynoReading::rear_brake_nm},
        {"front_load", DynoReading::front_brake_nm}, {"throttle", DynoReading::throttle},
        {"throttle_target", DynoReading::throttle_rpm}, {"gear", DynoReading::gear}};
    const auto signed_input = [&](const std::string& field) {
        return readings.contains(field) && std::ranges::find(cls.lines, "field " + field + " float64 1") != cls.lines.end();
    };
    if (rear_rocker(h, card.board.substr(0, card.board.rfind('/'))).has_value()) {
        // The BIOS clears the outstanding period and momentary pins on power-up.
        // Saved engine and hold spans still belong to the cell.
        FieldInitSettings init;
        init.set_one<double>("period_s", 0.);
        for (const auto& line : cls.lines) {
            std::istringstream field(line);
            std::string tag, name, storage;
            int count{};
            if (!(field >> tag >> name >> storage >> count) || tag != "field" || count != 1) continue;
            if (storage == "uint8") init.set_one<std::uint8_t>(name, 0);
            if (signed_input(name)) init.set_one<double>(name, 0.);
        }
        mains_board(h, s.canvas, s.table, card.board, {{"field_init", saved(init)}});
    } else {
        // Only the old all-button cards predate the wired supply.
        for (const auto& [name, lane] : readings)
            if (signed_input(name)) throw std::runtime_error(card.board + ": missing the fitted rear rocker");
        h.power_board(s.canvas, s.table, latch_settings(3, 1., 0., 0), {});
    }
    lay_timing_card(h, s.canvas, s.table, timing, "period_s", crystal);
    auto photos = board_photos(h, card.board, signed_input);
    for (std::size_t i = 0; i < photos.states.size(); ++i) {
        const auto& state = photos.states[i];
        const int lane = int(readings.at(state.field.data()));
        photos.measurement(i, "readings", lane, 0., (state.keys-1) * state.step);
    }
    h.row(s.canvas, s.table, "board_controls", saved(photos));
    python_chip(h, s.canvas, s.table, card.descriptor, card.board);
    const int readout = h.row(s.canvas, s.table, "dyno_readout");
    // Its monitor is drawn by the renderer when the package names one (panel_screen); a shell draws it otherwise.
    if (!h.has("panel_screen")) expose(h, s, "screen", false, readout, 0, 8, 2, false);
}

// The estate plant: its card, the coupling and the engine chip on one board, on the plant's pad-mount boundary.
struct PlantSeat {
    bool present = false;
    Seat seat;
    int coupling_row = -1;
};
PlantSeat lay_plant(HouseBuild& h, const Backbone& bb) {
    PlantSeat out;
    auto lines = h.lines_of("map_plant");
    if (lines.empty()) return out;
    auto& s = lines.front();
    const auto board = read_board(s, "estate plant");
    std::string room, transformer;
    PlantRating rating;
    s >> std::quoted(room) >> std::quoted(transformer) >> rating.rated_w >> rating.rated_hz >> rating.rated_phase_v;
    if (!s || !(rating.rated_w > 0.) || !(rating.rated_phase_v > 0.)) throw std::runtime_error("Invalid estate plant");
    if (!bb.present) throw std::runtime_error("The estate plant needs the estate backbone");
    if (!bb.has(transformer)) throw std::runtime_error("The estate backbone has no " + transformer);
    auto cls = ClassText::parse(read_text(h.packaged(board.schema)), class_name(board.board));
    cls.power_board();
    std::vector<std::pair<std::string, Bytes>> bios;
    prepare_card(h, cls, bios);
    auto seat_ = seat(h, identity_of(board.board + " machine"), identity_of(board.board), cls);
    h.power_board(seat_.canvas, seat_.table, latch_settings(3, 1., 0., 0), bios);
    // Its board: the timing card on the plant room's clock, then the coupling, then the engine chip. The card writes the
    // chip's period; the coupling puts what crosses the pad-mount into the chip's demand, ahead of its step.
    lay_card(h, seat_.canvas, seat_.table, identity_of(board.board), "period_s");
    out.coupling_row = h.row(seat_.canvas, seat_.table, "plant_coupling", saved(rating));
    python_chip(h, seat_.canvas, seat_.table, board.descriptor, board.board);
    out.seat = seat_;
    out.present = true;
    h.cable(bb.volts_out(transformer) + " > " + at(seat_, out.coupling_row, "pad-mount volts"),
            contract(sizeof(BoundaryVolts), 2, true));
    h.cable(at(seat_, out.coupling_row, "plant Norton") + " > " + bb.norton_in(transformer),
            contract(sizeof(BoundaryNorton), 2, true));
    return out;
}

// The energy controller: its card, the link and the strategy chip on one board, dispatching the plant from the
// backbone's meter and commanding the recloser; its reading leaves on the machine's own port "energy_state".
void lay_energy_controller(HouseBuild& h, const Backbone& bb, const PlantSeat& plant) {
    auto lines = h.lines_of("map_energy_controller");
    if (lines.empty()) return;
    auto& s = lines.front();
    const auto board = read_board(s, "estate energy controller");
    std::string room;
    EnergyLinkSetup setup;
    auto& prices = setup.prices;
    s >> std::quoted(room) >> prices.service_rate >> prices.fuel_price >> prices.offer_rate >> prices.offer_kw >>
        prices.refill_l >> prices.registered_l_per_kwh >> setup.plant_kw >> setup.day_tank_l;
    if (!s || !(setup.day_tank_l > 0.)) throw std::runtime_error("Invalid estate energy controller");
    if (!plant.present) throw std::runtime_error("The energy controller needs the estate plant");
    auto cls = ClassText::parse(read_text(h.packaged(board.schema)), class_name(board.board));
    cls.power_board();
    std::vector<std::pair<std::string, Bytes>> bios;
    prepare_card(h, cls, bios);
    auto seat_ = seat(h, identity_of(board.board + " machine"), identity_of(board.board), cls);
    h.power_board(seat_.canvas, seat_.table, latch_settings(3, 1., 0., 0), bios);
    lay_card(h, seat_.canvas, seat_.table, identity_of(board.board), "period_s");
    const int link = h.row(seat_.canvas, seat_.table, "energy_link", saved(setup));
    python_chip(h, seat_.canvas, seat_.table, board.descriptor, board.board);
    expose(h, seat_, "energy_state", false, link, 6, sizeof(EnergyReading), 2, true);
    h.cable(bb.place(bb.out_row, "meter") + " > " + at(seat_, link, "backbone meter"),
            contract(sizeof(BackboneMeter), 2, true));
    h.cable(at(plant.seat, plant.coupling_row, "plant reading") + " > " + at(seat_, link, "plant reading"),
            contract(sizeof(PlantReading), 2, true));
    h.cable(at(seat_, link, "plant dispatch") + " > " + at(plant.seat, plant.coupling_row, "dispatch"),
            contract(sizeof(PlantDispatch), 2, true));
    h.cable(at(seat_, link, "recloser") + " > " + bb.place(bb.in_row, "recloser"), contract(sizeof(double), 2, true));
    // Prices and fuel deliveries come from the machines that hold the city's offer and the supplier's order (none built
    // yet): until then the controller's price and delivery pins are unwired.
}

}  // namespace

void restore_raster_job_rows(HouseBuild& h);

void build_power(HouseBuild& h) {
    restore_raster_job_rows(h);
    const auto backbone = lay_backbone(h);
    const auto generator = lay_generator_card(h);
    lay_house_power(h, backbone, generator);
    lay_dyno_cell(h);
    const auto plant = lay_plant(h, backbone);
    lay_energy_controller(h, backbone, plant);
}

void carry_power(HouseBuild&, Carry& c, bool restore) {
    if (restore) program_counter = std::uint64_t(c.number("power.program_counter", 100));
    else c.put("power.program_counter", (long long)program_counter);
}

}  // namespace house_build

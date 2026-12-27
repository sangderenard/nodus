// build_outdoors: see house_build.h. The heavens, the pond, the ground under it, the garden's irrigation and the
// terrain geometry fibers, laid in the House canvas. What the old MapMachine::boot_heavens / boot_irrigation /
// boot_pond / boot_ground / boot_terrain_fibers did each time the shell started is laid here once.
//
// Declarations read: map_heavens, map_heavens_atmosphere, map_heavens_clouds, map_pond_float, pond_service,
// pond_float, pond_kernel, pond_terrain_law, pond_structure_cards, map_desk_timing, map_socketed_board,
// irrigation_controls, irrigation_profile, irrigation_soil_board, irrigation_region, irrigation_slot, garden_block,
// map_terrain_geometry, map_terrain_fiber.
//
//   House (canvas)
//     Heavens             power | ephemeris_in | if ephemeris_ask | law | end | ephemeris_out
//     Heavens atmosphere  power | atmosphere_in | if sun_request | sun law | end | if sky_request | sky law | end | out
//     Heavens clouds      power | clouds_in | if cloud_request | law | end | clouds_out
//     Garden irrigation   power | garden_irrigation
//     Pond fountain       power | loop | pond_fountain | break(step done) | (if ask, law, end) x stages | end
//     Pond ground         power | loop | pond_ground | break(not busy) | (if ask, law, end) x 4 | end
//     Terrain Geometry fibers (canvas): one table per board, each a power board and a terrain_relay
//
// BIOS: none. Each machine's start (the vane and epoch, the fountain's water, the irrigation's model, the cards'
// contact counts) is data of its row's settings, written here, never a step run at start. Every outdoor machine is
// always-on (power latch mode 3): the sky and the soil have no supply of their own to lose, and the fountain's and
// ground's electrical supply is the house power board's business.
//
// build_outdoors_cards() lays the cables that end on cabled card sockets (the cloud card, the soil cards, the pond
// stage cards, the pond structure cards); the sockets are laid by another subsystem after this one, so main (or
// build_cables) calls it once everything stands.
#include "house_build.h"
#include "port_empty.h"

#include "cpu_fabric_dispatch_tool.h"
#include "machine_table.h"
#include "nodus_shell_contract.h"

#include "house/garden_irrigation.h"
#include "house/heavens_atmosphere.h"
#include "house/heavens_clouds.h"
#include "house/heavens_ephemeris.h"
#include "house/luminaire_io.h"
#include "house/house_power_core.h"
#include "house/pond_fountain.h"
#include "house/pond_ground.h"
#include "house/signal_relays.h"
#include "house/walk_world.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iomanip>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace house_build {
namespace {

using namespace studio::machines;
using nodus::gpu::CpuLawLayout;
using nodus::gpu::CpuLawSettings;
using nodus::machine::LawStage;
using nodus::machine::MachineTable;

constexpr int port(int row, int pin = 0) { return GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE + pin; }

Bytes always_on() { return latch_settings(3, 1.0, 0.0, 1); }

// A table class: the power board's fields, then the machine's own, each float64 of its element count (the larger
// count wins when two laws name one field).
struct ClassText {
    std::string identity;
    std::vector<std::string> order;
    std::map<std::string, std::uint64_t> counts;
    void add(const std::string& name, std::uint64_t count = 1) {
        const auto [at, fresh] = counts.try_emplace(name, count);
        if (fresh) order.push_back(name);
        else at->second = std::max(at->second, count);
    }
    std::string text() const {
        std::string out = "nodus.table-class.v1\nclass " + identity + "\n" + kPowerBoardFields;
        for (const auto& name : order) out += "field " + name + " float64 " + std::to_string(counts.at(name)) + "\n";
        return out;
    }
};

// One edge between two ports of a canvas, as the old boot wired them: the FIFO's token size and depth, and whether
// it keeps only the newest.
void edge(NodusHeadlessGraph* canvas, int from, int from_contact, int to, int to_contact, std::size_t bytes, int slots,
          bool latest, const std::string& what) {
    const GP_CanvasEdgeDesc ends{from, from_contact, to, to_contact};
    const auto e = nodus_headless_add_edge(canvas, &ends, 0);
    const NodusHeadlessFifoConfig fifo{int32_t(bytes), slots, latest ? slots : 0, -1, 2, 0, 0};
    if (e < 0 || !nodus_headless_configure_edge_fifo(canvas, e, &fifo))
        throw std::runtime_error("Cannot wire " + what);
}

// A named port of the canvas's own boundary and the edge from (in) or to (out) a row's port.
void boundary_in(NodusHeadlessGraph* canvas, const std::string& name, int table, int contact, std::size_t bytes,
                 int slots, bool latest) {
    // The port first: the canvas's root module is made by its first port.
    const auto p = nodus_headless_declare_canvas_port(canvas, name.c_str(), 1, 1);
    const auto root = nodus_headless_canvas_root_module(canvas);
    if (root < 0 || p < 0) throw std::runtime_error("Cannot expose the port " + name);
    edge(canvas, root, p, table, contact, bytes, slots, latest, name);
}
void boundary_out(NodusHeadlessGraph* canvas, const std::string& name, int table, int contact, std::size_t bytes,
                  int slots, bool latest) {
    // The port first: the canvas's root module is made by its first port.
    const auto p = nodus_headless_declare_canvas_port(canvas, name.c_str(), 0, 1);
    const auto root = nodus_headless_canvas_root_module(canvas);
    if (root < 0 || p < 0) throw std::runtime_error("Cannot expose the port " + name);
    edge(canvas, table, contact, root, p, bytes, slots, latest, name);
}

// A machine table from the package; `stages` is how many stages it must have (any when not given).
MachineTable read_law(const HouseBuild& h, const std::string& file, const std::string& what,
                      std::size_t stages = std::size_t(-1)) {
    MachineTable table;
    std::string error;
    if (!nodus::machine::read_machine_table(h.packaged(file).string(), table, &error))
        throw std::runtime_error("Cannot read the " + what + " " + file + ": " + error);
    if (stages == std::size_t(-1)) return table;
    if (table.stages.size() != stages) throw std::runtime_error("The " + what + " " + file + " is not a one-stage law");
    return table;
}

// A law product's CPU law row on the table object: the buffers are the stage's columns in the table file's order, a
// column's field the file's binding of it (or its own name), the way the machine table lays its stage rows
// (machine_table.cpp), with the steps this row is run for.
CpuLawSettings law_of(const LawStage& st, const std::string& id, std::uint32_t steps, ClassText& fields) {
    CpuLawSettings law;
    law.id = id;
    law.dll = st.dll;
    law.entry = st.entry;
    law.batch = st.batch;
    law.steps = steps;
    law.layout = {};
    law.layout.kind = CpuLawLayout::Kind::Law;
    const auto field = [&](const std::string& column) {
        const auto it = st.bind.find(column);
        return it == st.bind.end() ? column : it->second;
    };
    for (const auto& c : st.inputs) {
        law.layout.inputs.push_back(c.buffer);
        law.columns.push_back(field(c.name));
        const bool sample = c.role == "sample";
        if (sample) law.layout.per_sample.push_back(c.buffer);
        fields.add(law.columns.back(), sample ? std::uint64_t(steps) * st.batch : st.batch);
    }
    for (const auto& c : st.outputs) {
        law.layout.outputs.push_back(c.buffer);
        law.columns.push_back(c.name);
        law.layout.per_sample.push_back(c.buffer);
        fields.add(c.name, std::uint64_t(steps) * st.batch);
    }
    law.layout.state = st.state;
    law.lookups = st.lookups;
    return law;
}

// A law product that is a plain positional kernel (the pond's and ground's stages): inputs 0..n-1 then outputs, one
// value per buffer, each buffer's field named by the caller.
CpuLawSettings kernel_of(const HouseBuild& h, const std::string& library, const std::string& entry,
                         const std::string& id, const std::vector<std::string>& inputs,
                         const std::vector<std::string>& outputs) {
    CpuLawSettings law;
    law.id = id;
    law.dll = h.packaged(library).string();
    law.entry = entry;
    law.batch = 1;
    law.steps = 1;
    law.layout = {};
    law.layout.kind = CpuLawLayout::Kind::Law;
    for (std::uint32_t i = 0; i < inputs.size(); ++i) law.layout.inputs.push_back(i);
    for (std::uint32_t i = 0; i < outputs.size(); ++i) law.layout.outputs.push_back(std::uint32_t(inputs.size()) + i);
    law.columns = inputs;
    law.columns.insert(law.columns.end(), outputs.begin(), outputs.end());
    return law;
}

// A machine's table: class, power board (always on), nothing to run at start.
int machine_table(HouseBuild& h, NodusHeadlessGraph* canvas, const std::string& name, const ClassText& fields) {
    const auto t = h.table(canvas, name);
    h.table_class(canvas, t, fields.text());
    h.power_board(canvas, t, always_on(), {});
    return t;
}

// Inside a table: flow_if <gate> | law | flow_end.
void gated_law(HouseBuild& h, NodusHeadlessGraph* canvas, int t, const std::string& gate, const CpuLawSettings& law) {
    h.flow(canvas, t, "flow_if", gate);
    h.row(canvas, t, "cpu_fabric_dispatch", saved(law));
    h.flow(canvas, t, "flow_end");
}

struct Heavens {
    int ephemeris = -1, atmosphere = -1, clouds = -1;      // the tables
    int ephemeris_in = -1, ephemeris_out = -1, atmosphere_in = -1, atmosphere_out = -1, clouds_in = -1, clouds_out = -1;
};
Heavens heavens;
int irrigation_table = -1, pond_table = -1, ground_table = -1, pond_row = -1, ground_row = -1, irrigation_row = -1;
std::string cloud_card;                                    // the cloud card's board identity
std::vector<std::string> soil_boards;                      // per irrigation soil card with a board, in cards' order
std::array<std::string, 4> pond_cards;                     // per pond stage the card's board identity, or empty
std::array<int, 4> pond_columns{};
std::array<std::string, 2> ground_cards;                   // integrity, breakage
double pond_area = 1.;                                     // the pond's surface, for the ground's head of water

void lay_heavens(HouseBuild& h) {
    if (!h.has("map_heavens")) return;
    auto* house = h.house;
    std::string table_file;
    EphemerisSetup setup;
    {
        auto lines = h.lines_of("map_heavens");
        if (lines.size() != 1) throw std::runtime_error("The house declares more than one heavens");
        lines.front() >> std::quoted(table_file) >> setup.vane.heading_deg >> setup.vane.latitude_deg >>
            setup.vane.longitude_deg >> setup.rated_sun_sine;
        if (!lines.front() || table_file.empty()) throw std::runtime_error("Invalid heavens");
    }
    // The data dish sends explicit environment samples, rather than a running
    // room tick. Evaluate every changed sample, including a small rewind.
    if(h.has("map_data_dish"))setup.period_s=0.;
    setup.follow_shell=h.has("map_video_lab_vcr");
    const auto ephemeris_law = read_law(h, table_file, "heavens' ephemeris law", 1);

    // The ephemeris: the weather vane and the shell clock in, the sky out.
    {
        ClassText cls{"HeavensEphemeris"};
        const auto law = law_of(ephemeris_law.stages.front(), "nodus.house.heavens.ephemeris", 1, cls);
        cls.add("ephemeris_ask");
        cls.add("ephemeris_cloud_cover");
        cls.add("ephemeris_rain_mm_h");
        cls.add("ephemeris_clock_seconds");
        cls.add("ephemeris_clock_opportunity");
        const auto t = machine_table(h, house, "Heavens", cls);
        heavens.ephemeris = t;
        heavens.ephemeris_in = h.row(house, t, "heavens_ephemeris_in", saved(setup));
        gated_law(h, house, t, "ephemeris_ask", law);
        heavens.ephemeris_out = h.row(house, t, "heavens_ephemeris_out", saved(setup));
        // Game time (pin 0) is the house clock's, wired with the clock.
        boundary_in(house, "weather_vane", t, port(heavens.ephemeris_in, 1), sizeof(VaneSettings), 2, true);
        boundary_in(house, nodus_shell_clock, t, port(heavens.ephemeris_in, 2), sizeof(NodusShellClock), 2, true);
    }
    for(auto& line:h.lines_of("map_video_lab_vcr")) {
        std::string recorder;
        line>>std::quoted(recorder);
        if(nodus_headless_find_place(h.top,("@"+recorder+"/Places").c_str(),nullptr)<0)continue;
        h.split("Heavens","heavens_ephemeris_out",{"environment state"},sizeof(EnvironmentReading),false,true);
        h.cable("@Heavens.heavens_ephemeris_out:environment state > @"+recorder+"/Places.panorama_places:house environment",
                "bytes "+std::to_string(sizeof(EnvironmentReading))+" slots 2 keep 1 empty skip");
    }
    int sky_from_table = heavens.ephemeris, sky_from_contact = port(heavens.ephemeris_out, 0);
    int sky_bytes = int(sizeof(SkyState));
    const bool air = h.has("map_heavens_atmosphere");
    if (air) {
        std::string sky_file, sun_file;
        AtmosphereSetup atmosphere;
        {
            auto lines = h.lines_of("map_heavens_atmosphere");
            lines.front() >> std::quoted(sky_file) >> std::quoted(sun_file) >> atmosphere.view_steps;
            if (!lines.front() || sky_file.empty() || sun_file.empty() || atmosphere.view_steps < 1)
                throw std::runtime_error("Invalid heavens atmosphere");
        }
        auto sky = read_law(h, sky_file, "heavens' sky law", 1);
        auto sun = read_law(h, sun_file, "heavens' sunlight law", 1);
        // The sunlight law's own mu_s and aerosol are the sky law's names too: its settings map them to fields of
        // their own, as the board reads them.
        auto& sun_stage = sun.stages.front();
        sun_stage.bind.try_emplace("mu_s", "sun_mu_s");
        sun_stage.bind.try_emplace("aerosol", "sun_aerosol");
        ClassText cls{"HeavensAtmosphere"};
        const std::uint32_t texels = std::uint32_t(SkyTexture::height) * SkyTexture::width * atmosphere.view_steps;
        const auto sky_law = law_of(sky.stages.front(), "nodus.house.heavens.sky", texels, cls);
        const auto sun_law = law_of(sun_stage, "nodus.house.heavens.sunlight", 3, cls);
        cls.add("atmosphere_sky", sizeof(SkyState) / sizeof(double));
        cls.add("heavens_sky_request");
        cls.add("heavens_sun_request");
        const auto t = machine_table(h, house, "Heavens atmosphere", cls);
        heavens.atmosphere = t;
        heavens.atmosphere_in = h.row(house, t, "heavens_atmosphere_in", saved(atmosphere));
        gated_law(h, house, t, "heavens_sun_request", sun_law);
        gated_law(h, house, t, "heavens_sky_request", sky_law);
        heavens.atmosphere_out = h.row(house, t, "heavens_atmosphere_out", saved(atmosphere));
        edge(house, sky_from_table, sky_from_contact, t, port(heavens.atmosphere_in, 0), sky_bytes, 2, true,
             "the sky to the atmosphere");
        // The sky's picture: to every lamp that watches it and to the live page; its frames to the renderer and the sky's dome.
        h.split("Heavens atmosphere", "heavens_atmosphere_out", {"1"}, sizeof(SkyTexture), false, true);
        h.split("Heavens atmosphere", "heavens_atmosphere_out", {"3", "texture to objects"}, 8, true, true);
        sky_from_table = t;
        sky_from_contact = port(heavens.atmosphere_out, 0);
    }
    if (air && h.has("map_heavens_clouds")) {
        std::string clouds_file;
        CloudSetup clouds;
        {
            auto lines = h.lines_of("map_heavens_clouds");
            lines.front() >> std::quoted(clouds_file) >> std::quoted(cloud_card) >> clouds.base_m;
            if (!lines.front() || clouds_file.empty() || cloud_card.empty() || !(clouds.base_m > 0.))
                throw std::runtime_error("Invalid heavens clouds");
        }
        if(h.has("map_data_dish"))clouds.ask_s=clouds.refill_s=0.;
        const auto law_table = read_law(h, clouds_file, "heavens' cloud law", 1);
        ClassText cls{"HeavensClouds"};
        const std::uint32_t samples = std::uint32_t(CloudTexture::height) * CloudTexture::width + 1;
        const auto law = law_of(law_table.stages.front(), "nodus.house.heavens.clouds", samples, cls);
        cls.add("heavens_cloud_request");
        cls.add("cloud_near", samples);
        const auto t = machine_table(h, house, "Heavens clouds", cls);
        heavens.clouds = t;
        heavens.clouds_in = h.row(house, t, "heavens_clouds_in", saved(clouds));
        gated_law(h, house, t, "heavens_cloud_request", law);
        heavens.clouds_out = h.row(house, t, "heavens_clouds_out", saved(clouds));
        edge(house, sky_from_table, sky_from_contact, t, port(heavens.clouds_in, 0), sky_bytes, 2, true,
             "the sky to the clouds");
        h.split("Heavens clouds", "heavens_clouds_out", {"1"}, sizeof(CloudTexture), false, true);
        h.split("Heavens clouds", "heavens_clouds_out", {"3", "texture to objects"}, 8, true, true);
        // The weather the clouds let through goes back to the ephemeris (the loop closes: a feedback edge).
        edge(house, t, port(heavens.clouds_out, 0), heavens.ephemeris, port(heavens.ephemeris_in, 3), sizeof(SkyWeather),
             2, true, "the weather to the ephemeris");
        // The sky leaves from the cloud board's in half, which passes it on.
        sky_from_table = t;
        sky_from_contact = port(heavens.clouds_in, 4);
    }
    if (heavens.clouds >= 0) h.split("Heavens clouds", "heavens_clouds_in", {"4"}, sizeof(SkyState), false, true);
    else if (heavens.atmosphere >= 0) h.split("Heavens atmosphere", "heavens_atmosphere_out", {"0"}, sizeof(SkyState), false, true);
    // The sky, its texture and the clouds reach the Phong board on the house's cables (map_cable); the sunlight to
    // the house power and the heading to the weather vane are cables to machines laid elsewhere.
}

void lay_luminaires(HouseBuild& h) {
    if (!h.has("map_sodium_luminaire")) return;
    ClassText fields{"SodiumLuminaire"};
    fields.add("dt"); fields.add("lamp_dt"); fields.add("luminaire_due");
    const auto column_name=[](const std::string& name) -> std::string {
        if (name=="dt") return "lamp_dt";
        if (name=="powered") return "lamp_powered";
        return name;
    };
    std::vector<CpuLawSettings> laws;
    for (auto& line:h.lines_of("map_sodium_law")) {
        std::string stage,dll,entry;
        std::size_t inputs{},outputs{};
        line>>std::quoted(stage)>>std::quoted(dll)>>std::quoted(entry)>>inputs;
        CpuLawSettings law;
        law.id="nodus.house.luminaire."+stage;
        law.dll=h.packaged(dll).string(); law.entry=entry; law.batch=1; law.steps=1;
        law.layout={};
        law.layout.kind=CpuLawLayout::Kind::Law;
        for (std::size_t i=0;i<inputs;++i) {
            std::string name;
            line>>std::quoted(name);
            law.layout.inputs.push_back(std::uint32_t(i));
            law.columns.push_back(column_name(name));
            fields.add(law.columns.back());
        }
        line>>outputs;
        for (std::size_t i=0;i<outputs;++i) {
            std::string name;
            line>>std::quoted(name);
            const auto index=std::uint32_t(inputs+i);
            law.layout.outputs.push_back(index);
            law.columns.push_back(column_name(name));
            fields.add(law.columns.back());
            if (name.ends_with("_next")) {
                const auto state=name.substr(0,name.size()-5);
                const auto it=std::ranges::find(law.columns,state);
                if (it==law.columns.end()) throw std::runtime_error("Unbound luminaire state "+state);
                law.layout.state.emplace_back(index,std::uint32_t(it-law.columns.begin()));
            }
        }
        if (!line || !inputs || !outputs) throw std::runtime_error("Invalid sodium luminaire law");
        laws.push_back(std::move(law));
    }
    if (laws.empty()) throw std::runtime_error("The sodium fixtures have no compiled law");
    std::string light;
    for (auto& line:h.lines_of("map_compute_board")) {
        std::string name,tool;
        if (line>>std::quoted(name)>>std::quoted(tool) && tool=="nodus.studio.light") light=name;
    }
    if (light.empty()) throw std::runtime_error("The luminaires need the Light machine");
    for (auto& line:h.lines_of("map_sodium_luminaire")) {
        LuminaireSettings settings;
        std::string branch,room;
        double x{},y{},z{};
        line>>std::quoted(settings.group)>>std::quoted(settings.profile)>>std::quoted(branch)>>std::quoted(room)>>x>>y>>z;
        if (!line || room.empty()) throw std::runtime_error("Invalid sodium fixture");
        for (auto& param:h.lines_of("map_sodium_parameter")) {
            std::string group,name; double value{};
            param>>std::quoted(group)>>std::quoted(name)>>value;
            if (group==settings.group) {
                settings.parameters.emplace_back(name,value);
                fields.add(column_name(name));
            }
        }
        h.placement_rooms[settings.group]=room;
        auto* fixture=h.machine(h.house,settings.group);
        const auto name=settings.group+".main";
        const auto t=machine_table(h,fixture,name,fields);
        const auto in=h.row(fixture,t,"luminaire_in",saved(settings));
        h.flow(fixture,t,"flow_if","luminaire_due");
        for (const auto& law:laws) h.row(fixture,t,"cpu_fabric_dispatch",saved(law));
        h.flow(fixture,t,"flow_end");
        const auto out=h.row(fixture,t,"luminaire_out",saved(settings));
        const auto sink="@"+name+".luminaire_in:";
        const std::string latest=" slots 2 keep 2 empty skip";
        h.cable("@House power.*:"+HousePowerDelivery::port_for(settings.group)+" > "+sink+"0","bytes 8"+latest);
        const auto sky=heavens.clouds>=0?"@Heavens clouds.heavens_clouds_in:4":"@Heavens atmosphere.heavens_atmosphere_out:0";
        h.cable(std::string(sky)+" > "+sink+"1","bytes "+std::to_string(sizeof(SkyState))+latest);
        h.cable("@Heavens atmosphere.heavens_atmosphere_out:1 > "+sink+"2","bytes "+std::to_string(sizeof(SkyTexture))+latest);
        if (heavens.clouds>=0)
            h.cable("@Heavens clouds.heavens_clouds_out:1 > "+sink+"3","bytes "+std::to_string(sizeof(CloudTexture))+latest);
        h.cable("@"+name+".luminaire_out:0 > @"+light+".light_in:11",
                "bytes 8 slots 4 type abstract-tensor dtype 16 empty skip");
        (void)in; (void)out;
    }
}

void lay_irrigation(HouseBuild& h) {
    if (!h.has("irrigation_controls")) return;
    IrrigationModel model;
    std::size_t soil_slots{};
    {
        auto lines = h.lines_of("irrigation_controls");
        auto& row = lines.front();
        for (int i = 0; i < 9; ++i) { double ignored{}; row >> ignored; }   // the three controls' positions: the shell's
        row >> model.regulated >> model.minimum >> model.rating >> model.coefficient >> soil_slots;
        if (!row || !(model.regulated >= model.minimum && model.minimum > 0. && model.rating > 0. &&
                      model.coefficient > 0.) || soil_slots > 64)
            throw std::runtime_error("Invalid irrigation meter ratings");
        model.soil_cards.resize(soil_slots);
    }
    for (auto& row : h.lines_of("irrigation_profile")) {
        std::string name;
        IrrigationModel::Profile profile;
        row >> std::quoted(name) >> profile.capacity >> profile.infiltration >> profile.drain;
        if (!row || name.empty() || !(profile.capacity > 0. && profile.infiltration >= 0. && profile.drain >= 0.) ||
            !model.profiles.emplace(name, profile).second)
            throw std::runtime_error("Invalid soil profile");
    }
    for (auto& row : h.lines_of("irrigation_soil_board")) {
        std::size_t slot{};
        std::string board;
        if (!(row >> slot >> std::quoted(board)) || slot >= model.soil_cards.size() || board.empty() ||
            !model.soil_cards[slot].board.empty())
            throw std::runtime_error("Invalid wheelbarrow soil card socket");
        model.soil_cards[slot].board = board;
    }
    for (auto& row : h.lines_of("irrigation_slot")) {
        auto& slot = model.slots.emplace_back();
        row >> slot.pose >> slot.region;
        if (!row || slot.pose <= 0 || slot.region < 0) throw std::runtime_error("Invalid sprinkler slot");
    }
    for (auto& row : h.lines_of("irrigation_region")) {
        int number{};
        double nozzle{};
        row >> number >> nozzle;
        if (!row || number <= 0 || !(nozzle > 0.) || !model.regions.emplace(number, IrrigationModel::Region{nozzle}).second)
            throw std::runtime_error("Invalid sprinkler region");
    }
    // Each bed's area is its zone's: the garden's blocks add theirs.
    for (auto& row : h.lines_of("garden_block")) {
        std::string identity;
        int pose{}, zone{};
        double base{}, left{}, right{}, back{}, front{};
        row >> std::quoted(identity) >> pose >> base >> left >> right >> back >> front;
        if (row && row.rdbuf()->in_avail() && row >> std::ws && !row.eof()) row >> zone;
        if (!row || identity.empty() || !(left < right && back < front))
            throw std::runtime_error("Invalid garden block");
        const auto region = model.regions.find(zone);
        if (region == model.regions.end()) throw std::runtime_error("A garden block is in a zone with no sprinkler region");
        region->second.area += (right - left) * (front - back);
    }
    if (!model.profiles.contains("loam") || model.slots.empty() || model.regions.empty() || model.soil_cards.empty())
        throw std::runtime_error("Incomplete irrigation controls");
    auto* house = h.house;
    ClassText cls{"GardenIrrigation"};
    const auto t = machine_table(h, house, "Garden irrigation", cls);
    irrigation_table = t;
    irrigation_row = h.row(house, t, "garden_irrigation", saved(model));
    // Its time is its room's clock, wired with the clock. The orders in, its state out; the rain is the clouds'.
    boundary_in(house, "irrigation_order", t, port(irrigation_row, 1), sizeof(IrrigationOrder), 128, false);
    boundary_out(house, "irrigation_state", t, port(irrigation_row, 3), sizeof(IrrigationModel*), 4, false);
    if (heavens.clouds >= 0)
        edge(house, heavens.clouds, port(heavens.clouds_out, 2), t, port(irrigation_row, 2), sizeof(SkyWeather), 2, true,
             "the garden's weather");
    for (const auto& card : model.soil_cards)
        if (!card.board.empty()) soil_boards.push_back(card.board);
}

// The three pond stages' names, in the stage order of the scene's pond_kernel lines.
constexpr const char* kPondStage[4]{"aperture", "flow", "level", "float"};

void lay_pond(HouseBuild& h) {
    if (!h.has("pond_service")) return;
    PondSetup setup;
    int float_pose = 0;
    {
        auto lines = h.lines_of("pond_service");
        auto& row = lines.front();
        int water_pose{}, jet_pose{};
        double origin[3]{};
        row >> water_pose >> jet_pose >> origin[0] >> origin[1] >> origin[2] >> setup.length >> setup.initial >>
            setup.capacity >> setup.area >> setup.angle;
        if (!row || !(setup.initial >= 0. && setup.initial <= setup.capacity && setup.length > 0. && setup.area > 0. &&
                      setup.angle > 0.))
            throw std::runtime_error("Invalid plumbed pond");
    }
    if (h.has("pond_float")) {
        auto lines = h.lines_of("pond_float");
        auto& row = lines.front();
        row >> float_pose >> setup.fill_low >> setup.fill_high >> setup.fill_length;
        if (!row || float_pose <= 0 || !(setup.fill_length > 0. && setup.fill_low >= 0. && setup.fill_low < setup.fill_high &&
                                         setup.fill_high <= setup.capacity))
            throw std::runtime_error("Invalid pond float switch");
    }
    setup.float_switch = float_pose > 0;
    if (h.has("map_pond_float")) {
        auto lines = h.lines_of("map_pond_float");
        std::string source, coil;
        lines.front() >> std::quoted(source) >> std::quoted(coil);
        setup.fill_wired = !source.empty() && !coil.empty();
    }
    struct Kernel { std::string library, entry, board; std::array<int, 4> columns{}; bool present{}; };
    std::array<Kernel, 4> kernels;
    for (auto& row : h.lines_of("pond_kernel")) {
        std::size_t stage{};
        if (!(row >> stage) || stage >= kernels.size()) throw std::runtime_error("Invalid pond stage");
        auto& k = kernels[stage];
        row >> std::quoted(k.library) >> std::quoted(k.entry) >> std::quoted(k.board);
        const auto columns = std::min<std::size_t>(4, stage + 2);
        for (std::size_t i = 0; i < columns; ++i) {
            row >> k.columns[i];
            if (!row || k.columns[i] < 0 || std::size_t(k.columns[i]) >= columns)
                throw std::runtime_error("Invalid pond kernel columns");
        }
        k.present = true;
    }
    ClassText cls{"PondFountain"};
    std::array<CpuLawSettings, 4> laws;
    for (std::size_t k = 0; k < 4; ++k) {
        auto& law = setup.laws[k];
        law.columns = int(std::min<std::size_t>(4, k + 2));
        law.inputs.clear();
        for (int i = 0; i < law.columns; ++i)
            law.inputs.push_back(std::string("pond_") + kPondStage[k] + "_in" + std::to_string(i));
        law.output = std::string("pond_") + kPondStage[k] + "_out";
        for (const auto& name : law.inputs) cls.add(name);
        cls.add(law.output);
        cls.add(std::string("pond_") + kPondStage[k] + "_ask");
        auto& kernel = kernels[k];
        if (!kernel.present || (k == 3 && !setup.float_switch)) { kernel.present = false; continue; }
        law.carded = !kernel.board.empty();
        pond_cards[k] = kernel.board;
        pond_columns[k] = law.columns;
        // The kernel's buffer j takes the stage's value i where the scene's column i names j.
        std::vector<std::string> buffers(std::size_t(law.columns));
        for (int i = 0; i < law.columns; ++i) buffers[std::size_t(kernel.columns[std::size_t(i)])] = law.inputs[std::size_t(i)];
        laws[k] = kernel_of(h, kernel.library, kernel.entry, std::string("nodus.house.pond.") + kPondStage[k], buffers,
                            {law.output});
    }
    cls.add("pond_step_done");
    auto* house = h.house;
    const auto t = h.table(house, "Pond fountain");
    h.table_class(house, t, cls.text());
    h.power_board(house, t, always_on(), {});
    pond_table = t;
    h.flow(house, t, "flow_loop");
    pond_area = setup.area > 0. ? setup.area : 1.;
    pond_row = h.row(house, t, "pond_fountain", saved(setup));
    h.flow(house, t, "flow_break", "pond_step_done", 1);
    for (const std::size_t k : {std::size_t(0), std::size_t(1), std::size_t(3), std::size_t(2)})
        if (kernels[k].present) gated_law(h, house, t, std::string("pond_") + kPondStage[k] + "_ask", laws[k]);
    h.flow(house, t, "flow_end");
    boundary_in(house, "pond_order", t, port(pond_row, 1), sizeof(PondOrder), 128, false);
    boundary_out(house, "pond_state", t, port(pond_row, 2), sizeof(PondState), 4, true);
}


// The cabled card a board identity names: its machine table, from the house's socketed board lines.
MachineTable card_design(const HouseBuild& h, const std::string& board) {
    for (auto& row : h.lines_of("map_socketed_board")) {
        std::string identity, product;
        row >> std::quoted(identity) >> std::quoted(product);
        if (identity == board) return read_law(h, product, "card " + board);
    }
    throw std::runtime_error("The card is not a socketed board: " + board);
}

// How far below its surveyed region the lot's ground goes, in regions' depths (the survey's is 7.2 m): the ground the
// walker can dig down through before the lot's floor.
constexpr int kGroundDepthBands = 8;

// The ground as it is first and the boxes it shows through, from the package: the surveyed region (pond_terrain), its
// leaves' size (pond_quadrant), its clocks (pond_timing), the pool of cell boxes (pond_terrain_cell), the lot's turf
// and subsoil slabs and the pieces they are cut into (grade_slab, grade_piece), the timbers' count (tunnel_lumber),
// the aquarium (pond_aquarium, aquarium_stack), the shovel (garden_soil names its part among the inventory's), the
// lot's bounds (minimum, maximum), the strata (ground_stratum), and the house's volumes below the ground's top
// (surface: a floor laid in the world, or the freight car's, keeps the air over it up to the ground's top out of the soil).
void read_ground(const HouseBuild& h, GroundSetup& setup) {
    auto& s = setup.survey;
    auto& f = setup.face;
    {
        auto lines = h.lines_of("pond_terrain");
        auto& row = lines.front();
        row >> s.site >> f.floor_pose;
        for (auto& v : s.origin) row >> v;
        for (auto& v : s.dimensions) row >> v;
        row >> s.spacing;
        for (auto& v : s.center) row >> v;
        row >> s.intake_radius >> s.porosity >> s.spill_steps >> s.strength;
        if (!row || !s.site || f.floor_pose <= 0 || !(s.spacing >= .1 && s.spacing <= 2.) || !(s.intake_radius > 0.) ||
            !(s.porosity > 0. && s.porosity < 1.) || s.spill_steps < 1 || !(s.strength > 0.) ||
            std::size_t(s.dimensions[0]) * s.dimensions[1] * s.dimensions[2] > studio::TerrainGeometry::max_cells ||
            !s.dimensions[0] || !s.dimensions[1] || !s.dimensions[2])
            throw std::runtime_error("Invalid pond terrain region");
        s.present = true;
    }
    s.pond_area = pond_area;
    for (auto& row : h.lines_of("pond_quadrant")) {
        std::string key;
        int x{}, z{}, size{};
        if (!(row >> key >> x >> z >> size) || size < 1) throw std::runtime_error("Bad terrain quadrant");
        if (!s.leaf_side) s.leaf_side = size;
    }
    for (auto& row : h.lines_of("pond_timing")) {
        std::string kind;
        double interval{}, step{};
        if (!(row >> kind >> interval >> step) || (kind != "water" && kind != "soil") ||
            !(interval >= .125 && interval <= 10.) || !(step >= 0. && step <= .5))
            throw std::runtime_error("Invalid terrain DT policy");
        s.clocks[kind == "soil"] = {interval, step, 0.};
    }
    for (auto& row : h.lines_of("pond_terrain_cell")) {
        std::array<int, 2> pair{};
        if (!(row >> pair[0] >> pair[1]) || pair[0] <= 0 || pair[1] <= 0)
            throw std::runtime_error("Invalid pond terrain cell");
        f.cells.push_back(pair);
    }
    for (auto& row : h.lines_of("grade_slab")) {
        GroundFace::Slab slab;
        row >> slab.pose >> slab.grass;
        for (auto& v : slab.center) row >> v;
        for (auto& v : slab.half) row >> v;
        if (!row || slab.pose < 1) throw std::runtime_error("Invalid grade surface");
        f.slabs.push_back(slab);
    }
    for (auto& row : h.lines_of("grade_piece")) {
        std::array<int, 2> pair{};
        if (!(row >> pair[0] >> pair[1]) || pair[0] < 1 || pair[1] < 1) throw std::runtime_error("Invalid grade poses");
        f.pieces.push_back(pair);
    }
    s.shores = int(h.lines.count("tunnel_lumber"));
    if (h.has("pond_aquarium")) {
        auto lines = h.lines_of("pond_aquarium");
        auto& row = lines.front();
        auto& a = s.aquarium.emplace();
        int installed{};
        std::array<double, 12> clearance{};
        std::array<double, 3> approach{};
        int hatch_pose{};
        row >> installed >> a.allowable;
        for (auto& v : clearance) row >> v;
        for (auto& v : a.anchor) row >> v;
        for (auto& v : approach) row >> v;
        row >> hatch_pose;
        if (!row || !(a.allowable > 0.)) throw std::runtime_error("Invalid aquarium placement envelope");
        // An aquarium already installed needs its doors' numbers in the walker's world, which this builder does not
        // have: the ground is laid for the aquarium as the package has it, not yet built.
        if (installed) throw std::runtime_error("The ground cannot be laid with the aquarium already installed");
        a.clearance_y = clearance[1];
        if (h.has("aquarium_stack")) {
            auto stacks = h.lines_of("aquarium_stack");
            auto& stack_row = stacks.front();
            auto& k = a.stack.emplace();
            stack_row >> k.radius >> k.height >> k.tank >> k.depth >> k.collar >> k.piston >> k.stroke >> k.aperture >>
                k.seal >> k.grate;
            if (!stack_row || !(k.tank > k.radius && k.radius > k.aperture && k.aperture > 0. && k.piston > 0. &&
                                k.piston < k.tank && k.stroke > 0. && k.depth > k.stroke && k.height > 0. && k.collar > 0. &&
                                k.seal >= 0. && k.seal <= 1. && k.grate > 0. && k.grate <= 1.))
                throw std::runtime_error("Invalid aquarium stack");
            k.tank_l = k.capacity() - 1000. * k.area() * .55;
        }
    }
    if (h.has("garden_soil")) {
        auto lines = h.lines_of("garden_soil");
        std::string shovel;
        if (!(lines.front() >> std::quoted(shovel)) || shovel.empty()) throw std::runtime_error("Invalid garden shovel");
        std::int64_t item = 0;
        for (auto& row : h.lines_of("inventory_part")) {
            std::string identity;
            if (row >> std::quoted(identity) && identity == shovel) f.dig_item = item;
            ++item;
        }
        if (f.dig_item < 0) throw std::runtime_error("The garden shovel is not among the inventory's parts");
    }
    const double top = s.origin[1] + double(s.dimensions[1]) * s.spacing;
    if (h.has("minimum") && h.has("maximum")) {
        std::array<double, 3> low{}, high{};
        auto lows = h.lines_of("minimum");
        auto highs = h.lines_of("maximum");
        for (auto& v : low) lows.front() >> v;
        for (auto& v : high) highs.front() >> v;
        if (!lows.front() || !highs.front() || !(low[0] < high[0] && low[2] < high[2]))
            throw std::runtime_error("Invalid world bounds");
        s.lot = {low[0], low[2], high[0], high[2]};
    }
    s.lowest = s.origin[1] - double(kGroundDepthBands) * double(s.dimensions[1]) * s.spacing;
    // What the ground is made of by depth (engine_toy house_terrain GROUND_STRATA): depth below the ground's top,
    // material, vein and the vein's share, the materials by their numbers. With none declared every cell is one soil.
    for (auto& row : h.lines_of("ground_stratum")) {
        GroundModel::Stratum stratum;
        int material{}, vein{};
        if (!(row >> stratum.depth >> material >> vein >> stratum.vein_fraction) || material < 0 || material > 255 ||
            vein < 0 || vein > 255 || !(stratum.vein_fraction >= 0. && stratum.vein_fraction < 1.) ||
            (s.strata.empty() ? stratum.depth != 0. : !(stratum.depth > s.strata.back().depth)))
            throw std::runtime_error("Invalid ground stratum");
        stratum.material = std::uint8_t(material);
        stratum.vein = std::uint8_t(vein);
        s.strata.push_back(stratum);
    }
    // The soil each material is (excavation_water.ground_soil), by the materials' numbers, and the loose fill beside the
    // basement walls (ground_backfill: its material, and the least depth of a floor it was dug out for).
    for (auto& row : h.lines_of("ground_soil")) {
        std::size_t material{};
        GroundModel::Soil soil;
        if (!(row >> material >> soil.density >> soil.void_ratio >> soil.index >> soil.past >> soil.densest >>
              soil.friction >> soil.cohesion >> soil.loose) || material != s.soils.size())
            throw std::runtime_error("Invalid ground soil");
        s.soils.push_back(soil);
    }
    for (auto& row : h.lines_of("ground_backfill"))
        if (!(row >> s.backfill.material >> s.backfill.least_depth) || s.backfill.material < 0 ||
            std::size_t(s.backfill.material) >= s.soils.size() || !(s.backfill.least_depth > 0.))
            throw std::runtime_error("Invalid ground backfill");
    // The freight car is the one floor on a pose that has a room of its own: it is written at its lower landing and
    // goes up from there, so its shaft stays open from that floor to the ground's top. Its pose is the lift's first.
    int car{};
    for (auto& row : h.lines_of("map_freight_lift"))
        if (!(row >> car) || car <= 0) throw std::runtime_error("Invalid freight car pose");
    for (auto& row : h.lines_of("surface")) {
        std::array<std::array<double, 3>, 3> corner{};
        for (auto& point : corner) for (auto& v : point) row >> v;
        if (!row) throw std::runtime_error("Invalid walk surface");
        int pose{};
        // Any other floor on a pose moves with its part: not a room's floor.
        if (row >> pose && pose != 0 && pose != car) continue;
        const double y = corner[0][1];
        if (std::abs(corner[1][1] - y) > 1e-6 || std::abs(corner[2][1] - y) > 1e-6 || y >= top - 1e-6) continue;
        GroundModel::Keep keep;
        // The rectangle's fourth corner is the second plus the third less the first.
        const std::array<double, 3> fourth{corner[1][0] + corner[2][0] - corner[0][0], y,
                                           corner[1][2] + corner[2][2] - corner[0][2]};
        keep.low = keep.high = corner[0];
        for (const auto& point : {corner[1], corner[2], fourth})
            for (int axis : {0, 2}) {
                keep.low[axis] = std::min(keep.low[axis], point[axis]);
                keep.high[axis] = std::max(keep.high[axis], point[axis]);
            }
        keep.low[1] = y;
        keep.high[1] = top;
        s.kept.push_back(keep);
    }
}

void lay_ground(HouseBuild& h) {
    if (!h.has("pond_terrain") || pond_table < 0) return;
    GroundSetup setup;
    setup.walker_radius = studio::WalkState::radius;
    read_ground(h, setup);
    {
        auto lines = h.lines_of("pond_structure_cards");
        if (!lines.empty())
            for (auto& board : ground_cards)
                if (!(lines.front() >> std::quoted(board)) || board.empty())
                    throw std::runtime_error("Invalid Blueprint structural card");
    }
    for (std::size_t c = 0; c < 2; ++c) {
        if (ground_cards[c].empty()) continue;
        const auto design = card_design(h, ground_cards[c]);
        setup.card_inputs[c] = int(design.inputs.size());
        setup.card_outputs[c] = int(design.outputs.size());
    }
    // The desk's structural and breakage timers send the structure turns.
    setup.gated_turns = h.lines.count("map_desk_timing") == 2;
    ClassText cls{"PondGround"};
    constexpr const char* names[3]{"balance", "collapse", "port"};
    constexpr std::size_t value_in[3]{7, 9, 8}, value_out[3]{4, 3, 2};
    std::array<CpuLawSettings, 3> laws;
    std::array<bool, 3> present{};
    for (auto& row : h.lines_of("pond_terrain_law")) {
        std::string kind, library, entry;
        if (!(row >> kind) || (kind != "balance" && kind != "collapse" && kind != "port"))
            throw std::runtime_error("Invalid pond terrain law");
        const std::size_t k = kind == "port" ? 2 : kind == "collapse";
        row >> std::quoted(library) >> std::quoted(entry);
        std::vector<std::size_t> in_pins(value_in[k]), out_pins(value_out[k]);
        for (auto* pins : {&in_pins, &out_pins})
            for (auto& pin : *pins)
                if (!(row >> pin) || pin >= pins->size()) throw std::runtime_error("Invalid pond terrain law pin");
        auto& law = setup.laws[k];
        law.inputs.clear();
        law.outputs.clear();
        for (std::size_t i = 0; i < value_in[k]; ++i)
            law.inputs.push_back(std::string("pond_ground_") + names[k] + "_in" + std::to_string(i));
        for (std::size_t i = 0; i < value_out[k]; ++i)
            law.outputs.push_back(std::string("pond_ground_") + names[k] + "_out" + std::to_string(i));
        // The kernel's buffer j takes the call's value i where the scene's pin i names j.
        std::vector<std::string> inputs(value_in[k]), outputs(value_out[k]);
        for (std::size_t i = 0; i < value_in[k]; ++i) inputs[in_pins[i]] = law.inputs[i];
        for (std::size_t i = 0; i < value_out[k]; ++i) outputs[out_pins[i]] = law.outputs[i];
        laws[k] = kernel_of(h, library, entry, std::string("nodus.house.pond.ground.") + names[k], inputs, outputs);
        present[k] = true;
        for (const auto& name : law.inputs) cls.add(name);
        for (const auto& name : law.outputs) cls.add(name);
        cls.add(std::string("pond_ground_") + names[k] + "_ask");
    }
    // The packing law (ground_press_law: its library, entry and cells a call, then the kernel's buffer of each value). A
    // package without it lays the ground without one: soil dug, filled and fallen is loose, and nothing packs it.
    std::optional<CpuLawSettings> press_law;
    for (auto& row : h.lines_of("ground_press_law")) {
        std::string library, entry;
        row >> std::quoted(library) >> std::quoted(entry) >> setup.press_lanes;
        std::array<std::vector<std::string>, 2> buffers;
        auto& press = setup.press;
        press.inputs.clear();
        press.outputs.clear();
        for (std::size_t i = 0; i < GroundSetup::kPressInputs; ++i) press.inputs.push_back("pond_ground_press_in" + std::to_string(i));
        for (std::size_t i = 0; i < GroundSetup::kPressOutputs; ++i) press.outputs.push_back("pond_ground_press_out" + std::to_string(i));
        for (std::size_t side = 0; side < 2; ++side) {
            const auto& names = side ? press.outputs : press.inputs;
            buffers[side].resize(names.size());
            for (const auto& name : names) {
                std::size_t pin{};
                if (!(row >> pin) || pin >= names.size() || !buffers[side][pin].empty() || setup.press_lanes < 1)
                    throw std::runtime_error("Invalid ground packing law");
                buffers[side][pin] = name;
                cls.add(name, std::uint64_t(setup.press_lanes));
            }
        }
        press_law = kernel_of(h, library, entry, "nodus.house.pond.ground.press", buffers[0], buffers[1]);
        press_law->batch = std::uint64_t(setup.press_lanes);
        cls.add("pond_ground_press_ask");
    }
    if (!press_law) setup.press = {};
    cls.add(setup.busy);
    auto* house = h.house;
    const auto t = h.table(house, "Pond ground");
    h.table_class(house, t, cls.text());
    h.power_board(house, t, always_on(), {});
    ground_table = t;
    h.flow(house, t, "flow_loop");
    ground_row = h.row(house, t, "pond_ground", saved(setup));
    h.flow(house, t, "flow_break", setup.busy, 0);
    for (std::size_t k = 0; k < 3; ++k)
        if (present[k]) gated_law(h, house, t, std::string("pond_ground_") + names[k] + "_ask", laws[k]);
    if (press_law) gated_law(h, house, t, "pond_ground_press_ask", *press_law);
    h.flow(house, t, "flow_end");
    boundary_in(house, "ground_order", t, port(ground_row, 1), sizeof(GroundOrder), 256, false);
    boundary_out(house, "ground_state", t, port(ground_row, 2), sizeof(GroundState), 64, false);
    // The pond's water: the fountain's level to the ground, and what the ground takes or returns back to it.
    edge(house, pond_table, port(pond_row, 3), t, port(ground_row, 3), sizeof(PondLevel), 2, true, "the pond's level");
    edge(house, t, port(ground_row, 4), pond_table, port(pond_row, 4), sizeof(double), 64, false, "the pond's draws");
}

// The geometry fibers: one canvas, a table per board (the publisher, then each placed receiver) holding a relay row,
// the publisher fanning the newest region out and each receiver reporting it on its own boundary port.
void lay_terrain_fibers(HouseBuild& h) {
    if (!h.has("map_terrain_geometry")) return;
    std::string publisher;
    {
        auto lines = h.lines_of("map_terrain_geometry");
        if (!(lines.front() >> std::quoted(publisher)) || publisher.empty())
            throw std::runtime_error("Invalid terrain Geometry board");
    }
    struct Fiber { std::string receiver; int slots{}; };
    std::array<Fiber, 3> fibers;
    constexpr std::array<const char*, 3> services{"pond", "irrigation", "soil"};
    for (auto& row : h.lines_of("map_terrain_fiber")) {
        std::string service, board;
        int slots{};
        if (!(row >> std::quoted(service) >> std::quoted(board) >> slots) || board.empty() || slots < 1 || slots > 16)
            throw std::runtime_error("Invalid terrain geometry fiber");
        const auto found = std::ranges::find(services, service);
        if (found == services.end()) throw std::runtime_error("Unknown terrain receiver " + service);
        auto& fiber = fibers[std::size_t(found - services.begin())];
        if (!fiber.receiver.empty()) throw std::runtime_error("Duplicate terrain receiver " + service);
        fiber = {board, slots};
    }
    auto* canvas = h.place_parent(publisher);
    constexpr std::size_t bytes = sizeof(studio::TerrainGeometry);
    // A fiber table is the fiber's relay for a board, not the board itself (the Geometry Filter's own table holds that
    // identity): it is named <board>/terrain_fiber.
    const auto relay = [](const std::string& board) { return board + "/terrain_fiber"; };
    const auto board = [&](const std::string& name, bool receiver, bool forward) {
        auto* canvas=receiver?h.place_parent(name):h.place_parent(publisher);
        const auto t = h.table(canvas, relay(name));
        h.table_class(canvas, t, ClassText{"TerrainFiber"}.text());
        h.power_board(canvas, t, always_on(), {});
        const auto r = h.row(canvas, t, "terrain_relay", saved(TerrainRelaySettings{std::uint32_t(bytes), receiver, forward}));
        // Stateless latest-only relays have no timer or outstanding response to service.
        if (!nodus_headless_set_port_empty(canvas, t, port(r, 0), nodus::kPortEmptyWait))
            throw std::runtime_error("Cannot set the terrain fiber's input contract");
        return std::pair{t, r};
    };
    const auto [sender, source] = board(publisher, false, false);
    for (std::size_t i = 0; i < fibers.size(); ++i) {
        if (fibers[i].receiver.empty()) continue;
        const auto& fiber = fibers[i];
        const auto [receiver, row] = board(fiber.receiver, true, i != std::size_t(studio::TerrainReceiver::irrigation));
        auto* end=h.place_parent(fiber.receiver);
        const NodusHeadlessFifoConfig fifo{int32_t(bytes),fiber.slots,fiber.slots,-1,2,0,0};
        char why[512]{};
        if (nodus_headless_connect_across(canvas,sender,port(source,int(i)+1),end,receiver,port(row,0),
                                           fiber.receiver.c_str(),&fifo,why,sizeof(why))<0)
            throw std::runtime_error("Cannot connect terrain fiber: "+std::string(why));
        // Each delivery is reported to the shell's view of the ground on its own port.
        boundary_out(end, "terrain_report_" + std::to_string(i), receiver, port(row, 2), bytes, fiber.slots, true);
    }
    // The ground's geometry to the publisher, and the pond and soil receivers' deliveries back to the ground.
    if (ground_table >= 0) {
        h.cable("@Pond ground.pond_ground:7 > @" + relay(publisher) + ".terrain_relay:0", "bytes 832 slots 1 keep 1");
        constexpr std::array<std::size_t, 2> roles{std::size_t(studio::TerrainReceiver::pond),
                                                   std::size_t(studio::TerrainReceiver::soil)};
        for (std::size_t r = 0; r < 2; ++r)
            if (!fibers[roles[r]].receiver.empty())
                h.cable("@" + relay(fibers[roles[r]].receiver) + ".terrain_relay:1 > @Pond ground.pond_ground:" +
                            std::to_string(8 + r),
                        "bytes 832 slots 8 keep 8");
    }
}

}  // namespace

void build_outdoors(HouseBuild& h) {
    lay_heavens(h);
    lay_luminaires(h);
    lay_irrigation(h);
    lay_pond(h);
    lay_ground(h);
    lay_terrain_fibers(h);
}

// The cables that end on cabled card sockets: the cloud card, the soil cards, the pond stage cards and the pond's
// structure cards. The sockets belong to another subsystem and stand only after build_outdoors has run, so this is
// called once everything is laid (from main after build_objects, or by build_cables).
void build_outdoors_cards(HouseBuild& h) {
    const std::string packets = "bytes 8 slots 4 type abstract-tensor dtype 16";
    // A card's socket is one of its board's contacts: "@<board>.io:<n>", numbered as its machine table numbers them.
    const auto socket = [&](const std::string& board, const std::string& contact) {
        const auto n = nodus::machine::machine_contact(card_design(h, board), contact);
        if (n < 0) throw std::runtime_error("The card on " + board + " has no socket " + contact);
        return "@" + board + ".io:" + std::to_string(n);
    };
    if (heavens.clouds >= 0 && !cloud_card.empty()) {
        const auto card = card_design(h, cloud_card);
        (void)card;
        // The board's question to the card's enable contact, its answer back on two.
        h.cable("@Heavens clouds.heavens_clouds_in:5 > " + socket(cloud_card, "enable"), packets);
        h.cable(socket(cloud_card, "light_loss") + " > @Heavens clouds.heavens_clouds_in:1", packets);
        h.cable(socket(cloud_card, "rain_mm_h") + " > @Heavens clouds.heavens_clouds_in:2", packets);
    }
    // The heavens' sky texture, cloud texture and sky state reach the Phong raster row on its ports 13, 14 and 15: the row sits on
    // the first GPU worker board (build_compute.cpp's raster board).
    {
        const std::string raster_board = h.raster_board();
        if (!raster_board.empty()) {
            const std::string frames = "bytes 8 slots 2 type abstract-tensor dtype 16 empty skip";
            const std::string raster = "@" + raster_board + ".phong_raster:";
            if (heavens.atmosphere >= 0) {
                h.cable("@Heavens atmosphere.heavens_atmosphere_out:3 > " + raster + "13", frames);
                h.cable("@Heavens atmosphere.heavens_atmosphere_out:2 > " + raster + "15", frames);
            }
            if (heavens.clouds >= 0) h.cable("@Heavens clouds.heavens_clouds_out:3 > " + raster + "14", frames);
        }
    }
    int pin = 4;
    for (std::size_t i = 0; i < soil_boards.size(); ++i) {
        const auto& board = soil_boards[i];
        h.cable("@Garden irrigation.garden_irrigation:" + std::to_string(pin) + " > " + socket(board, "soil_selector"),
                packets);
        constexpr std::array<const char*, 3> outputs{"capacity", "infiltration", "drain"};
        for (int k = 0; k < 3; ++k)
            h.cable(socket(board, outputs[std::size_t(k)]) + " > @Garden irrigation.garden_irrigation:" +
                        std::to_string(pin + 1 + k),
                    packets);
        pin += 4;
    }
    const std::string stage_packets = "bytes 8 slots 8 type abstract-tensor dtype 16";
    pin = 5;
    for (std::size_t k = 0; k < 4; ++k) {
        if (pond_cards[k].empty()) continue;
        const auto design = card_design(h, pond_cards[k]);
        if (design.inputs.size() != std::size_t(pond_columns[k]) || design.outputs.size() != 1)
            throw std::runtime_error("The pond card's contacts differ from its stage: " + pond_cards[k]);
        for (const auto& [name, field] : design.inputs)
            h.cable("@Pond fountain.pond_fountain:" + std::to_string(pin++) + " > " + socket(pond_cards[k], name),
                    stage_packets);
        h.cable(socket(pond_cards[k], design.outputs[0].first) + " > @Pond fountain.pond_fountain:" +
                    std::to_string(pin++),
                stage_packets);
    }
    pin = 18;   // pond_ground.h: the fixed pins, then per card its inputs out and its results in
    for (std::size_t c = 0; c < 2; ++c) {
        if (ground_cards[c].empty()) continue;
        const auto design = card_design(h, ground_cards[c]);
        for (const auto& [name, field] : design.inputs)
            h.cable("@Pond ground.pond_ground:" + std::to_string(pin++) + " > " + socket(ground_cards[c], name),
                    stage_packets);
        for (const auto& [name, field] : design.outputs)
            h.cable(socket(ground_cards[c], name) + " > @Pond ground.pond_ground:" + std::to_string(pin++),
                    stage_packets);
    }
}

void carry_outdoors(HouseBuild&, Carry& c, bool restore) {
    const std::pair<const char*, int*> numbers[] = {
        {"heavens.ephemeris", &heavens.ephemeris}, {"heavens.atmosphere", &heavens.atmosphere},
        {"heavens.clouds", &heavens.clouds}, {"heavens.ephemeris_in", &heavens.ephemeris_in},
        {"heavens.ephemeris_out", &heavens.ephemeris_out}, {"heavens.atmosphere_in", &heavens.atmosphere_in},
        {"heavens.atmosphere_out", &heavens.atmosphere_out}, {"heavens.clouds_in", &heavens.clouds_in},
        {"heavens.clouds_out", &heavens.clouds_out}, {"irrigation_table", &irrigation_table}, {"pond_table", &pond_table},
        {"ground_table", &ground_table}, {"pond_row", &pond_row}, {"ground_row", &ground_row},
        {"irrigation_row", &irrigation_row}};
    for (const auto& [key, value] : numbers) {
        const std::string k = std::string("outdoors.") + key;
        if (restore) *value = int(c.number(k, -1));
        else c.put(k, (long long)*value);
    }
    const auto strings = [&](const std::string& key, std::string* first, std::size_t count) {
        for (std::size_t i = 0; i < count; ++i) {
            const auto k = "outdoors." + key + "." + std::to_string(i);
            if (restore) first[i] = c.text(k);
            else c.put(k, first[i]);
        }
    };
    for (std::size_t k = 0; k < pond_columns.size(); ++k) {
        const std::string key = "outdoors.pond_columns." + std::to_string(k);
        if (restore) pond_columns[k] = int(c.number(key, 0));
        else c.put(key, (long long)pond_columns[k]);
    }
    strings("cloud_card", &cloud_card, 1);
    strings("pond_cards", pond_cards.data(), pond_cards.size());
    strings("ground_cards", ground_cards.data(), ground_cards.size());
    if (restore) soil_boards.assign(std::size_t(c.number("outdoors.soil_boards", 0)), {});
    else c.put("outdoors.soil_boards", (long long)soil_boards.size());
    strings("soil_board", soil_boards.data(), soil_boards.size());
}

}  // namespace house_build

// build_fabricators: see house_build.h. Each fabricator machine's output: the row (fabricator_output) that turns a job the
// machine finished into a manufactured part with its full accounting (engine_toy/manufacture.py):
//   - map_fabricator "<machine identity>" "<name>" "<marking>"     a fabricator and how it marks what it makes
//   - map_product "<machine>" "<key>" "<make>" "<model>" "<version>" "<lot>" "<revision>"   what its row can issue a unit of
//   - map_job_product "<machine>" "<job name>" "<product key>"     which job on the machine's card makes which product
// A machine with a card that counts its finished jobs (the sheet motion cards: the bench printer, the sheet cutter, the
// sheet brake; the Fabricator Server's panel order card, whose `completed` count of boards the etcher and the assembler each
// watch) holds the row in that card's own table, after its chip and mail slot, watching the card's `completed` lanes. The
// others (the winder, the woodshop, the garage engine shop, the office's purchase, and the chip programmer) hold their row on a
// table of their own named "<machine>/output". The chip programmer's job is its canvas's own burn on its link and has no job row
// here; the others have a job row (fabricator_job) on a table "<machine>/jobs" in the machine's canvas: orders arrive on the
// canvas port "orders:<machine>", reports leave on "reports:<machine>", the jobs done go to the output row's pin 0, and the
// machine's stock is its table's `stock` field (opened by a field_values BIOS row). Its recipes are a product each (a job that
// takes no time and draws on no stock) unless declared (map_fabricator_recipe, map_fabricator_stock) or, for the engine shop,
// its stations' work (engine_shop_*).
// Every row is cabled, one to one, to its own lane of the unit register (orders out, receipts in) and to the inventory's
// edit pin (the new part in); the lanes are the register's `lanes`, in the order of the map_fabricator lines of the
// fabricators that make anything (build_objects counts them the same way). Each marks on a table "<machine>/marks" with a
// mark_decal row cabled from the output row's pin 4 (the decal pictures leave on its pins 1 and 2: the draw of the part takes
// them); the brake holds brake_wear in its card's table instead (its bend records cabled to the output row's pin 6). The output rows' clock pin is left unwired: a table with a
// clock_seconds field (a timing card's) gives it directly: each table of a fabricator's own (its output table, its jobs table)
// carries the standard timing card of the room timing card's product (build_timing's lay_timing_card) after its power board, so
// it holds the machine's game time; the card's clock pin is the House Clock's, cabled by the house and never here. A card's
// table (sheet motion, panel order) is that card's own.
// BIOS rows: none on the output table; the job table's is the field_values of its opening stock.
#include "house_build.h"

#include "house/brake_wear.h"
#include "house/fabricator_job.h"
#include "house/fabricator_output.h"
#include "house/field_values.h"
#include "house/inventory.h"
#include "house/mark_decal.h"
#include "house/unit_register.h"

#include <algorithm>
#include <cstdint>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace house_build {
studio::machines::BrakeStockProfile prepared_brake_stock(HouseBuild&,const std::string&);
namespace {

constexpr int board_port(int row, int pin = 0) {
    return GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE + pin;
}
NodusHeadlessFifoConfig packets(std::int32_t bytes, std::int32_t slots) { return {bytes, slots, 0, -1, 2, 0, 0}; }

struct Found { NodusHeadlessGraph* graph{}; int table{}, row{}; };
void find_rows(NodusHeadlessGraph* graph, const std::string& tool_id, std::vector<Found>& out) {
    const int tables = nodus_headless_get_module_count(graph);
    for (int module = 0; module < tables; ++module) {
        const int rows = nodus_headless_get_module_row_count(graph, module);
        for (int row = 0; row < rows; ++row) {
            GP_CanvasModuleRowInfo info{};
            char id[512]{};
            if (nodus_headless_get_module_row(graph, module, row, &info, id, sizeof(id)) && same_tool(tool_id, id)) out.push_back({graph, module, row});
            if (auto* nested = nodus_headless_row_canvas(graph, module, row)) find_rows(nested, tool_id, out);
        }
    }
}
std::string word(std::istringstream& in, const char* what) {
    std::string s;
    if (!(in >> std::quoted(s))) throw std::runtime_error(std::string("Invalid fabricator declaration: ") + what);
    return s;
}

struct Fabricator {
    std::string identity, name, marking;
    studio::machines::FabricatorOutputSettings settings;
    bool jobs{};                                       // a job row of its own does its jobs (the others' jobs are counted by their cards)
    studio::machines::FabricatorJobSettings job;       // its job row's settings, when it has one
    std::vector<double> opening;                       // the opening stock of each of the job row's lanes
};

// A fabricator's marking that is no mark at all: the brake keeps its stroke record (brake_wear) and draws nothing.
constexpr const char* kStrokeRecord = "stroke-record";

double number(std::istringstream& in, const char* what) {
    double v{};
    if (!(in >> v)) throw std::runtime_error(std::string("Invalid fabricator declaration: ") + what);
    return v;
}
std::vector<studio::machines::JobStock> stock_list(std::istringstream& in, const char* what) {
    const auto n = std::size_t(number(in, what));
    if (n > 64) throw std::runtime_error(std::string("Too many stock lanes in a recipe: ") + what);
    std::vector<studio::machines::JobStock> out;
    for (std::size_t i = 0; i < n; ++i) {
        auto lane = word(in, what);
        out.push_back({std::move(lane), number(in, what)});
    }
    return out;
}
// A machine's canvas: the machine already laid under the identity, else a new one in the house.
NodusHeadlessGraph* machine_canvas(HouseBuild& h, const std::string& identity, NodusHeadlessGraph** parent, int* holder) {
    NodusHeadlessGraph* where = nullptr;
    const int t = nodus_headless_find_place(h.top, ("@" + identity).c_str(), &where);
    if (t >= 0) {
        auto* child = nodus_headless_row_canvas(where, t, 0);
        if (!child) throw std::runtime_error(identity + " is a table, not a machine");
        *parent = where;
        *holder = t;
        return child;
    }
    *parent = h.place_parent(identity);
    return h.machine(*parent, identity, holder);
}
void declare_port(NodusHeadlessGraph* canvas, const std::string& name, bool input, int table, int contact, const NodusHeadlessFifoConfig& fifo) {
    const int p = nodus_headless_declare_canvas_port(canvas, name.c_str(), input ? GP_CANVAS_PORT_IN : GP_CANVAS_PORT_OUT, 1);
    if (p < 0) throw std::runtime_error("Cannot declare the port " + name);
    const int root = nodus_headless_canvas_root_module(canvas);
    const GP_CanvasEdgeDesc ends = input ? GP_CanvasEdgeDesc{root, p, table, contact} : GP_CanvasEdgeDesc{table, contact, root, p};
    const int e = nodus_headless_add_edge(canvas, &ends, 0);
    if (e < 0 || !nodus_headless_configure_edge_fifo(canvas, e, &fifo)) throw std::runtime_error("Cannot wire the port " + name);
}

}  // namespace

void build_fabricators(HouseBuild& h) {
    if (!h.has("map_fabricator")) return;
    std::vector<Fabricator> fabricators;
    std::map<std::string, std::size_t> by_identity;
    for (auto& line : h.lines_of("map_fabricator")) {
        Fabricator f;
        f.identity = word(line, "identity");
        f.name = word(line, "name");
        f.marking = word(line, "marking");
        f.settings.made_by = f.identity;
        f.settings.marking = f.marking;
        if (!by_identity.emplace(f.identity, fabricators.size()).second) throw std::runtime_error("Fabricator declared twice: " + f.identity);
        fabricators.push_back(std::move(f));
    }
    const auto fabricator = [&](const std::string& identity) -> Fabricator& {
        const auto at = by_identity.find(identity);
        if (at == by_identity.end()) throw std::runtime_error("A product of no fabricator: " + identity);
        return fabricators[at->second];
    };
    for (auto& line : h.lines_of("map_product")) {
        auto& f = fabricator(word(line, "product machine"));
        studio::machines::FabricatorProduct p;
        p.key = word(line, "product key");
        p.make = word(line, "product make");
        p.model = word(line, "product model");
        p.version = word(line, "product version");
        p.lot = word(line, "product lot");
        p.revision = word(line, "product revision");
        f.settings.products.push_back(std::move(p));
    }
    std::map<std::string, std::map<std::string, std::string>> job_product;   // machine -> job name -> product key
    for (auto& line : h.lines_of("map_job_product")) {
        const auto machine = word(line, "job machine");
        const auto job = word(line, "job name");
        job_product[machine][job] = word(line, "job product");
    }
    // The sheet motion cards: the card's board, and each job slot's name.
    std::map<std::string, std::map<std::size_t, std::string>> card_jobs;   // board -> slot -> job name
    for (auto& line : h.lines_of("map_sheet_job")) {
        const auto board = word(line, "sheet job board");
        std::size_t slot{};
        line >> slot;
        card_jobs[board][slot] = word(line, "sheet job name");
    }
    std::map<std::string, std::string> card_of;   // machine identity -> its card's board
    std::map<std::int64_t, std::string> revisions;
    for (auto& row : h.lines_of("inventory_output_item")) {
        std::int64_t index{}, bin{};
        if (!(row >> index >> bin)) throw std::runtime_error("Invalid output pickup");
        revisions[index] = word(row,"output revision");
    }
    std::map<std::string, std::vector<studio::machines::FabricatorPickup>> pickups;
    for (auto& row : h.lines_of("inventory_output_producer")) {
        std::int64_t index{};
        std::string board, recipe;
        if (!(row >> index >> std::quoted(board)) || !revisions.count(index)) throw std::runtime_error("Invalid pickup producer");
        if (row >> std::quoted(recipe) && !recipe.empty())
            pickups[board].push_back({recipe, revisions.at(index), index});
    }
    std::map<std::string, std::string> blank_sources;
    for (auto& line : h.lines_of("map_sheet_motion")) {
        const auto board = word(line, "sheet motion board");
        const auto slash = board.rfind('/');
        if (slash != std::string::npos) {
            const auto owner = board.substr(0, slash);
            card_of[owner] = board;
            if (board.ends_with("/filament-printer.motion_board")) {
                const auto entry = by_identity.find(owner);
                if (entry == by_identity.end() || fabricators[entry->second].name != "printer")
                    throw std::runtime_error("No printer production record for installed motion board " + board);
            }
        }
        std::string schema,descriptor,source;
        if (line >> std::quoted(schema) >> std::quoted(descriptor) >> std::quoted(source) && !source.empty() &&
            job_product[source.substr(0,source.rfind('/'))]["cover"] == "sheet/cover-blank")
            blank_sources[board] = source;
    }
    // The Fabricator Server's panel order card counts the boards its jobs finish (`completed`, an int32): the etcher and the
    // assembler that make the boards each hold their row in that card's table and watch the one count, for the job "board".
    std::string panel_board;
    for (auto& line : h.lines_of("map_panel_order")) panel_board = word(line, "panel order board");

    // What the machines with a job row of their own do. A recipe per product (a job that takes no time and draws on no stock),
    // overlaid by the declared stock and recipes (map_fabricator_stock "<machine>" "<lane>" <count>; map_fabricator_recipe
    // "<machine>" "<product>" <seconds> "<cost lane>" <n> ("<lane>" <count>)... <n> ("<lane>" <count>)...) and, for the machine
    // that makes the shop's engines, by the engine shop's own stations (engine_shop_*): each station's work on an engine takes
    // its parts and gives its pieces, and the assembly that gives the engine's output item reports the engine made.
    std::map<std::string, std::vector<std::pair<std::string, double>>> declared_stock;
    for (auto& line : h.lines_of("map_fabricator_stock")) {
        auto machine = word(line, "stock machine");
        auto lane = word(line, "stock lane");
        declared_stock[machine].emplace_back(std::move(lane), number(line, "stock count"));
    }
    std::map<std::string, std::map<std::string, studio::machines::JobRecipe>> declared_recipe;
    for (auto& line : h.lines_of("map_fabricator_recipe")) {
        auto machine = word(line, "recipe machine");
        studio::machines::JobRecipe r;
        r.name = r.product = word(line, "recipe product");
        r.seconds = number(line, "recipe seconds");
        r.cost_lane = word(line, "recipe cost lane");
        r.requires_ = stock_list(line, "recipe requires");
        r.produces = stock_list(line, "recipe produces");
        declared_recipe[machine][r.product] = std::move(r);
    }
    struct ShopWork { std::string name, engine; std::vector<std::string> takes, gives; };
    std::vector<ShopWork> shop_work;
    std::map<std::string, std::string> shop_output;   // engine -> the item its assembly gives
    {
        std::string station;
        const auto parts = [&](std::istringstream& in) {
            std::vector<std::string> names;
            const auto n = std::size_t(number(in, "engine shop parts"));
            if (n > 16) throw std::runtime_error("Invalid engine shop station parts");
            for (std::size_t i = 0; i < n; ++i) names.push_back(word(in, "engine shop part"));
            return names;
        };
        for (const auto& [key, rest] : h.ordered) {
            if (key != "engine_shop_recipe" && key != "engine_shop_station" && key != "engine_shop_selector" && key != "engine_shop_work") continue;
            std::istringstream in(rest);
            if (key == "engine_shop_recipe") {
                number(in, "engine shop pose");
                const auto engine = word(in, "engine shop engine");
                word(in, "engine shop label");
                shop_output[engine] = word(in, "engine shop output");
            } else if (key == "engine_shop_work") {
                const auto engine = word(in, "engine shop engine");
                auto takes = parts(in);
                auto gives = parts(in);
                shop_work.push_back({station + ":" + engine, engine, std::move(takes), std::move(gives)});
            } else {
                station = word(in, "engine shop station");
                for (int i = 0; i < 9; ++i) number(in, "engine shop station pose");
                if (key == "engine_shop_station") {
                    auto takes = parts(in);
                    auto gives = parts(in);
                    if (!takes.empty() || !gives.empty()) shop_work.push_back({station, std::string(), std::move(takes), std::move(gives)});
                }
            }
        }
    }
    std::string programmer_owner;   // the chip programmer's job is its canvas's own (a burn on its link), not a timed job here
    for (auto& line : h.lines_of("map_programmer")) {
        const auto board = word(line, "programmer board");
        programmer_owner = board.substr(0, board.rfind('/'));
    }
    for (auto& f : fabricators) {
        if (f.settings.products.empty() || card_of.count(f.identity) || f.identity == programmer_owner) continue;
        const auto board_job = job_product.find(f.identity);
        if (!panel_board.empty() && board_job != job_product.end() && board_job->second.count("board")) continue;
        f.jobs = true;
        auto lane_of = [&](const std::string& lane) {
            auto& lanes = f.job.lanes;
            const auto at = std::find(lanes.begin(), lanes.end(), lane);
            if (at != lanes.end()) return std::size_t(at - lanes.begin());
            lanes.push_back(lane);
            f.opening.push_back(0.);
            return lanes.size() - 1;
        };
        const auto shop_product = [&](const std::string& engine) {
            const auto key = "engine/" + engine;
            return std::any_of(f.settings.products.begin(), f.settings.products.end(), [&](const auto& p) { return p.key == key; });
        };
        const bool shop = std::any_of(shop_output.begin(), shop_output.end(), [&](const auto& e) { return shop_product(e.first); });
        const auto declared = declared_recipe.find(f.identity);
        for (const auto& product : f.settings.products) {
            if (shop && product.key.rfind("engine/", 0) == 0) continue;   // the shop's engines are made by its stations, below
            studio::machines::JobRecipe r;
            r.name = r.product = product.key;
            if (declared != declared_recipe.end() && declared->second.count(product.key)) r = declared->second.at(product.key);
            f.job.recipes.push_back(std::move(r));
        }
        if (shop)
            for (const auto& work : shop_work) {
                studio::machines::JobRecipe r;
                r.name = work.name;
                for (const auto& item : work.takes) r.requires_.push_back({item, 1.});
                for (const auto& item : work.gives) r.produces.push_back({item, 1.});
                const auto output = shop_output.find(work.engine);
                if (output != shop_output.end() && shop_product(work.engine) &&
                    std::find(work.gives.begin(), work.gives.end(), output->second) != work.gives.end()) {
                    r.product = "engine/" + work.engine;
                    r.produces.clear();            // the engine is a unit now, not a piece in stock
                }
                // the station's declared time and raw stock (map_fabricator_recipe "<machine>" "<station>:<engine>" ...)
                if (declared != declared_recipe.end() && declared->second.count(r.name)) {
                    const auto& d = declared->second.at(r.name);
                    r.seconds = d.seconds;
                    r.cost_lane = d.cost_lane;
                    r.requires_.insert(r.requires_.end(), d.requires_.begin(), d.requires_.end());
                    r.produces.insert(r.produces.end(), d.produces.begin(), d.produces.end());
                }
                f.job.recipes.push_back(std::move(r));
            }
        for (auto& r : f.job.recipes) {
            if (!r.cost_lane.empty()) lane_of(r.cost_lane);
            for (const auto& item : r.requires_) lane_of(item.lane);
            for (const auto& item : r.produces) lane_of(item.lane);
        }
        if (const auto stock = declared_stock.find(f.identity); stock != declared_stock.end())
            for (const auto& [lane, count] : stock->second) f.opening[lane_of(lane)] = count;
    }

    // Each table of a fabricator's own carries the standard timing card (build_timing's), so it holds clock_seconds: the
    // machine's game time. Its clock pin is the House Clock's to cable and is left unwired here.
    const auto timing = timing_product(h);
    const auto timed = [&](const std::string& class_text) { return timing.empty() ? class_text : timed_class(h, timing, class_text); };
    const auto timed_rows = [&](NodusHeadlessGraph* canvas, int table) { if (!timing.empty()) lay_timing_card(h, canvas, table, timing); };

    // Lay each row that has something to issue: in its card's table, or on a table of its own.
    std::vector<std::size_t> lanes;   // fabricator index of each lane, in lane order
    for (std::size_t k = 0; k < fabricators.size(); ++k) {
        auto& f = fabricators[k];
        if (f.settings.products.empty()) continue;
        const auto lane = std::uint64_t(lanes.size());
        lanes.push_back(k);
        f.settings.ticket_base = lane << 40;
        NodusHeadlessGraph* canvas = nullptr;
        int table = -1;
        const auto board_job = job_product.find(f.identity);
        const bool on_panel_card = !panel_board.empty() && board_job != job_product.end() && board_job->second.count("board") &&
                                   !card_of.count(f.identity);
        if (on_panel_card) {
            card_of[f.identity] = panel_board;
            table = nodus_headless_find_place(h.top, ("@" + panel_board).c_str(), &canvas);
            if (table < 0 || !canvas) throw std::runtime_error("The panel order card " + panel_board + " is not laid");
            f.settings.watches.push_back({"completed", 0, board_job->second.at("board")});
        } else if (const auto card = card_of.find(f.identity); card != card_of.end()) {
            table = nodus_headless_find_place(h.top, ("@" + card->second).c_str(), &canvas);
            if (table < 0 || !canvas) throw std::runtime_error("The sheet motion card " + card->second + " is not laid");
            const auto products = job_product.find(f.identity);
            f.settings.pickups = pickups[card->second];
            f.settings.receives_blanks = blank_sources.contains(card->second);
            f.settings.certifies_blanks = f.settings.receives_blanks && h.has("map_brake_ductility") &&
                h.has("map_records_cabinet") && h.has("map_stock_form");
            f.settings.forwards_blanks = std::any_of(blank_sources.begin(),blank_sources.end(),
                [&](const auto& pair) { return pair.second == card->second; });
            if (f.marking == kStrokeRecord) f.settings.bends_per_job = h.lines_of("map_brake_bend").size();
            for (const auto& [slot, job] : card_jobs[card->second]) {
                if (products == job_product.end() || !products->second.count(job)) continue;   // a job with no product (custom mesh)
                f.settings.watches.push_back({"completed", std::uint32_t(slot), products->second.at(job), job});
            }
        } else {
            NodusHeadlessGraph* parent = nullptr;
            int holder = -1;
            canvas = f.jobs ? machine_canvas(h, f.identity, &parent, &holder) : h.place_parent(f.identity);
            table = h.table(canvas, f.identity + "/output");
            h.table_class(canvas, table, timed("nodus.table-class.v1\nclass FabricatorOutput\n" + std::string(kPowerBoardFields)));
            h.machine_power_board(canvas, table, f.identity + "/output", latch_settings(3, 85., 60., 1), {});
            timed_rows(canvas, table);
        }
        h.row(canvas, table, "fabricator_output", saved(f.settings));
    }
    if (lanes.empty()) return;

    // The cables: one lane each of the register, and the inventory's edit pin.
    const auto tool = [&](const char* name) {
        const auto id = h.tool_id(name);
        if (id.empty()) throw std::runtime_error(std::string("The row ") + name + " did not build");
        return id;
    };
    std::vector<Found> producers, registers, inventories;
    find_rows(h.top, tool("fabricator_output"), producers);
    find_rows(h.top, tool("unit_register"), registers);
    find_rows(h.top, tool("inventory"), inventories);
    if (registers.size() != 1 || inventories.size() != 1)
        throw std::runtime_error("The fabricators need the one unit register and the one inventory");
    if (producers.size() != lanes.size()) throw std::runtime_error("Not every fabricator's output row was found");
    // The rows were laid in lane order, but the tree finds them in its own: each is told apart by its made_by (its machine).
    // (Rows of one table, the panel order card's etcher and assembler, come in the order they were laid.)
    std::map<std::string, std::vector<Found>> by_machine;
    for (const auto& found : producers) {
        char identity[256]{};
        // a card's table is named by the card's board; a table of its own by "<machine>/output"
        if (nodus_headless_module_identity(found.graph, found.table, identity, sizeof(identity)) < 0)
            throw std::runtime_error("A fabricator's output table has no identity");
        by_machine[identity].push_back(found);
    }
    for (auto& [place, rows] : by_machine) std::sort(rows.begin(), rows.end(), [](const Found& a, const Found& b) { return a.row < b.row; });
    std::map<std::string, std::size_t> taken_in;   // how many rows of a table are already matched to a lane
    char error[256]{};
    const auto order = packets(int(sizeof(studio::machines::UnitOrder)), 16);
    const auto receipt = packets(int(sizeof(studio::machines::UnitReceipt)), 16);
    const auto edit = packets(int(sizeof(studio::machines::InventoryEdit)), 64);
    const auto& reg = registers.front();
    const auto& inv = inventories.front();
    for (const auto& [board,source] : blank_sources) {
        const auto& from = by_machine.at(source).at(0);
        const auto& to = by_machine.at(board).at(0);
        const auto packet = packets(int(sizeof(studio::machines::SheetBlank)),8);
        if (nodus_headless_connect_across(from.graph,from.table,board_port(from.row,7),to.graph,to.table,
                                          board_port(to.row,8),"registered_cover_blanks",&packet,error,sizeof(error)) < 0)
            throw std::runtime_error("Cannot carry the cutter's registered blanks to the brake: " + std::string(error));
    }
    for (std::size_t lane = 0; lane < lanes.size(); ++lane) {
        const auto& f = fabricators[lanes[lane]];
        const auto card = card_of.find(f.identity);
        const auto place = card != card_of.end() ? card->second : f.identity + "/output";
        const auto at = by_machine.find(place);
        if (at == by_machine.end() || taken_in[place] >= at->second.size()) throw std::runtime_error("No output row on " + place);
        const auto p = at->second[taken_in[place]++];
        const auto name = "units_" + std::to_string(lane);
        if (nodus_headless_connect_across(p.graph, p.table, board_port(p.row, 1), reg.graph, reg.table,
                                          board_port(reg.row, int(2 * lane)), (name + "_orders").c_str(), &order, error, sizeof(error)) < 0 ||
            nodus_headless_connect_across(reg.graph, reg.table, board_port(reg.row, int(2 * lane + 1)), p.graph, p.table,
                                          board_port(p.row, 2), (name + "_receipts").c_str(), &receipt, error, sizeof(error)) < 0 ||
            nodus_headless_connect_across(p.graph, p.table, board_port(p.row, 3), inv.graph, inv.table, board_port(inv.row, 2),
                                          (name + "_inventory").c_str(), &edit, error, sizeof(error)) < 0)
            throw std::runtime_error(f.identity + ": cannot cable its output: " + error);

        // Its mark: the decal row on a table of its own beside the output row (a wire has one writer and one reader), drawn in
        // the machine's marking. The brake does not mark: its table holds the stroke counter and tool wear instead.
        if (f.marking == kStrokeRecord) {
            // the brake's wear law, from its materials (engine_toy sheet_metal_parts.brake_wear_law): metres of nose
            // radius a right-angle fold wears, degrees of bend a metre of it costs
            studio::machines::BrakeWearSettings brake_law;
            if (h.has("map_brake_ductility") && h.has("map_records_cabinet")) {
                for (const auto& product : f.settings.products)
                    if (product.key == "sheet/folded-case") brake_law.lot = product.lot;
                if (brake_law.lot.empty()) throw std::runtime_error("No stock heat for the sheet brake");
            }
            for (auto& law : h.lines_of("map_brake_wear"))
                if (!(law >> brake_law.wear_per_stroke >> brake_law.shortfall_deg_per_wear))
                    throw std::runtime_error("Invalid brake wear law");
            for (auto& law : h.lines_of("map_brake_ductility"))
                if (!(law >> brake_law.thickness >> brake_law.nose_radius >> brake_law.elongation >> brake_law.elongation_spread))
                    throw std::runtime_error("Invalid brake ductility law");
            for (auto& line : h.lines_of("map_brake_bend")) {
                studio::machines::BrakeBend bend;
                if (!(line >> bend.x >> bend.y >> bend.radius)) throw std::runtime_error("Invalid brake bend station");
                brake_law.bends.push_back(bend);
            }
            if (f.settings.certifies_blanks) {
                brake_law.stock=prepared_brake_stock(h,brake_law.lot);
                if (brake_law.stock.thickness!=brake_law.thickness)
                    throw std::runtime_error("Prepared brake tape thickness differs from its purchased sheet form");
                brake_law.version=5;
            }
            const auto wear = h.row(p.graph, p.table, "brake_wear", saved(brake_law));
            if (f.settings.certifies_blanks) {
                const auto selection=packets(int(sizeof(studio::machines::SheetBlank)),1);
                const auto certificate=packets(int(sizeof(studio::machines::SheetCertificateReceipt)),1);
                if (nodus_headless_connect_across(p.graph,p.table,board_port(p.row,9),p.graph,p.table,board_port(wear,4),
                        (name+"_selected_sheet").c_str(),&selection,error,sizeof(error))<0||
                    nodus_headless_connect_across(p.graph,p.table,board_port(wear,5),p.graph,p.table,board_port(p.row,10),
                        (name+"_sheet_certificate").c_str(),&certificate,error,sizeof(error))<0)
                    throw std::runtime_error("Cannot cable the selected sheet certificate: "+std::string(error));
            }
            // Each bend's record (stroke number, tool, commanded and delivered angle) to the output row: the unit's order
            // document names the strokes and the tool its bends were made with.
            const auto bend = packets(int(sizeof(studio::machines::BendRecord)), 16);
            if (nodus_headless_connect_across(p.graph, p.table, board_port(wear, 0), p.graph, p.table, board_port(p.row, 6),
                                              (name + "_bends").c_str(), &bend, error, sizeof(error)) < 0)
                throw std::runtime_error(f.identity + ": cannot cable its bend records: " + error);
        } else {
            const auto marks = h.table(p.graph, f.identity + "/marks");
            h.table_class(p.graph, marks, "nodus.table-class.v1\nclass FabricatorMarks\n" + std::string(kPowerBoardFields));
            h.machine_power_board(p.graph, marks, f.identity + "/marks", latch_settings(3, 85., 60., 1), {});
            const auto decal = h.row(p.graph, marks, "mark_decal", saved(studio::machines::MarkDecalSettings{}));
            const auto mark = packets(int(sizeof(studio::machines::FabricatorMark)), 16);
            if (nodus_headless_connect_across(p.graph, p.table, board_port(p.row, 4), p.graph, marks, board_port(decal, 0),
                                              (name + "_marks").c_str(), &mark, error, sizeof(error)) < 0)
                throw std::runtime_error(f.identity + ": cannot cable its marks: " + error);
        }

        // Its jobs: the job row on a table of its own in the machine, orders in and reports out on the machine's canvas ports,
        // its jobs done on the output row's pin 0, its opening stock set by its BIOS.
        if (f.jobs) {
            const auto jobs = h.table(p.graph, f.identity + "/jobs");
            const auto lanes_n = std::max<std::size_t>(1, f.job.lanes.size());
            h.table_class(p.graph, jobs, timed("nodus.table-class.v1\nclass FabricatorJobs\n" + std::string(kPowerBoardFields) +
                                               "field stock float64 " + std::to_string(lanes_n) + "\n"));
            std::vector<std::pair<std::string, Bytes>> bios;
            if (std::any_of(f.opening.begin(), f.opening.end(), [](double v) { return v != 0.; })) {
                studio::machines::FieldValuesSettings start;
                start.fields.push_back({"stock", f.opening, false});
                bios.emplace_back("field_values", saved(start));
            }
            h.machine_power_board(p.graph, jobs, f.identity + "/jobs", latch_settings(3, 85., 60., 1), bios);
            timed_rows(p.graph, jobs);
            const auto job = h.row(p.graph, jobs, "fabricator_job", saved(f.job));
            const auto done = packets(int(sizeof(studio::machines::FabricatorJobDone)), 16);
            if (nodus_headless_connect_across(p.graph, jobs, board_port(job, 1), p.graph, p.table, board_port(p.row, 0),
                                              (name + "_jobs_done").c_str(), &done, error, sizeof(error)) < 0)
                throw std::runtime_error(f.identity + ": cannot cable its jobs done: " + error);
            declare_port(p.graph, "orders:" + f.identity, true, jobs, board_port(job, 0),
                         packets(int(sizeof(studio::machines::FabricatorOrder)), 32));
            declare_port(p.graph, "reports:" + f.identity, false, jobs, board_port(job, 3),
                         packets(int(sizeof(studio::machines::FabricatorJobReport)), 64));
            NodusHeadlessGraph* parent = nullptr;
            int holder = -1;
            machine_canvas(h, f.identity, &parent, &holder);
            nodus_headless_row_canvas(parent, holder, 0);   // the machine's row takes up the ports declared on its canvas
        }
    }
}

}  // namespace house_build

// build_fabricators: see house_build.h. Each fabricator machine's output: the row (fabricator_output) that turns a job the
// machine finished into a manufactured part with its full accounting (engine_toy/manufacture.py):
//   - map_fabricator "<machine identity>" "<name>" "<marking>"     a fabricator and how it marks what it makes
//   - map_product "<machine>" "<key>" "<make>" "<model>" "<version>" "<lot>" "<revision>"   what its row can issue a unit of
//   - map_job_product "<machine>" "<job name>" "<product key>"     which job on the machine's card makes which product
// A machine with a card that counts its finished jobs (the sheet motion cards: the bench printer, the sheet cutter, the
// sheet brake) holds the row in that card's own table, after its chip and mail slot, watching the card's `completed`
// lanes. The other fabricators (the Fabricator rack's etcher, assembler, winder and chip programmer, the woodshop, the
// garage engine shop, the office's purchase) have no job count in the house yet: each holds its row on a table of its own
// named "<machine>/output", whose "jobs done" pin their job row will cable.
// Every row is cabled, one to one, to its own lane of the unit register (orders out, receipts in) and to the inventory's
// edit pin (the new part in); the lanes are the register's `lanes`, in the order of the map_fabricator lines of the
// fabricators that make anything (build_objects counts them the same way). The marks and the clock pins are for the
// machine's marking and clock wiring.
// BIOS rows: none. The row reads its table and its pins; its products and watches are its settings.
#include "house_build.h"

#include "house/fabricator_output.h"
#include "house/inventory.h"
#include "house/unit_register.h"

#include <cstdint>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace house_build {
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
            if (nodus_headless_get_module_row(graph, module, row, &info, id, sizeof(id)) && tool_id == id) out.push_back({graph, module, row});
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
};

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
    for (auto& line : h.lines_of("map_sheet_motion")) {
        const auto board = word(line, "sheet motion board");
        const auto slash = board.rfind('/');
        if (slash != std::string::npos) card_of[board.substr(0, slash)] = board;
    }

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
        if (const auto card = card_of.find(f.identity); card != card_of.end()) {
            table = nodus_headless_find_place(h.top, ("@" + card->second).c_str(), &canvas);
            if (table < 0 || !canvas) throw std::runtime_error("The sheet motion card " + card->second + " is not laid");
            const auto products = job_product.find(f.identity);
            for (const auto& [slot, job] : card_jobs[card->second]) {
                if (products == job_product.end() || !products->second.count(job)) continue;   // a job with no product (custom mesh)
                f.settings.watches.push_back({"completed", std::uint32_t(slot), products->second.at(job)});
            }
        } else {
            canvas = h.house;
            table = h.table(canvas, f.identity + "/output");
            h.table_class(canvas, table, "nodus.table-class.v1\nclass FabricatorOutput\n" + std::string(kPowerBoardFields));
            h.power_board(canvas, table, latch_settings(3, 85., 60., 1), {});
        }
        h.row(canvas, table, "fabricator_output", saved(f.settings));
    }
    if (lanes.empty()) return;

    // The cables: one lane each of the register, and the inventory's edit pin.
    const auto tool = [&](const char* name) {
        const auto known = h.tool_ids.find(name);
        if (known == h.tool_ids.end() || known->second.empty()) throw std::runtime_error(std::string("The row ") + name + " is not in the house");
        return known->second;
    };
    std::vector<Found> producers, registers, inventories;
    find_rows(h.top, tool("fabricator_output"), producers);
    find_rows(h.top, tool("unit_register"), registers);
    find_rows(h.top, tool("inventory"), inventories);
    if (registers.size() != 1 || inventories.size() != 1)
        throw std::runtime_error("The fabricators need the one unit register and the one inventory");
    if (producers.size() != lanes.size()) throw std::runtime_error("Not every fabricator's output row was found");
    // The rows were laid in lane order, but the tree finds them in its own: each is told apart by its made_by (its machine).
    std::map<std::string, Found> by_machine;
    for (const auto& found : producers) {
        char identity[256]{};
        // a card's table is named by the card's board; a table of its own by "<machine>/output"
        if (nodus_headless_module_identity(found.graph, found.table, identity, sizeof(identity)) < 0)
            throw std::runtime_error("A fabricator's output table has no identity");
        by_machine[identity] = found;
    }
    char error[256]{};
    const auto order = packets(int(sizeof(studio::machines::UnitOrder)), 16);
    const auto receipt = packets(int(sizeof(studio::machines::UnitReceipt)), 16);
    const auto edit = packets(int(sizeof(studio::machines::InventoryEdit)), 64);
    const auto& reg = registers.front();
    const auto& inv = inventories.front();
    for (std::size_t lane = 0; lane < lanes.size(); ++lane) {
        const auto& f = fabricators[lanes[lane]];
        const auto card = card_of.find(f.identity);
        const auto place = card != card_of.end() ? card->second : f.identity + "/output";
        const auto at = by_machine.find(place);
        if (at == by_machine.end()) throw std::runtime_error("No output row on " + place);
        const auto& p = at->second;
        const auto name = "units_" + std::to_string(lane);
        if (nodus_headless_connect_across(p.graph, p.table, board_port(p.row, 1), reg.graph, reg.table,
                                          board_port(reg.row, int(2 * lane)), (name + "_orders").c_str(), &order, error, sizeof(error)) < 0 ||
            nodus_headless_connect_across(reg.graph, reg.table, board_port(reg.row, int(2 * lane + 1)), p.graph, p.table,
                                          board_port(p.row, 2), (name + "_receipts").c_str(), &receipt, error, sizeof(error)) < 0 ||
            nodus_headless_connect_across(p.graph, p.table, board_port(p.row, 3), inv.graph, inv.table, board_port(inv.row, 2),
                                          (name + "_inventory").c_str(), &edit, error, sizeof(error)) < 0)
            throw std::runtime_error(f.identity + ": cannot cable its output: " + error);
    }
}

}  // namespace house_build

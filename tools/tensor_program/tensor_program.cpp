// Lays a row program written by Turing's src/compiler/nodus_row_program.py, and saves it as a canvas or checks it.
//
//   nodus_tensor_program <row library folder> <program.txt> save <out.canvas>
//   nodus_tensor_program <row library folder> <program.txt> check [ticks]     beside the answers written in the file, then
//                                                                             as many ticks again for the time
//
// The file, a line each:  length n | constant name rows columns values | hold name next rows columns values |
//                         table name program | output name | answer name rows columns values
#include "layer.h"

#include <chrono>
#include <cmath>
#include <fstream>

namespace {
using namespace tensor_program;
struct Written {
    std::map<std::string, HeldTensor> constants, answers;
    std::vector<std::tuple<std::string, std::string, HeldTensor>> holds;
    std::vector<std::pair<std::string, std::string>> tables;
    std::vector<std::string> outputs;
};
HeldTensor numbers(std::istream& in, const std::string& name) {
    std::uint64_t r = 0, c = 0;
    must(bool(in >> r >> c) && r && c && r * c <= (1u << 26), name + " has no size");
    HeldTensor t{{r, c}, std::vector<float>(std::size_t(r * c))};
    std::string word;
    for (auto& v : t.values) { must(bool(in >> word), name + " is short of numbers"); v = float(std::strtod(word.c_str(), nullptr)); }
    return t;
}
Written read(const std::string& path) {
    std::ifstream file(path);
    must(bool(file), "no program " + path);
    Written w;
    for (std::string line; std::getline(file, line);) {
        std::istringstream in(line);
        std::string kind, name;
        if (!(in >> kind >> name)) continue;
        if (kind == "constant") w.constants[name] = numbers(in, name);
        else if (kind == "answer") w.answers[name] = numbers(in, name);
        else if (kind == "hold") { std::string next; in >> next; w.holds.emplace_back(name, next, numbers(in, name)); }
        else if (kind == "table") { std::string rest; std::getline(in, rest); w.tables.emplace_back(name, rest); }
        else if (kind == "output") w.outputs.push_back(name);
        else must(kind == "length", "no such line: " + kind);
    }
    return w;
}
// Tables in the order that has each one's operands made before it, as they are to be laid.
std::vector<std::pair<std::string, std::string>> in_order(const Written& w) {
    std::set<std::string> made;
    for (const auto& [name, next, first] : w.holds) made.insert({name, name + "!"});
    std::set<std::string> all;
    for (const auto& [name, program] : w.tables) all.insert(name);
    std::vector<std::pair<std::string, std::string>> left = w.tables, out;
    while (!left.empty()) {
        const auto ready = std::find_if(left.begin(), left.end(), [&](const auto& t) {
            std::istringstream in(t.second);
            for (std::string word; in >> word;) if (all.count(word) && !made.count(word)) return false;
            return true;
        });
        must(ready != left.end(), left.front().first + " waits for itself");
        made.insert(ready->first);
        out.push_back(*ready);
        left.erase(ready);
    }
    return out;
}
// What a hold keeps now.
HeldTensor held_state(NodusHeadlessGraph* g, int table, int row) {
    std::size_t size = 0;
    nodus_headless_get_row_state(g, table, row, nullptr, 0, &size);
    std::vector<std::uint8_t> bytes(size);
    must(size && nodus_headless_get_row_state(g, table, row, bytes.data(), bytes.size(), &size), "a hold does not say what it holds");
    MemoryInputArchive in(bytes);
    house::Reader r{in};
    HeldTensor t;
    must(house::open_settings(r, house::magic("THLD"), 1) && t.pass(r), "a hold's state does not read");
    return t;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) { std::printf("usage: nodus_tensor_program <row library folder> <program.txt> save <out.canvas> | check [ticks]\n"); return 2; }
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        const bool check = std::string(argv[3]) == "check";
        must(check || (std::string(argv[3]) == "save" && argc > 4), "save where?");
        const auto w = read(argv[2]);
        const auto rows = rows_of(argv[1]);
        auto* g = nodus_headless_create();
        Layer l(g, rows);
        for (const auto& [name, t] : w.constants) l.constant(name, t);
        for (const auto& [name, next, first] : w.holds) l.hold(name, next, first);
        for (const auto& [name, program] : in_order(w)) l.table(name, program);
        if (check) for (const auto& [name, t] : w.answers) l.hold("check " + name, name, HeldTensor{t.shape, std::vector<float>(t.values.size(), -9e9f)});
        else for (const auto& name : w.outputs) l.unread(name);
        l.lay(1);
        std::printf("%d tables, %d cables\n", l.count(), nodus_headless_get_edge_count(g));
        if (!check) {
            must(nodus_headless_save_file(g, argv[4]), std::string("not saved: ") + argv[4]);
            nodus_headless_destroy(g);
            return 0;
        }
        for (int k = 0; k < 200; ++k) nodus_headless_step(g, 1. / 60);
        int wrong = 0;
        for (const auto& [name, want] : w.answers) {
            const auto have = held_state(g, l.at("check " + name), 0);
            double worst = have.values.size() == want.values.size() ? 0 : 1e9;
            for (std::size_t k = 0; k < want.values.size() && worst < 1e9; ++k) worst = std::max(worst, double(std::abs(have.values[k] - want.values[k])));
            const bool good = worst < 2e-5;
            wrong += !good;
            std::printf("%-12s furthest from the solver %.2e%s\n", name.c_str(), worst, good ? "" : "   WRONG");
        }
        const int ticks = argc > 4 ? std::atoi(argv[4]) : 2000;
        const auto began = std::chrono::steady_clock::now();
        for (int k = 0; k < ticks; ++k) nodus_headless_step(g, 1. / 60);
        const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
        std::printf("%d ticks in %.3f s, %.1f us a tick\n%d wrong\n", ticks, s, 1e6 * s / ticks, wrong);
        nodus_headless_destroy(g);
        return wrong ? 1 : 0;
    } catch (const std::exception& e) { std::printf("stopped: %s\n", e.what()); return 1; }
}

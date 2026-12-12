// A table of logical flow rows and Turing-compiled rows, run as Nodus runs it (flow rows and row tools on one stateful
// table, include/table_flow.h) and as one row compiled from it by tools/compile_row_table.py (its object form): every
// field of the table's object equal after each turn. The tables are the ones the compiled products were made from
// (their .table.json): a Loop with its phi, a conditional Break, If/Else with the End's merge, a conditional Continue, a
// Switch with Cases and a Default, a top-level Break; then a once-per-turn Loop in each mode over four turns.
//
// Usage: compiled_table_test <work folder> <flow_step receipt> <flow_mark receipt> <flow_main receipt>
//                            <flow_once1 receipt> <flow_once2 receipt>
#include "headless_rows.h"
#include "nodus_headless_abi.h"
#include "turing_product_adopter.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {

int fail(const std::string& what) { std::printf("compiled_table_test: FAILED %s\n", what.c_str()); std::fflush(stdout); return 1; }

struct Archive {
    std::vector<std::uint8_t> b;
    void u32(std::uint32_t v) { auto* p = reinterpret_cast<std::uint8_t*>(&v); b.insert(b.end(), p, p + 4); }
    void str(const std::string& s) { u32(static_cast<std::uint32_t>(s.size())); b.insert(b.end(), s.begin(), s.end()); }
    void f64(double v) { auto* p = reinterpret_cast<std::uint8_t*>(&v); b.insert(b.end(), p, p + 8); }
};
using Pairs = std::vector<std::pair<std::string, std::string>>;
std::vector<std::uint8_t> flow(const std::string& condition, bool expect, double case_value, const Pairs& on0,
                               const Pairs& on1, std::uint32_t loop_mode = 0) {
    Archive a;
    a.u32(0x574C464Eu); a.u32(1); a.str(condition); a.u32(expect ? 1 : 0); a.f64(case_value); a.u32(loop_mode);
    for (const Pairs* list : {&on0, &on1}) {
        a.u32(static_cast<std::uint32_t>(list->size()));
        for (const auto& c : *list) { a.str(c.first); a.str(c.second); }
    }
    return a.b;
}
std::vector<std::uint8_t> fields(const Pairs& bind) {  // a row tool's columns renamed to fields ('NBOF')
    Archive a;
    a.u32(0x464F424Eu); a.u32(static_cast<std::uint32_t>(bind.size()));
    for (const auto& [column, field] : bind) { a.str(column); a.str(field); }
    return a.b;
}

std::string adopt(const std::string& receipt) {
    const auto library = (std::filesystem::path(receipt).parent_path() / "module_library").string();
    GP_TuringProductAdoptionReport report{};
    char id[1024] = {}, staged[4096] = {};
    if (!gp_turing_product_adopt_and_load(receipt.c_str(), NODUS_REPO_ROOT, library.c_str(), &report, id, sizeof(id),
                                          staged, sizeof(staged)))
        return {};
    return id;
}

const char* kNames[] = {"i", "i_next", "acc", "acc_next", "n", "more", "odd", "m", "m_t", "m_f", "c0", "c2", "cd",
                        "after", "never", "seen", "post", "susp"};

struct Row { std::string id; std::vector<std::uint8_t> state; };

struct Table {
    NodusHeadlessGraph* g = nullptr;
    int32_t t = -1;
    bool open(const std::vector<Row>& rows, double n) {
        g = nodus_headless_create();
        if (!g || !nodus_headless_set_scheduler_mode(g, 1)) return false;
        GP_CanvasModuleDesc desc{};
        desc.w = 400; desc.h = 900;
        std::snprintf(desc.label, sizeof(desc.label), "compiled");
        t = nodus_headless_add_module(g, &desc);
        std::vector<GP_CanvasModuleRowDesc> d;
        for (const auto& r : rows) d.push_back({1, 0, 0, 1, r.id.c_str()});
        if (t < 0 || !nodus_headless_set_module_rows(g, t, d.data(), static_cast<int>(d.size()))) return false;
        std::string cls = "nodus.table-class.v1\nclass compiled_check\n";
        for (const char* f : kNames) cls += std::string("field ") + f + " float64 1\n";
        if (!nodus_headless_set_module_class(g, t, cls.c_str())) return false;
        for (std::size_t r = 0; r < rows.size(); ++r)
            if (!rows[r].state.empty() &&
                !nodus_headless_set_row_state(g, t, static_cast<int32_t>(r), rows[r].state.data(), rows[r].state.size()))
                return false;
        *field("n") = n;
        return true;
    }
    double* field(const char* name) {
        uint64_t count = 0;
        const char* storage = nullptr;
        return static_cast<double*>(nodus_headless_module_object_field(g, t, name, &count, &storage));
    }
    ~Table() { if (g) nodus_headless_destroy(g); }
};

// Every field but the once-per-turn loop's suspended flag, which the interpreted Loop row keeps itself.
std::string compare(Table& a, Table& b, int turn) {
    std::string line;
    for (const char* f : kNames) {
        if (std::strcmp(f, "susp") == 0) continue;
        const double x = *a.field(f), y = *b.field(f);
        if (x != y) return std::string("turn ") + std::to_string(turn) + ": field " + f + " " + std::to_string(x) +
                           " (rows) vs " + std::to_string(y) + " (compiled)";
        line += std::string(f) + "=" + std::to_string(static_cast<long long>(x)) + " ";
    }
    std::printf("compiled_table_test:   turn %d: %s\n", turn, line.c_str());
    return {};
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 7) return fail("usage: compiled_table_test <work> <step> <mark> <main> <once1> <once2>");
    const std::filesystem::path lib = std::filesystem::path(argv[1]) / "rows";
    std::map<std::string, std::string> id;
    for (const char* n : {"flow_loop", "flow_if", "flow_else", "flow_switch", "flow_case", "flow_default", "flow_end",
                          "flow_break", "flow_continue"}) {
        id[n] = headless_rows::build_named(n, lib);
        if (id[n].empty()) return fail(n);
    }
    const char* names[] = {"step", "mark", "main", "once1", "once2"};
    for (int k = 0; k < 5; ++k) {
        id[names[k]] = adopt(argv[2 + k]);
        if (id[names[k]].empty()) return fail(std::string("adopt ") + argv[2 + k]);
    }
    const Pairs none;
    auto mark = [&](const char* x, const char* y) { return Row{id["mark"], fields({{"x", x}, {"y", y}})}; };
    const std::vector<Row> main_rows = {
        {id["flow_loop"], flow("", true, 0, none, {{"i", "i_next"}, {"acc", "acc_next"}})},
        {id["step"], {}},
        {id["flow_break"], flow("more", false, 0, none, none)},
        {id["flow_if"], flow("odd", true, 0, none, none)}, mark("i", "m_t"),
        {id["flow_else"], flow("", true, 0, none, none)}, mark("acc", "m_f"),
        {id["flow_end"], flow("", true, 0, {{"m", "m_t"}}, {{"m", "m_f"}})},
        {id["flow_continue"], flow("odd", true, 0, none, none)},
        {id["flow_switch"], flow("i", true, 0, none, none)},
        {id["flow_case"], flow("", true, 0, none, none)}, mark("i", "c0"),
        {id["flow_case"], flow("", true, 2, none, none)}, mark("acc", "c2"),
        {id["flow_default"], flow("", true, 0, none, none)}, mark("i", "cd"),
        {id["flow_end"], flow("", true, 0, none, none)},
        {id["flow_end"], flow("", true, 0, none, none)},
        mark("acc_next", "after"),
        {id["flow_break"], flow("", true, 0, none, none)},
        mark("i", "never"),
    };
    {
        Table rows, compiled;
        if (!rows.open(main_rows, 7) || !compiled.open({{id["main"], {}}}, 7)) return fail("main tables");
        std::printf("compiled_table_test: loop, break, if/else + merge, continue, switch, top-level break (n = 7)\n");
        if (!nodus_headless_step(rows.g, 1.0 / 60.0) || !nodus_headless_step(compiled.g, 1.0 / 60.0)) return fail("step");
        const std::string why = compare(rows, compiled, 1);
        if (!why.empty()) return fail(why);
        if (*rows.field("i") != 6 || *rows.field("acc") != 15 || *rows.field("cd") != 41 || *rows.field("never") != 0)
            return fail("the interpreted table's own values");
    }
    for (std::uint32_t mode : {1u, 2u}) {
        const std::vector<Row> once_rows = {
            {id["flow_loop"], flow("", true, 0, none, {{"i", "i_next"}}, mode)},
            {id["step"], {}},
            {id["flow_break"], flow("more", false, 0, none, none)},
            mark("i", "seen"),
            {id["flow_end"], flow("", true, 0, none, none)},
            mark("i", "post"),
        };
        Table rows, compiled;
        if (!rows.open(once_rows, 3) || !compiled.open({{id[mode == 1 ? "once1" : "once2"], {}}}, 3))
            return fail("once tables");
        std::printf("compiled_table_test: once per turn (%s), n = 3\n", mode == 1 ? "then on" : "then end the turn");
        for (int turn = 1; turn <= 4; ++turn) {
            if (!nodus_headless_step(rows.g, 1.0 / 60.0) || !nodus_headless_step(compiled.g, 1.0 / 60.0))
                return fail("step");
            const std::string why = compare(rows, compiled, turn);
            if (!why.empty()) return fail(why);
        }
    }
    std::printf("compiled_table_test: ok\n");
    return 0;
}

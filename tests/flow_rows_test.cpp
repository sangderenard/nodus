// Logical flow rows in one stateful table (ToolFlow, include/tool_api.h; include/table_flow.h): a Loop whose header
// commits its phi (i <- i_next, acc <- acc_next on the back edge), a conditional Break leaving the loop, an If/Else whose
// End commits the merge (m <- m_t or m_f), a conditional Continue, a Switch over i with two Cases and a Default, and a
// top-level Break that ends the table's turn before its last row. One sequential turn; the trace is checked row by row.
// Then a loop in each once-per-turn mode (ToolFlowLoop), over three turns: one iteration a turn, resumed from its back
// edge, the turn going on below the loop (OnceThenOn) or ending at its End (OnceThenStop), until its Break leaves it.
//
// Usage: flow_rows_test <work folder>
#include "headless_rows.h"
#include "nodus_headless_abi.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace {

int fail(const char* what) { std::printf("flow_rows_test: FAILED %s\n", what); std::fflush(stdout); return 1; }

struct Archive {
    std::vector<std::uint8_t> b;
    void u32(std::uint32_t v) { auto* p = reinterpret_cast<std::uint8_t*>(&v); b.insert(b.end(), p, p + 4); }
    void str(const std::string& s) { u32(static_cast<std::uint32_t>(s.size())); b.insert(b.end(), s.begin(), s.end()); }
    void f64(double v) { auto* p = reinterpret_cast<std::uint8_t*>(&v); b.insert(b.end(), p, p + 8); }
};
using Commits = std::vector<std::pair<std::string, std::string>>;
std::vector<std::uint8_t> flow(const std::string& condition, bool expect, double case_value, const Commits& on0, const Commits& on1,
                               std::uint32_t loop_mode = 0) {
    Archive a;
    a.u32(0x574C464Eu); a.u32(1); a.str(condition); a.u32(expect ? 1 : 0); a.f64(case_value); a.u32(loop_mode);
    for (const Commits* list : {&on0, &on1}) {
        a.u32(static_cast<std::uint32_t>(list->size()));
        for (const auto& c : *list) { a.str(c.first); a.str(c.second); }
    }
    return a.b;
}
std::vector<std::uint8_t> probe(const std::string& field) { Archive a; a.str(field); return a.b; }

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return fail("usage: flow_rows_test <work folder>");
    const std::filesystem::path lib = std::filesystem::path(argv[1]) / "rows";
    const char* names[] = {"flow_loop", "flow_if", "flow_else", "flow_switch", "flow_case", "flow_default", "flow_end",
                           "flow_break", "flow_continue"};
    for (const char* n : names) if (headless_rows::build_named(n, lib).empty()) return fail(n);
    const std::filesystem::path here = std::filesystem::path(NODUS_REPO_ROOT) / "tests" / "flow_rows";
    if (headless_rows::build(here / "flow_step.cpp", lib).empty() || headless_rows::build(here / "flow_probe.cpp", lib).empty())
        return fail("test rows");

    auto* g = nodus_headless_create();
    if (!g || !nodus_headless_set_scheduler_mode(g, 1)) return fail("graph");
    GP_CanvasModuleDesc desc{};
    desc.w = 400; desc.h = 900;
    std::snprintf(desc.label, sizeof(desc.label), "flow");
    const int32_t t = nodus_headless_add_module(g, &desc);
    if (t < 0) return fail("table");

    struct Row { const char* id; std::vector<std::uint8_t> state; };
    const Commits none;
    const std::vector<Row> rows = {
        /*  0 */ {"flow_loop", flow("", true, 0, none, {{"i", "i_next"}, {"acc", "acc_next"}})},
        /*  1 */ {"flow_step", {}},
        /*  2 */ {"flow_break", flow("more", false, 0, none, none)},     // leave the loop when more == 0
        /*  3 */ {"flow_if", flow("odd", true, 0, none, none)},
        /*  4 */ {"flow_probe", probe("one")},
        /*  5 */ {"flow_else", flow("", true, 0, none, none)},
        /*  6 */ {"flow_probe", probe("two")},
        /*  7 */ {"flow_end", flow("", true, 0, {{"m", "m_t"}}, {{"m", "m_f"}})},  // the If's merge
        /*  8 */ {"flow_probe", probe("m")},
        /*  9 */ {"flow_continue", flow("odd", true, 0, none, none)},   // odd iterations skip the Switch
        /* 10 */ {"flow_switch", flow("i", true, 0, none, none)},
        /* 11 */ {"flow_case", flow("", true, 0, none, none)},
        /* 12 */ {"flow_probe", probe("hundred")},
        /* 13 */ {"flow_case", flow("", true, 2, none, none)},
        /* 14 */ {"flow_probe", probe("two_hundred")},
        /* 15 */ {"flow_default", flow("", true, 0, none, none)},
        /* 16 */ {"flow_probe", probe("three_hundred")},
        /* 17 */ {"flow_end", flow("", true, 0, none, none)},           // the Switch
        /* 18 */ {"flow_end", flow("", true, 0, none, none)},           // the Loop: back to its header
        /* 19 */ {"flow_probe", probe("acc_next")},
        /* 20 */ {"flow_break", flow("", true, 0, none, none)},         // unconditional: the turn ends here
        /* 21 */ {"flow_probe", probe("nine")},
    };
    std::vector<GP_CanvasModuleRowDesc> descs;
    for (const auto& r : rows) descs.push_back({1, 0, 0, 1, r.id});
    if (!nodus_headless_set_module_rows(g, t, descs.data(), static_cast<int>(descs.size()))) return fail("rows");
    const char* cls =
        "nodus.table-class.v1\nclass flow_test\n"
        "field i float64 1\nfield i_next float64 1\nfield acc float64 1\nfield acc_next float64 1\nfield n float64 1\n"
        "field more float64 1\nfield odd float64 1\nfield m float64 1\nfield m_t float64 1\nfield m_f float64 1\n"
        "field one float64 1\nfield two float64 1\nfield hundred float64 1\nfield two_hundred float64 1\n"
        "field three_hundred float64 1\nfield nine float64 1\nfield trace float64 32\nfield trace_n float64 1\n";
    if (!nodus_headless_set_module_class(g, t, cls)) return fail("class");
    for (std::size_t r = 0; r < rows.size(); ++r)
        if (!rows[r].state.empty() && !nodus_headless_set_row_state(g, t, static_cast<int32_t>(r), rows[r].state.data(), rows[r].state.size()))
            return fail("row state");
    auto field = [&](const char* name) {
        uint64_t count = 0;
        const char* storage = nullptr;
        return static_cast<double*>(nodus_headless_module_object_field(g, t, name, &count, &storage));
    };
    const std::pair<const char*, double> values[] = {{"n", 4}, {"m_t", 10}, {"m_f", 20}, {"one", 1}, {"two", 2},
                                                     {"hundred", 100}, {"two_hundred", 200}, {"three_hundred", 300},
                                                     {"nine", 9}};
    for (const auto& v : values) { double* p = field(v.first); if (!p) return fail(v.first); *p = v.second; }

    if (!nodus_headless_step(g, 1.0 / 60.0)) return fail("step");
    // i = 0: else (2), merge m_f (20), case 0 (100); i = 1: if (1), merge m_t (10), continue; i = 2: else (2), 20, case 2
    // (200); i = 3: more = 0, the Break leaves the loop: acc_next = 0 + 1 + 2 + 3 = 6; the top-level Break ends the turn.
    const std::vector<double> expected = {2, 20, 100, 1, 10, 2, 20, 200, 6};
    const double* trace = field("trace");
    const auto got = static_cast<std::size_t>(*field("trace_n"));
    std::string seen;
    for (std::size_t k = 0; k < got; ++k) seen += std::to_string(static_cast<int>(trace[k])) + " ";
    std::printf("flow_rows_test: trace %s\n", seen.c_str());
    if (got != expected.size()) return fail("trace length");
    for (std::size_t k = 0; k < got; ++k) if (trace[k] != expected[k]) return fail("trace value");
    if (*field("i") != 3 || *field("acc") != 3) return fail("the phi's carried values");
    nodus_headless_destroy(g);

    // Once per turn: [probe pre | Loop (mode) | step | Break unless more | probe i | End | probe post], n = 3.
    for (std::uint32_t mode : {1u, 2u}) {
        auto* h = nodus_headless_create();
        if (!h || !nodus_headless_set_scheduler_mode(h, 1)) return fail("graph");
        const int32_t u = nodus_headless_add_module(h, &desc);
        const std::vector<Row> loop_rows = {
            {"flow_probe", probe("pre")},
            {"flow_loop", flow("", true, 0, none, {{"i", "i_next"}}, mode)},
            {"flow_step", {}},
            {"flow_break", flow("more", false, 0, none, none)},
            {"flow_probe", probe("i")},
            {"flow_end", flow("", true, 0, none, none)},
            {"flow_probe", probe("post")},
        };
        std::vector<GP_CanvasModuleRowDesc> d;
        for (const auto& r : loop_rows) d.push_back({1, 0, 0, 1, r.id});
        if (u < 0 || !nodus_headless_set_module_rows(h, u, d.data(), static_cast<int>(d.size()))) return fail("rows");
        const std::string loop_cls = std::string(cls) + "field pre float64 1\nfield post float64 1\n";
        if (!nodus_headless_set_module_class(h, u, loop_cls.c_str())) return fail("class");
        for (std::size_t r = 0; r < loop_rows.size(); ++r)
            if (!loop_rows[r].state.empty() &&
                !nodus_headless_set_row_state(h, u, static_cast<int32_t>(r), loop_rows[r].state.data(), loop_rows[r].state.size()))
                return fail("row state");
        auto lf = [&](const char* name) {
            uint64_t count = 0;
            const char* storage = nullptr;
            return static_cast<double*>(nodus_headless_module_object_field(h, u, name, &count, &storage));
        };
        *lf("n") = 3; *lf("pre") = 7; *lf("post") = 8;
        for (int turn = 0; turn < 3; ++turn) if (!nodus_headless_step(h, 1.0 / 60.0)) return fail("step");
        // turn 1: i = 0; turn 2: resumed, i = 1; turn 3: i = 2, more = 0, the Break leaves the loop (no probe of i).
        const std::vector<double> want = mode == 1 ? std::vector<double>{7, 0, 8, 7, 1, 8, 7, 8}
                                                   : std::vector<double>{7, 0, 7, 1, 7, 8};
        const double* tr = lf("trace");
        const auto n = static_cast<std::size_t>(*lf("trace_n"));
        std::string line;
        for (std::size_t k = 0; k < n; ++k) line += std::to_string(static_cast<int>(tr[k])) + " ";
        std::printf("flow_rows_test: once per turn (%s): trace %s\n", mode == 1 ? "then on" : "then end the turn", line.c_str());
        if (n != want.size()) return fail("once-per-turn trace length");
        for (std::size_t k = 0; k < n; ++k) if (tr[k] != want[k]) return fail("once-per-turn trace value");
        nodus_headless_destroy(h);
    }
    std::printf("flow_rows_test: ok\n");
    return 0;
}

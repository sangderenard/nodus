// A running graph's rows put in, taken out, and replaced by another version of themselves (canvas_hook.h InsertRow,
// RemoveRow, ReplaceRows, RowVersion), and a row's version history (plugin_versions.h).
//   row_replace_test <work folder> <adds 1> <adds 100> <other port> <refuses the state> <bad memory access> <throws>
#include "canvas_hook.h"
#include "nodus_headless_abi.h"
#include "plugin_manager.h"
#include "plugin_versions.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using nodus::canvas_hook::Op;
namespace {
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)
NodusHeadlessGraph* g = nullptr;
struct Answer { int32_t status = 0, value = 0; std::string text; };
void step(int n) { for (int i = 0; i < n; ++i) nodus_headless_step(g, 1. / 60.); }

Answer ask(Op op, int32_t module, int32_t row, int32_t a, int32_t b, const std::string& text = "", const void* data = nullptr, size_t bytes = 0) {
    const auto req = nodus::canvas_hook::request(op, 7, module, row, a, b, text, data, bytes);
    const uint64_t shape[1] = {req.size()};
    const uint64_t t = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
    CHECK(t && nodus_tensor_write(t, 0, req.data(), req.size()) == int64_t(req.size()));
    CHECK(nodus_headless_canvas_port_publish(g, "requests", &t, sizeof(t)));
    Answer out;
    for (int k = 0; k < 8; ++k) {
        step(1);
        uint64_t h = 0;
        size_t n = 0;
        if (!nodus_headless_canvas_port_consume(g, "results", &h, sizeof(h), &n) || !h) continue;
        NodusTensorDesc d{};
        CHECK(nodus_tensor_describe(h, &d) == NODUS_OK);
        std::vector<uint8_t> r(size_t(d.shape[0]));
        nodus_tensor_read(h, 0, r.data(), r.size());
        nodus_tensor_destroy(h);
        nodus::canvas_hook::Result head;
        std::memcpy(&head, r.data(), sizeof(head));
        out.status = head.status; out.value = head.value;
        out.text.assign(r.begin() + sizeof(head), r.end());
        return out;
    }
    std::printf("FAIL no answer to operation %u\n", unsigned(op));
    ++failures;
    return out;
}

int table(const char* label, const std::vector<GP_CanvasModuleRowDesc>& rows) {
    GP_CanvasModuleDesc d{};
    d.w = 300; d.h = 200;
    std::snprintf(d.label, sizeof(d.label), "%s", label);
    const int m = nodus_headless_add_module(g, &d);
    CHECK(m >= 0 && nodus_headless_set_module_rows(g, m, rows.data(), int(rows.size())) && nodus_headless_set_module_stack_contract(g, m, 1));
    return m;
}
int64_t total(int module, int row) {
    int64_t v = -1;
    size_t n = 0;
    CHECK(nodus_headless_get_row_state(g, module, row, reinterpret_cast<uint8_t*>(&v), sizeof(v), &n) && n == sizeof(v));
    return v;
}
bool has(const Answer& a, const char* what) { return a.text.find(what) != std::string::npos; }

void versions(const fs::path& work) {
    namespace v = nodus::plugin_versions;
    const fs::path repo = work / "repo";
    std::error_code e;
    fs::remove_all(repo, e);
    fs::create_directories(repo / "include");
    const auto put = [](const fs::path& p, const std::string& text) { std::ofstream(p, std::ios::binary) << text; };
    put(repo / "row.cpp", "#include \"part.h\"\r\n#include <vector>\nint a;\n");
    put(repo / "include/part.h", "#include \"more.h\"\n");
    put(repo / "include/more.h", "int one;\n");
    put(repo / "include/late.h", "int late;\n");
    CHECK(v::run("git init -q \"" + repo.generic_string() + "\""));
    auto files = v::sources_of(repo / "row.cpp", repo);
    CHECK(files.size() == 3 && files[0].filename() == "row.cpp");
    // The compiler read one more: it is found and joins the record.
    std::string late = (repo / "include" / "late.h").string(), escaped;
    for (const char c : late) { if (c == '\\') escaped += c; escaped += c; }
    put(work / "read.json", "{\"Includes\":[\"" + escaped + "\",\"C:\\\\elsewhere\\\\x.h\"]}");
    const auto more = v::unlisted(work / "read.json", repo, files);
    CHECK(more.size() == 1 && more[0].filename() == "late.h");
    files.insert(files.end(), more.begin(), more.end());
    std::string why, out;
    const auto first = v::record_library(repo, files, work / "row-1.dll", "first \"quoted\" & more", why);
    CHECK(!first.empty() && v::version_of(work / "row-1.dll") == first);
    put(repo / "include/more.h", "int two;\n");
    const auto second = v::record_library(repo, files, work / "row-2.dll", "second", why);
    if (!why.empty()) std::printf("record: %s\n", why.c_str());
    const std::string git = "git -C \"" + repo.generic_string() + "\" ";
    CHECK(v::run(git + "rev-parse " + second + "~1", &out) && out == first);
    CHECK(v::run(git + "diff --name-only " + first + " " + second, &out) && out == "include/more.h");
    CHECK(v::run(git + "cat-file blob " + first + ":row.cpp", &out) && out.find("\r\n#include <vector>") != std::string::npos);   // the exact bytes
    CHECK(v::run(git + "ls-tree -r --name-only " + first, &out) && out.find("include/late.h") != std::string::npos);
    CHECK(v::run(git + "ls-files", &out) && out.empty());   // the checkout's own index is untouched
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 8) return 2;
    const fs::path work = fs::absolute(argv[1]);
    fs::create_directories(work);
    versions(work);
    std::string library[6];
    for (int i = 0; i < 6; ++i) library[i] = fs::absolute(argv[2 + i]).string();
    const auto& [one, hundred, port, stubborn, fault, throws] = library;
    g = nodus_headless_create();
    // Through the headless ABI, so the graph's own registry has it.
    CHECK(g);
    char id[512] = {};
    CHECK(gp_plugin_load_from_path(one.c_str(), id, int(sizeof(id))));
    const GP_CanvasModuleRowDesc in{0, 0, 1, 0, nullptr}, out{2, 0, 1, 0, nullptr}, row{1, 0, 0, 1, "swap_row"};
    const int asker = table("asker", {in, out}), answers = table("answers", {in, out}), source = table("source", {in, out}),
              target = table("target", {in, row, out}), other = table("other", {in, row, row, out});
    const NodusHeadlessFifoConfig fifo{8, 8, 0, nodus_headless_abstract_tensor_type_id(), 2, 0, 0};
    const int requests = nodus_headless_declare_canvas_port(g, "requests", GP_CANVAS_PORT_IN, 0), hooks = nodus_headless_declare_canvas_port(g, "hooks", GP_CANVAS_PORT_HOOK, 0),
              results = nodus_headless_declare_canvas_port(g, "results", GP_CANVAS_PORT_OUT, 0), data = nodus_headless_declare_canvas_port(g, "data", GP_CANVAS_PORT_IN, 0);
    const int root = nodus_headless_canvas_root_module(g);
    const auto lay = [&](int a, int ac, int b, int bc) {
        const GP_CanvasEdgeDesc d{a, ac, b, bc};
        const int e = nodus_headless_add_edge(g, &d, 0);
        CHECK(e >= 0 && nodus_headless_configure_edge_fifo(g, e, &fifo));
    };
    lay(root, requests, asker, 0); lay(asker, 1, root, hooks); lay(root, hooks, answers, 0); lay(answers, 1, root, results);
    lay(root, data, source, 0); lay(source, 1, target, 0);
    step(4);

    // Where they are, with what they run.
    auto a = ask(Op::RowVersion, -1, -1, 0, 0, "swap_row");
    CHECK(a.status == 1 && a.value == 3 && has(a, "\"rows\":3") && !has(a, "last"));

    // A version whose ports differ, or that refuses the state, changes nothing.
    const int64_t before = total(other, 1);
    for (const auto& [lib, why] : {std::pair{port, "ports"}, std::pair{stubborn, "state"}}) {
        a = ask(Op::ReplaceRows, -1, -1, 0, 0, "swap_row\n" + lib);
        CHECK(a.status == 1 && a.value == 3);
        step(2);
        a = ask(Op::RowVersion, -1, -1, 0, 0, "swap_row");
        CHECK(has(a, "\"state\":\"refused\"") && has(a, why));
    }
    const int64_t still = total(other, 1);
    CHECK(still > before && still - before < 100);

    // The target is paused, so what waits for it never empties: refused when it must, and the supply is open again.
    CHECK(ask(Op::SetPaused, target, -1, 1, 0).status == 1);
    const auto feed = [&] {
        const uint64_t shape[1] = {1}, t = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
        return nodus_headless_canvas_port_publish(g, "data", &t, sizeof(t)) != 0;
    };
    CHECK(feed());
    step(3);
    CHECK(ask(Op::ReplaceRows, -1, -1, 20, 1, "swap_row\n" + hundred).status == 1);
    CHECK(ask(Op::ReplaceRows, -1, -1, 20, 1, "swap_row\n" + hundred).status == 0);   // one at a time
    CHECK(feed());   // refused at the target's queue while it is closed
    step(24);
    a = ask(Op::RowVersion, -1, -1, 0, 0, "swap_row");
    CHECK(has(a, "did not empty") && has(a, "\"left\":1"));

    // Running again it empties, and every row is the new version with the count the old one had.
    CHECK(ask(Op::SetPaused, target, -1, 0, 0).status == 1);
    const int64_t was = total(other, 1);
    CHECK(was < 1000);
    CHECK(ask(Op::ReplaceRows, -1, -1, 60, 1, "swap_row\n" + hundred).status == 1);
    step(12);
    a = ask(Op::RowVersion, -1, -1, 0, 0, "swap_row");
    std::printf("%s\n", a.text.c_str());
    CHECK(has(a, "\"state\":\"done\"") && has(a, "\"left\":0") && has(a, "\"fresh\":0"));
    CHECK(total(other, 1) >= was + 100 && total(other, 2) >= was + 100 && total(target, 1) >= 100);

    // And back, to the version still loaded.
    CHECK(ask(Op::ReplaceRows, -1, -1, 0, 0, "swap_row\n" + one).status == 1);
    step(3);
    const int64_t back = total(other, 1);
    step(5);
    CHECK(total(other, 1) == back + 5);

    // A version that fails under guard pauses its tables, not the process; the next one starts them again with the count.
    for (const auto& bad : {fault, throws}) {
        const int64_t had = total(other, 1), below = total(other, 2);
        CHECK(ask(Op::ReplaceRows, -1, -1, 0, 2, "swap_row\n" + bad).status == 1);
        step(4);
        a = ask(Op::RowVersion, -1, -1, 0, 0, "swap_row");
        std::printf("%s\n", a.text.c_str());
        int32_t paused = 0, guard = 0;
        CHECK(has(a, "\"guarded\":3") && has(a, "\"failed\":2") && nodus_headless_get_module_paused(g, other, &paused) && paused);
        CHECK(gp_canvas_get_module_guard(nodus_headless_canvas_context(g), target, &guard, nullptr) && guard == 3);   // row 1 alone
        const int64_t at = total(other, 1);
        CHECK(at > had && at - had == total(other, 2) - below + 1);   // it ran once, and the row below it did not
        step(3);
        CHECK(total(other, 1) == at);
        CHECK(ask(Op::ReplaceRows, -1, -1, 600, 2, "swap_row\n" + one).status == 1);   // does not wait for a stopped table
        step(8);
        CHECK(total(other, 1) > at && nodus_headless_get_module_paused(g, other, &paused) && !paused);
    }
    a = ask(Op::RowVersion, -1, -1, 2, 0, "swap_row");
    CHECK(has(a, "\"guarded\":0"));

    // A row put in at a chosen place with its state, and taken out again; a Free table's waits for its worker.
    CHECK(nodus_headless_set_module_exec_mode(g, other, 3));
    step(3);
    const int64_t begin = 1000000000;
    a = ask(Op::InsertRow, other, 2, 0, 0, "swap_row", &begin, sizeof(begin));
    CHECK(a.status == 1 && a.value == 2 && nodus_headless_get_module_row_count(g, other) == 5);
    CHECK(nodus_headless_set_module_exec_mode(g, other, 0));
    step(2);
    CHECK(total(other, 2) >= begin && total(other, 1) < begin && total(other, 3) < begin);
    CHECK(ask(Op::RemoveRow, other, 2, 0, 0).status == 1 && nodus_headless_get_module_row_count(g, other) == 4);
    CHECK(total(other, 2) < begin);
    CHECK(ask(Op::InsertRow, other, 9, 0, 0, "swap_row").status == 0 && ask(Op::InsertRow, other, 1, 0, 0, "no_such_row").status == 0);
    CHECK(nodus_headless_get_module_row_count(g, other) == 4);
    nodus_headless_destroy(g);
    std::printf("row_replace_test: %d failures\n", failures);
    return failures ? 1 : 0;
}

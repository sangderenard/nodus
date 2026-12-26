#pragma once
// A row program: tables of tensor rows (abstract_tensor.*) joined by cables, laid from lines of postfix.
//
// Each table is one line, read left to right as its rows from top to bottom: a name is an Input row, #name a constant row,
// d a duplicate, @ a matrix product, + - * / and the functions of one tensor the operations. Whatever reads a name has a
// cable and a tensor of its own. name! is what a hold sends once for each time it was set, name what it holds now.
#include "nodus_headless_abi.h"
#include "tests/headless_rows.h"
#include "port_empty.h"
#include "stack_fan_settings.h"
#include "table_abi.h"
#include "tensor_held.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace tensor_program {
inline const std::set<std::string> kFunctions{"sqrt", "exp", "log", "sin", "cos", "tanh"};

inline void must(bool ok, const std::string& what) { if (!ok) throw std::runtime_error(what); }
inline int contact(int row, int pin) { return GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE + pin; }
inline int lay_table(NodusHeadlessGraph* g, const std::string& name) {
    GP_CanvasModuleDesc d{};
    d.w = 300; d.h = 200;
    std::snprintf(d.label, sizeof(d.label), "%s", name.c_str());
    const int m = nodus_headless_add_module(g, &d);
    must(m >= 0 && nodus_headless_set_module_identity(g, m, name.c_str()) && nodus_headless_set_module_stack_contract(g, m, 1), "no table " + name);
    return m;
}
inline int lay(NodusHeadlessGraph* g, int a, int from, int b, int to, const NodusHeadlessFifoConfig& fifo) {
    const GP_CanvasEdgeDesc d{a, from, b, to};
    const int e = nodus_headless_add_edge(g, &d, 0);
    must(e >= 0 && nodus_headless_configure_edge_fifo(g, e, &fifo), "no cable");
    return e;
}

struct Rows { std::map<std::string, std::string> id; };
inline Rows rows_of(const std::filesystem::path& folder, const std::vector<std::string>& more = {}) {
    Rows rows;
    const auto library = folder / "module_library";
    std::vector<std::string> names{"tensor_hold", "tensor_constant", "tensor_clone", "tensor_handle_dup", "tensor_returns", "tensor_mint"};
    names.insert(names.end(), more.begin(), more.end());
    for (const auto& name : names) rows.id[name] = headless_rows::build_named(name.c_str(), library);
    // The tensor rows are Nodus's own, built in.
    for (const auto& [sign, op] : std::map<std::string, std::string>{{"+", "add"}, {"-", "sub"}, {"*", "mul"}, {"/", "truediv"}, {"@", "matmul"}})
        rows.id[sign] = "abstract_tensor." + op;
    for (const auto& name : kFunctions) rows.id[name] = "abstract_tensor." + name;
    for (const auto& [name, id] : rows.id) must(!id.empty(), "row " + name + " did not build");
    return rows;
}

template <class Write> std::vector<std::uint8_t> state_of(Write&& write) {
    MemoryOutputArchive bytes;
    must(write(bytes), "a row's settings are not written");
    return bytes.bytes;
}
template <class T> std::vector<std::uint8_t> state_of(const T& whole, std::uint32_t tag) {
    return state_of([&](OutputArchive& out) { house::Writer w{out}; return house::open_settings(w, tag, 1) && w(whole).ok; });
}
inline std::vector<std::uint8_t> state_of(const HeldTensor& held, const char (&tag)[5]) {
    return state_of([&](OutputArchive& out) { house::Writer w{out}; auto h = held; return house::open_settings(w, house::magic(tag), 1) && h.pass(w); });
}

class Layer {
public:
    Layer(NodusHeadlessGraph* g, const Rows& rows) : g_(g), rows_(rows) {}

    // In a program a constant's name has _ where it has a space.
    void constant(std::string name, std::uint64_t r, std::uint64_t c, const std::function<double(std::uint64_t, std::uint64_t)>& f) {
        std::replace(name.begin(), name.end(), ' ', '_');
        constants_[name] = tensor(r, c, f);
    }
    void constant(const std::string& name, HeldTensor t) { constants_[name] = std::move(t); }
    static HeldTensor tensor(std::uint64_t r, std::uint64_t c, const std::function<double(std::uint64_t, std::uint64_t)>& f) {
        HeldTensor t{{r, c}, {}};
        for (std::uint64_t a = 0; a < r; ++a) for (std::uint64_t b = 0; b < c; ++b) t.values.push_back(float(f(a, b)));
        return t;
    }
    // A table of one row with ports of its own.
    int single(const std::string& name, const std::string& row, const std::vector<std::uint8_t>& state) {
        const int m = lay_table(g_, name);
        must(nodus_headless_bind_plugin_tool(g_, m, rows_.id.at(row).c_str()) == 0 && nodus_headless_set_module_empty_input(g_, m, 1) &&
             (state.empty() || nodus_headless_set_row_state(g_, m, 0, state.data(), state.size())), "no " + name);
        return m;
    }
    int plug(int a, int out, int b, int in, int slots, bool waits, const NodusHeadlessFifoConfig& like) {
        auto fifo = like;
        fifo.slots = slots;
        const int e = tensor_program::lay(g_, a, out, b, in, fifo);
        if (in >= GP_CANVAS_ROW_PORT_CONTACT_BASE) must(nodus_headless_set_port_empty(g_, b, in, waits ? nodus::kPortEmptyWait : nodus::kPortEmptySkip), "no empty port");
        return e;
    }
    // name = a table's program, or a program already begun by a row whose pushed tensor has this shape.
    void table(const std::string& name, const std::string& program) { programs_.push_back({name, program, {}, {}}); }
    void begins(const std::string& name, const std::string& row, std::vector<std::uint64_t> shape) { programs_.push_back({name, "", row, std::move(shape)}); }
    void hold(const std::string& name, const std::string& next, HeldTensor first) { holds_.push_back({name, next, std::move(first), -1, 2}); }
    void takes(const std::string& name, int table, int contact) { asked_[name].push_back({table, contact}); }     // a row that reads a tensor by its port
    // What nobody else reads goes to a mint without a size, which frees it.
    void unread(const std::string& name) {
        if (std::any_of(programs_.begin(), programs_.end(), [&](const auto& p) { const auto w = words(p.program); return std::count(w.begin(), w.end(), name) > 0; })) return;
        takes(name, single(name + " end", "tensor_mint", {}), tensor_program::contact(0, 0));
    }
    int at(const std::string& name) const { return tables_.at(name); }

    // Lays every table, then every cable.
    void lay(int bins) {
        for (auto& h : holds_) {
            shapes_[h.name] = shapes_[h.name + "!"] = h.first.shape;
            tables_[h.name] = h.table = single(h.name, "tensor_hold", state_of(h.first, "THLD"));
        }
        for (const auto& p : programs_) for (const auto& t : words(p.program)) if (is_name(t)) ++readers_[t];
        for (const auto& [name, who] : asked_) readers_[name] += int(who.size());
        for (const auto& h : holds_) ++readers_[h.next];
        const NodusHeadlessFifoConfig tensors{8, 16, 0, nodus_headless_abstract_tensor_type_id(), 2, 0, 0};
        std::vector<std::pair<int, int>> used;       // tables and their returns rows
        for (const auto& p : programs_) used.push_back(lay_program(p));
        // Every table's used tensors go to a mint without a size, which frees them.
        for (int b = 0; b < bins; ++b) {
            const int m = lay_table(g_, "bin " + std::to_string(b + 1));
            std::vector<std::pair<int, int>> mine;
            for (std::size_t k = std::size_t(b); k < used.size(); k += std::size_t(bins)) mine.push_back(used[k]);
            const std::vector<GP_CanvasModuleRowDesc> mints(mine.size(), {1, 0, 0, 1, rows_.id.at("tensor_mint").c_str()});
            must(nodus_headless_set_module_rows(g_, m, mints.data(), int(mints.size())) && nodus_headless_set_module_empty_input(g_, m, 1), "no bin");
            for (std::size_t k = 0; k < mine.size(); ++k) plug(mine[k].first, tensor_program::contact(mine[k].second, 0), m, tensor_program::contact(int(k), 0), 64, false, tensors);
        }
        for (const auto& h : holds_) asked_[h.next].push_back({h.table, tensor_program::contact(0, 0)});
        std::map<std::string, int> sent;
        for (const auto& [name, who] : asked_) for (const auto& [table, contact] : who) {
            const bool once = name.back() == '!', input = contact < GP_CANVAS_ROW_PORT_CONTACT_BASE;
            const std::string plain = once ? name.substr(0, name.size() - 1) : name;
            const auto h = std::find_if(holds_.begin(), holds_.end(), [&](const auto& x) { return x.name == plain; });
            const int n = sent[name]++;
            if (h != holds_.end()) plug(h->table, tensor_program::contact(0, once ? 1 : 2 + n), table, contact, 2, !input, tensors);
            else {
                must(outputs_.count(name), "nobody makes " + name);
                const bool to_hold = std::any_of(holds_.begin(), holds_.end(), [&](const auto& x) { return x.table == table; });
                const int e = plug(tables_.at(name), outputs_.at(name) + n, table, contact, 16, !to_hold, tensors);
                // Every loop goes through a hold and breaks there: a tick runs its tables from the holds round to them.
                must(!to_hold || nodus_headless_set_edge_delay(g_, e, 1), "a loop does not break");
            }
        }
    }
    int count() const { return nodus_headless_get_module_count(g_); }

private:
    struct Program { std::string name, program, row; std::vector<std::uint64_t> shape; };
    struct Hold { std::string name, next; HeldTensor first; int table, slots; };
    NodusHeadlessGraph* g_;
    const Rows& rows_;
    std::map<std::string, HeldTensor> constants_;
    std::vector<Program> programs_;
    std::vector<Hold> holds_;
    std::map<std::string, std::vector<std::pair<int, int>>> asked_;
    std::map<std::string, int> tables_, outputs_, readers_;
    std::map<std::string, std::vector<std::uint64_t>> shapes_;

    static std::vector<std::string> words(const std::string& s) { std::istringstream in(s); return {std::istream_iterator<std::string>(in), {}}; }
    static bool is_name(const std::string& t) { return std::isalpha(static_cast<unsigned char>(t[0])) && t != "d" && !kFunctions.count(t); }

    // Programs are laid in order, so that each one's operands have their shapes; a row that would refuse its operands
    // when it runs is refused here instead.
    std::pair<int, int> lay_program(const Program& p) {
        using Shape = std::vector<std::uint64_t>;
        const int m = lay_table(g_, p.name);
        std::vector<GP_CanvasModuleRowDesc> rows;
        std::vector<std::pair<int, std::vector<std::uint8_t>>> states;
        std::vector<Shape> stack;
        int inputs = 0;
        const auto tool = [&](const std::string& row) { rows.push_back({1, 0, 0, 1, rows_.id.at(row).c_str()}); };
        if (!p.row.empty()) { tool(p.row); stack.push_back(p.shape); }
        for (const auto& t : words(p.program)) {
            if (t[0] == '#') {
                const auto& held = constants_.at(t.substr(1));
                states.push_back({int(rows.size()), state_of(held, "TCON")});
                tool("tensor_constant");
                stack.push_back(held.shape);
            } else if (is_name(t)) {
                must(shapes_.count(t), p.name + " reads " + t + " before it is made");
                rows.push_back({0, 0, 1, 0, nullptr});
                asked_[t].push_back({m, inputs++});
                stack.push_back(shapes_.at(t));
            } else if (t == "d") { must(!stack.empty(), p.name); tool("tensor_handle_dup"); stack.push_back(stack.back()); }
            else if (kFunctions.count(t)) { must(!stack.empty(), p.name); tool(t); }
            else {
                must(stack.size() >= 2, p.name + " is short of operands");
                const Shape b = stack.back(); stack.pop_back();
                Shape& a = stack.back();
                if (t == "@") { must(a[1] == b[0], p.name + ": a product does not fit"); a = {a[0], b[1]}; }
                else must((b[0] == a[0] || b[0] == 1) && (b[1] == a[1] || b[1] == 1), p.name + ": the right operand is larger");
                tool(t);
            }
        }
        must(stack.size() == 1, p.name + " leaves " + std::to_string(stack.size()) + " tensors");
        shapes_[p.name] = stack.back();
        const int copies = std::max(1, readers_[p.name]);
        must(copies <= 16, p.name + " has too many readers");
        if (copies > 1) {
            TensorCloneSettings fan;
            fan.copies = std::uint32_t(copies - 1);
            states.push_back({int(rows.size()), state_of([&](OutputArchive& out) { return fan.serialize(out); })});
            tool("tensor_clone");
        }
        for (int k = 0; k < copies; ++k) rows.push_back({2, 0, 1, 0, nullptr});
        const int back = int(rows.size());
        tool("tensor_returns");
        must(nodus_headless_set_module_rows(g_, m, rows.data(), int(rows.size())) && nodus_headless_set_module_empty_input(g_, m, 1), "no table " + p.name);
        for (const auto& [row, state] : states) must(nodus_headless_set_row_state(g_, m, row, state.data(), state.size()), "a row of " + p.name + " is not set");
        tables_[p.name] = m;
        outputs_[p.name] = inputs;
        return {m, back};
    }
};
}  // namespace tensor_program

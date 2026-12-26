#pragma once
// Three sources and three microphones in open space, and a row program of tensor rows (abstract_tensor.*) that finds the
// sources again from the microphones alone. Every microphone hears every source late by its distance and weaker by it, so
// one matrix for the whole sound will not do: there is one 3 x 3 complex matrix W for each of 257 frequencies.
//
//   X = the microphones' last 512 samples, windowed, in frequencies          Y_k = sum over m of W_km X_m
//   f_j = 1 / the loudness of Y_j over all its frequencies                    V_j <- keep V_j + (1 - keep) f_j X X^H
//   v_jk = w_j V_j w_k^H / w_k V_j w_k^H                                      w_j <- w_j - step * sum over k of v_jk w_k
//
// This is independent vector analysis: a source's loudness over all frequencies rises and falls together (f), which is
// what tells which of the 257 outputs belong to the same source. v_jk is how much of output k is still in output j,
// weighed by when j is quiet, and that much of it is taken away: iterative source steering (Scheibler and Ono 2020),
// which needs no inverse, here with every pair at once and a step below 1 where the paper goes pair by pair. The scale it
// leaves free is settled after: each output is brought to what the first microphone hears of it, by running averages of
// X_1 conj(Y_k) and |Y_k|^2.
//
// Each table is one line of postfix, read left to right as its rows from top to bottom: a name is an Input row, #name a
// constant row, d a duplicate, @ a matrix product, + - * / and sqrt the operations. Whatever reads a name has a cable
// and a tensor of its own. name! is what a hold sends once for each time it was set, name what it holds now.
#include "headless_rows.h"
#include "mock_networks.h"
#include "open_space.h"
#include "stack_fan_settings.h"
#include "tensor_held.h"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <filesystem>
#include <functional>
#include <iterator>
#include <map>
#include <numbers>
#include <sstream>

namespace sound {
using mock::must;
struct Rows { std::map<std::string, std::string> id; };
inline Rows rows_of(const std::filesystem::path& folder) {
    Rows rows;
    const auto library = folder / "module_library";
    for (const char* name : {"space_source", "space_mic", "space_frame", "space_speaker", "space_listener", "tensor_hold", "tensor_constant",
                             "tensor_clone", "tensor_handle_dup", "tensor_returns", "tensor_mint", "canvas_row"})
        rows.id[name] = headless_rows::build_named(name, library);
    // The tensor rows are Nodus's own, built in.
    for (const auto& [sign, op] : std::map<std::string, std::string>{{"+", "add"}, {"-", "sub"}, {"*", "mul"}, {"/", "truediv"}, {"sqrt", "sqrt"}, {"@", "matmul"}})
        rows.id[sign] = "abstract_tensor." + op;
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
    static HeldTensor tensor(std::uint64_t r, std::uint64_t c, const std::function<double(std::uint64_t, std::uint64_t)>& f) {
        HeldTensor t{{r, c}, {}};
        for (std::uint64_t a = 0; a < r; ++a) for (std::uint64_t b = 0; b < c; ++b) t.values.push_back(float(f(a, b)));
        return t;
    }
    // A table of one row with ports of its own.
    int single(const std::string& name, const std::string& row, const std::vector<std::uint8_t>& state) {
        const int m = mock::lay_table(g_, name);
        must(nodus_headless_bind_plugin_tool(g_, m, rows_.id.at(row).c_str()) == 0 && nodus_headless_set_module_empty_input(g_, m, 1) &&
             (state.empty() || nodus_headless_set_row_state(g_, m, 0, state.data(), state.size())), "no " + name);
        return m;
    }
    int plug(int a, int out, int b, int in, int slots, bool waits, const NodusHeadlessFifoConfig& like) {
        auto fifo = like;
        fifo.slots = slots;
        const int e = mock::lay(g_, a, out, b, in, fifo);
        if (in >= GP_CANVAS_ROW_PORT_CONTACT_BASE) must(nodus_headless_set_port_empty(g_, b, in, waits ? nodus::kPortEmptyWait : nodus::kPortEmptySkip), "no empty port");
        return e;
    }
    // name = a table's program, or a program already begun by a row whose pushed tensor has this shape.
    void table(const std::string& name, const std::string& program) { programs_.push_back({name, program, {}, {}}); }
    void begins(const std::string& name, const std::string& row, std::vector<std::uint64_t> shape) { programs_.push_back({name, "", row, std::move(shape)}); }
    void hold(const std::string& name, const std::string& next, HeldTensor first) { holds_.push_back({name, next, std::move(first), -1, 2}); }
    void takes(const std::string& name, int table, int contact) { asked_[name].push_back({table, contact}); }     // a row that reads a tensor by its port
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
            const int m = mock::lay_table(g_, "bin " + std::to_string(b + 1));
            std::vector<std::pair<int, int>> mine;
            for (std::size_t k = std::size_t(b); k < used.size(); k += std::size_t(bins)) mine.push_back(used[k]);
            const std::vector<GP_CanvasModuleRowDesc> mints(mine.size(), {1, 0, 0, 1, rows_.id.at("tensor_mint").c_str()});
            must(nodus_headless_set_module_rows(g_, m, mints.data(), int(mints.size())) && nodus_headless_set_module_empty_input(g_, m, 1), "no bin");
            for (std::size_t k = 0; k < mine.size(); ++k) plug(mine[k].first, mock::contact(mine[k].second, 0), m, mock::contact(int(k), 0), 64, false, tensors);
        }
        for (const auto& h : holds_) asked_[h.next].push_back({h.table, mock::contact(0, 0)});
        std::map<std::string, int> sent;
        for (const auto& [name, who] : asked_) for (const auto& [table, contact] : who) {
            const bool once = name.back() == '!', input = contact < GP_CANVAS_ROW_PORT_CONTACT_BASE;
            const std::string plain = once ? name.substr(0, name.size() - 1) : name;
            const auto h = std::find_if(holds_.begin(), holds_.end(), [&](const auto& x) { return x.name == plain; });
            const int n = sent[name]++;
            if (h != holds_.end()) plug(h->table, mock::contact(0, once ? 1 : 2 + n), table, contact, 2, !input, tensors);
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
    static bool is_name(const std::string& t) { return std::isalpha(static_cast<unsigned char>(t[0])) && t != "d" && t != "sqrt"; }

    // Programs are laid in order, so that each one's operands have their shapes; a row that would refuse its operands
    // when it runs is refused here instead.
    std::pair<int, int> lay_program(const Program& p) {
        using Shape = std::vector<std::uint64_t>;
        const int m = mock::lay_table(g_, p.name);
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
            else if (t == "sqrt") { must(!stack.empty(), p.name); tool(t); }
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

// The same program with what runs over outputs j and k, microphones n and m stacked into the rows of one tensor: nothing of
// one waits for another within a frame, so that a call does all of them. W has rows (k, m), V (j, n, m), S (p, m), where
// p is one of the six pairs of outputs (j, k). A constant of ones and noughts takes rows to where they are wanted, or adds.
inline void stacked(Layer& l, int K, int B, double fresh) {
    using at = std::uint64_t;
    const at k3 = at(K), pairs = k3 * (k3 - 1);
    const auto own = [=](at p) { return p / (k3 - 1); };
    const auto other = [=](at p) { return (p / (k3 - 1) + 1 + p % (k3 - 1)) % k3; };
    const auto takes = [&](const std::string& name, at rows, at of, const std::function<at(at)>& from) { l.constant(name, rows, of, [from](at r, at c) { return from(r) == c ? 1. : 0.; }); };
    const auto adds = [&](const std::string& name, at rows, at of, const std::function<at(at)>& to) { l.constant(name, rows, of, [to](at r, at c) { return to(c) == r ? 1. : 0.; }); };
    takes("mic of km", k3 * k3, k3, [=](at r) { return r % k3; });
    takes("first of km", k3 * k3, k3, [=](at r) { return r / k3; });
    takes("nm of jnm", k3 * k3 * k3, k3 * k3, [=](at r) { return r % (k3 * k3); });
    takes("j of jnm", k3 * k3 * k3, k3, [=](at r) { return r / (k3 * k3); });
    takes("V of pnm", pairs * k3 * k3, k3 * k3 * k3, [=](at r) { return own(r / (k3 * k3)) * k3 * k3 + r % (k3 * k3); });
    takes("Wk of pnm", pairs * k3 * k3, k3 * k3, [=](at r) { return other(r / (k3 * k3)) * k3 + r / k3 % k3; });
    takes("Wk of pm", pairs * k3, k3 * k3, [=](at r) { return other(r / k3) * k3 + r % k3; });
    takes("Wj of pm", pairs * k3, k3 * k3, [=](at r) { return own(r / k3) * k3 + r % k3; });
    takes("p of pm", pairs * k3, pairs, [=](at r) { return r / k3; });
    takes("mic 1", k3, k3, [](at) { return at(0); });
    adds("sum km", k3, k3 * k3, [=](at c) { return c / k3; });
    adds("sum pnm", pairs * k3, pairs * k3 * k3, [=](at c) { return c / (k3 * k3) * k3 + c % k3; });
    adds("sum pm", pairs, pairs * k3, [=](at c) { return c / k3; });
    adds("sum p", k3 * k3, pairs * k3, [=](at c) { return own(c / k3) * k3 + c % k3; });
    l.constant("news", k3, 1, [fresh](at, at) { return fresh; });
    const at b = at(B);
    for (const std::string part : {"r", "i"}) {
        const bool real = part == "r";
        l.hold("W" + part, "W" + part + " next", Layer::tensor(k3 * k3, b, [=](at r, at) { return real && r / k3 == r % k3 ? 1. : 0.; }));
        l.hold("V" + part, "V" + part + " next", Layer::tensor(k3 * k3 * k3, b, [=](at r, at) { return real && r / k3 % k3 == r % k3 ? 1e-2 : 0.; }));
        l.hold("A" + part, "A" + part + " next", Layer::tensor(k3, b, [](at, at) { return 0.; }));
    }
    l.hold("P", "P next", Layer::tensor(k3, b, [](at, at) { return 1e-3; }));
    const auto both = [&](const std::string& name, const std::string& program) {   // the real part and the imaginary one
        for (const char part : {'r', 'i'}) {
            auto n = name, t = program;
            for (auto* s : {&n, &t}) std::replace(s->begin(), s->end(), '&', part);
            l.table(n, t);
        }
    };
    both("Xm&", "#mic_of_km X& @");
    both("Xn&", "#first_of_km X& @");
    both("X1&", "#mic_1 X& @");
    l.table("Yr", "#sum_km Wr Xmr * Wi Xmi * - @");
    l.table("Yi", "#sum_km Wr Xmi * Wi Xmr * + @");
    l.table("Q", "Yr d * Yi d * +");
    l.table("F", "#news Q #mean @ #quiet + sqrt /");
    l.table("Fj", "#j_of_jnm F @");
    l.table("XXr", "Xmr Xnr * Xmi Xni * +");
    l.table("XXi", "Xmi Xnr * Xmr Xni * -");
    both("V& next", "V&! #keep * #nm_of_jnm XX& @ Fj * +");
    both("Vp&", "#V_of_pnm V& @");
    both("Wp&", "#Wk_of_pnm W& @");
    both("Wk&", "#Wk_of_pm W& @");
    both("Wj&", "#Wj_of_pm W& @");
    l.table("Sr", "#sum_pnm Vpr Wpr * Vpi Wpi * + @");
    l.table("Si", "#sum_pnm Vpi Wpr * Vpr Wpi * - @");
    l.table("D", "#sum_pm Wkr Sr * Wki Si * - @ #little +");
    l.table("vr", "#p_of_pm #sum_pm Wjr Sr * Wji Si * - @ D / @");
    l.table("vi", "#p_of_pm #sum_pm Wjr Si * Wji Sr * + @ D / @");
    l.table("Wr next", "Wr! #sum_p Wkr vr * Wki vi * - @ #step * -");
    l.table("Wi next", "Wi! #sum_p Wki vr * Wkr vi * + @ #step * -");
    l.table("Ar next", "Ar! #keep * X1r Yr * X1i Yi * + #new * +");
    l.table("Ai next", "Ai! #keep * X1i Yr * X1r Yi * - #new * +");
    l.table("P next", "P! #keep * Q #new * +");
    l.table("z", "Yr Ar * Yi Ai * - P / #cosback @ Yr Ai * Yi Ar * + P / #sinback @ +");
    for (int k = 1; k <= K; ++k) l.table("z" + std::to_string(k), "#pick" + std::to_string(k) + " z @");
}

struct Setting {
    double step = .4;           // how much of what is found of one output in another is taken away with one frame
    double keep = .99;          // the running averages' share of what they were
    bool stacked = false;       // the outputs, their pairs and the microphones as rows of one tensor, not tables of their own
    std::string folder;         // where the listener keeps the sound; empty: nowhere
};
// The inside canvas. Table "listener", row 0, has the scores.
inline NodusHeadlessGraph* lay(const Rows& rows, const Setting& set = {}) {
    constexpr int N = space::kFrame, B = N / 2 + 1, K = 3;
    constexpr double turn = 2 * std::numbers::pi / N;
    auto* g = nodus_headless_create();
    Layer l(g, rows);
    const auto window = [](std::uint64_t n) { return .5 - .5 * std::cos(turn * double(n)); };
    l.constant("cos", N, B, [&](auto n, auto b) { return window(n) * std::cos(turn * double(n * b % N)); });
    l.constant("sin", N, B, [&](auto n, auto b) { return -window(n) * std::sin(turn * double(n * b % N)); });
    const auto back = [&](std::uint64_t b, std::uint64_t n) { return window(n) * (b == 0 || b == B - 1 ? 1. : 2.) / N * 2 / 3; };
    l.constant("cosback", B, N, [&](auto b, auto n) { return back(b, n) * std::cos(turn * double(n * b % N)); });
    l.constant("sinback", B, N, [&](auto b, auto n) { return -back(b, n) * std::sin(turn * double(n * b % N)); });
    l.constant("sum", 1, K, [](auto, auto) { return 1.; });
    for (int n = 0; n < K; ++n) l.constant("pick" + std::to_string(n + 1), 1, K, [n](auto, auto m) { return m == std::uint64_t(n) ? 1. : 0.; });
    l.constant("mean", B, 1, [](auto, auto) { return 1. / B; });
    const auto one = [&](const std::string& name, double v) { l.constant(name, 1, 1, [v](auto, auto) { return v; }); };
    one("step", set.step); one("keep", set.keep); one("new", 1 - set.keep); one("quiet", 1e-6); one("little", 1e-9);

    const std::array<space::Place, K> stands{{{1.2f, 2.1f}, {-1.6f, 1.4f}, {.3f, -1.9f}}}, hangs{{{0, .24f}, {-.2f, -.12f}, {.2f, -.12f}}};
    const std::array<std::string, K> who{"low voice", "high voice", "shaker"};
    const std::array<space::SourceSettings, K> sounds{{{space::voice, 118, 3, 16667, stands[0], 101}, {space::voice, 211, 4, 16667, stands[1], 202}, {space::shaker, 0, 5, 16667, stands[2], 303}}};
    const NodusHeadlessFifoConfig sound{int(sizeof(space::Sound)), 16, 0, 0, 0, 0, 0}, number{8, 32, 0, 0, 0, 0, 0};
    std::array<int, K> source, mic, truth, speaker;
    for (int k = 0; k < K; ++k) {
        space::SourceState start;
        start.set = sounds[std::size_t(k)];
        source[std::size_t(k)] = l.single(who[std::size_t(k)], "space_source", state_of(start, space::kSourceTag));
    }
    const auto microphone = [&](const std::string& name, space::Place place, std::uint32_t sources) {
        space::MicState s;
        s.place = place;
        s.sources = sources;
        return l.single(name, "space_mic", state_of(s, space::kMicTag));
    };
    for (int m = 0; m < K; ++m) mic[std::size_t(m)] = microphone("mic " + std::to_string(m + 1), hangs[std::size_t(m)], K);
    for (int k = 0; k < K; ++k) truth[std::size_t(k)] = microphone(who[std::size_t(k)] + " alone at mic 1", hangs[0], 1);
    const int listener = l.single("listener", "space_listener", {});
    if (!set.folder.empty()) {
        const auto state = state_of([&](OutputArchive& out) { house::Writer w{out}; return house::open_settings(w, space::kListenerTag, 1) && w(set.folder)(space::Heard{})(std::vector<space::Score>{}).ok; });
        must(nodus_headless_set_row_state(g, listener, 0, state.data(), state.size()), "the listener is not set");
    }

    const auto flat = [&](double v) { return Layer::tensor(1, B, [v](auto, auto) { return v; }); };
    const auto T = [](int n) { return std::to_string(n); };
    if (!set.stacked) for (int k = 1; k <= K; ++k) {
        for (const std::string part : {"r", "i"}) {
            const bool real = part == "r";
            l.hold("W" + part + T(k), "W" + part + T(k) + " next", Layer::tensor(K, B, [k, real](auto m, auto) { return real && m + 1 == std::uint64_t(k) ? 1. : 0.; }));
            for (int n = 1; n <= K; ++n)
                l.hold("V" + part + T(k) + T(n), "V" + part + T(k) + T(n) + " next", Layer::tensor(K, B, [n, real](auto m, auto) { return real && m + 1 == std::uint64_t(n) ? 1e-2 : 0.; }));
            l.hold("A" + part + T(k), "A" + part + T(k) + " next", flat(0));
        }
        l.hold("P" + T(k), "P" + T(k) + " next", flat(1e-3));
    }
    l.begins("x", "space_frame", {K, N});
    l.table("Xr", "x #cos @");
    l.table("Xi", "x #sin @");
    // & is the output a table works for, % another output or a microphone.
    const auto fill = [](std::string t, const std::string& k, const std::string& n) {
        for (std::size_t p = 0; p < t.size(); ++p) if (t[p] == '&') t.replace(p, 1, k); else if (t[p] == '%') t.replace(p, 1, n);
        return t;
    };
    const auto each = [&](const std::string& name, const std::string& program) { for (int k = 1; k <= K; ++k) l.table(fill(name, T(k), {}), fill(program, T(k), {})); };
    const auto grid = [&](const std::string& name, const std::string& program, bool same) {
        for (int k = 1; k <= K; ++k) for (int n = 1; n <= K; ++n) if (same || k != n) l.table(fill(name, T(k), T(n)), fill(program, T(k), T(n)));
    };
    if (set.stacked) stacked(l, K, B, 1 - set.keep);
    else {
    each("X&r", "#pick& Xr @");
    each("X&i", "#pick& Xi @");
    each("XX&r", "Xr X&r * Xi X&i * +");                                   // X conj(X_n), one column of X X^H
    each("XX&i", "Xi X&r * Xr X&i * -");
    each("Yr&", "#sum Wr& Xr * Wi& Xi * - @");
    each("Yi&", "#sum Wr& Xi * Wi& Xr * + @");
    each("Q&", "Yr& d * Yi& d * +");
    each("F&", "#new Q& #mean @ #quiet + sqrt /");
    grid("Vr&% next", "Vr&%! #keep * XX%r F& * +", true);
    grid("Vi&% next", "Vi&%! #keep * XX%i F& * +", true);
    grid("Wr&%", "#pick% Wr& @", true);
    grid("Wi&%", "#pick% Wi& @", true);
    grid("Sr&%", "Vr&1 Wr%1 * Vi&1 Wi%1 * + Vr&2 Wr%2 * + Vi&2 Wi%2 * + Vr&3 Wr%3 * + Vi&3 Wi%3 * +", false);      // V_j w_k^H
    grid("Si&%", "Vi&1 Wr%1 * Vr&1 Wi%1 * - Vi&2 Wr%2 * + Vr&2 Wi%2 * - Vi&3 Wr%3 * + Vr&3 Wi%3 * -", false);
    grid("D&%", "#sum Wr% Sr&% * Wi% Si&% * - @ #little +", false);
    grid("vr&%", "#sum Wr& Sr&% * Wi& Si&% * - @ D&% /", false);
    grid("vi&%", "#sum Wr& Si&% * Wi& Sr&% * + @ D&% /", false);
    for (int k = 1; k <= K; ++k) {
        const std::string a = T(k % K + 1), b = T((k + 1) % K + 1);
        const auto both = [&](const std::string& t) { return fill(t, T(k), a) + " " + fill(t, T(k), b) + " +"; };
        l.table("Wr" + T(k) + " next", "Wr" + T(k) + "! " + both("Wr% vr&% * Wi% vi&% * -") + " #step * -");
        l.table("Wi" + T(k) + " next", "Wi" + T(k) + "! " + both("Wi% vr&% * Wr% vi&% * +") + " #step * -");
    }
    each("Ar& next", "Ar&! #keep * X1r Yr& * X1i Yi& * + #new * +");
    each("Ai& next", "Ai&! #keep * X1i Yr& * X1r Yi& * - #new * +");
    each("P& next", "P&! #keep * Q& #new * +");
    each("z&", "Yr& Ar& * Yi& Ai& * - P& / #cosback @ Yr& Ai& * Yi& Ar& * + P& / #sinback @ +");
    }
    for (int k = 0; k < K; ++k) {
        speaker[std::size_t(k)] = l.single("speaker " + std::to_string(k + 1), "space_speaker", {});
        l.takes("z" + std::to_string(k + 1), speaker[std::size_t(k)], mock::contact(0, 0));
    }
    l.lay(8);

    const auto pin = [](int p) { return mock::contact(0, p); };
    for (int k = 0; k < K; ++k) {
        const auto s = std::size_t(k);
        for (int m = 0; m < K; ++m) l.plug(source[s], pin(m), mic[std::size_t(m)], pin(k), 16, true, sound);
        l.plug(source[s], pin(K), truth[s], pin(0), 16, true, sound);
        l.plug(mic[s], pin(space::kMicSources), l.at("x"), pin(k), 16, true, sound);
        l.plug(l.at("x"), pin(K + k), speaker[s], pin(1), 32, true, number);
        l.plug(speaker[s], pin(2), listener, pin(k), 16, false, sound);
        l.plug(truth[s], pin(space::kMicSources), listener, pin(K + k), 16, false, sound);
    }
    l.plug(mic[0], pin(space::kMicSources + 1), listener, pin(2 * K), 16, false, sound);
    return g;
}
}  // namespace sound

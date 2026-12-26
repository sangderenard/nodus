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
// Each table is one line of postfix (tools/tensor_program/layer.h).
#include "headless_rows.h"
#include "tools/tensor_program/layer.h"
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
using tensor_program::Layer;
using tensor_program::Rows;
using tensor_program::state_of;
inline Rows rows_of(const std::filesystem::path& folder) {
    return tensor_program::rows_of(folder, {"space_source", "space_mic", "space_frame", "space_speaker", "space_listener", "canvas_row"});
}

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

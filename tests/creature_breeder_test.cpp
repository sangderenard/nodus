// creature_breeder_test [folder of creature_try.dll]: networks that learn by descent. No canvas is made.
//   1 every one of a heat is given the very same try, no one runs in two heats at once, and never more are out than `hands`
//   2 on a riddle whose answer is known, switches and numbers both, the herd comes to it; with nothing changing in the young it does not
//   3 a try that fails is run again; what a stopped host had out is run again, and comes to the same
//   4 with the folder: the coop's small graph on real tries, through the worker (creature_try_evolved), and no gradient is asked for
//   5 settings come back as they were saved, wrong ones are refused, and no tensor is left
#include "creature_trainer_bench.h"
#include "house/creature_cards.h"

namespace {
using Breeder = CreatureBreederSettings;
struct Herd {
    Object o; CreatureBreeder row; Queue orders, answers, weights, film, told; Ports p;
    Herd(const Breeder& s, double hands) : o(herd_of(s, hands)) { o.access.host = &o; settle(row, s, "breeder.settings"); p.in[0] = &answers; p.out = {{1, {&orders, 64}}, {2, {&weights, 1}}, {3, {&film, 2}}, {4, {&told, 2}}}; }
    void drop(Queue& q) { for (auto t : q) nodus_tensor_destroy(t); q.clear(); }
    void empty() { for (auto* q : {&orders, &answers, &weights, &film, &told}) drop(*q); }
};
std::vector<double> doubles(const nodus::link::TensorBytes& b) { std::vector<double> v(b.bytes.size() / 8); std::memcpy(v.data(), b.bytes.data(), v.size() * 8); return v; }

// The riddle: eight switches and eight numbers. A switch set wrong costs one, and a number its distance from its own. `noise` is the try's, and every one of a heat has the same.
double riddle(const std::vector<double>& w, double seed) { double off = .5 + .5 * std::sin(seed); for (int i = 0; i < 8; ++i) { off += std::fabs(w[std::size_t(i)] - (i % 3 == 0)); const double d = w[std::size_t(8 + i)] - .4 * (i - 3); off += std::sqrt(d * d + 1e-6); } return off; }
struct Solved { double first, last; std::vector<double> w; };
Solved solve(double change, int births, bool rough, int& worst_out, bool& same, bool& alone) {
    Breeder s; s.tries.program = 9; s.tries.weights = 16; s.tries.state = 3; s.tries.frames = 2; s.tries.wide = 2; s.tries.animals = 3; s.tries.beds = 2; s.genes = {{0, 8, 1}, {8, 8, 0}}; s.herd = 24; s.heats = 3; CHECK(s.valid());
    auto h = std::make_unique<Herd>(s, 7.); auto& f = h->o.fields; f["change"] = {change}; std::mt19937 dice(5); std::map<std::uint64_t, std::vector<double>> asked; Solved out{}; bool begun = false; int out_now = 0, stops = 0;
    for (int pass = 0; pass < 200000 && f["trainer_steps"][0] < births; ++pass) {
        visit(h->row, h->p, &h->o); if (!begun) { begun = true; out.first = riddle(f["w"], 0.); }
        out_now = 0; for (std::size_t k = 0; k < 12; ++k) out_now += f["heat_number"][k / 4] > 0. && f["heat_at"][k] == 1.; worst_out = std::max(worst_out, out_now);
        std::set<double> in; int placed = 0; for (std::size_t k = 0; k < 12; ++k) if (f["heat_number"][k / 4] > 0.) { in.insert(f["heat_who"][k]); ++placed; } alone = alone && int(in.size()) == placed;
        h->drop(h->weights); h->drop(h->film); h->drop(h->told);
        if (rough && pass % 97 == 96) { h->drop(h->orders); h->drop(h->answers); h->row.shutdown(); ++stops; continue; }      // the host stops, and what was out is gone
        if (h->orders.empty()) continue;
        const auto at = dice() % h->orders.size(); const auto t = h->orders[at]; h->orders.erase(h->orders.begin() + long(at)); nodus::link::WorkItem item; CHECK(nodus::link::decode_work(nodus::link::tensor_of(t).bytes, item)); nodus_tensor_destroy(t);      // in any order
        auto ask = doubles(item.inputs[1]); CHECK(ask.size() == 6 && ask[5] < 0.); const auto bed = doubles(item.inputs[2]); ask.insert(ask.end(), bed.begin(), bed.end());
        const auto heat = (item.id >> 24) / 4; if (auto [i, fresh] = asked.emplace(heat, ask); !fresh) same = same && i->second == ask;
        nodus::link::WorkOutputs a; a.id = item.id; a.status = rough && dice() % 11 == 0; std::vector<double> said(32, 0.); said[creature_try::ran] = 1.; said[creature_try::loss] = riddle(doubles(item.inputs[0]), ask[2]); said[creature_try::high] = .2;
        const auto raw = [](const std::vector<double>& v) { std::vector<std::uint8_t> b(v.size() * 8); std::memcpy(b.data(), v.data(), b.size()); return b; };
        a.state = {{creature_try::at_told, raw(said)}, {creature_try::at_last, raw({double(item.id >> 24), 1., 2.})}, {creature_try::at_film, raw({1., 2., 3., 4.})}};
        nodus::link::TensorBytes b{NODUS_DTYPE_U8, {}, nodus::link::encode_outputs(a)}; b.shape = {b.bytes.size()}; h->answers.push_back(nodus::link::handle_of(b));
    }
    if (rough) CHECK(stops > 3); out.w = f["w"]; out.last = riddle(out.w, 0.); h->empty(); return out;
}
}  // namespace

int main(int n, char** arg) {
    std::setvbuf(stdout, nullptr, _IONBF, 0); const int before = live();
    { int most = 0; bool same = true, alone = true; const auto good = solve(.3, 1500, false, most, same, alone); CHECK(good.last - .5 < .25 * (good.first - .5)); CHECK(same && alone); CHECK(most == 7);
      int right = 0; for (int i = 0; i < 8; ++i) right += good.w[std::size_t(i)] == double(i % 3 == 0); CHECK(right == 8); std::printf("  the riddle: %.2f off at first, %.2f after 1500 births, %d of 8 switches right; %d out at most\n", good.first - .5, good.last - .5, right, most); }
    { int most = 0; bool same = true, alone = true; const auto still = solve(0., 1500, false, most, same, alone); CHECK(still.last - .5 > .5 * 8.97); std::printf("  with nothing changing in the young: %.2f off\n", still.last - .5); }
    { int most = 0; bool same = true, alone = true; const auto rough = solve(.3, 1500, true, most, same, alone); CHECK(rough.last - .5 < .25 * (rough.first - .5)); CHECK(same && alone); std::printf("  with failed tries and a host that stops and starts: %.2f off\n", rough.last - .5); }
    if (n > 1) {
        const std::string folder = arg[1]; std::uint64_t z[4]{}; auto* lib = platform_library_open((folder + "/creature_try.dll").c_str());
        auto sizes = lib ? reinterpret_cast<int (*)(std::uint64_t*)>(platform_library_symbol(lib, "creature_try_evolved_sizes")) : nullptr; if (!sizes || !sizes(z)) { std::printf("no creature_try_evolved\n"); return 1; }
        Breeder s; s.tries.program = 0xC7EB; s.tries.weights = z[0]; s.tries.state = z[1]; s.tries.frames = 240; s.tries.wide = z[2]; s.tries.animals = z[3]; s.tries.most_ticks = 6.; s.herd = 8; s.heats = 1; const auto card = CreatureCard::read(folder, "evolved"); CHECK(!card.learns && card.genes.size() > 3 && card.genes[1].switches && !card.genes[0].switches); s.genes = card.genes;
        CHECK(s.valid()); Herd h(s, 2.); h.o.fields["w"] = card.w;
        const auto f = [](std::initializer_list<std::uint64_t> d) { return nodus::work::LawBuffer{NODUS_DTYPE_F64, d}; }; nodus::work::LawWorkerSettings law; law.threads = 2; law.pending = 8; nodus::work::LawProgram p; p.id = s.tries.program; p.library = folder + "/creature_try.dll"; p.entry = "creature_try_evolved"; p.concurrent = true;
        p.inputs = {f({z[0]}), f({6}), f({z[1]})}; p.outputs = {f({z[0]}), f({32}), f({z[1]}), f({240, z[2]})}; law.programs = {p}; LawWorkerTool worker; settle(worker, law, "breeder_worker.settings"); Ports w; w.in[0] = &h.orders; w.out[1] = {&h.answers, 8};
        const auto began = std::chrono::steady_clock::now(); const auto late = [&] { return std::chrono::steady_clock::now() - began > std::chrono::seconds(60); }; int films = 0;
        while (h.o.fields["trainer_steps"][0] < 3. && !late()) { visit(h.row, h.p, &h.o); visit(worker, w, nullptr); films += int(h.film.size()); h.drop(h.weights); h.drop(h.film); h.drop(h.told); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
        CHECK(!late() && h.o.fields["trainer_steps"][0] >= 3.); CHECK(h.o.fields["trainer_refused"][0] == 0. && films >= 12); CHECK(h.o.fields["trainer_told"][creature_try::learned] == 0. && h.o.fields["trainer_told"][creature_try::loss] > 0.);
        std::printf("  real tries: %.0f run, %.0f births, %d films, %.1f s\n", h.o.fields["trainer_answers"][0], h.o.fields["trainer_steps"][0], films, std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count());
        worker.shutdown(); h.empty();
    }
    { Breeder s; s.tries.program = 9; s.tries.weights = 16; s.tries.state = 3; s.tries.frames = 2; s.tries.wide = 2; s.tries.animals = 3; s.genes = {{0, 8, 1}, {8, 7, 0}}; CHECK(!s.valid()); s.genes[1].many = 8; CHECK(s.valid()); s.herd = 7; CHECK(!s.valid()); }
    CHECK(live() == before); std::printf(failures ? "%d failed\n" : "all held\n", failures); return failures != 0;
}

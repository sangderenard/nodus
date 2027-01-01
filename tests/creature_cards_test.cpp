// creature_cards_test <folder of creature_try.dll> <folder of the cards' Adams> [ticks] [card...]: every network card there is, on one carousel, with one worker between them, on real tries.
// No canvas is made.
//   1 turned to, each card learns its own way from tries of its own network: by a gradient and its own Adam, or by descent
//   2 a card that is not turned to stands still, whatever the others do
//   3 nothing is refused, and no tensor is left
#include "creature_trainer_bench.h"
#include "house/card_carousel.h"
#include "house/creature_cards.h"
#include <memory>

namespace {
struct Seated {
    CreatureCard card; Object o; Queue orders, answers, weights, film, told; Ports a, b; std::unique_ptr<Chip> adam; std::unique_ptr<CreatureTrainerWire<true>> in; std::unique_ptr<CreatureTrainerWire<false>> out; std::unique_ptr<CreatureBreeder> breeder;
    Seated(const CreatureCard& c, const CreatureTrainerSettings& s, const std::string& adams) : card(c) {
        const std::uint64_t z[4] = {s.weights, s.state, s.wide, s.animals}; const std::string file = "cards_" + card.entry() + ".settings";
        if (card.learns) { o = board_of(z, 2.); adam = std::make_unique<Chip>(adams + "/" + card.adam()); CHECK(adam->run); in = std::make_unique<CreatureTrainerWire<true>>(); out = std::make_unique<CreatureTrainerWire<false>>(); settle(*in, s, file); settle(*out, s, file); a.in[0] = &answers; b.out = {{0, {&orders, 8}}, {1, {&weights, 1}}, {2, {&film, 2}}, {3, {&told, 2}}}; }
        else { CreatureBreederSettings d; d.tries = s; d.genes = card.genes; d.herd = 8; d.heats = 1; o = herd_of(d, 2.); breeder = std::make_unique<CreatureBreeder>(); settle(*breeder, d, file); a.in[0] = &answers; a.out = {{1, {&orders, 8}}, {2, {&weights, 1}}, {3, {&film, 2}}, {4, {&told, 2}}}; }
        o.access.host = &o; o.fields["w"] = card.w;
    }
    double steps() { return o.fields["trainer_steps"][0]; }
    void turn() { if (breeder) { visit(*breeder, a, &o); return; } visit(*in, a, &o); if (o.fields["trainer_step"][0] != 0.) adam->call(o); visit(*out, b, &o); }
    void empty() { for (auto* q : {&orders, &answers, &weights, &film, &told}) { for (auto t : *q) nodus_tensor_destroy(t); q->clear(); } }
};
}  // namespace

int main(int n, char** arg) {
    std::setvbuf(stdout, nullptr, _IONBF, 0); if (n < 3) { std::printf("creature_cards_test <folder> <adams> [ticks] [card...]\n"); return 2; }
    const std::string folder = arg[1]; const int before = live(); auto* lib = platform_library_open((folder + "/creature_try.dll").c_str()); if (!lib) { std::printf("no creature_try.dll\n"); return 1; }
    nodus::work::LawWorkerSettings law; law.threads = 2; law.pending = 8; const auto f = [](std::initializer_list<std::uint64_t> d) { return nodus::work::LawBuffer{NODUS_DTYPE_F64, d}; };
    std::vector<std::unique_ptr<Seated>> cards; CardCarouselSettings ring; ring.lanes = {{"weights", -1}, {"film", -1}, {"told", 1}}; std::uint64_t program = 0xC700;
    for (const auto& c : CreatureCard::all(folder)) {
        bool wanted = n < 5; for (int i = 4; i < n; ++i) wanted = wanted || c.name == arg[i] || (c.name.empty() && !std::strcmp(arg[i], "herd")); if (!wanted) continue;
        std::uint64_t z[4]{}; auto sizes = reinterpret_cast<int (*)(std::uint64_t*)>(platform_library_symbol(lib, (c.entry() + "_sizes").c_str())); if (!sizes || !sizes(z) || z[0] != c.w.size()) { std::printf("no %s\n", c.entry().c_str()); return 1; }
        CreatureTrainerSettings s; s.program = ++program; s.weights = z[0]; s.state = z[1]; s.frames = 240; s.wide = z[2]; s.animals = z[3]; s.most_ticks = n > 3 ? std::atof(arg[3]) : 4.; CHECK(s.valid());
        nodus::work::LawProgram p; p.id = s.program; p.library = folder + "/creature_try.dll"; p.entry = c.entry(); p.concurrent = true; p.inputs = {f({z[0]}), f({6}), f({z[1]})}; p.outputs = {f({z[0]}), f({32}), f({z[1]}), f({240, z[2]})}; law.programs.push_back(p);
        cards.push_back(std::make_unique<Seated>(c, s, arg[2])); ring.cards.push_back({std::uint32_t(cards.size()), c.title});
    }
    CHECK(!cards.empty() && ring.valid()); CardCarousel row; settle(row, ring, "cards_ring.settings"); LawWorkerTool worker; settle(worker, law, "cards_worker.settings");
    Object table; table.access.host = &table; table.fields["carousel_seat"] = {1.}; table.fields["carousel_orders"].assign(48, 0.); table.fields["carousel_answers"].assign(48, 0.);
    Queue orders, results, weights, film, told, turned; Ports r, w; w.in[0] = &orders; w.out[1] = {&results, 8}; r.in[ring.answers_in()] = &results; r.out[ring.orders_out()] = {&orders, 8}; r.out[ring.turned_out()] = {&turned, 2};
    Queue Seated::* shown[] = {&Seated::weights, &Seated::film, &Seated::told}; Queue* screen[] = {&weights, &film, &told};
    for (int c = 0; c < int(cards.size()); ++c) { r.in[ring.orders_in(c)] = &cards[std::size_t(c)]->orders; r.out[ring.answers_out(c)] = {&cards[std::size_t(c)]->answers, 8}; for (int l = 0; l < 3; ++l) r.in[ring.lane_in(l, c)] = &(*cards[std::size_t(c)].*shown[l]); }
    for (int l = 0; l < 3; ++l) r.out[ring.lane_out(l)] = {screen[l], 2};
    int films = 0; const auto pass = [&] { for (auto& c : cards) c->turn(); visit(row, r, &table); visit(worker, w, nullptr); films += int(film.size()); for (auto* q : {&weights, &film, &told, &turned}) { for (auto t : *q) nodus_tensor_destroy(t); q->clear(); } std::this_thread::sleep_for(std::chrono::milliseconds(2)); };
    const auto began = std::chrono::steady_clock::now(); const auto gone = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count(); };
    for (std::size_t c = 0; c < cards.size(); ++c) {
        Seated& it = *cards[c]; table.fields["carousel_seat"] = {double(c + 1)}; std::vector<std::vector<double>> was; std::vector<double> at; for (auto& o : cards) { was.push_back(o->o.fields["w"]); at.push_back(o->steps()); } const double start = gone(); const int seen = films;
        while (it.steps() < 2. && gone() - start < 60.) pass();
        CHECK(it.steps() >= 2.); CHECK(it.o.fields["trainer_refused"][0] == 0.); CHECK(films > seen); if (it.card.learns) CHECK(it.o.fields["w"] != was[c]);
        for (std::size_t o = c + 1; o < cards.size(); ++o) CHECK(cards[o]->steps() == 0. && cards[o]->o.fields["w"] == was[o]);       // not turned to yet
        std::printf("  %zu %-18s %6zu weights, %s: %.0f %s from %.0f tries, loss %.4f, %.1f s\n", c + 1, it.card.title.c_str(), it.card.w.size(), it.card.learns ? "a gradient" : "descent", it.steps(), it.card.learns ? "steps" : "births", it.o.fields["trainer_answers"][0], it.o.fields["trainer_told"][creature_try::loss], gone() - start);
    }
    worker.shutdown(); row.shutdown(); for (auto& c : cards) c->empty(); for (auto* q : {&orders, &results, &weights, &film, &told, &turned}) for (auto t : *q) nodus_tensor_destroy(t);
    CHECK(live() == before); std::printf(failures ? "%d failed\n" : "all held\n", failures); return failures != 0;
}

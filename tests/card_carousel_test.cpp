// card_carousel_test <folder of creature_try.dll> <Adam's product folder> <trained weights> [ticks]: two network cards on one carousel with
// one worker between them, on real tries. No canvas is made.
//   1 only the card that is turned to gets its tries run, and it learns bit for bit what it learns with a worker to itself
//   2 turned away from, a card gets back what it had out and then stands still, its weights its own; the other goes on from its own
//   3 what is shown is the turned card's, film and words always of the same try; which card it is, is told
//   4 a seat with no card in it runs nothing; an order that leaves no room for a seat comes back refused
//   5 settings come back as they were saved, wrong ones are refused, and no tensor is left
#include "creature_trainer_bench.h"
#include "house/card_carousel.h"

namespace {
struct Card {
    Object o; CreatureTrainerWire<true> in; CreatureTrainerWire<false> out; Queue orders, answers, weights, film, told; Ports a, b;
    Card(const std::uint64_t* z, const CreatureTrainerSettings& s, double hands) : o(board_of(z, hands)) {
        o.access.host = &o; settle(in, s, "card_trainer.settings"); settle(out, s, "card_trainer.settings");
        a.in[0] = &answers; b.out = {{0, {&orders, 8}}, {1, {&weights, 1}}, {2, {&film, 2}}, {3, {&told, 2}}};
    }
    double steps() { return o.fields["trainer_steps"][0]; }
    double out_now() { return o.fields["trainer_dealt"][0] - o.fields["trainer_answers"][0]; }
    void turn(Chip& adam) { visit(in, a, &o); if (o.fields["trainer_step"][0] != 0.) adam.call(o); visit(out, b, &o); }
    void start(const CreatureTrainerStart& from) { FieldInitSettings f; from.put(f); for (const auto& e : f.entries) std::memcpy(o.fields.at(e.field).data(), e.bytes.data(), e.bytes.size()); }
    void empty() { for (auto* q : {&orders, &answers, &weights, &film, &told}) { for (auto t : *q) nodus_tensor_destroy(t); q->clear(); } }
};
std::vector<double> numbers(std::uint64_t t) { NodusTensorDesc d{}; nodus_tensor_describe(t, &d); std::vector<double> v(std::size_t(d.total_bytes) / 8); nodus_tensor_read(t, 0, v.data(), d.total_bytes); nodus_tensor_destroy(t); return v; }
}  // namespace

int main(int n, char** arg) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (n < 4) { std::printf("card_carousel_test <folder> <adam product> <trained weights> [ticks]\n"); return 2; }
    const std::string folder = arg[1]; const int before = live(); std::uint64_t z[4]{};
    auto* lib = platform_library_open((folder + "/creature_try.dll").c_str());
    auto sizes = lib ? reinterpret_cast<int (*)(std::uint64_t*)>(platform_library_symbol(lib, "creature_try_sizes")) : nullptr;
    Chip adam(arg[2]);
    if (!sizes || !sizes(z) || !adam.run) { std::printf("the chips do not open\n"); return 1; }
    CreatureTrainerSettings s; s.program = 0xC7EA; s.weights = z[0]; s.state = z[1]; s.frames = 240; s.wide = z[2]; s.animals = z[3]; s.most_ticks = n > 4 ? std::atof(arg[4]) : 6.;
    const auto f = [](std::initializer_list<std::uint64_t> d) { return nodus::work::LawBuffer{NODUS_DTYPE_F64, d}; };
    nodus::work::LawWorkerSettings law; law.threads = 2; law.pending = 8; nodus::work::LawProgram p; p.id = s.program; p.library = folder + "/creature_try.dll"; p.entry = "creature_try"; p.concurrent = true;
    p.inputs = {f({z[0]}), f({6}), f({z[1]})}; p.outputs = {f({z[0]}), f({32}), f({z[1]}), f({240, z[2]})}; law.programs = {p};
    const auto trained = CreatureTrainerStart::read(arg[3], z[0]);
    constexpr double tries = 3.;
    const auto late = [began = std::chrono::steady_clock::now()] { return std::chrono::steady_clock::now() - began > std::chrono::seconds(80); };
    const auto pause = [] { std::this_thread::sleep_for(std::chrono::milliseconds(2)); };

    Card alone(z, s, 1.); alone.start(trained);
    { LawWorkerTool worker; settle(worker, law, "card_worker.settings"); Ports w; Queue answers; w.in[0] = &alone.orders; w.out[1] = {&alone.answers, 8};
      while (alone.steps() < trained.steps + tries && !late()) { alone.turn(adam); if (alone.steps() >= trained.steps + tries) break; visit(worker, w, nullptr); pause(); }
      worker.shutdown(); alone.empty(); }
    CHECK(alone.steps() == trained.steps + tries);

    CardCarouselSettings ring; ring.cards = {{1, "herd"}, {14, "herd, from nothing"}}; ring.lanes = {{"weights", -1}, {"film", -1}, {"told", 1}}; CHECK(ring.valid() && ring.pins() == 16);
    { auto bad = ring; bad.cards[1].seat = 1; CHECK(!bad.valid()); bad = ring; bad.cards[1].seat = 49; CHECK(!bad.valid()); bad = ring; bad.lanes[1].follows = 2; CHECK(!bad.valid()); }
    Card first(z, s, 1.), second(z, s, 2.); first.start(trained); Card* cards[] = {&first, &second};
    CardCarousel row; settle(row, ring, "card_carousel.settings"); CHECK(row.row_port_count() == ring.pins());
    LawWorkerTool worker; settle(worker, law, "card_worker.settings");
    Object table; table.access.host = &table; table.fields["carousel_seat"] = {1.}; table.fields["carousel_orders"].assign(48, 0.); table.fields["carousel_answers"].assign(48, 0.);
    Queue orders, results, weights, film, told, turned; Ports r, w; w.in[0] = &orders; w.out[1] = {&results, 8};
    r.in[ring.answers_in()] = &results; r.out[ring.orders_out()] = {&orders, 8}; r.out[ring.turned_out()] = {&turned, 2};
    Queue Card::* shown[] = {&Card::weights, &Card::film, &Card::told}; Queue* screen[] = {&weights, &film, &told};
    for (int c = 0; c < 2; ++c) { r.in[ring.orders_in(c)] = &cards[c]->orders; r.out[ring.answers_out(c)] = {&cards[c]->answers, 8}; for (int l = 0; l < 3; ++l) r.in[ring.lane_in(l, c)] = &(cards[c]->*shown[l]); }
    for (int l = 0; l < 3; ++l) r.out[ring.lane_out(l)] = {screen[l], 2};
    double seen[3]{}, said = 0.; int pairs = 0;
    const auto pass = [&] {
        for (auto* c : cards) c->turn(adam);
        visit(row, r, &table); visit(worker, w, nullptr);
        for (; !turned.empty(); turned.pop_front()) { const auto v = numbers(turned.front()); CHECK(v.size() == 49 && v[1] == 1. && v[14] == 1. && v[2] == 0.); said = v[0]; }
        for (; !film.empty() && !told.empty(); film.pop_front(), told.pop_front()) {
            const auto line = numbers(told.front()), picture = numbers(film.front()); CHECK(line.size() == 36 && picture.size() == 240 * z[2]); ++pairs;
            CHECK(said == 1. || said == 14.); (said == 1. ? seen[0] : seen[1]) += 1.; CHECK(said == 1. ? line[3] > trained.steps : line[3] <= second.steps());   // the two cards' counts of steps are far apart
        }
        for (; !weights.empty(); weights.pop_front()) { const auto v = numbers(weights.front()); CHECK(v.size() == z[0]); seen[2] += 1.; }
        pause();
    };
    CHECK(trained.steps > 50.);
    while (first.steps() < trained.steps + tries && !late()) {   // the other card's tries wait on its cable
        pass(); CHECK(second.steps() == 0. && second.o.fields["trainer_answers"][0] == 0.);
    }
    CHECK(first.o.fields["w"] == alone.o.fields["w"] && first.o.fields["m"] == alone.o.fields["m"] && first.o.fields["v"] == alone.o.fields["v"]); CHECK(first.o.fields["w"] != trained.w);
    std::printf("  seat 1 learned from %.0f tries, bit for bit as alone\n", first.steps() - trained.steps);

    while (table.fields["carousel_orders"][0] == table.fields["carousel_answers"][0] && !late()) pass();    // turn while a try of the first card's is still out
    table.fields["carousel_seat"] = {14.}; const double sent = table.fields["carousel_orders"][0];
    while ((second.steps() < tries || table.fields["carousel_answers"][0] < sent || first.out_now() > double(first.orders.size())) && !late()) pass();
    CHECK(table.fields["carousel_orders"][0] == sent && table.fields["carousel_answers"][0] == sent); CHECK(second.steps() >= tries);
    const auto kept = first.o.fields["w"]; const double was = first.steps(), at = second.steps();
    while (second.steps() < at + 2. && !late()) pass();
    CHECK(first.o.fields["w"] == kept && first.steps() == was); CHECK(second.o.fields["w"] != kept); CHECK(seen[0] > 0. && seen[1] > 0. && seen[2] > 1.);
    std::printf("  turned to seat 14: %.0f tries of its own, and seat 1 stands at step %.0f\n", second.steps(), first.steps());

    table.fields["carousel_seat"] = {7.}; for (int k = 0; k < 2000 && (orders.size() || first.out_now() > double(first.orders.size()) || second.out_now() > double(second.orders.size())); ++k) pass();
    const double ran = table.fields["carousel_orders"][0] + table.fields["carousel_orders"][13]; for (int k = 0; k < 50; ++k) pass();
    CHECK(said == 7. && ran == table.fields["carousel_orders"][0] + table.fields["carousel_orders"][13]); std::printf("  seat 7 is empty and runs nothing\n");

    {   // a number with its top bits in use; what is no record at all
        Queue no; Ports q = r; q.access.host = &q; q.in[ring.orders_in(1)] = &no; Queue back; q.out[ring.answers_out(1)] = {&back, 8}; table.fields["carousel_seat"] = {14.};
        nodus::link::WorkItem item; item.id = ~std::uint64_t(0); item.definition = s.program; nodus::link::TensorBytes b{NODUS_DTYPE_U8, {}, nodus::link::encode_work(item)}; b.shape = {b.bytes.size()}; no.push_back(nodus::link::handle_of(b));
        b.bytes.assign(40, 7); b.shape = {40}; no.push_back(nodus::link::handle_of(b)); results.push_back(nodus::link::handle_of(b));
        const auto many = orders.size(); visit(row, q, &table); visit(row, q, &table); CHECK(orders.size() == many && no.empty() && back.size() == 1);
        for (auto t : back) { nodus::link::WorkOutputs o; CHECK(nodus::link::decode_outputs(nodus::link::tensor_of(t).bytes, o) && o.id == ~std::uint64_t(0) && o.status == 1); nodus_tensor_destroy(t); }
    }
    { CardCarousel again; { FileOutputArchive o("card_carousel_2.settings"); CHECK(row.serialize(o)); } FileInputArchive i("card_carousel_2.settings"); CHECK(again.deserialize(i) && again.row_port_count() == ring.pins() && !std::strcmp(again.row_port(ring.lane_in(2, 1)).name, "told_14") && !std::strcmp(again.row_port(ring.turned_out()).name, "turned")); }
    worker.shutdown(); row.shutdown(); for (auto* c : cards) c->empty(); for (auto* q : {&orders, &results, &weights, &film, &told, &turned}) for (auto t : *q) nodus_tensor_destroy(t);
    std::printf("  %d films, each with its own words\n", pairs); CHECK(!late()); CHECK(live() == before); std::printf(failures ? "%d failed\n" : "all held\n", failures); return failures != 0;
}

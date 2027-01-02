// creature_trainer_test <folder of creature_try.dll and its record's numbers> <Adam's product folder> [steps] [trained weights]: the trainer's two wire rows, the law
// worker's own row and the compiled Adam chip, joined by this test as a level's cables and table would join them. No canvas is made.
//   1 tries go out on order, as many as the board has hands, every goal in its turn and every animal before any comes again
//   2 each answer moves the weights by one step of the chip, which is the step Adam's formula gives
//   3 the weights, the film and what it was worth go out; what is fuller than its cable holds nobody up
//   4 settings come back as they were saved; a worker without the program is asked eight times and then left alone; no tensor is left
//   5 given the window's file, the board goes on from it: its weights, Adam's averages and count; a file of another size is refused
#include "creature_trainer_bench.h"

int main(int n, char** arg) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (n < 3) { std::printf("creature_trainer_test <folder> <adam product> [steps] [trained weights]\n"); return 2; }
    const std::string folder = arg[1]; const double want = n > 3 ? std::atof(arg[3]) : 6.; const int before = live();
    std::uint64_t z[4]{}; auto* lib = platform_library_open((folder + "/creature_try.dll").c_str()); auto sizes = lib ? reinterpret_cast<int (*)(std::uint64_t*)>(platform_library_symbol(lib, "creature_try_sizes")) : nullptr; if (!sizes || !sizes(z)) { std::printf("no try to run\n"); return 2; }
    CreatureTrainerSettings s; s.program = 0xC7EA; s.weights = z[0]; s.state = z[1]; s.frames = 240; s.wide = z[2]; s.animals = z[3]; s.most_ticks = 6; CHECK(s.valid());
    nodus::work::LawWorkerSettings law; law.threads = 2; law.pending = 8; nodus::work::LawProgram p; const auto f = [](std::initializer_list<std::uint64_t> d) { return nodus::work::LawBuffer{NODUS_DTYPE_F64, d}; };
    p.id = s.program; p.library = folder + "/creature_try.dll"; p.entry = "creature_try"; p.concurrent = true; p.inputs = {f({z[0]}), f({6}), f({z[1]})}; p.outputs = {f({z[0]}), f({32}), f({z[1]}), f({240, z[2]})}; law.programs = {p};
    Chip adam(arg[2]); CHECK(adam.run != nullptr); if (!adam.run) return 1;

    const auto board = [&](double hands) { return board_of(z, hands); };
    {
        Object o = board(2.); double from = 0.;
        if (n > 4) {
            const auto start = CreatureTrainerStart::read(arg[4], z[0]); FieldInitSettings init; start.put(init); from = start.steps;
            for (const auto& e : init.entries) { auto& f = o.fields.at(e.field); CHECK(e.bytes.size() == f.size() * 8); std::memcpy(f.data(), e.bytes.data(), e.bytes.size()); }
            CHECK(o.fields["w"] == start.w && o.fields["m"] == start.m && o.fields["v"] == start.v); double size = 0.; for (double x : start.w) size += x * x; CHECK(size > 0.);
            bool refused = false; try { CreatureTrainerStart::read(arg[4], z[0] + 1); } catch (const std::exception&) { refused = true; } CHECK(refused);
            std::printf("  going on from step %.0f, after %.0f tries\n", start.steps, start.tries);
        }
        o.access.host = &o; Queue orders, results, weights, film, told; CreatureTrainerWire<true> in; CreatureTrainerWire<false> out; LawWorkerTool worker; settle(in, s, "creature_trainer.settings"); settle(out, s, "creature_trainer.settings"); settle(worker, law, "creature_worker.settings");
        Ports a, b, c; a.in[0] = &results; b.out = {{0, {&orders, 8}}, {1, {&weights, 1}}, {2, {&film, 1}}, {3, {&told, 1}}}; c.in[0] = &orders; c.out[1] = {&results, 8};
        auto& q = o.fields; std::size_t most = 0; std::vector<std::pair<int, int>> tries; double worst = 0., films = 0.; const auto began = std::chrono::steady_clock::now(); int first = 0;
        while (q["trainer_steps"][0] - from < want && std::chrono::steady_clock::now() - began < std::chrono::seconds(70)) {
            visit(in, a, &o); const auto was = q["w"], m_was = q["m"], v_was = q["v"];
            if (q["trainer_step"][0] != 0.) {
                adam.call(o); const double t = q["trainer_steps"][0] + 1.; double len = 0.; for (double x : q["g"]) len += x * x; len = std::sqrt(len); CHECK(len > 0.); const double cut = 1. / (len + 1.);   // the chip shortens a long gradient smoothly
                if (!first++) for (std::size_t i = 0; i < z[0]; ++i) { const double g = q["g"][i] * cut, m = (.9 * m_was[i] + .1 * g) / (1 - std::pow(.9, t)), v = (.999 * v_was[i] + .001 * g * g) / (1 - std::pow(.999, t)); worst = std::max(worst, std::fabs(was[i] - 3e-4 * m / (std::sqrt(v) + 1e-8) - q["w_after"][i])); }
            }
            visit(out, b, &o); visit(worker, c, nullptr); most = std::max(most, orders.size());
            if (!told.empty() && !film.empty()) {
                std::vector<double> line(36), picture(240 * z[2]); nodus_tensor_read(told.front(), 0, line.data(), 36 * 8); nodus_tensor_read(film.front(), 0, picture.data(), std::int64_t(picture.size() * 8)); CHECK(int(line[1]) == s.goal(std::uint64_t(line[2]))); tries.push_back({int(line[0]) + 1000 * int(line[2] / double(z[3])), int(line[1])}); films += std::any_of(picture.begin(), picture.end(), [](double x) { return x != 0.; });
                std::printf("  try %2.0f: animal %2.0f, goal %.0f, loss %8.5f, %2.0f ticks, %2.0f frames; step %.0f\n", line[2], line[0], line[1], line[4 + creature_try::loss], line[4 + creature_try::ticks], line[4 + creature_try::frames], line[3]);
                for (auto* l : {&told, &film}) { nodus_tensor_destroy(l->front()); l->pop_front(); }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(q["trainer_steps"][0] - from >= want); CHECK(worst < 1e-9); std::printf("  the first step is off Adam's formula by %.1e\n", worst); CHECK(films >= want - 1.); CHECK(q["trainer_dealt"][0] - q["trainer_answers"][0] <= 2.);
        std::set<int> goals, who; for (auto [w, g] : tries) { goals.insert(g); who.insert(w); } CHECK(goals.size() >= std::min<std::size_t>(4, tries.size()));   // two hands may finish out of turn
        CHECK(who.size() == tries.size());   // once in each deal of all the animals
        // the weights' cable holds one and was never emptied: nobody waited for whoever reads it
        CHECK(weights.size() == 1); if (!weights.empty()) { nodus_tensor_destroy(weights.front()); weights.clear(); } visit(out, b, &o); q["training"] = {0.}; visit(out, b, &o);
        if (!weights.empty()) { std::vector<double> sent(z[0]); nodus_tensor_read(weights.front(), 0, sent.data(), std::int64_t(z[0] * 8)); CHECK(sent == q["w"]); } else CHECK(!"the newest weights go out");
        worker.shutdown(); for (auto* l : {&orders, &results, &weights, &film, &told}) for (auto t : *l) nodus_tensor_destroy(t);
    }
    {   // a worker that has another program
        Object o = board(2.); o.access.host = &o; Queue orders, results; CreatureTrainerWire<true> in; CreatureTrainerWire<false> out; LawWorkerTool worker; auto other = law; other.programs[0].id = 1; settle(in, s, "creature_trainer.settings"); settle(out, s, "creature_trainer.settings"); settle(worker, other, "creature_worker.settings");
        Ports a, b, c; a.in[0] = &results; b.out = {{0, {&orders, 8}}}; c.in[0] = &orders; c.out[1] = {&results, 8}; for (int i = 0; i < 400; ++i) { visit(in, a, &o); visit(out, b, &o); visit(worker, c, nullptr); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
        CHECK(o.fields["trainer_refused"][0] >= 8. && o.fields["trainer_dealt"][0] <= 10. && o.fields["trainer_steps"][0] == 0.); std::printf("  a worker without the program was asked %.0f times\n", o.fields["trainer_dealt"][0]); worker.shutdown(); for (auto* l : {&orders, &results}) for (auto t : *l) nodus_tensor_destroy(t);
    }
    CHECK(live() == before); std::printf(failures ? "%d failed\n" : "all held\n", failures); return failures != 0;
}

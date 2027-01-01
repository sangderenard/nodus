// creature_trainer_test <folder of creature_try.dll and its record's numbers> <Adam's product folder> [steps] [trained weights]: the trainer's two wire rows, the law
// worker's own row and the compiled Adam chip, joined by this test as a level's cables and table would join them. No canvas is made.
//   1 tries go out on order, as many as the board has hands, every goal in its turn and every animal before any comes again
//   2 each answer moves the weights by one step of the chip, which is the step Adam's formula gives
//   3 the weights, the film and what it was worth go out; what is fuller than its cable holds nobody up
//   4 settings come back as they were saved; a worker without the program is asked eight times and then left alone; no tensor is left
//   5 given the window's file, the board goes on from it: its weights, Adam's averages and count; a file of another size is refused
#include "nodus_work_records.h"
#include "../module_library/source/tools/law_worker.cpp"
#include "house/creature_trainer.h"
#include "house/creature_trainer_start.h"

#include <chrono>
#include <cstdio>
#include <deque>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>

namespace {
using namespace studio::machines;
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %d %s\n", __LINE__, #c); ++failures; } } while (0)
using Queue = std::deque<std::uint64_t>;
struct Ports {
    std::map<int, std::pair<Queue*, std::size_t>> out; std::map<int, Queue*> in; ToolRowPortAccess access;
    Ports() {
        access.host = this;
        access.publish = [](void* h, int32_t p, const void* b, size_t n) -> int32_t { auto& o = static_cast<Ports*>(h)->out; const auto i = o.find(p); if (i == o.end() || n != 8 || i->second.first->size() >= i->second.second) return 0; std::uint64_t t; std::memcpy(&t, b, 8); i->second.first->push_back(t); return 1; };
        access.consume = [](void* h, int32_t p, void* b, size_t n, size_t* got) -> int32_t { auto& o = static_cast<Ports*>(h)->in; const auto i = o.find(p); if (i == o.end() || i->second->empty() || n < 8) return 0; std::memcpy(b, &i->second->front(), 8); i->second->pop_front(); if (got) *got = 8; return 1; };
        access.can_publish = [](void* h, int32_t p, int32_t n) -> int32_t { auto& o = static_cast<Ports*>(h)->out; const auto i = o.find(p); return i != o.end() && i->second.first->size() + std::size_t(n) <= i->second.second; };
    }
};
struct Object {
    std::map<std::string, std::vector<double>> fields; ToolTableObject access;
    Object() { access.host = this; access.field = [](void* h, const char* n, uint64_t* c, const char** s) -> void* { auto& f = static_cast<Object*>(h)->fields; const auto i = f.find(n); if (i == f.end()) return nullptr; *c = i->second.size(); *s = "float64"; return i->second.data(); }; }
};
int live() { int n = 0; for (std::uint64_t id = 1; id <= (1u << 16); ++id) { NodusTensorDesc d{}; if (nodus_tensor_describe(id, &d) == NODUS_OK) ++n; } return n; }
template<class Settings> void settle(ITool& row, const Settings& s, const std::string& file) { { FileOutputArchive out(file.c_str()); CHECK(s.serialize(out)); } FileInputArchive in(file.c_str()); CHECK(row.deserialize(in)); }
void visit(ITool& row, Ports& p, Object* o) { ToolStackContext c; c.row_ports = &p.access; c.object = o ? &o->access : nullptr; c.dt = 1. / 60; row.execute_stack(c); CHECK(c.succeeded); }

// Adam's product, from its receipt's own description: every buffer by its column's name.
struct Chip {
    void (*run)(void**, int32_t*) = nullptr; std::vector<std::string> order; std::map<std::string, std::string> column; std::map<std::string, std::size_t> size; std::map<std::string, std::vector<double>> own;
    explicit Chip(const std::string& folder) {
        const auto unquoted = [](std::istringstream& s) { std::string w; s >> std::quoted(w); return w; };
        std::string abi, dll, entry, line; { std::ifstream f(folder + "/nodus-row-tool-product.receipt"); while (std::getline(f, line)) { std::istringstream s(line); std::string k; s >> k; if (k == "ABI") abi = unquoted(s); if (k == "BINARY") dll = unquoted(s); } }
        std::ifstream f(folder + "/" + abi); while (std::getline(f, line)) { std::istringstream s(line); std::string k; s >> k; if (k == "ENTRY") entry = unquoted(s); if (k == "BUFFER") order.push_back(unquoted(s)); if (k == "COLUMN") { const auto v = unquoted(s); column[v] = unquoted(s); } if (k == "VALUE") { unquoted(s); std::string role; const auto v = unquoted(s); unquoted(s); int rank; s >> rank; std::size_t n = 1, d; while (rank-- && s >> d) n *= d; size[v] = n; } }
        auto* lib = platform_library_open((folder + "/" + dll).c_str()); if (lib) run = reinterpret_cast<void (*)(void**, int32_t*)>(platform_library_symbol(lib, entry.c_str()));
    }
    void call(Object& o) { std::vector<void*> b; for (auto& v : order) if (column.count(v)) b.push_back(o.fields.at(column[v]).data()); else { auto& m = own[v]; m.resize(size[v]); b.push_back(m.data()); } run(b.data(), nullptr); }
};
}  // namespace

int main(int n, char** arg) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (n < 3) { std::printf("creature_trainer_test <folder> <adam product> [steps] [trained weights]\n"); return 2; }
    const std::string folder = arg[1]; const double want = n > 3 ? std::atof(arg[3]) : 6.; const int before = live();
    std::uint64_t z[4]{}; auto* lib = platform_library_open((folder + "/creature_try.dll").c_str()); auto sizes = lib ? reinterpret_cast<int (*)(std::uint64_t*)>(platform_library_symbol(lib, "creature_try_sizes")) : nullptr; if (!sizes || !sizes(z)) { std::printf("no try to run\n"); return 2; }
    CreatureTrainerSettings s; s.program = 0xC7EA; s.weights = z[0]; s.state = z[1]; s.frames = 240; s.wide = z[2]; s.animals = z[3]; s.most_ticks = 6; CHECK(s.valid());
    nodus::work::LawWorkerSettings law; law.threads = 2; law.pending = 8; nodus::work::LawProgram p; const auto f = [](std::initializer_list<std::uint64_t> d) { return nodus::work::LawBuffer{NODUS_DTYPE_F64, d}; };
    p.id = s.program; p.library = folder + "/creature_try.dll"; p.entry = "creature_try"; p.concurrent = true; p.inputs = {f({z[0]}), f({6}), f({z[1]})}; p.outputs = {f({z[0]}), f({32}), f({z[1]}), f({240, z[2]})}; law.programs = {p};
    Chip adam(arg[2]); CHECK(adam.run != nullptr); if (!adam.run) return 1;

    const auto board = [&](double hands) { Object o; auto& q = o.fields; for (auto* k : {"w", "g", "m", "v", "w_after", "m_after", "v_after"}) q[k].assign(z[0], 0.); for (auto* k : {"rate", "most", "one", "two", "size", "trainer_step", "trainer_news", "trainer_answers", "trainer_refused", "trainer_steps", "trainer_dealt", "hands", "only", "training", "seed"}) q[k] = {0.};
        q["trainer_told"].assign(32, 0.); q["trainer_was"].assign(3, 0.); q["trainer_film"].assign(240 * z[2], 0.); q["trainer_bed_count"].assign(z[3], 0.); q["trainer_beds"].assign(z[3] * 24 * z[1], 0.); q["rate"] = {3e-4}; q["most"] = {1.}; q["hands"] = {hands}; q["training"] = {1.}; q["seed"] = {5.}; std::mt19937_64 dice(3); std::normal_distribution<double> bell(0., .02); for (double& x : q["w"]) x = bell(dice); return o; };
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

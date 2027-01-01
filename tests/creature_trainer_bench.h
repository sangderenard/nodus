#pragma once
// What the creature trainer's tests join its rows with: cables, a table's fields, the compiled Adam chip and a board. The tests include the rows' sources.
#include "nodus_work_records.h"
#include "../module_library/source/tools/law_worker.cpp"
#include "house/creature_trainer.h"
#include "house/creature_trainer_start.h"
#include "house/creature_breeder.h"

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
// A trainer's board with every field at its start: `z` are the sizes creature_try_sizes gives.
inline Object board_of(const std::uint64_t* z, double hands) { Object o; auto& q = o.fields; for (auto* k : {"w", "g", "m", "v", "w_after", "m_after", "v_after"}) q[k].assign(z[0], 0.); for (auto* k : {"rate", "most", "one", "two", "size", "trainer_step", "trainer_news", "trainer_answers", "trainer_refused", "trainer_steps", "trainer_dealt", "hands", "only", "training", "seed"}) q[k] = {0.};
        q["trainer_told"].assign(32, 0.); q["trainer_was"].assign(3, 0.); q["trainer_film"].assign(240 * z[2], 0.); q["trainer_bed_count"].assign(z[3], 0.); q["trainer_beds"].assign(z[3] * 24 * z[1], 0.); q["rate"] = {3e-4}; q["most"] = {1.}; q["hands"] = {hands}; q["training"] = {1.}; q["seed"] = {5.}; std::mt19937_64 dice(3); std::normal_distribution<double> bell(0., .02); for (double& x : q["w"]) x = bell(dice); return o; }
// A breeder's board at its start.
inline Object herd_of(const CreatureBreederSettings& s, double hands) {
    const std::uint64_t z[4] = {s.tries.weights, s.tries.state, s.tries.wide, s.tries.animals};
    Object o = board_of(z, hands); auto& f = o.fields; const auto places = std::size_t(s.heats * s.heat);
    f["trainer_film"].assign(s.tries.frames * s.tries.wide, 0.); f["trainer_beds"].assign(s.tries.animals * s.tries.beds * s.tries.state, 0.);
    f["herd_weights"].assign(s.herd * s.tries.weights, 0.); f["herd_score"].assign(s.herd, 0.); f["herd_founded"] = {0.}; f["change"] = {.3}; f["heat_number"].assign(s.heats, 0.);
    for (auto* k : {"heat_at", "heat_who", "heat_lacked"}) f[k].assign(places, 0.);
    f["heat_beds"].assign(s.heats * s.tries.state, 0.); f["heat_lesson"].assign(s.heats * 4, 0.); return o;
}
}  // namespace


// creature_screen_test <folder of creature_try.dll and creature_bodies.bin> <trained weights> <folder for the pictures> [ticks]: the creature
// trainer's two display rows on real tries, joined as a level's cables would join them. No canvas is made, and nothing is shown on a screen.
//   1 six tries of six animals come out as one picture of the size that was asked for, each in its box, with what there is to read over it
//   2 the ground has no end: the same tries a hundred metres on, either way, draw the same picture
//   3 a try that flew apart leaves its box alone; a film of another shape is thrown away; no tensor is left
#define NODUS_PLUGIN_FACTORY_NAME create_boxes
#define NODUS_PLUGIN_DESTROY_NAME destroy_boxes
#define NODUS_PLUGIN_SOURCE_NAME source_boxes
#include "../module_library/source/tools/creature_boxes.cpp"
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME create_overlay
#define NODUS_PLUGIN_DESTROY_NAME destroy_overlay
#define NODUS_PLUGIN_SOURCE_NAME source_overlay
#include "../module_library/source/tools/creature_overlay.cpp"
#include "house/creature_trainer_start.h"
#include "platform_library.h"

#include <atomic>
#include <mutex>
#include <thread>

namespace {
using namespace studio::machines;
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %d %s\n", __LINE__, #c); ++failures; } } while (0)
using Queue = std::deque<std::uint64_t>;
struct Ports {
    std::map<int, Queue*> in, out; ToolRowPortAccess access;
    Ports() {
        access.host = this;
        access.publish = [](void* h, int32_t p, const void* b, size_t) -> int32_t { auto& o = static_cast<Ports*>(h)->out; if (!o.count(p) || !o[p]->empty()) return 0; std::uint64_t v; std::memcpy(&v, b, 8); o[p]->push_back(v); return 1; };
        access.consume = [](void* h, int32_t p, void* b, size_t, size_t* got) -> int32_t { auto& i = static_cast<Ports*>(h)->in; if (!i.count(p) || i[p]->empty()) return 0; std::memcpy(b, &i[p]->front(), 8); i[p]->pop_front(); if (got) *got = 8; return 1; };
        access.can_publish = [](void* h, int32_t p, int32_t) -> int32_t { auto& o = static_cast<Ports*>(h)->out; return o.count(p) && o[p]->empty(); };
    }
};
int live() { int n = 0; for (std::uint64_t id = 1; id <= (1u << 16); ++id) { NodusTensorDesc d{}; if (nodus_tensor_describe(id, &d) == NODUS_OK) ++n; } return n; }
struct Try { std::vector<double> film, line; };
struct Seen { std::vector<std::uint8_t> picture; double milliseconds{}; int pictures{}; };

// `seconds` of the screen with these tries on it: the last picture.
Seen show(const CreatureScreenSettings& s, const std::vector<Try>& tries, double seconds, const std::string& scratch, const std::vector<double>& turned_to = {}, int boxes_too = 0) {
    std::unique_ptr<ITool> boxes(create_boxes()), overlay(create_overlay());
    { FileOutputArchive out(scratch.c_str()); CHECK(s.serialize(out)); }
    for (auto* row : {boxes.get(), overlay.get()}) { FileInputArchive in(scratch.c_str()); CHECK(row->deserialize(in)); }
    Queue to_boxes, to_overlay, picture, panes, screen;                       // the news of each, house/creature_news.h
    Ports a, b;
    a.in = {{0, &to_boxes}}; a.out = {{1, &picture}, {2, &panes}}; b.in = {{0, &picture}, {1, &panes}, {2, &to_overlay}}; b.out = {{3, &screen}};
    const auto say = [&](Queue& q, CreatureNews::Kind kind, std::span<const double> numbers, std::span<const double> film = {}) { q.push_back(CreatureNews::tensor(CreatureNews::pack(kind, numbers, film))); };
    const auto films = [&] { for (const auto& t : tries) say(to_boxes, CreatureNews::tried, t.line, std::span(t.film).first(std::min(t.film.size(), std::size_t(t.line[18]) * s.wide))); };
    films();
    if (turned_to.empty()) for (const auto& t : tries) say(to_overlay, CreatureNews::tried, t.line);
    Seen seen;
    std::size_t next = 0;
    const auto turn = [&] { std::vector<double> v(49); v[0] = turned_to[next++]; v[1] = v[2] = v[14] = 1.; say(to_overlay, CreatureNews::turned, v); if (boxes_too) say(to_boxes, CreatureNews::turned, v); };
    if (!turned_to.empty()) turn();                                           // the tries belong to the first of them
    auto began = std::chrono::steady_clock::now();
    for (int k = 0; k < int(seconds * 60); ++k) {
        if (k == 1 && !turned_to.empty()) for (const auto& t : tries) say(to_overlay, CreatureNews::tried, t.line);
        if (k >= 3 && next < turned_to.size()) turn();
        if (k == 8 && boxes_too == 2) films();      // the next card's first tries
        for (auto [row, ports] : {std::pair{boxes.get(), &a}, std::pair{overlay.get(), &b}}) { ToolStackContext c; c.row_ports = &ports->access; c.dt = 1. / 60; row->execute_stack(c); CHECK(c.succeeded); }
        for (; !screen.empty(); screen.pop_front()) {
            NodusTensorDesc d{};
            CHECK(nodus_tensor_describe(screen.front(), &d) == NODUS_OK && d.dtype == NODUS_DTYPE_U8 && std::uint64_t(d.total_bytes) == std::uint64_t(s.width) * s.height * 4);
            seen.picture.resize(std::size_t(d.total_bytes));
            nodus_tensor_read(screen.front(), 0, seen.picture.data(), std::int64_t(seen.picture.size()));
            nodus_tensor_destroy(screen.front());
            if (!seen.pictures++) began = std::chrono::steady_clock::now();      // the first one carries the making of everything
        }
    }
    seen.milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count() / std::max(1, seen.pictures - 1);
    for (auto* q : {&to_boxes, &to_overlay, &picture, &panes}) { CHECK(q->empty()); for (auto t : *q) nodus_tensor_destroy(t); }
    for (auto* row : {boxes.get(), overlay.get()}) row->shutdown();
    return seen;
}
void write_bmp(const std::string& file, const Seen& p, std::uint32_t w, std::uint32_t h) {
    std::ofstream f(file, std::ios::binary);
    const std::uint32_t head[13] = {54 + w * h * 4, 0, 54, 40, w, std::uint32_t(-std::int32_t(h)), 1 | 32 << 16, 0, w * h * 4, 2835, 2835, 0, 0};
    f.write("BM", 2); f.write(reinterpret_cast<const char*>(head), sizeof(head));
    auto bgr = p.picture;
    for (std::size_t i = 0; i < bgr.size(); i += 4) std::swap(bgr[i], bgr[i + 2]);
    f.write(reinterpret_cast<const char*>(bgr.data()), std::streamsize(bgr.size()));
}
double apart(const Seen& a, const Seen& b) { if (a.picture.size() != b.picture.size() || a.picture.empty()) return 1.; std::size_t n = 0; for (std::size_t i = 0; i < a.picture.size(); i += 4) n += std::abs(a.picture[i] - b.picture[i]) + std::abs(a.picture[i + 1] - b.picture[i + 1]) + std::abs(a.picture[i + 2] - b.picture[i + 2]) > 24; return 4. * double(n) / double(a.picture.size()); }
}  // namespace

int main(int n, char** arg) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (n < 4) { std::printf("creature_screen_test <folder> <trained weights> <folder for the pictures> [ticks]\n"); return 2; }
    const std::string folder = arg[1], to = arg[3]; const double ticks = n > 4 ? std::atof(arg[4]) : 60.;
    const int before = live();
    auto* lib = platform_library_open((folder + "/creature_try.dll").c_str());
    auto sizes = lib ? reinterpret_cast<int (*)(std::uint64_t*)>(platform_library_symbol(lib, "creature_try_sizes")) : nullptr;
    auto law = lib ? reinterpret_cast<void (*)(void**, int32_t*)>(platform_library_symbol(lib, "creature_try")) : nullptr;
    std::uint64_t z[4]{};
    if (!sizes || !law || !sizes(z)) { std::printf("creature_try.dll does not open\n"); return 1; }
    const auto start = CreatureTrainerStart::read(arg[2], z[0]);
    CreatureScreenSettings s; s.bodies = folder + "/creature_bodies.bin"; s.frames = 240; s.wide = z[2]; CHECK(s.valid());
    const auto names = CreatureBodies::read(s.bodies, false); CHECK(names.bodies.size() == z[3] && names.goals.size() == 5);
    struct Asked { const char* who; int goal; }; const Asked asked[] = {{"Dog", 3}, {"Hen", 4}, {"Person", 4}, {"Horse", 3}, {"Frog", 0}, {"Theropod", 2}};
    std::vector<Try> tries(6); std::atomic<std::size_t> next{0}; std::vector<std::thread> hands;
    for (int k = 0; k < 3; ++k) hands.emplace_back([&] { for (std::size_t i; (i = next++) < tries.size();) {
        std::size_t who = 0; while (who < names.bodies.size() && names.bodies[who].name != asked[i].who) ++who;
        if (who == names.bodies.size()) who = i;
        std::vector<double> w = start.w, ask{double(who), double(asked[i].goal), 100. + double(i), 0., ticks, 30.}, bed(z[1]), gradient(z[0]), told(32), last(z[1]); tries[i].film.assign(240 * z[2], 0.);
        void* at[] = {w.data(), ask.data(), bed.data(), gradient.data(), told.data(), last.data(), tries[i].film.data()}; law(at, nullptr);
        tries[i].line = {double(who), double(asked[i].goal), double(i), start.steps}; tries[i].line.insert(tries[i].line.end(), told.begin(), told.end()); } });
    for (auto& h : hands) h.join();
    for (const auto& t : tries) std::printf("  %-10s %-15s loss %7.4f, %3.0f frames over %.2f s\n", names.bodies[std::size_t(t.line[0])].name.c_str(), names.goals[std::size_t(t.line[1])].c_str(), t.line[6], t.line[18], t.line[16]);
    const std::string scratch = to + "/creature_screen.settings";
    const auto here = show(s, tries, .5, scratch); CHECK(here.pictures >= 10);
    {   // with a carousel: a card's curves are its own, and are there again when it is turned back to
        auto ring = s; ring.cards.assign(48, ""); ring.cards[0] = "herd network"; ring.cards[1] = "herd network, from nothing"; ring.cards[13] = "linear layers"; CHECK(ring.valid());
        const auto card = show(ring, tries, .5, scratch, {1.}), other = show(ring, tries, .5, scratch, {1., 14.}), again = show(ring, tries, .5, scratch, {1., 14., 1.});
        CHECK(apart(card, again) == 0.); CHECK(apart(card, other) > .002); CHECK(apart(card, here) > .0002); CHECK(other.pictures > 2); write_bmp(to + "/screen.bmp", card, s.width, s.height); write_bmp(to + "/screen_other.bmp", other, s.width, s.height);
    }
    {   // the boxes are told as well: the last card's animals are gone at once, and the next one's are shown when they come
        auto ring = s; ring.cards.assign(48, ""); ring.cards[0] = "herd network"; ring.cards[13] = "one linear layer";
        const auto kept = show(ring, tries, .5, scratch, {1., 14.}), gone = show(ring, tries, .5, scratch, {1., 14.}, 1), same = show(ring, tries, .5, scratch, {1., 1.}, 1), come = show(ring, tries, .5, scratch, {1., 14.}, 2);
        CHECK(apart(kept, gone) > .01); CHECK(apart(come, gone) > .01); CHECK(apart(same, gone) > .01); std::printf("  turned away, %.1f%% of the picture was the last card's animals; %.1f%% is the next one's\n", 100 * apart(kept, gone), 100 * apart(come, gone));
    }
    std::printf("  %d pictures, %.1f ms each, both rows\n", here.pictures, here.milliseconds);
    for (const double far_off : {100., -100.}) {       // a hundred metres is a whole number of every ground's lines
        auto moved = tries;
        for (auto& t : moved) for (std::size_t f = 0; f < s.frames; ++f) { double* row = &t.film[f * s.wide]; row[creature_film::along] += far_off; for (std::size_t part : {creature_film::rig, creature_film::example}) for (std::size_t b = 0; b < 40; ++b) if (part == creature_film::rig || row[creature_film::shown] > .5) row[part + 12 * b + 11] += far_off; }
        const double share = apart(here, show(s, moved, .5, scratch)); CHECK(share < .002); std::printf("  %.0f m on, %.4f%% of the picture differs\n", far_off, 100 * share);
    }
    { auto broken = tries; broken[0].line[4 + 1] = 0.; broken[0].line[4 + 14] = 0.; broken[1].film.pop_back(); const auto p = show(s, broken, .2, scratch); CHECK(p.pictures > 2); }
    CHECK(live() == before); std::printf(failures ? "%d failed\n" : "all held\n", failures); return failures != 0;
}

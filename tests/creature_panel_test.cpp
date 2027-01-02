// creature_panel_test <folder of creature_bodies.bin> <folder for the picture>: the creature day care's front panel and what keeps a board's numbers. No
// canvas is made, and nothing is shown on a screen.
//   1 every knob does what it says, by mouse and by key; the switch is only pressed, and what the panel shows is the volts that came back
//   2 the picture shows where the knobs stand, the pointer, and that the power is off
//   3 a board's fields are written when the count moves on and not before, and come back bit for bit, once; a file that is not whole is refused
#define NODUS_PLUGIN_FACTORY_NAME create_overlay
#define NODUS_PLUGIN_DESTROY_NAME destroy_overlay
#define NODUS_PLUGIN_SOURCE_NAME source_overlay
#include "../module_library/source/tools/creature_overlay.cpp"
#include "house/board_fields.h"

#include <deque>
#include <map>
#include <memory>

namespace {
using namespace studio::machines;
using C = CreatureControls;
int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %d %s\n", __LINE__, #c); ++failures; } } while (0)
struct Ports {
    std::map<int, std::deque<std::string>> in, out; ToolRowPortAccess access;
    Ports() {
        access.host = this;
        access.publish = [](void* h, int32_t p, const void* b, size_t n) -> int32_t { static_cast<Ports*>(h)->out[p].emplace_back(static_cast<const char*>(b), n); return 1; };
        access.consume = [](void* h, int32_t p, void* b, size_t n, size_t* got) -> int32_t { auto& q = static_cast<Ports*>(h)->in[p]; if (q.empty() || q.front().size() > n) return 0; std::memcpy(b, q.front().data(), q.front().size()); if (got) *got = q.front().size(); q.pop_front(); return 1; };
        access.can_publish = [](void*, int32_t, int32_t) -> int32_t { return 1; };
    }
    template<class T> void put(int pin, const T& v) { in[pin].emplace_back(reinterpret_cast<const char*>(&v), sizeof(v)); }
    std::uint64_t last(int pin) { std::uint64_t t{}; for (auto& s : out[pin]) { if (t) nodus_tensor_destroy(t); std::memcpy(&t, s.data(), 8); } out[pin].clear(); return t; }
};
struct Object {
    std::map<std::string, std::vector<double>> f; ToolTableObject access;
    Object() { access.host = this; access.field = [](void* h, const char* n, uint64_t* c, const char** s) -> void* { auto& f = static_cast<Object*>(h)->f; const auto i = f.find(n); if (i == f.end()) return nullptr; *c = i->second.size(); *s = "float64"; return i->second.data(); }; }
};
int live() { int n = 0; for (std::uint64_t id = 1; id <= (1u << 16); ++id) { NodusTensorDesc d{}; if (nodus_tensor_describe(id, &d) == NODUS_OK) ++n; } return n; }
std::uint64_t tensor(const std::vector<double>& v, std::vector<std::uint64_t> shape = {}) { if (shape.empty()) shape = {v.size()}; const auto t = nodus_tensor_create(NODUS_DTYPE_F64, int(shape.size()), shape.data()); nodus_tensor_write(t, 0, v.data(), std::int64_t(v.size() * 8)); return t; }
template<class S> bool settle(ITool& row, const S& s, const std::string& file) { { FileOutputArchive out(file.c_str()); CHECK(s.serialize(out)); } FileInputArchive in(file.c_str()); return row.deserialize(in); }
bool visit(ITool& row, Ports& p, Object* o) { ToolStackContext c; c.row_ports = &p.access; c.object = o ? &o->access : nullptr; c.dt = 1. / 60; row.execute_stack(c); return c.succeeded; }
}  // namespace

int main(int n, char** arg) {
    std::setvbuf(stdout, nullptr, _IONBF, 0); if (n < 3) { std::printf("creature_panel_test <folder of creature_bodies.bin> <folder for the picture>\n"); return 2; }
    const int before = live(); const std::string out = arg[2], scratch = out + "/panel.settings";
    CreatureScreenSettings s; s.bodies = std::string(arg[1]) + "/creature_bodies.bin"; s.height = 948; s.foot = 48; s.frames = 240; s.wide = creature_film::gates + 4; s.cards.resize(48); s.cards[0] = "herd network"; s.cards[1] = "one linear layer"; s.cards[6] = "evolved graph"; s.breeds = {7};
    CreaturePanel panel; CHECK(settle(panel, s, scratch));
    Object o; for (auto* k : {"panel_training", "panel_hands", "panel_rate", "panel_only", "panel_seat", "panel_changes"}) o.f[k] = {0.}; o.f["panel_training"] = {1.}; o.f["panel_hands"] = {6.}; o.f["panel_rate"] = {3e-4}; o.f["panel_seat"] = {1.};
    Ports p; double px = .5 * s.width, py = .5 * s.height; bool caught = true;
    const auto shown = [&] { const auto t = p.last(3); return t ? creature_numbers(t, creature_knob::numbers) : std::vector<double>{}; };
    const auto send = [&](double dx, double dy, std::uint64_t press, int key, bool held = true) { NodusShellInputV2 i{}; i.devices.mouse_dx = dx; i.devices.mouse_dy = dy; i.devices.mouse_captured = held; i.mouse_presses[0] = press; if (key) i.devices.keys[key >> 6] |= std::uint64_t(1) << (key & 63); p.put(0, i); CHECK(visit(panel, p, &o)); };
    const auto click = [&](int place) { const auto b = C::box(s, place); if (!caught) { px = .5 * s.width; py = .5 * s.height; caught = true; } const double x = b.x + .5 * b.w, y = b.y + .5 * b.h; CHECK(C::at(s, x, y) == place); send(x - px, y - py, 1, 0); px = x; py = y; };
    p.put(1, 120.); CHECK(visit(panel, p, &o)); auto v = shown(); CHECK(v.size() == creature_knob::numbers && v[creature_knob::power] == 1. && v[creature_knob::hands] == 6. && v[creature_knob::seat] == 1.);
    click(C::more); CHECK(o.f["panel_hands"][0] == 7.); click(C::fewer); click(C::fewer); CHECK(o.f["panel_hands"][0] == 5.); for (int k = 0; k < 20; ++k) click(C::more); CHECK(o.f["panel_hands"][0] == 12.); for (int k = 0; k < 20; ++k) click(C::fewer); CHECK(o.f["panel_hands"][0] == 1.);
    click(C::faster); CHECK(o.f["panel_rate"][0] == 1e-3); click(C::slower); click(C::slower); CHECK(o.f["panel_rate"][0] == 1e-4);
    click(C::card_on); CHECK(o.f["panel_seat"][0] == 2.); click(C::card_on); CHECK(o.f["panel_seat"][0] == 7.); click(C::card_on); CHECK(o.f["panel_seat"][0] == 1.); click(C::card_back); CHECK(o.f["panel_seat"][0] == 7.);
    click(C::goal + 2); CHECK(o.f["panel_only"][0] == 3.); click(C::goal + 2); CHECK(o.f["panel_only"][0] == 0.); click(C::goal + 4); CHECK(o.f["panel_only"][0] == 5.); click(C::all_goals); CHECK(o.f["panel_only"][0] == 0.);
    click(C::training); CHECK(o.f["panel_training"][0] == 0.); send(0, 0, 0, 15); CHECK(o.f["panel_training"][0] == 1.); send(0, 0, 0, 15); CHECK(o.f["panel_training"][0] == 1.);   // L, and L still down
    send(0, 0, 0, 0); send(0, 0, 0, 79); CHECK(o.f["panel_seat"][0] == 1.); send(0, 0, 0, 82); CHECK(o.f["panel_hands"][0] == 2.);
    { const double at = o.f["panel_changes"][0]; send(0, 0, 1, 0, false); send(500, 500, 0, 0, false); caught = false; CHECK(o.f["panel_changes"][0] == at); }                                          // the window has no hold of the mouse
    v = shown(); CHECK(v[creature_knob::hands] == 2. && v[creature_knob::power] == 1.); CHECK(p.out[2].empty());
    click(C::power); CHECK(p.out[2].size() == 1); CHECK(visit(panel, p, &o)); v = shown(); CHECK(v.empty());                                                                             // pressed; the switch has not answered
    p.put(1, 0.); CHECK(visit(panel, p, &o)); v = shown(); CHECK(v.size() == creature_knob::numbers && v[creature_knob::power] == 0.);

    std::unique_ptr<ITool> overlay(create_overlay()); CHECK(settle(*overlay, s, scratch)); Ports q;
    const auto picture = [&](double power, double seat, const char* file) {
        std::vector<double> turned(49); turned[0] = seat; turned[1] = turned[2] = turned[7] = 1.; q.put(2, CreatureNews::tensor(CreatureNews::pack(CreatureNews::turned, turned)));
        q.put(2, CreatureNews::tensor(CreatureNews::pack(CreatureNews::knobs, std::vector<double>{1., 6., 3e-4, 2., seat, power, 12.}))); const auto b = C::box(s, C::faster);
        { NodusShellInputV2 i{}; q.put(4, i); i.devices.mouse_captured = 1.; i.devices.mouse_dx = b.x + 12. - .5 * s.width; i.devices.mouse_dy = b.y + 12. - .5 * s.height; q.put(4, i); }
        const std::uint64_t shape[3] = {s.boxes_height(), s.boxes_width(), 4}; const auto boxes = nodus_tensor_create(NODUS_DTYPE_U8, 3, shape); std::vector<std::uint8_t> grey(shape[0] * shape[1] * 4, 30); nodus_tensor_write(boxes, 0, grey.data(), std::int64_t(grey.size()));
        q.put(0, boxes); std::vector<double> panes(s.panes() * s.pane()); for (std::size_t k = 0; k < s.panes(); ++k) panes[k * s.pane()] = -1.; q.put(1, tensor(panes, {s.panes(), s.pane()}));
        CHECK(visit(*overlay, q, nullptr)); const auto t = q.last(3); std::vector<std::uint8_t> rgba(std::size_t(s.width) * s.height * 4); CHECK(t && nodus_tensor_read(t, 0, rgba.data(), std::int64_t(rgba.size())) == std::int64_t(rgba.size())); if (t) nodus_tensor_destroy(t);
        std::ofstream f(out + "/" + file, std::ios::binary); f << "P6\n" << s.width << " " << s.height << "\n255\n"; for (std::size_t i = 0; i < rgba.size(); i += 4) f.write(reinterpret_cast<const char*>(&rgba[i]), 3); return rgba;
    };
    CHECK(picture(1., 1., "panel_on.ppm") != picture(0., 7., "panel_off.ppm"));
    CHECK(q.out[5].size() == 4);                                                                                                                                                         // and the mouse is sent on
    {   // the pointer moves with the mouse alone, though no cable has room and nothing else comes
        q.access.can_publish = [](void*, int32_t, int32_t) -> int32_t { return 0; };
        NodusShellInputV2 i{}; i.devices.mouse_captured = 1.; i.devices.mouse_dx = -200.; q.put(4, i); CHECK(visit(*overlay, q, nullptr)); CHECK(q.out[3].empty());
        q.put(4, i); CHECK(visit(*overlay, q, nullptr)); CHECK(q.out[3].empty() && q.in[4].empty());
        q.access.can_publish = [](void*, int32_t, int32_t) -> int32_t { return 1; };
        CHECK(visit(*overlay, q, nullptr)); CHECK(q.out[3].size() == 1); const auto t = q.last(3); const auto b = C::box(s, C::faster); std::uint8_t dot[4]{}, was[4]{};
        nodus_tensor_read(t, (std::int64_t(b.y + 12.) * s.width + std::int64_t(b.x + 12.) - 400) * 4, dot, 4); CHECK(dot[0] == 235 && dot[1] == 242); nodus_tensor_read(t, (std::int64_t(b.y + 24.) * s.width + std::int64_t(b.x + 13.)) * 4, was, 4); CHECK(was[0] != 235); nodus_tensor_destroy(t);
    }
    {   // the news: in order, nothing piles up with no window, and one that opens hears all of it
        auto few = s; few.frames = 4; CreatureNewsRow news; CHECK(settle(news, few, scratch)); Ports r;
        const auto one = [&](double turn) { std::vector<double> line(few.told), film(few.frames * few.wide, turn); line[creature_told::turn] = turn; line[creature_told::first + 14] = 3.; r.put(1, tensor(line)); r.put(0, tensor(film)); };
        const auto heard = [&] { std::vector<CreatureNews> all; CHECK(visit(news, r, nullptr)); r.in[5] = std::move(r.out[5]); r.out[5].clear(); for (CreatureNews n; CreatureNews::next(r.access, 5, n);) all.push_back(n); return all; };
        std::vector<double> ring(49); ring[0] = 1.; r.put(2, tensor(ring)); r.put(3, tensor(std::vector<double>(creature_knob::numbers, 1.))); for (int k = 0; k < 20; ++k) one(k); CHECK(heard().empty());
        r.put(4, std::int32_t(1)); auto h = heard(); CHECK(h.size() == 23 && h[0].kind == CreatureNews::begin && h[1].kind == CreatureNews::turned && h[22].kind == CreatureNews::knobs);
        int films = 0; for (int k = 0; k < 20 && h.size() == 23; ++k) { CHECK(h[k + 2].kind == CreatureNews::tried && h[k + 2].numbers[creature_told::turn] == k); films += h[k + 2].film.size() == 3 * few.wide && h[k + 2].film[5] == float(k); } CHECK(films == 12);
        one(20); h = heard(); CHECK(h.size() == 1 && h[0].numbers[creature_told::turn] == 20.); r.put(4, std::int32_t(0)); one(21); CHECK(heard().empty()); r.put(4, std::int32_t(1)); CHECK(heard().size() == 25); news.shutdown();
    }

    BoardFieldsSettings keep; keep.file = out + "/kept.fields"; keep.fields = {"w", "steps"}; keep.when = "steps"; keep.every = 2.; std::filesystem::remove(keep.path());
    BoardFieldsFileRow<false> save; CHECK(settle(save, keep, scratch)); Object a, b; a.f["w"] = {1. / 3., -0., 1e-300}; a.f["steps"] = {4.}; Ports none;
    CHECK(visit(save, none, &a)); a.f["steps"] = {5.}; CHECK(visit(save, none, &a)); CHECK(!std::filesystem::exists(keep.path())); a.f["steps"] = {6.}; CHECK(visit(save, none, &a)); CHECK(std::filesystem::exists(keep.path()));
    BoardFieldsFileRow<true> load; CHECK(settle(load, keep, scratch)); b.f["w"].assign(3, 0.); b.f["steps"] = {0.}; CHECK(visit(load, none, &b)); CHECK(!std::memcmp(b.f["w"].data(), a.f["w"].data(), 24) && b.f["steps"] == a.f["steps"]); b.f["w"][0] = 9.; CHECK(visit(load, none, &b)); CHECK(b.f["w"][0] == 9.);
    { BoardFieldsFileRow<true> other; CHECK(settle(other, keep, scratch)); Object c; c.f["w"].assign(4, 7.); c.f["steps"] = {1.}; CHECK(!visit(other, none, &c)); CHECK(c.f["steps"][0] == 1.); }
    std::filesystem::resize_file(keep.path(), std::filesystem::file_size(keep.path()) - 1); { BoardFieldsFileRow<true> cut; CHECK(!settle(cut, keep, scratch)); }
    FieldsInSettings in; in.numbers = 3; in.puts = {{2, "rate"}, {0, "hands"}}; FieldsIn row; CHECK(settle(row, in, scratch)); Object d; d.f["rate"] = {0.}; d.f["hands"] = {0.}; Ports r; r.put(0, tensor({1., 2., 3.})); r.put(0, tensor({4., 5., 6.})); r.put(0, tensor({1.})); CHECK(visit(row, r, &d)); CHECK(d.f["rate"][0] == 6. && d.f["hands"][0] == 4.);
    overlay->shutdown(); CHECK(live() == before); std::printf(failures ? "%d failed\n" : "all held\n", failures); return failures != 0;
}

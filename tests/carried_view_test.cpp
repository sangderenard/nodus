// The head's page of what the player carries: I opens it over the camera's picture, a click asks for the thing under the
// pointer, and while it is open the house hears nothing of the shell.
#include "house/carried_view.cpp"
#include "house_row_test_ports.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdio>
#include <fstream>
#include <memory>

using namespace studio;
using namespace studio::machines;
using house_test::Ports;

namespace {
constexpr int w = 1280, h = 720;
using View = CarriedView;
struct Saved final : OutputArchive, InputArchive {
    std::vector<std::uint8_t> bytes; std::size_t at{};
    bool write(const void* p, std::size_t n) override { const auto* b = static_cast<const std::uint8_t*>(p); bytes.insert(bytes.end(), b, b + n); return true; }
    bool read(void* p, std::size_t n) override { if (n > bytes.size() - at) return false; std::memcpy(p, bytes.data() + at, n); at += n; return true; }
};
NodusShellInputV2 keys(std::initializer_list<int> held) {
    NodusShellInputV2 i{};
    i.devices.mouse_captured = 1;
    for (const int k : held) i.devices.keys[k >> 6] |= std::uint64_t(1) << (k & 63);
    return i;
}
std::uint64_t record(const std::vector<std::int64_t>& v) {
    const std::uint64_t n = v.size();
    const auto t = nodus_tensor_create(NODUS_DTYPE_I64, 1, &n);
    nodus_tensor_write(t, 0, v.data(), n * 8);
    return t;
}
std::vector<std::uint8_t> shown(Ports& p) {
    std::uint64_t t = 0;
    while (!p.outputs[View::out_picture].empty()) { if (t) nodus_tensor_destroy(t); t = p.take<std::uint64_t>(View::out_picture); }
    assert(t && pixel_frame_valid(t));
    std::vector<std::uint8_t> v(std::size_t(w * h * 4));
    assert(nodus_tensor_read(t, 0, v.data(), v.size()) == std::int64_t(v.size()));
    nodus_tensor_destroy(t);
    return v;
}
}  // namespace

int main(int argc, char** argv) {
    HotbarSettings s;
    s.actor = 2; s.width = 4; s.height = 3;
    s.names = {"Shovel", "Hammer", "Bolt", "Nut"};
    s.picture = {0, 1, 0, -1};
    s.rgba.assign(4 * 3 * 4 * 2, 255);
    for (std::size_t i = 0; i < 4 * 3; ++i) { s.rgba[i * 4 + 1] = s.rgba[i * 4 + 2] = 0; s.rgba[(12 + i) * 4] = 0; }   // red; cyan
    Saved saved;
    assert(s.serialize(saved));
    std::unique_ptr<ITool> view(make_carried_view());
    assert(view->deserialize(saved));

    // Three actors, three slots each: 1 has the hammer; 2 the shovel in slot 1, the second of three bolts in slot 2, chosen.
    const std::vector<std::int64_t> told{3, 3, 5, 1, 2, 1, 2, 0, 0, 1, 6, 0, 0, 0, 0, 1, 2, 2, 2, 1, 1, 2, 5, 3, 2, 6, 3, 2, 7, 3};
    const auto kinds = carried_kinds(told, 2);
    assert((kinds == std::vector<CarriedKind>{{1, 1, 1, 1, false}, {3, 6, 2, 3, true}}));
    assert(carried_kinds(told, 3).empty() && carried_kinds(told, 4).empty() && carried_kinds({told.begin(), told.end() - 1}, 2).empty());

    Ports p;
    for (const int pin : {View::out_input, View::out_info, View::out_wheel, View::out_picture, View::out_pointer, View::out_order}) p.available[pin] = true;
    NodusShellDisplayInfo info{};
    info.width = w; info.height = h;
    p.send(View::in_info, info);
    p.send(View::in_link, std::int32_t(1));
    p.send(View::in_belongings, record(told));
    p.send(View::in_input, keys({26}));
    p.send(View::in_wheel, 1.);
    p.run(*view);
    assert(p.take<NodusShellDisplayInfo>(View::out_info).width == w);
    auto order = p.take<InventoryOrder>(View::out_order);
    assert(order.action == inventory_tell && order.actor == 1);         // asked once a link
    assert(p.take<NodusShellInputV2>(View::out_input).devices.keys[0] == std::uint64_t(1) << 26);
    assert(p.take<double>(View::out_wheel) == 1. && p.outputs[View::out_picture].empty() && p.outputs[View::out_order].empty());

    p.send(View::in_input, keys({26, 12}));                             // I
    p.run(*view);
    const auto let_go = p.take<NodusShellInputV2>(View::out_input);     // W is let go for the house
    assert(!let_go.devices.keys[0] && p.outputs[View::out_input].empty());
    auto picture = shown(p);
    const auto count = [&](int r, int g, int b) { int n = 0; for (std::size_t i = 0; i < picture.size(); i += 4) n += picture[i] == r && picture[i + 1] == g && picture[i + 2] == b; return n; };
    assert(count(255, 0, 0) > 2 * 100 * 100 && count(0, 255, 255) == 0);  // two red tiles; not the other player's hammer
    if (argc > 1) std::ofstream(argv[1], std::ios::binary).write(reinterpret_cast<const char*>(picture.data()), std::streamsize(picture.size()));

    // The camera's picture goes no further, and the pointer finds the bolt: a click asks for the one in the belt.
    const std::uint64_t shape[]{h, w, 4};
    p.send(View::in_picture, nodus_tensor_create(NODUS_DTYPE_U8, 3, shape));
    auto move = keys({});
    move.devices.mouse_dx = -(w / 2) + (w - 6 * 176) / 2 + 176 + 60; move.devices.mouse_dy = -(h / 2) + 34 + 60;
    p.send(View::in_input, move);
    auto click = keys({26});
    click.mouse_presses[0] = 1;
    p.send(View::in_input, click);
    p.run(*view);
    order = p.take<InventoryOrder>(View::out_order);
    assert(order.action == inventory_hold && order.actor == 1 && order.target == 5);
    assert(p.outputs[View::out_input].empty() && p.outputs[View::out_order].empty());
    picture = shown(p);

    // What is told while it is open is drawn; nothing changed is no new picture.
    p.run(*view);
    assert(p.outputs[View::out_picture].empty());
    p.send(View::in_belongings, record({1, 1, 0, 1, 0}));
    p.run(*view);
    picture = shown(p);
    assert(count(255, 0, 0) == 0);

    p.send(View::in_input, keys({12}));
    p.send(View::in_input, keys({}));
    p.send(View::in_picture, nodus_tensor_create(NODUS_DTYPE_U8, 3, shape));
    p.run(*view);
    assert(p.outputs[View::out_picture].size() == 1 && !p.outputs[View::out_input].empty());   // closed: everything passes again
    nodus_tensor_destroy(p.take<std::uint64_t>(View::out_picture));
    std::puts("carried_view: ok");
}

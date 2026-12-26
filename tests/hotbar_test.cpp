// The number keys choose a slot, the first tool taken is in the hand, and the hotbar draws the watched actor's slots over a
// picture: once when they change, and nothing before it is told them.
#include "house/hotbar.cpp"
#include "house/game_io_rows.h"
#include "house/machine_signals.h"
#include "nodus_shell_contract.h"
#include "house_row_test_ports.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <chrono>
#include <memory>

using namespace studio;
using namespace studio::machines;
using house_test::Ports;

namespace {
constexpr int w = 1280, h = 720;

struct Saved final : OutputArchive, InputArchive {
    std::vector<std::uint8_t> bytes; std::size_t at{};
    bool write(const void* p, std::size_t n) override { const auto* b = static_cast<const std::uint8_t*>(p); bytes.insert(bytes.end(), b, b + n); return true; }
    bool read(void* p, std::size_t n) override { if (n > bytes.size() - at) return false; std::memcpy(p, bytes.data() + at, n); at += n; return true; }
};
NodusShellInputV2 sample(int key, bool captured = true) {
    NodusShellInputV2 i{};
    i.devices.mouse_captured = captured;
    if (key) i.devices.keys[key >> 6] |= std::uint64_t(1) << (key & 63);
    return i;
}
// The slots ordered by what the shell sampled in one tick.
std::vector<std::int64_t> pressed(std::initializer_list<NodusShellInputV2> samples, std::uint64_t player) {
    std::unique_ptr<ITool> antenna(make_sdl_input()), chip(make_game_controller());
    Saved settings;
    assert(GameControllerSettings{player}.serialize(settings) && chip->deserialize(settings));
    Ports shell, game;
    shell.available[1] = shell.available[6] = game.available[3] = game.available[8] = true;
    shell.send(5, sample(0, samples.begin()->devices.mouse_captured != 0));   // the hand is on the mouse before the key
    std::vector<std::int64_t> slots;
    const auto pass = [&] {
        shell.run(*antenna);
        while (!shell.outputs[1].empty()) game.send(0, shell.take<signals::KeySet>(1));
        while (!shell.outputs[6].empty()) game.send(7, shell.take<signals::MouseSample>(6));
        game.run(*chip);
        while (!game.outputs[8].empty()) {
            const auto o = game.take<InventoryOrder>(8);
            assert(o.actor == std::int64_t(player) && o.action == 2);
            slots.push_back(o.target);
        }
    };
    pass();
    for (const auto& s : samples) shell.send(5, s);
    pass(); pass(); pass();
    return slots;
}

void number_keys() {
    using Slots = std::vector<std::int64_t>;
    assert((pressed({sample(signals::key_1)}, 0) == Slots{0}));
    assert((pressed({sample(signals::key_0)}, 3) == Slots{9}));
    assert((pressed({sample(signals::key_1 + 4), sample(0)}, 0) == Slots{4}));          // a tap shorter than a tick
    assert((pressed({sample(signals::key_1), sample(signals::key_1)}, 0) == Slots{0})); // held is one press
    assert(pressed({sample(signals::key_1, false)}, 0).empty());                         // the pointer is not in the game
    assert(pressed({sample(signals::key_w)}, 0).empty());
    Saved old;                                                                            // a chip laid before it had settings
    assert(house::open_settings(*std::make_unique<house::Writer>(house::Writer{old}), house::magic("HGCT"), 1));
    GameControllerSettings read{7};
    assert(read.deserialize(old) && read.player == 0);
}

std::unique_ptr<ITool> two_tools(std::size_t actors) {
    InventoryConfig c;
    c.width = 10; c.actors = actors; c.pickup_actor = 1;
    c.revisions.assign(3, {});
    c.output_items = {false, false, false}; c.workpieces = c.fixed_bins = c.output_items; c.portable = {true, true, true};
    c.initial.assign(std::size_t(InventoryField::count), std::vector<std::int64_t>(3, 0));
    c.initial[std::size_t(InventoryField::selected)].assign(actors, 1);
    c.initial[std::size_t(InventoryField::slots)].assign(actors * c.width, 0);
    c.initial[std::size_t(InventoryField::workbench)].assign(1, 0);
    Saved s;
    assert(inventory_format::save(c, s));
    std::unique_ptr<ITool> row(make_inventory());
    assert(row->deserialize(s));
    return row;
}

HotbarSlots slots() {
    const auto row = two_tools(3);
    Ports p;
    for (const int pin : {1, 15, 18, 19}) p.available[pin] = true;
    const auto hand = [&](std::uint64_t actor, std::int64_t item) {
        const auto h = p.take<ActorHand>(15);
        return h.actor == actor && h.item == item && h.here == (actor == 1);
    };
    p.run(*row);
    assert(p.outputs[18].empty());                                      // nobody watches
    assert(hand(0, 0) && hand(1, 0) && hand(2, 0));                     // every hand once, from the start
    p.send(17, std::int64_t(2));
    p.run(*row);
    assert((p.take<HotbarSlots>(18) == HotbarSlots{2, 1, {}}));
    p.send(0, InventoryOrder{1, 1, 1, 2});                              // take the third item: it is in the hand
    p.run(*row);
    assert(hand(1, 3));
    assert((p.take<HotbarSlots>(18) == HotbarSlots{2, 1, {3}}));
    p.send(0, InventoryOrder{2, 1, 1, 0});
    p.send(0, InventoryOrder{3, 1, 2, 1});                              // and key 2 changes to the second one taken
    p.send(0, InventoryOrder{4, 0, 1, 1});                              // another actor's hand is not this one's
    p.run(*row);
    assert(hand(0, 2) && hand(1, 1) && p.outputs[15].empty());
    const auto now = p.take<HotbarSlots>(18);
    assert((now == HotbarSlots{2, 2, {3, 1}}));
    p.run(*row);
    assert(p.outputs[18].empty());                                      // nothing changed
    p.send(17, std::int64_t(0));
    p.send(0, InventoryOrder{5, 1, 2, 0});
    p.run(*row);
    assert(p.outputs[18].empty());                                      // the watcher went
    assert(hand(1, 3));
    // Actor 0 leaves: what they carried is where it was kept, another may take it, and nobody else's is touched.
    p.send(0, InventoryOrder{6, 0, inventory_choose, 4});
    p.run(*row);
    assert(hand(0, 0));                                                 // a slot with nothing in it
    p.send(0, InventoryOrder{7, 0, inventory_put_back, 0});
    p.send(0, InventoryOrder{8, 2, 1, 1});
    p.run(*row);
    assert(hand(2, 2) && p.outputs[15].empty());
    p.send(17, std::int64_t(1));
    p.run(*row);
    assert((p.take<HotbarSlots>(18) == HotbarSlots{1, 1, {}}));         // and they come back as they first came
    // What everybody carries, in one record: told when it changes, and again to who asks.
    const auto belongings = [&] {
        std::vector<std::int64_t> v;
        while (!p.outputs[19].empty()) {
            const auto t = p.take<std::uint64_t>(19);
            NodusTensorDesc d{};
            assert(nodus_tensor_describe(t, &d) == NODUS_OK && d.dtype == NODUS_DTYPE_I64 && d.rank == 1);
            v.resize(d.shape[0]);
            assert(nodus_tensor_read(t, 0, v.data(), v.size() * 8) == std::int64_t(v.size() * 8));
            nodus_tensor_destroy(t);
        }
        return v;
    };
    const auto told = belongings();
    assert(told.size() == 3 + 3 * 11 + 3 * 3 && told[0] == 3 && told[1] == 10 && told[2] == 3);
    assert(told[3] == 1 && told[4] == 1 && told[5] == 1);               // the chosen slots
    assert(told[6 + 10] == 3 && told[6 + 11] == 1 && told[6 + 20] == 2);
    assert((std::vector(told.end() - 9, told.end()) == std::vector<std::int64_t>{2, 1, 1, 3, 2, 2, 2, 3, 3}));
    p.run(*row);
    assert(p.outputs[19].empty());
    p.send(0, InventoryOrder{0, 0, inventory_tell, 0});
    p.run(*row);
    assert(belongings() == told && p.outputs[18].empty());              // and nobody's watching is changed by it
    p.send(0, InventoryOrder{9, 1, inventory_hold, 0});                 // an item asked for by its number is in the hand
    p.run(*row);
    assert(hand(1, 1) && belongings()[4] == 2);
    p.send(0, InventoryOrder{10, 1, inventory_hold, 1});                // but not another's
    p.run(*row);
    assert(p.outputs[15].empty() && belongings().empty());
    return now;
}

std::uint64_t grey() {
    const std::uint64_t shape[]{h, w, 4};
    const auto t = nodus_tensor_create(NODUS_DTYPE_U8, 3, shape);
    const std::vector<std::uint8_t> v(std::size_t(w * h * 4), 77);
    assert(nodus_tensor_write(t, 0, v.data(), v.size()) == std::int64_t(v.size()));
    return t;
}
std::vector<std::uint8_t> through(ITool& row, Ports& p) {
    const auto t = grey();
    p.send(0, t);
    p.run(row);
    assert(p.take<std::uint64_t>(3) == t);                              // the same picture goes on
    std::vector<std::uint8_t> v(std::size_t(w * h * 4));
    assert(nodus_tensor_read(t, 0, v.data(), v.size()) == std::int64_t(v.size()));
    nodus_tensor_destroy(t);
    return v;
}

void drawn(HotbarSlots s) {
    HotbarSettings settings;
    settings.actor = 2; settings.width = settings.height = 2;
    settings.names = {"Screwdriver", "Shovel", "Room editor"};
    settings.picture = {0, -1, 1};
    for (int i = 0; i < 8; ++i) for (const std::uint8_t v : {i < 4 ? 250 : 0, 0, i < 4 ? 0 : 250, 255}) settings.rgba.push_back(v);
    Saved saved;
    assert(settings.serialize(saved));
    std::unique_ptr<ITool> row(make_hotbar());
    assert(row->deserialize(saved));
    Ports p;
    p.available[3] = p.available[4] = true;
    const std::vector<std::uint8_t> plain(std::size_t(w * h * 4), 77);
    assert(through(*row, p) == plain && p.outputs[4].empty());          // no link, no slots: the picture as it came
    p.send(2, std::int32_t(1));
    p.run(*row);
    assert(p.take<std::int64_t>(4) == 2);
    auto other = s;
    other.actor = 1;
    p.send(1, other);
    assert(through(*row, p) == plain);                                  // another actor's
    p.send(1, s);
    const auto first = through(*row, p);
    int red = 0, blue = 0, gold = 0, low = h;
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
        const auto* q = &first[std::size_t(y * w + x) * 4];
        red += q[0] == 250 && !q[2]; blue += q[2] == 250 && !q[0]; gold += q[0] == 230 && q[1] == 186;
        if (q[0] != 77 && y < low) low = y;
    }
    assert(red > 1000 && blue > 1000 && gold > 100 && low > h * 4 / 5);  // both pictures, the chosen slot, the bottom only
    assert(through(*row, p) == first);
    s.selected = 1;
    p.send(1, s);
    assert(through(*row, p) != first);
    std::uint64_t t = grey();
    const auto began = std::chrono::steady_clock::now();
    for (int i = 0; i < 1000; ++i) { p.send(0, t); p.run(*row); t = p.take<std::uint64_t>(3); }
    std::printf("a passing picture: %.4f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count() / 1000);
    nodus_tensor_destroy(t);
    p.send(2, std::int32_t(0));                                         // the house went
    assert(through(*row, p) == plain);
}
}  // namespace

int main() {
    number_keys();
    drawn(slots());
    std::puts("hotbar: ok");
}

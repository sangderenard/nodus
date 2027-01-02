// The photo desk's row: words in, the studio's stands and the camera sent to their places, the picture ordered and shown.
#include "house/photo_desk.cpp"
#include "house/studio_lights.cpp"
#include "house/photo_sync.cpp"
#include "house/camera_spool.cpp"
#include "house/photo_settings.cpp"
#include "house/photo_album.cpp"
#include "house/game_io_rows.cpp"
#include "house_row_test_ports.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <filesystem>
#include <fstream>
#include <memory>

using namespace studio::machines;
using house_test::Ports;

namespace {
PhotoDeskSettings studio() {
    PhotoDeskSettings s;
    const auto subject = [](std::string name, std::string side, double yaw, std::array<double, 3> middle, std::array<double, 2> half,
                            std::array<double, 3> low, std::array<double, 3> high, std::uint32_t first) {
        return PhotoSubject{name, name.substr(name.rfind('/') + 1), side, yaw, middle, half, low, high, {{first, 10}, {first + 20, 2}}};
    };
    s.subjects = {subject("lab/rack_a/amp", "front", 0., {28., 1., 12.}, {.24, .045}, {27.76, .95, 11.4}, {28.24, 1.05, 12.}, 100),
                  subject("lab/rack_a/amp", "rear", 180., {28., 1., 11.4}, {.24, .045}, {27.76, .95, 11.4}, {28.24, 1.05, 12.}, 100),
                  subject("garage/hoist", "front", 90., {40., 5., 0.}, {6., 5.}, {38., 0., -6.}, {40., 10., 6.}, 500),
                  subject("lab/rack_a", "front", 0., {28., 1.42, 12.}, {.29, 1.42}, {27.71, 0., 11.2}, {28.29, 2.84, 12.}, 90)};
    s.units = {{"stage", 1, {5.55, 3., .9}, 0.},
               {"camera", 2, {5.55, 3., 4.4}, 180.}, {"camera_head", 3, {5.55, 4.4, 4.27}, 180.},
               {"key_left", 4, {3.8, 3., 3.7}, 155.}, {"key_left_head", 5, {3.9, 5.1, 3.5}, 155.},
               {"key_right", 6, {7.3, 3., 3.7}, -155.}, {"key_right_head", 7, {7.2, 5.1, 3.5}, -155.},
               {"fill", 8, {3.5, 3., 3.}, 137.}};
    s.cords = {{"key_left", {9, 10}, {2.6, 3., .4}, {3.7, 3., 3.9}, {3., 3., 2.2}}};
    s.room = {3., 6.14, 2.43, 9.39, -3.56, 6.83, 5.55, .77, .9, .9, .9, 8.6, 5.};
    s.lens = {24., 200., 36., 24., .6};
    s.head = 0;
    s.eye = {5.55, 4.397, 4.273};
    return s;
}
PhotoCommand words(const char* text) {
    PhotoCommand c{};
    std::strncpy(c.text.data(), text, c.text.size() - 1);
    return c;
}
std::vector<double> doubles(Ports& p, int pin) {
    const auto tensor = p.take<std::uint64_t>(pin);
    NodusTensorDesc d{};
    assert(nodus_tensor_describe(tensor, &d) == NODUS_OK && d.dtype == NODUS_DTYPE_F64 && d.rank == 1);
    std::vector<double> values(std::size_t(d.shape[0]));
    assert(nodus_tensor_read(tensor, 0, values.data(), values.size() * 8) == std::int64_t(values.size() * 8));
    nodus_tensor_destroy(tensor);
    return values;
}
std::map<int, Pose> stands(Ports& p) {
    std::map<int, Pose> out;
    while (!p.outputs[1].empty()) {
        const auto e = p.take<WalkEdit>(1);
        assert(e.kind == WalkEdit::pose);
        out[e.index] = e.values;
    }
    return out;
}
void clear_screen(Ports& p) { while (!p.outputs[5].empty()) nodus_tensor_destroy(p.take<std::uint64_t>(5)); }
std::uint64_t picture(int width, int height) {
    const std::uint64_t shape[]{std::uint64_t(height), std::uint64_t(width), 3};
    const auto t = nodus_tensor_create(NODUS_DTYPE_U8, 3, shape);
    std::vector<std::uint8_t> rgb(std::size_t(width * height * 3));
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) rgb[std::size_t((y * width + x) * 3)] = std::uint8_t(255 * x / width), rgb[std::size_t((y * width + x) * 3 + 1)] = std::uint8_t(255 * y / height);
    nodus_tensor_write(t, 0, rgb.data(), rgb.size());
    return t;
}
bool near(double a, double b, double within = 1e-9) { return std::abs(a - b) <= within; }

void album(const PhotoPrint& print) {
    const std::filesystem::path folder = "photo-album-test";
    std::filesystem::remove_all(folder);
    auto row = std::unique_ptr<ITool>(make_photo_album());
    MemoryOutputArchive saved;
    assert(PhotoAlbumSettings{folder.string()}.serialize(saved));
    MemoryInputArchive in(saved.bytes);
    assert(row->deserialize(in));
    Ports p;
    p.send(0, print);
    p.run(*row);
    std::ifstream file(folder / "lab.rack_a.amp.front.png", std::ios::binary);
    const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(file)), {});
    const auto image = studio::png::read(bytes);
    assert(image && image->width == 2150 && image->height == 403 && bytes.size() < 2150u * 403u);
    assert(image->rgb[(200 * 2150 + 1075) * 3] == 255 * 1075 / 2150 && image->rgb[(402 * 2150 + 7) * 3 + 1] == 255 * 402 / 403);
    assert(image->text[0] == std::pair(std::string("name"), std::string("lab/rack_a/amp")));
    assert(std::distance(std::filesystem::directory_iterator(folder), {}) == 1);
}
// What the PNG writer packs, its reader gives back: noise, flat colour, a page of repeats, the smallest picture.
void pictures() {
    unsigned state = 7;
    for (const auto& [w, h, kind] : {std::array{1, 1, 0}, std::array{97, 61, 0}, std::array{300, 200, 1}, std::array{513, 90, 2}}) {
        studio::png::Image image{w, h, std::vector<std::uint8_t>(std::size_t(w * h * 3)), {{"side", "front"}}};
        for (std::size_t i = 0; i < image.rgb.size(); ++i) {
            state = state * 1103515245u + 12345u;
            image.rgb[i] = kind == 0 ? std::uint8_t(state >> 16) : kind == 1 ? 90 : std::uint8_t(i / 3 % 64 * 3);
        }
        auto bytes = studio::png::write(image);
        const auto back = studio::png::read(bytes);
        assert(back && back->width == w && back->rgb == image.rgb && back->text == image.text);
        assert(!studio::png::read(bytes, false)->rgb.size());
        bytes[bytes.size() / 2] ^= 1;
        assert(!studio::png::read(bytes));
    }
}

void one_picture() {
    auto row = std::unique_ptr<ITool>(make_photo_desk());
    MemoryOutputArchive saved;
    assert(studio().serialize(saved));
    MemoryInputArchive in(saved.bytes);
    assert(row->deserialize(in));
    MemoryOutputArchive again;
    assert(row->serialize(again) && again.bytes == saved.bytes);

    Ports p;
    for (int pin : {1, 2, 5}) p.available[pin] = true;
    p.run(*row);
    assert(p.outputs[5].size() == 1 && p.outputs[1].empty() && p.outputs[2].empty());   // nothing is moved until it is asked
    clear_screen(p);

    TerminalDelivery click{};
    click.event.session=1;
    std::strcpy(click.action.data(),"shoot");
    p.send(row->row_port_count()-1, click);
    p.run(*row);
    const auto sent = stands(p);
    assert(!sent.contains(8));                 // the fill light is not part of this
    assert(sent.contains(2) && sent.contains(3) && sent.contains(5) && sent.contains(7));
    assert(!sent.contains(1));                 // the table stays for a machine that stands on it
    for (const int legs : {2, 4, 6}) assert(sent.at(legs)[13] == 0. && sent.at(legs)[0] == sent.at(legs + 1)[0]);
    // Its cord has gone with the lamp it hangs from, and is still in the strip.
    const auto cord = studio().cords[0];
    assert(near(studio_set::moved(sent.at(9), cord.anchor)[0], cord.anchor[0]) && near(studio_set::moved(sent.at(9), cord.anchor)[2], cord.anchor[2]));
    for (std::size_t i = 0; i < 3; ++i) {
        const double hangs = studio_set::moved(sent.at(5), cord.foot)[i];
        assert(near(studio_set::moved(sent.at(10), cord.foot)[i], i == 1 ? std::max(hangs, cord.foot[1]) : hangs));
        assert(near(studio_set::moved(sent.at(9), cord.elbow)[i], studio_set::moved(sent.at(10), cord.elbow)[i]));
    }
    const auto head = doubles(p, 2);
    assert(head.size() == 7 && head[5] == -1. && head[6] == 0.);
    const auto eye = studio_set::moved(sent.at(3), studio().eye);
    for (std::size_t i = 0; i < 3; ++i) assert(near(eye[i], head[i]));   // the camera that is seen stands where the picture is taken

    // The order waits for its cable, and is then the picture of this machine.
    assert(p.outputs[3].empty());
    p.available[3] = true;
    p.run(*row);
    const auto order = decode_photo_order(doubles(p, 3));
    assert(order && order->ticket == 1 && order->stands.size() == 10 && order->parts == studio().subjects[0].parts);
    assert(order->width == 4301 && near(double(order->width) / order->height, .48 / .09, .01));
    const auto middle = studio_set::moved(order->subject, studio().subjects[0].middle);
    assert(near(middle[0], 5.55) && near(middle[0], order->eye[0]) && near(middle[1], order->eye[1]));
    assert(middle[2] < order->eye[2] && near(middle[1], 3.9 + .05));     // its foot is on the table
    const double tall = 2. * (order->eye[2] - middle[2]) * std::tan(.5 * order->vertical_fov * studio_set::degrees);
    assert(near(tall, .09 * 1.12, 1e-6));      // the face and its margin fill the frame

    // Another order's picture is not this one's.
    clear_screen(p);
    p.send(4, PhotoTaken{7, 0});
    p.run(*row);
    assert(p.outputs[5].empty());
    p.send(4, PhotoTaken{1, picture(2150, 403)});
    p.run(*row);
    assert(p.outputs[5].size() == 1);
    const auto screen = p.take<std::uint64_t>(5);
    std::vector<std::uint8_t> rgba(960 * 600 * 4);
    assert(nodus_tensor_read(screen, 0, rgba.data(), rgba.size()) == std::int64_t(rgba.size()));
    nodus_tensor_destroy(screen);
    const auto at = [&](int x, int y) { return &rgba[std::size_t((y * 960 + x) * 4)]; };
    assert(at(900, 354)[0] > 200 && at(440, 354)[0] < 40);
    std::ofstream("photo-desk-screen.rgba", std::ios::binary).write(reinterpret_cast<const char*>(rgba.data()), std::streamsize(rgba.size()));

    // The print waits for its cable, says where each of its pixels is on the machine, and the album keeps it as a file.
    p.available[6] = true;
    p.run(*row);
    const auto print = p.take<PhotoPrint>(6);
    assert(std::string(print.name.data()) == "lab/rack_a/amp" && std::string(print.side.data()) == "front");
    assert(near(print.scale * 806., .09 * 1.12, 1e-6) && print.middle == studio().subjects[0].middle && print.distance > .5);
    album(print);

    // Down chooses the next machine once even when held. The wheel goes
    // back to this amp's rear face, and a click selects an individual row.
    TerminalDelivery key{};
    key.event.session=1;
    key.event.input.devices.keys[1]=1ull<<(81-64);
    p.send(row->row_port_count()-1,key);
    p.send(row->row_port_count()-1,key);
    key.event.input={};
    key.event.wheel=1;
    p.send(row->row_port_count()-1,key);
    p.send(0, words("place"));
    p.run(*row);
    const auto wheel_back=decode_photo_order(doubles(p,3));
    assert(wheel_back && near(wheel_back->subject[0],-1.));
    nodus_tensor_destroy(p.take<std::uint64_t>(2));
    stands(p);
    p.send(0,words("side"));
    p.run(*row);
    key.event.wheel=0;
    key.event.x=.1;
    key.event.y=195./600.;
    key.event.input.mouse_presses[0]=1;
    p.send(row->row_port_count()-1,key);
    p.send(0, words("place"));
    p.run(*row);
    const auto back = decode_photo_order(doubles(p, 3));
    assert(back && back->width == 0 && back->height == 0 && near(back->subject[0], -1.));
    nodus_tensor_destroy(p.take<std::uint64_t>(2));
    stands(p);

    // The rack stands on the floor: the table goes aside, and everything comes back to where it was built.
    p.send(0, words("shoot rack_a front rack"));
    p.send(0, words("find nowhere"));
    p.run(*row);
    p.send(0, words("find rack a"));
    p.send(0, words("rack"));
    p.send(0, words("shoot"));
    p.run(*row);
    stands(p);
    while (!p.outputs[2].empty()) nodus_tensor_destroy(p.take<std::uint64_t>(2));
    std::optional<PhotoOrder> rack;
    while (!p.outputs[3].empty()) rack = decode_photo_order(doubles(p, 3));
    assert(rack && rack->height == 8192 && rack->parts == studio().subjects[3].parts);
    assert(near(rack->stands.front().second[12], 8.6 - 5.55) && near(rack->stands.front().second[14], 5. - .77));
    assert(near(studio_set::moved(rack->subject, {28., 0., 12.})[1], 3.));
    p.send(0, words("clear"));
    p.run(*row);
    for (const auto& [pose, matrix] : stands(p)) assert(matrix == kAsBuilt);
    assert(near(doubles(p, 2)[2], 4.273));
    const auto empty = decode_photo_order(doubles(p, 3));
    assert(empty && empty->parts.empty() && !empty->width);
    clear_screen(p);
}

void every_machine() {
    auto row = std::unique_ptr<ITool>(make_photo_desk());
    MemoryOutputArchive saved;
    assert(studio().serialize(saved));
    MemoryInputArchive in(saved.bytes);
    assert(row->deserialize(in));
    Ports p;
    for (int pin : {1, 2, 3, 5, 6}) p.available[pin] = true;
    p.send(0, words("all"));
    int shot = 0;
    for (int turn = 0; turn < 12; ++turn) {
        p.run(*row);
        stands(p);
        clear_screen(p);
        while (!p.outputs[2].empty()) nodus_tensor_destroy(p.take<std::uint64_t>(2));
        while (!p.outputs[6].empty()) nodus_tensor_destroy(p.take<PhotoPrint>(6).image);
        if (p.outputs[3].empty()) continue;
        const auto order = decode_photo_order(doubles(p, 3));
        assert(order && order->width);
        ++shot;
        p.send(4, PhotoTaken{order->ticket, picture(64, 32)});
    }
    assert(shot == 3);                          // the hoist does not fit the studio and is passed over
}
std::map<std::string, double> levels(Ports& p) {
    std::map<std::string, double> out;
    const auto tensor = p.take<std::uint64_t>(2);
    NodusTensorDesc d{};
    assert(nodus_tensor_describe(tensor, &d) == NODUS_OK && d.dtype == NODUS_DTYPE_U8 && d.rank == 1);
    std::string text(std::size_t(d.total_bytes), ' ');
    assert(nodus_tensor_read(tensor, 0, text.data(), text.size()) == std::int64_t(text.size()));
    nodus_tensor_destroy(tensor);
    std::istringstream lines(text);
    std::string group, profile;
    for (double gain{}; lines >> std::quoted(group) >> std::quoted(profile) >> gain;) out[group] = gain;
    return out;
}
void lamps() {
    StudioLightsSettings s;
    s.lamps = {{"studio/key left", "tungsten_3200k", 16., .5}, {"studio/fill", "lambertian_diffuser", 1.2, .25}};
    const auto fresh = [](const StudioLightsSettings& settings) {
        auto row = std::unique_ptr<ITool>(make_studio_lights());
        MemoryOutputArchive saved;
        assert(settings.serialize(saved));
        MemoryInputArchive in(saved.bytes);
        assert(row->deserialize(in));
        return row;
    };
    auto row = fresh(s);
    Ports p;
    p.available[2] = true;
    p.run(*row);
    assert(levels(p) == (std::map<std::string, double>{{"studio/key left", 8.}, {"studio/fill", .3}}));
    p.run(*row);
    assert(p.outputs[2].empty());                       // nothing new, nothing sent
    p.send(0, StudioLampOrder{0, 0});                   // a press: full, and the next one off
    p.run(*row);
    assert(levels(p)["studio/key left"] == 16.);
    p.send(0, StudioLampOrder{0, 0});
    p.send(0, StudioLampOrder{1, -1});
    p.send(0, StudioLampOrder{7, 1});
    p.run(*row);
    const auto off = levels(p);
    assert(off.at("studio/key left") == 0. && std::abs(off.at("studio/fill") - .15) < 1e-12);
    // The circuit's breaker: no light, whatever the dial says; then as it was.
    const auto circuit = [&](const std::string& text) {
        const std::uint64_t n = text.size();
        const auto t = nodus_tensor_create(NODUS_DTYPE_U8, 1, &n);
        nodus_tensor_write(t, 0, text.data(), text.size());
        p.send(1, t);
        p.run(*row);
    };
    circuit("\"studio/fill\" 0\n\"kitchen\" 0\n");
    assert(levels(p)["studio/fill"] == 0.);
    circuit("\"studio/fill\" 1\n");
    assert(std::abs(levels(p)["studio/fill"] - .15) < 1e-12);
    circuit("\"studio/fill\" 1\n");
    assert(p.outputs[2].empty());
    // The dials are where they were after a save.
    MemoryOutputArchive saved;
    assert(row->serialize(saved));
    MemoryInputArchive in(saved.bytes);
    StudioLightsSettings kept;
    assert(kept.deserialize(in) && kept.lamps[0].level == 0. && kept.lamps[1].level == .125);
}

// A floor cord's runs stay joined, at its outlet, at the elbow and at the foot, wherever the stand goes, and as thick.
void cords() {
    using namespace studio_set;
    const Cord c{{1., 0., 1.}, {4., 0., 2.}, {2.4, 0., 1.8}};
    const auto same = [](const Vec3& a, const Vec3& b) { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]) < 1e-9; };
    const auto apart = [](const Vec3& a, const Vec3& b) { return std::hypot(a[0] - b[0], a[2] - b[2]); };
    for (const Vec3 foot : {c.foot, Vec3{2., 0., 4.}, Vec3{5., 0., -1.5}, Vec3{1.2, 0., 1.}, Vec3{3., .4, 3.}}) {
        const auto [a, b] = cord_poses(c, foot, {-9., -9.}, {9., 9.});
        const auto elbow = moved(a, c.elbow);
        assert(same(moved(a, c.anchor), c.anchor) && same(elbow, moved(b, c.elbow)) && same(moved(b, c.foot), foot));
        assert(std::abs(apart(c.anchor, elbow) / apart(c.anchor, foot) - apart(c.anchor, c.elbow) / apart(c.anchor, c.foot)) < 1e-9);
        const double x = c.elbow[0] - c.anchor[0], z = c.elbow[2] - c.anchor[2], l = std::hypot(x, z);
        const Vec3 edge{c.elbow[0] - .01 * z / l, .01, c.elbow[2] + .01 * x / l};
        assert(std::abs(apart(moved(a, edge), elbow) - .01) < 1e-9 && moved(a, edge)[1] == .01);
    }
    assert(moved(cord_poses(c, {3., -.4, 3.}, {-9., -9.}, {9., 9.})[1], c.foot)[1] == 0.);
    // With no room on the side it was laid on, the elbow is on the other.
    const auto [a, b] = cord_poses(c, c.foot, {-9., -9.}, {9., 1.7});
    assert(moved(a, c.elbow)[2] < 1.7 && same(moved(a, c.elbow), moved(b, c.elbow)) && same(moved(b, c.foot), c.foot));
}
// The photo rack: an order waits for the flash, the heads rest again when the picture is back, the switches cut a lamp.
void sync_rack() {
    PhotoSyncSettings s;
    s.lamps = {{"key", 0}, {"fill", 1}, {"kicker", 2}};
    s.outputs = {1, 0};
    s.settle = 3;
    auto row = std::unique_ptr<ITool>(make_photo_sync());
    MemoryOutputArchive saved;
    assert(s.serialize(saved));
    MemoryInputArchive in(saved.bytes);
    assert(row->deserialize(in));
    Ports p;
    for (const int pin : {1, 3, 5}) p.available[pin] = true;
    const auto levels = [&] {
        assert(!p.outputs[5].empty());
        std::uint64_t tensor{};
        std::memcpy(&tensor, p.outputs[5].back().data(), sizeof(tensor));
        p.outputs[5].clear();
        NodusTensorDesc d{};
        assert(nodus_tensor_describe(tensor, &d) == NODUS_OK);
        std::string text(std::size_t(d.total_bytes), ' ');
        nodus_tensor_read(tensor, 0, text.data(), text.size());
        nodus_tensor_destroy(tensor);
        std::istringstream lines(text);
        std::map<std::string, double> out;
        std::string group;
        for (double level{}; lines >> std::quoted(group) >> level;) out[group] = level;
        return out;
    };
    using Levels = std::map<std::string, double>;
    const Levels rest{{"key", 1.}, {"fill", .5}, {"kicker", .5}}, fired{{"key", 1.}, {"fill", 1.}, {"kicker", .5}};
    p.run(*row);
    assert(levels() == rest);
    p.run(*row);
    assert(p.outputs[5].empty());
    const std::uint64_t one = 1, order = nodus_tensor_create(NODUS_DTYPE_F64, 1, &one);
    p.send(0, order);
    p.run(*row);
    assert(levels() == fired && p.outputs[1].empty());
    p.run(*row);
    p.run(*row);
    assert(p.outputs[1].empty());                       // the light is on its way
    p.run(*row);
    std::uint64_t passed{};
    assert(p.outputs[1].size() == 1);
    std::memcpy(&passed, p.outputs[1].back().data(), sizeof(passed));
    assert(passed == order && p.outputs[5].empty());
    for (int k = 0; k < 9; ++k) p.run(*row);
    assert(p.outputs[5].empty());                       // held until the picture is back
    p.send(2, PhotoTaken{7, 0});
    p.run(*row);
    assert(p.outputs[3].size() == 1 && levels() == rest);
    nodus_tensor_destroy(order);
    p.send(4, PhotoRackPress{PhotoRackPress::lamp, 0});
    p.send(4, PhotoRackPress{PhotoRackPress::output, 1});
    p.run(*row);
    assert((levels() == Levels{{"key", 0.}, {"fill", .5}, {"kicker", .5}}));
    p.send(4, PhotoRackPress{PhotoRackPress::test, 0});
    p.run(*row);
    assert((levels() == Levels{{"key", 0.}, {"fill", 1.}, {"kicker", 1.}}));
    for (int k = 0; k < 5; ++k) p.run(*row);
    assert(levels()["fill"] == .5 && p.outputs[1].size() == 1);
}
template <class S> void set(ITool& row, const S& settings) {
    MemoryOutputArchive saved, again;
    assert(settings.serialize(saved));
    MemoryInputArchive in(saved.bytes);
    assert(row.deserialize(in) && row.serialize(again) && again.bytes == saved.bytes);
}
std::uint64_t order_tensor(std::uint64_t ticket) {
    PhotoOrder order;
    order.ticket = ticket;
    const auto words = encode_photo_order(order);
    const std::uint64_t count = words.size();
    const auto tensor = nodus_tensor_create(NODUS_DTYPE_F64, 1, &count);
    nodus_tensor_write(tensor, 0, words.data(), count * 8);
    return tensor;
}
// A camera's spool: one order at a time to the shutter, round robin, each picture back under its requester's own ticket.
void camera_spool() {
    auto row = std::unique_ptr<ITool>(make_camera_spool());
    set(*row, CameraSpoolSettings{2, 3});
    Ports p;
    for (const int pin : {2, 4, 5, 6}) p.available[pin] = true;
    // Both requesters use ticket 1. The last order is one more than the spool has room for.
    for (const std::uint64_t ticket : {1, 2, 3, 4}) p.send(0, order_tensor(ticket));
    p.send(1, order_tensor(1));
    p.run(*row);
    assert(p.inputs[0].size() == 1 && p.outputs[2].size() == 1);
    assert((p.take<CameraSpoolState>(6) == CameraSpoolState{3, 1, 0, 0}));
    std::vector<std::pair<int, std::uint64_t>> back;
    for (int k = 0; k < 5; ++k) {
        const auto shot = decode_photo_order(doubles(p, 2));
        assert(shot && p.outputs[2].empty());
        p.send(3, PhotoTaken{shot->ticket + 100, picture(2, 2)});       // a picture nobody here ordered
        p.run(*row);
        assert(p.outputs[2].empty() && p.outputs[4].empty() && p.outputs[5].empty());
        p.send(3, PhotoTaken{shot->ticket, k == 4 ? 0 : picture(2, 2)});
        p.run(*row);
        for (const int pin : {4, 5})
            while (!p.outputs[pin].empty()) {
                const auto photo = p.take<PhotoTaken>(pin);
                assert(bool(photo.image) == (k != 4));
                if (photo.image) nodus_tensor_destroy(photo.image);
                back.emplace_back(pin - 4, photo.ticket);
            }
    }
    assert((back == std::vector<std::pair<int, std::uint64_t>>{{0, 1}, {1, 1}, {0, 2}, {0, 3}, {0, 4}}));
    CameraSpoolState last{};
    while (!p.outputs[6].empty()) last = p.take<CameraSpoolState>(6);
    assert((last == CameraSpoolState{0, 0, 4, 1}));
}
// Two cameras on the photo rack: one that is busy does not hold up the other, and the heads rest when both are done.
void sync_two_cameras() {
    PhotoSyncSettings s;
    s.lamps = {{"key", 1}};
    s.outputs = {1};
    s.settle = 0;
    s.cameras = 2;
    auto row = std::unique_ptr<ITool>(make_photo_sync());
    set(*row, s);
    assert(row->row_port_count() == 10);
    Ports p;
    for (const int pin : {3, 5, 7, 9}) p.available[pin] = true;         // the first camera's shutter is busy
    const auto a = order_tensor(1), b = order_tensor(1);
    p.send(0, a);
    p.send(6, b);
    for (int k = 0; k < 4; ++k) p.run(*row);
    assert(p.outputs[1].empty() && p.outputs[7].size() == 1 && p.take<std::uint64_t>(7) == b);
    p.available[1] = true;
    p.run(*row);
    assert(p.take<std::uint64_t>(1) == a);
    p.send(8, PhotoTaken{1, 0});
    p.run(*row);
    assert(p.outputs[9].size() == 1 && p.outputs[3].empty());
    p.send(2, PhotoTaken{1, 0});
    p.run(*row);
    assert(p.outputs[3].size() == 1);
    while (!p.outputs[5].empty()) nodus_tensor_destroy(p.take<std::uint64_t>(5));
    nodus_tensor_destroy(a);
    nodus_tensor_destroy(b);
}
// The desk with three cameras' spools: a wide picture from each placed one, and the player's while they expose.
void every_camera() {
    auto s = studio();
    s.handheld = 7;
    s.cameras = {{"studio", 0, s.eye, {0., 0., -1.}, 0}, {"oblique", 1, {1., 2., 3.}, {1., 0., 0.}, 0}, {"held", 0, {}, {0., 0., -1.}, 1}};
    auto row = std::unique_ptr<ITool>(make_photo_desk());
    set(*row, s);
    assert(row->row_port_count() == 18);
    Ports p;
    for (const int pin : {1, 2, 3, 5, 6, 10, 11, 13, 15}) p.available[pin] = true;
    p.send(0, words("every"));
    p.send(0, words("camera-phong"));
    p.send(0, words("every"));
    p.run(*row);
    assert(p.outputs[3].empty() && p.outputs[11].size() == 2 && p.outputs[13].size() == 2 && p.outputs[15].empty());
    const auto first = decode_photo_order(doubles(p, 13)), second = decode_photo_order(doubles(p, 13));
    assert(first && second && !first->studio_phong && second->studio_phong);
    assert(second->width == 768 && second->job == RenderJob::player_camera);
    assert(first && second && first->ticket != second->ticket && first->eye == s.cameras[1].eye && first->direction == s.cameras[1].direction);
    p.send(7, PlayerPhotoPose{{4., 5., 6.}, {0., 0., -1.}, 60., 2.});
    p.send(0, words("shoot-here"));
    p.run(*row);
    const auto held = decode_photo_order(doubles(p, 15));
    assert(held && held->studio_phong && held->width == 768 && held->height == 384);
    assert(held && (held->eye == std::array<double, 3>{4., 5., 6.}));
    // Both of the oblique camera's pictures are printed, each under a name of its own.
    p.send(14, PhotoTaken{first->ticket, picture(8, 6)});
    p.send(14, PhotoTaken{second->ticket, picture(8, 6)});
    p.run(*row);
    const auto one = p.take<PhotoPrint>(6), two = p.take<PhotoPrint>(6);
    assert(std::string(one.name.data()) == "oblique" && std::string(two.name.data()) == "oblique");
    assert(std::string(one.side.data()) != two.side.data());
    nodus_tensor_destroy(one.image);
    nodus_tensor_destroy(two.image);
    clear_screen(p);
}
// A control unit's card gives null at a start mark, and the route sends the lines to the camera the selector names.
void control_units() {
    std::map<std::string, double> fields{{"resolution", 1.}, {"rays", 40.4}, {"focus", 2.5}, {"camera", 1.}};
    ToolTableObject table{&fields, nullptr, [](void* host, const char* name, std::uint64_t* count, const char** storage) -> void* {
        auto& held = *static_cast<std::map<std::string, double>*>(host);
        const auto at = held.find(name);
        if (at == held.end()) return nullptr;
        *count = 1;
        *storage = "float64";
        return &at->second;
    }};
    auto unit = std::unique_ptr<ITool>(make_photo_settings()), route = std::unique_ptr<ITool>(make_photo_settings_route());
    set(*unit, PhotoSettingsSettings{{{"resolution", "camera.resolution", 0., {0., 1.}, 0, {"512", "1024"}}, {"rays", "rays", 8., {1., 64.}, 1, {}},
                                      {"focus", "camera.focus_distance_m", .1, {.1, 10.}, 0, {}}}});
    set(*route, PhotoSettingsRouteSettings{"camera", 1, 2});
    Ports from, to;
    from.available[0] = to.available[1] = to.available[2] = true;
    const auto lines = [&] {
        from.run(*unit, &table);
        while (!from.outputs[0].empty()) to.send(0, from.take<std::uint64_t>(0));
        to.run(*route, &table);
        std::array<std::string, 2> out;
        for (int k = 0; k < 2; ++k)
            while (!to.outputs[1 + k].empty()) {
                const auto tensor = to.take<std::uint64_t>(1 + k);
                NodusTensorDesc d{};
                assert(nodus_tensor_describe(tensor, &d) == NODUS_OK);
                out[k].assign(std::size_t(d.total_bytes), ' ');
                nodus_tensor_read(tensor, 0, out[k].data(), out[k].size());
                nodus_tensor_destroy(tensor);
            }
        return out;
    };
    using Sent = std::array<std::string, 2>;
    const std::string set_lines = "photo_setting camera.resolution 1024\nphoto_setting rays 40\nphoto_setting camera.focus_distance_m 2.5\n";
    assert((lines() == Sent{"", set_lines}));
    assert((lines() == Sent{}));                        // nothing has moved
    fields["camera"] = 0.;
    assert((lines() == Sent{set_lines, ""}));
    fields["resolution"] = 0.;
    fields["focus"] = .1;
    assert((lines() == Sent{"photo_setting camera.resolution null\nphoto_setting rays 40\nphoto_setting camera.focus_distance_m null\n", ""}));
    fields["rays"] = 500.;                              // turned past its end stops
    fields["focus"] = -3.;
    assert((lines() == Sent{"photo_setting camera.resolution null\nphoto_setting rays 64\nphoto_setting camera.focus_distance_m null\n", ""}));
    assert(fields["rays"] == 64. && fields["focus"] == .1);
}
}  // namespace

static void player_shutter() {
    auto input = std::unique_ptr<ITool>(make_sdl_input());
    auto controller = std::unique_ptr<ITool>(make_game_controller());
    auto desk = std::unique_ptr<ITool>(make_photo_desk());
    PhotoDeskSettings settings;
    settings.handheld = 7;
    MemoryOutputArchive saved;
    assert(settings.serialize(saved));
    MemoryInputArchive in(saved.bytes);
    assert(desk->deserialize(in));
    Ports device, game, photo;
    device.available[1] = game.available[9] = photo.available[3] = photo.available[6] = true;
    photo.available[10] = true;
    NodusShellInput pressed{}, released{};
    pressed.keys[1] = std::uint64_t{1} << (studio::signals::key_f7 - 64);
    device.send(0, pressed);
    device.send(0, released);
    device.run(*input);
    while (!device.outputs[1].empty()) game.send(0, device.take<studio::signals::KeySet>(1));
    game.run(*controller);
    const auto menu = game.take<PhotoCommand>(9);
    assert(game.outputs[9].empty());

    PlayerPhotoPose pose{{1., 2., 3.}, {0., 0., -1.}, 60., 2.};
    const AdmittedFire use{2, {3., 4., 5.}, {0., 0., 1.}};
    photo.send(7, pose);
    photo.send(8, ActorHand{2, 6, 1});
    photo.send(0, menu);
    photo.send(9, use);
    photo.run(*desk);
    assert(!photo.take<PlayerCameraMenu>(10).open && photo.outputs[3].empty());
    photo.send(8, ActorHand{2, 7, 1});
    photo.send(0, menu);
    photo.send(0, words("camera-detail"));
    photo.send(9, use);
    photo.run(*desk);
    const auto shown = photo.take<PlayerCameraMenu>(10);
    assert(shown.open && shown.quality == 2 && photo.outputs[3].empty());

    photo.send(0, menu);
    photo.send(9, use);
    photo.run(*desk);
    const auto order = decode_photo_order(doubles(photo, 3));
    assert(order && order->player_view && order->eye == use.eye && order->direction == use.direction);
    assert(order->player_quality == 2);
    assert(order->vertical_fov == 60. && order->width == 4096 && order->height == 2048);
    assert(photo.outputs[1].empty() && photo.outputs[2].empty() && photo.outputs[6].empty());

    pose.eye[0] += 1.;
    photo.send(7, pose);
    photo.send(9, use);
    photo.run(*desk);
    assert(photo.outputs[3].empty());
    const auto pixels = picture(32, 16);
    photo.send(4, PhotoTaken{order->ticket, pixels});
    photo.run(*desk);
    const auto printed = photo.take<PhotoPrint>(6);
    assert(printed.image == pixels && printed.middle == order->eye);
    nodus_tensor_destroy(pixels);

    // The renderer key goes through the same keyboard and menu contacts as F7.
    pressed = {};
    pressed.keys[0] = std::uint64_t{1} << studio::signals::key_slash;
    device.send(0, pressed);
    device.send(0, released);
    device.run(*input);
    while (!device.outputs[1].empty()) game.send(0, device.take<studio::signals::KeySet>(1));
    game.run(*controller);
    photo.send(0, menu);
    photo.send(0, game.take<PhotoCommand>(9));
    photo.send(0, menu);
    photo.send(9, use);
    photo.run(*desk);
    const auto phong = decode_photo_order(doubles(photo, 3));
    assert(phong && phong->studio_phong && phong->width == 1024 && phong->height == 512);
    assert(phong->eye == use.eye && phong->direction == use.direction && phong->vertical_fov == 60.);

    photo.send(4, PhotoTaken{phong->ticket, 0});
    photo.run(*desk);
    pose.direction = {0., -1., 0.};
    photo.send(7, pose);
    photo.send(0, words("shoot-here"));
    photo.run(*desk);
    const auto vertical = decode_photo_order(doubles(photo, 3));
    assert(vertical && vertical->studio_phong && vertical->direction == pose.direction);
    assert((vertical->up == std::array<double, 3>{0., 0., -1.}));
}

int main() {
    cords();
    lamps();
    sync_rack();
    pictures();
    one_picture();
    every_machine();
    player_shutter();
    camera_spool();
    sync_two_cameras();
    every_camera();
    control_units();
    std::puts("photo desk ok");
}

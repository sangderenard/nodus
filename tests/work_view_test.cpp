// The head's work view: V before a rack brings its pictures from the shelf, and a click turns the player to the control and
// uses it. The house is played by this test, with its walker's own rule for turning.
#include "house/photo_album.cpp"
#include "house/photo_shelf.cpp"
#include "house/work_view.cpp"
#include "house_row_test_ports.h"
#undef HOUSE_ROW_PLUGIN
#define HOUSE_ROW_PLUGIN(EXPR)
#include "face_photo.cpp"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <memory>

using namespace studio;
using namespace studio::machines;
using house_test::Ports;

namespace {
constexpr double sensitivity = .0025;
constexpr int w = 1280, h = 720;

struct Saved final : OutputArchive, InputArchive {
    std::vector<std::uint8_t> bytes; std::size_t at{};
    bool write(const void* p, std::size_t n) override { const auto* b = static_cast<const std::uint8_t*>(p); bytes.insert(bytes.end(), b, b + n); return true; }
    bool read(void* p, std::size_t n) override { if (n > bytes.size() - at) return false; std::memcpy(p, bytes.data() + at, n); at += n; return true; }
};
void picture(ITool& album, const char* name, const char* side, double yaw, Spot middle, int width, int height, std::uint8_t shade) {
    PhotoPrint p{};
    std::strcpy(p.name.data(), name); std::strcpy(p.title.data(), name); std::strcpy(p.side.data(), side);
    p.middle = middle; p.yaw = yaw; p.scale = .001; p.distance = 6;
    const std::uint64_t shape[]{std::uint64_t(height), std::uint64_t(width), 3};
    p.image = nodus_tensor_create(NODUS_DTYPE_U8, 3, shape);
    const std::vector<std::uint8_t> rgb(std::size_t(width * height * 3), shade);
    nodus_tensor_write(p.image, 0, rgb.data(), rgb.size());
    Ports ports;
    ports.send(0, p);
    ports.run(album);
}
NodusShellInputV2 keys(std::initializer_list<int> held) {
    NodusShellInputV2 i{};
    i.devices.mouse_captured = 1;
    for (const int k : held) i.devices.keys[k >> 6] |= std::uint64_t(1) << (k & 63);
    return i;
}
std::vector<std::uint8_t> shown(Ports& p) {
    std::uint64_t t = 0;
    while (!p.outputs[WorkView::out_picture].empty()) { if (t) nodus_tensor_destroy(t); t = p.take<std::uint64_t>(WorkView::out_picture); }
    assert(t && pixel_frame_valid(t));
    std::vector<std::uint8_t> v(std::size_t(w * h * 4));
    assert(nodus_tensor_read(t, 0, v.data(), v.size()) == std::int64_t(v.size()));
    nodus_tensor_destroy(t);
    return v;
}
void check_partial_photo_album(const std::filesystem::path& folder) {
    const auto home = folder.u8string();
    FacePhotoSettings config;
    config.album.assign(home.begin(), home.end());
    config.revision = "1234";
    Saved album_state;
    const PhotoAlbumSettings settings{config.album, {}, config.revision};
    assert(settings.serialize(album_state));
    std::unique_ptr<ITool> album(make_photo_album());
    assert(album->deserialize(album_state));
    picture(*album, "first rack", "front", 0, {0, 1, 0}, 8, 8, 90);
    picture(*album, "other rack", "rear", 180, {0, 1, 0}, 8, 8, 90);
    const auto shot = [](const char* name, const char* side, std::uint64_t ticket) {
        FacePhotoShot out;
        std::strcpy(out.print.name.data(), name);
        std::strcpy(out.print.side.data(), side);
        PhotoOrder order;
        order.width = order.height = 16;
        order.vertical_fov = 45;
        order.ticket = ticket;
        out.request = encode_photo_order(order);
        return out;
    };
    auto patch = shot("", "", 3);
    std::strcpy(patch.patch.photo.data(), "other rack");
    std::strcpy(patch.patch.side.data(), "rear");
    patch.patch.sequence = 3;
    config.shots = {shot("first rack", "front", 1), shot("new rack", "front", 2),
                    patch, shot("other rack", "rear", 4)};
    Saved saved;
    assert(config.serialize(saved));
    FacePhoto camera;
    assert(camera.deserialize(saved));
    Ports ports;
    ports.available[0] = true;
    const auto ticket = [&] {
        const auto order = ports.take<std::uint64_t>(0);
        double words[2]{};
        assert(nodus_tensor_read(order, 0, words, sizeof(words)) == sizeof(words));
        nodus_tensor_destroy(order);
        return std::uint64_t(words[1]);
    };
    ports.run(camera);
    assert(ticket() == 2);   // The ready face keeps its own print when a second face is missing.
    ports.send(1, PhotoTaken{2, 0});
    ports.run(camera);
    ports.run(camera);
    assert(ticket() == 3);   // The rear face's base exists but its pose patch still needs exposure.
}
}  // namespace

int main() {
    const auto folder = std::filesystem::temp_directory_path() / "nodus-work-view-test";
    std::filesystem::remove_all(folder);
    const auto named = folder.u8string();
    Saved album_state, shelf_state, view_state;
    assert(PhotoAlbumSettings({{named.begin(), named.end()}}).serialize(album_state));
    shelf_state.bytes = album_state.bytes;
    std::unique_ptr<ITool> album(make_photo_album()), shelf(make_photo_shelf()), view(make_work_view());
    assert(album->deserialize(album_state) && shelf->deserialize(shelf_state));
    // A rack whose front faces +z: two machines one above the other, its own elevation, one's rear, and a rack out of reach.
    picture(*album, "lab/rack/low", "front", 0, {10, .8, 5}, 480, 90, 60);
    picture(*album, "lab/rack/high", "front", 0, {10, 1.6, 5}, 480, 90, 200);
    picture(*album, "lab/rack", "front", 0, {10, 1.2, 5}, 600, 1800, 9);
    picture(*album, "lab/rack/high", "rear", 180, {10, 1.6, 4.4}, 480, 90, 9);
    picture(*album, "lab/far", "front", 0, {10, 1.2, 1}, 600, 900, 9);
    assert(std::distance(std::filesystem::directory_iterator(folder), {}) == 5);

    WorkViewSettings settings;
    settings.sensitivity = sensitivity;
    settings.controls = {{"lab/rack/low", "Start", {10.1, .8, 5}, {0, 0, 1}, {.01, .01}}, {"lab/rack/high/chip", "Gain", {9.9, 1.61, 5.01}, {0, 0, 1}, {.012, .012}},
                         {"lab/rack/high", "Rear fuse", {10, 1.6, 4.4}, {0, 0, -1}, {.01, .01}}};
    assert(settings.serialize(view_state) && view->deserialize(view_state));

    Ports p, s;
    s.available[1] = true;
    for (int pin = WorkView::out_input; pin <= WorkView::out_ask; ++pin) p.available[pin] = true;
    double yaw = -std::numbers::pi / 2 + .3, pitch = 0;       // the walker's, looking at the rack from in front, a little aside
    const Spot eye{10.2, 1.6, 6.5};
    const auto look = [&] {
        InventoryPickupRay ray{};
        ray.eye = eye; ray.direction = {std::cos(yaw) * std::cos(pitch), std::sin(pitch), std::sin(yaw) * std::cos(pitch)};
        p.send(WorkView::in_aim, ray);
    };
    // Shut, everything goes through.
    p.send(WorkView::in_info, NodusShellDisplayInfo{w, h, 1, 1, 60});
    look();
    p.send(WorkView::in_input, keys({signals::key_w}));
    const std::uint64_t small[]{2, 2, 4};
    const auto frame = nodus_tensor_create(NODUS_DTYPE_U8, 3, small);
    p.send(WorkView::in_picture, frame);
    p.run(*view);
    assert(p.take<NodusShellInputV2>(WorkView::out_input).devices.keys[0] == std::uint64_t(1) << signals::key_w);
    assert(p.take<std::uint64_t>(WorkView::out_picture) == frame);

    // V: what was held is let go, the camera's picture stops, and the shelf is asked.
    p.send(WorkView::in_input, keys({signals::key_w, 25}));
    p.send(WorkView::in_picture, frame);
    p.run(*view);
    assert(p.take<NodusShellInputV2>(WorkView::out_input).devices.keys[0] == 0);
    s.send(0, p.take<PhotoAsk>(WorkView::out_ask));
    s.run(*shelf);
    std::vector<std::string> names;
    while (!s.outputs[1].empty()) {
        const auto print = s.take<PhotoWorkPrint>(1);
        names.push_back(print.photo.name.data());
        p.send(WorkView::in_print, print);
    }
    assert((names == std::vector<std::string>{"lab/rack/high", "lab/rack/low", ""}));
    shown(p);
    p.send(WorkView::in_input, keys({}));
    p.run(*view);
    const auto sheet = shown(p);
    const auto at = [&](int x, int y) { return int(sheet[std::size_t(y * w + x) * 4]); };
    // 1100 wide in the middle, 206 tall each, 6 apart, below the bar of 34; the higher machine first.
    assert(at(200, 100) == 200 && at(200, 34 + 206 + 6 + 50) == 60 && at(20, 100) == 11);

    // The pointer goes to the lower machine's button: 0.1 m right of its middle, 2.2917 pixels a millimetre.
    const double x = 640 + 100 * 1100. / 480, y = 34 + 206 + 6 + 103;
    auto move = keys({});
    move.devices.mouse_dx = x - 640; move.devices.mouse_dy = y - 360;
    p.send(WorkView::in_input, move);
    auto click = keys({});
    click.mouse_presses[0] = 1;
    p.send(WorkView::in_input, click);
    bool used = false;
    int turns = 0;
    for (int i = 0; i < 12 && !used; ++i) {
        p.run(*view);
        while (!p.outputs[WorkView::out_input].empty()) {
            const auto sent = p.take<NodusShellInputV2>(WorkView::out_input);
            assert(sent.devices.mouse_captured == 1 && !sent.mouse_presses[0]);
            if (sent.devices.mouse_dx != 0 || sent.devices.mouse_dy != 0) { yaw += sent.devices.mouse_dx * sensitivity; pitch -= sent.devices.mouse_dy * sensitivity; ++turns; look(); }
            if (sent.devices.keys[0] & std::uint64_t(1) << signals::key_e) used = true;
        }
    }
    const Spot to = minus(settings.controls[0].center, eye);
    const double length = std::sqrt(dot(to, to));
    assert(used && turns == 1 && std::abs(std::cos(yaw) * std::cos(pitch) - to[0] / length) < .003 && std::abs(std::sin(pitch) - to[1] / length) < .003);
    p.run(*view);
    assert(p.take<NodusShellInputV2>(WorkView::out_input).devices.keys[0] == 0);   // the key comes up again
    shown(p);
    if (const char* out = std::getenv("WORK_VIEW_PICTURE")) {
        p.send(WorkView::in_input, keys({}));
        auto nudge = keys({}); nudge.devices.mouse_dx = 1;
        p.send(WorkView::in_input, nudge);
        p.run(*view);
        const auto last = shown(p);
        png::Image image{w, h, {}, {}};
        for (std::size_t i = 0; i < last.size(); i += 4) image.rgb.insert(image.rgb.end(), &last[i], &last[i] + 3);
        const auto bytes = png::write(image);
        std::ofstream(out, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    }

    // V again: the camera's picture and the shell's input go through as before.
    p.send(WorkView::in_input, keys({25}));
    p.send(WorkView::in_input, keys({signals::key_d}));
    const auto next = nodus_tensor_create(NODUS_DTYPE_U8, 3, small);
    p.send(WorkView::in_picture, next);
    p.run(*view);
    assert(p.take<NodusShellInputV2>(WorkView::out_input).devices.keys[0] == std::uint64_t(1) << 25);
    assert(p.take<NodusShellInputV2>(WorkView::out_input).devices.keys[0] == std::uint64_t(1) << signals::key_d);
    assert(p.take<std::uint64_t>(WorkView::out_picture) == next);
    nodus_tensor_destroy(next);
    check_partial_photo_album(folder / "cache");
    std::filesystem::remove_all(folder);
    std::puts("work_view_test ok");
}

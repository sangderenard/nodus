// The rack's own camera (module_library/source/tools/face_photo.cpp): it does not ask twice for what it has.
#undef NDEBUG
#include "house_row_test_ports.h"
#include "../module_library/source/tools/face_photo.cpp"

int main() {
    using namespace studio::machines;
    namespace fs = std::filesystem;
    const auto album = fs::temp_directory_path() / "face_photo_row_test";
    fs::remove_all(album);
    FacePhotoSettings s;
    for (int n = 0; n < 3; ++n) {
        PhotoOrder order;
        order.ticket = 2 + n;
        order.width = order.height = 64;
        order.vertical_fov = 30.;
        order.direction = {0., 0., -1.};
        if (n != 1) order.job = RenderJob::rack_photograph;
        if (n < 2) order.window = PhotoWindow{8 * n, 0, 8, 8};
        FacePhotoShot shot;
        shot.request = encode_photo_order(order);
        const auto back = decode_photo_order(shot.request);
        assert(back && back->job == order.job && back->window == order.window && back->width == 64);
        if (n < 2) shot.patch.sequence = order.ticket;
        std::ranges::copy(std::string_view("rack"), shot.print.name.begin());
        std::ranges::copy(std::string_view("front"), shot.print.side.begin());
        s.shots.push_back(shot);
    }
    const auto folder = album.u8string();
    s.album.assign(folder.begin(), folder.end());
    s.revision = "7";
    const auto fresh = [&] {
        auto row = std::make_unique<FacePhoto>();
        MemoryOutputArchive saved;
        assert(s.serialize(saved));
        MemoryInputArchive in(saved.bytes);
        assert(row->deserialize(in));
        return row;
    };
    const auto asked = [](house_test::Ports& ports) {
        const auto h = ports.take<std::uint64_t>(0);
        double v[2]{};
        assert(nodus_tensor_read(h, 0, v, sizeof(v)) == std::int64_t(sizeof(v)));
        nodus_tensor_destroy(h);
        return int(v[1]);
    };
    {   // the first piece is asked for
        house_test::Ports ports;
        ports.available.fill(true);
        auto row = fresh();
        ports.run(*row);
        assert(asked(ports) == 2);
        ports.run(*row);                                     // and the shutter held until it comes
        const auto held = ports.take<std::uint64_t>(0);
        NodusTensorDesc desc{};
        double word = 1.;
        assert(nodus_tensor_describe(held, &desc) == NODUS_OK && desc.total_bytes == sizeof(word));
        assert(nodus_tensor_read(held, 0, &word, sizeof(word)) == std::int64_t(sizeof(word)) && word == photo_held);
        nodus_tensor_destroy(held);
    }
    {   // the first piece is in the album already: it goes on with the second
        const auto layers = album / photo_layers(photo_file_name("rack", "front"), s.revision);
        fs::create_directories(layers);
        std::ofstream(layers / "2.png") << "x";
        house_test::Ports ports;
        ports.available.fill(true);
        auto row = fresh();
        ports.run(*row);
        assert(asked(ports) == 3);
    }
    fs::remove_all(album);
    std::puts("face photo: ok");
}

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
        shot.patch.photo = shot.print.name;
        shot.patch.side = shot.print.side;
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
        // Another rack later in a multi-face album must not hide this patch.
        auto last = s.shots.back();
        last.print.name[0] = 'x';
        s.shots.push_back(last);
        house_test::Ports ports;
        ports.available.fill(true);
        auto row = fresh();
        ports.run(*row);
        assert(asked(ports) == 3);
    }
    {   // Two independent keys in one sensor window, with back pressure.
        auto shot = s.shots[1];
        auto order = decode_photo_order(shot.request).value();
        order.window = PhotoWindow{8,12,8,8};
        shot.request = encode_photo_order(order);
        auto patch = shot.patch;
        patch.x = 8; patch.y = 12;
        shot.cuts.push_back({patch,2,2});
        patch.x = 14; patch.y = 18; ++patch.sequence;
        shot.cuts.push_back({patch,2,2});
        s.shots = {shot};
        house_test::Ports ports;
        ports.available.fill(true);
        auto row = fresh();
        ports.run(*row);
        assert(asked(ports) == 3);
        const std::uint64_t shape[]{8,8,3};
        const auto sensor = nodus_tensor_create(NODUS_DTYPE_U8,3,shape);
        std::array<std::uint8_t,192> bytes{};
        for (int i=0; i<192; ++i) bytes[i]=std::uint8_t(i);
        assert(nodus_tensor_write(sensor,0,bytes.data(),192)==192);
        ports.send(1,PhotoTaken{3,sensor});
        ports.available[3]=false;
        ports.run(*row);
        assert(ports.outputs[3].empty());
        nodus_tensor_destroy(ports.take<std::uint64_t>(0));
        ports.available[3]=true;
        ports.run(*row);
        for (int k=0; k<2; ++k) {
            const auto cut=ports.take<PhotoPatch>(3);
            assert(cut.sequence==std::uint64_t(3+k));
            std::uint8_t rgb[12]{};
            assert(nodus_tensor_read(cut.image,0,rgb,12)==12);
            for (int i=0; i<12; ++i) assert(rgb[i]==bytes[k*162+(i/6)*24+i%6]);
            nodus_tensor_destroy(cut.image);
        }
        ports.run(*row);
        assert(ports.outputs[3].empty() && ports.outputs[0].empty());
        // One cut survived an interruption. Only the missing one goes out.
        const auto layers = album / photo_layers(photo_file_name("rack", "front"), s.revision);
        std::ofstream(layers / "3.png") << "present";
        row=fresh();
        ports.run(*row);
        assert(asked(ports)==3);
        const auto again=nodus_tensor_create(NODUS_DTYPE_U8,3,shape);
        assert(nodus_tensor_write(again,0,bytes.data(),192)==192);
        ports.send(1,PhotoTaken{3,again});
        ports.run(*row);
        nodus_tensor_destroy(ports.take<std::uint64_t>(0));
        const auto missing=ports.take<PhotoPatch>(3);
        assert(missing.sequence==4 && ports.outputs[3].empty());
        nodus_tensor_destroy(missing.image);
        s.shots.front().cuts[1].width=3;
        MemoryOutputArchive saved;
        assert(s.serialize(saved));
        MemoryInputArchive in(saved.bytes);
        FacePhotoSettings invalid;
        assert(!invalid.deserialize(in));
    }
    fs::remove_all(album);
    std::puts("face photo: ok");
}

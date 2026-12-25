// The photo desk's album (photo_desk.h). Machine code: compiled with STUDIO_MACHINE_ROW.
#include "photo_desk.h"
#include "png_image.h"

#include "common/tensors/abstraction/tensor_abi.h"
#include "tool_api.h"

#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <system_error>

namespace studio::machines {
namespace {

class PhotoAlbum final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "photo_album"; }
    const char* name_cstr() const noexcept override { return "Photo album"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override { return s_.deserialize(in); }
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t) const override { return {ToolPortKind::Argument, 0.f, .5f, "prints", sizeof(PhotoPrint)}; }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        for (PhotoPrint print{}; ports.consume(ports.host, 0, &print, sizeof(print), &used);) {
            if (used != sizeof(print) || !print.image) continue;
            keep(print);
            nodus_tensor_destroy(print.image);
        }
    }

private:
    void keep(PhotoPrint& print) const {
        print.name.back() = print.title.back() = print.side.back() = 0;
        NodusTensorDesc d{};
        if (nodus_tensor_describe(print.image, &d) != NODUS_OK || d.dtype != NODUS_DTYPE_U8 || d.rank != 3 || d.shape[2] != 3 ||
            d.shape[0] > std::uint64_t(png::largest) || d.shape[1] > std::uint64_t(png::largest)) return;
        png::Image image{int(d.shape[1]), int(d.shape[0]), std::vector<std::uint8_t>(std::size_t(d.total_bytes)), {}};
        if (nodus_tensor_read(print.image, 0, image.rgb.data(), image.rgb.size()) != std::int64_t(image.rgb.size())) return;
        std::ostringstream place;
        place << std::setprecision(17) << print.middle[0] << ' ' << print.middle[1] << ' ' << print.middle[2] << ' ' << print.yaw;
        std::ostringstream scale, distance;
        scale << std::setprecision(17) << print.scale;
        distance << std::setprecision(17) << print.distance;
        const std::string name(print.name.data()), side(print.side.data());
        image.text = {{"name", name}, {"title", print.title.data()}, {"side", side}, {"place", place.str()}, {"metres-per-pixel", scale.str()}, {"distance", distance.str()}};
        const auto bytes = png::write(image);
        std::string file = name + "." + side;
        for (char& c : file) if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') && c != '-' && c != '_') c = '.';
        // Written beside its place and then put there, so a reader never finds half a picture.
        const auto folder = std::filesystem::path(std::u8string(s_.folder.begin(), s_.folder.end()));
        const auto beside = folder / (file + ".part"), at = folder / (file + ".png");
        std::error_code error;
        std::filesystem::create_directories(folder, error);
        std::ofstream out(beside, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
        out.close();
        if (out) std::filesystem::rename(beside, at, error);
        if (!out || error) std::fprintf(stderr, "[photo album] could not keep %s\n", at.string().c_str());
    }
    PhotoAlbumSettings s_;
};

}  // namespace

ITool* make_photo_album() { return new PhotoAlbum(); }

}  // namespace studio::machines

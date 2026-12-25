// The work view's shelf (work_view.h): asked from where the player stands, it reads the album's pictures of what is in front.
// The album grows while the house runs, so its folder is read when it is asked; its table runs Free, and nothing waits on it.
#include "png_image.h"
#include "work_view.h"

#include "common/tensors/abstraction/tensor_abi.h"
#include "tool_api.h"

#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <system_error>

namespace studio::machines {
namespace {

class PhotoShelf final : public ITool {
public:
    ~PhotoShelf() override { for (const auto& p : waiting_) if (p.image) nodus_tensor_destroy(p.image); }
    const char* id_cstr() const noexcept override { return "photo_shelf"; }
    const char* name_cstr() const noexcept override { return "Photo shelf"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: the album's folder, as the album has it.
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override { return s_.deserialize(in); }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument, 0.f, .5f, "asked from", sizeof(PhotoAsk)};
        return {ToolPortKind::Return, 1.f, .5f, "prints", sizeof(PhotoPrint)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        for (PhotoAsk ask{}; ports.consume(ports.host, 0, &ask, sizeof(ask), &used);)
            if (used == sizeof(ask)) look(ask);
        while (!waiting_.empty() && ports.can_publish(ports.host, 1, 1) && ports.publish(ports.host, 1, &waiting_.front(), sizeof(PhotoPrint)))
            waiting_.pop_front();
    }

private:
    static std::optional<png::Image> open(const std::filesystem::path& file, bool pixels) {
        std::ifstream in(file, std::ios::binary);
        const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in), {}};
        return in.bad() ? std::nullopt : png::read(bytes, pixels);
    }
    static bool told(const png::Image& image, PhotoPrint& print) {
        const auto text = [&](const char* key) {
            for (const auto& [k, v] : image.text) if (k == key) return v;
            return std::string();
        };
        const auto put = [&](auto& to, const char* key) { const auto v = text(key); std::copy_n(v.data(), std::min(v.size(), to.size() - 1), to.data()); };
        put(print.name, "name"); put(print.title, "title"); put(print.side, "side");
        std::istringstream place(text("place") + " " + text("metres-per-pixel") + " " + text("distance"));
        return bool(place >> print.middle[0] >> print.middle[1] >> print.middle[2] >> print.yaw >> print.scale >> print.distance) &&
               print.name[0] && print.scale > 0 && print.distance > 0;
    }
    void look(const PhotoAsk& ask) {
        std::vector<PhotoFace> faces;
        std::vector<std::filesystem::path> files;
        std::error_code error;
        for (std::filesystem::directory_iterator at(std::filesystem::path(std::u8string(s_.folder.begin(), s_.folder.end())), error), end; !error && at != end; at.increment(error)) {
            if (at->path().extension() != ".png") continue;
            const auto image = open(at->path(), false);
            PhotoPrint print{};
            if (!image || !told(*image, print)) continue;
            faces.push_back({print.name.data(), print.middle, print.yaw, image->width * print.scale, image->height * print.scale});
            files.push_back(at->path());
        }
        for (const auto i : work_faces(faces, ask)) {
            const auto image = open(files[i], true);
            PhotoPrint print{};
            if (!image || !told(*image, print)) continue;
            const std::uint64_t shape[3]{std::uint64_t(image->height), std::uint64_t(image->width), 3};
            print.image = nodus_tensor_create(NODUS_DTYPE_U8, 3, shape);
            if (!print.image) continue;
            if (nodus_tensor_write(print.image, 0, image->rgb.data(), image->rgb.size()) == std::int64_t(image->rgb.size())) waiting_.push_back(print);
            else nodus_tensor_destroy(print.image);
        }
        waiting_.push_back({});
    }
    PhotoAlbumSettings s_;
    std::deque<PhotoPrint> waiting_;
};

}  // namespace

ITool* make_photo_shelf() { return new PhotoShelf(); }

}  // namespace studio::machines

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
    ~PhotoShelf() override {
        for (const auto& p : waiting_) { if (p.photo.image) nodus_tensor_destroy(p.photo.image); if (p.control_map) nodus_tensor_destroy(p.control_map); }
        for (const auto& p : patches_) if (p.image) nodus_tensor_destroy(p.image);
    }
    const char* id_cstr() const noexcept override { return "photo_shelf"; }
    const char* name_cstr() const noexcept override { return "Photo shelf"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: the album's folder, as the album has it.
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override { return s_.deserialize(in); }
    int32_t row_port_count() const override { return 3; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument, 0.f, .5f, "asked from", sizeof(PhotoAsk)};
        if (pin == 2) return {ToolPortKind::Return, 1.f, .7f, "pose patches", sizeof(PhotoPatch)};
        return {ToolPortKind::Return, 1.f, .5f, "prints", sizeof(PhotoWorkPrint)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        for (PhotoAsk ask{}; ports.consume(ports.host, 0, &ask, sizeof(ask), &used);)
            if (used == sizeof(ask)) look(ask);
        while (!waiting_.empty() && ports.can_publish(ports.host, 1, 1) && ports.publish(ports.host, 1, &waiting_.front(), sizeof(PhotoWorkPrint)))
            waiting_.pop_front();
        while (!patches_.empty() && ports.can_publish(ports.host, 2, 1) && ports.publish(ports.host, 2, &patches_.front(), sizeof(PhotoPatch)))
            patches_.pop_front();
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
    void layers(const std::filesystem::path& file, const PhotoPrint& print, const png::Image& base) {
        std::string version;
        for (const auto& [name,value] : base.text)
            if (name=="pose-revision" && !value.empty() && value.find_first_not_of("-0123456789")==std::string::npos)
                version=value;
        const auto folder=file.parent_path()/photo_layers(file.stem().string(),version);
        std::error_code error;
        for (std::filesystem::directory_iterator at(folder, error), end; !error && at != end; at.increment(error)) {
            if (at->path().extension() != ".png") continue;
            const auto image = open(at->path(), true);
            if (!image) continue;
            PhotoPatch patch;
            patch.photo=print.name; patch.side=print.side;
            bool key{}, crop{};
            for (const auto& [name, value] : image->text) {
                if (name == "layer" && value.size() < patch.layer.size()) std::ranges::copy(value, patch.layer.begin());
                else if (name == "key") { std::istringstream words(value); key=bool(words >> patch.key); }
                else if (name == "crop") { std::istringstream words(value); crop=bool(words >> patch.x >> patch.y); }
            }
            if (!key || !crop || !patch.layer[0] || patch.x < 0 || patch.y < 0 ||
                patch.x > base.width - image->width || patch.y > base.height - image->height) continue;
            const std::uint64_t shape[]{std::uint64_t(image->height), std::uint64_t(image->width), std::uint64_t(3)};
            patch.image=nodus_tensor_create(NODUS_DTYPE_U8, 3, shape);
            if (patch.image && nodus_tensor_write(patch.image, 0, image->rgb.data(), image->rgb.size()) == std::int64_t(image->rgb.size()))
                patches_.push_back(patch);
            else if (patch.image) nodus_tensor_destroy(patch.image);
        }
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
            if (nodus_tensor_write(print.image, 0, image->rgb.data(), image->rgb.size()) != std::int64_t(image->rgb.size())) {
                nodus_tensor_destroy(print.image);
                continue;
            }
            PhotoWorkPrint bundle{print};
            for (const auto& [key, value] : image->text) {
                if (key != "control-map" || value.empty() || value.size() > 64 * 1024) continue;
                const std::uint64_t size[]{value.size()};
                const auto handle = nodus_tensor_create(NODUS_DTYPE_U8, 1, size);
                if (handle && nodus_tensor_write(handle, 0, value.data(), value.size()) == std::int64_t(value.size()))
                    bundle.control_map = handle;
                else if (handle) nodus_tensor_destroy(handle);
                break;
            }
            waiting_.push_back(bundle);
            layers(files[i], print, *image);
        }
        waiting_.push_back({});
    }
    PhotoAlbumSettings s_;
    std::deque<PhotoWorkPrint> waiting_;
    std::deque<PhotoPatch> patches_;
};

}  // namespace

ITool* make_photo_shelf() { return new PhotoShelf(); }

}  // namespace studio::machines

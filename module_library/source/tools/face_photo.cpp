#include "house/face_photo.h"
#include "house/png_image.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "tool_api.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>

namespace studio::machines {
namespace {
// The fixed face camera takes its photograph on the renderer's normal turn.
// What it had taken before a restart it does not take again.
class FacePhoto final : public ITool {
public:
    ~FacePhoto() override { if (print_.image) nodus_tensor_destroy(print_.image); }
    const char* id_cstr() const noexcept override { return "face_photo"; }
    const char* name_cstr() const noexcept override { return "Face photograph"; }
    ToolCaps caps() const override { return ToolCaps::None; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override { return settings_.deserialize(in); }
    int32_t row_port_count() const override { return 4; }
    ToolRowPort row_port(int port) const override {
        if (port == 0) return {ToolPortKind::Return, 1.f, .3f, "shutter", 8};
        if (port == 1) return {ToolPortKind::Argument, 0.f, .5f, "photo", sizeof(PhotoTaken)};
        if (port == 2) return {ToolPortKind::Return, 1.f, .7f, "print", sizeof(PhotoPrint)};
        if (port == 3) return {ToolPortKind::Return, 1.f, .85f, "pose patch", sizeof(PhotoPatch)};
        return {};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        if (!ctx.row_ports) return;
        if (next_ == settings_.shots.size()) {
            if (!(settings_.every > 0) || std::chrono::duration<double>(std::chrono::steady_clock::now() - began_).count() < settings_.every) return;
            next_ = 0;
        }
        if (!next_ && !sent_) began_ = std::chrono::steady_clock::now();
        if (!checked_) {
            checked_=true;
            skip_saved();
            if (next_ == settings_.shots.size()) return;
        }
        const auto& ports = *ctx.row_ports;
        if (!print_.image) {
            if (sent_) send(ports,{&photo_held,1}); else ask(ports);
        }
        const auto& shot = settings_.shots[next_];
        PhotoTaken answer;
        std::size_t size{};
        if (!print_.image && ports.consume(ports.host, 1, &answer, sizeof(answer), &size) && size == sizeof(answer)) {
            if (answer.ticket == std::uint64_t(shot.request[1]) && answer.image) {
                print_ = shot.print;
                print_.image = answer.image;
            } else {
                if (answer.image) nodus_tensor_destroy(answer.image);
                if (answer.ticket == std::uint64_t(shot.request[1])) {
                    if (shot.patch.sequence) {
                        std::fprintf(stderr, "[face-photo] bake incomplete: %s key %d did not expose\n",
                                     shot.patch.layer.data(), shot.patch.key);
                        next_=settings_.shots.size();
                    } else {
                        std::fprintf(stderr, "[face-photo] no photograph of %s\n", shot.print.name.data());
                        advance();
                    }
                    return;
                }
            }
        }
        if (!print_.image) return;
        if (!shot.cuts.empty()) {
            // Keep the original sensor until the album takes its last crop.
            // Back pressure leaves the next cut for a later scheduled turn.
            while (cut_ < shot.cuts.size()) {
                const auto& cut = shot.cuts[cut_];
                if (!saved_patch(cut.patch)) {
                    if (!ports.can_publish(ports.host,3,1)) return;
                    auto patch = cut.patch;
                    patch.image = crop(shot, cut);
                    if (!patch.image) {
                        std::fprintf(stderr, "[face-photo] cannot cut %s key %d\n",patch.layer.data(),patch.key);
                        nodus_tensor_destroy(print_.image);
                        print_.image = 0;
                        next_ = settings_.shots.size();
                        return;
                    }
                    if (!ports.publish(ports.host,3,&patch,sizeof(patch))) {
                        nodus_tensor_destroy(patch.image);
                        return;
                    }
                }
                ++cut_;
            }
            nodus_tensor_destroy(print_.image);
            print_.image = 0;
            cut_ = 0;
            advance();
            ask(ports);
            return;
        }
        auto patch = shot.patch;
        patch.image = print_.image;
        const bool cropped = patch.sequence != 0;
        if (print_.image && (cropped ? ports.publish(ports.host, 3, &patch, sizeof(patch)) :
                                       ports.publish(ports.host, 2, &print_, sizeof(print_)))) {
            print_.image = 0;
            advance();
            ask(ports);
        }
    }
private:
    std::filesystem::path album() const { return std::filesystem::path(std::u8string(settings_.album.begin(),settings_.album.end())); }
    std::uint64_t crop(const FacePhotoShot& shot, const PhotoCut& cut) const {
        const auto order = decode_photo_order(shot.request);
        if (!order) return 0;
        const auto area = order->window.value_or(PhotoWindow{0,0,order->width,order->height});
        NodusTensorDesc d{};
        if (nodus_tensor_describe(print_.image, &d) != NODUS_OK || d.dtype != NODUS_DTYPE_U8 ||
            d.rank != 3 || d.shape[0] != area.height || d.shape[1] != area.width || d.shape[2] != 3) return 0;
        const std::uint64_t shape[]{std::uint64_t(cut.height), std::uint64_t(cut.width), 3};
        std::vector<std::uint8_t> pixels(std::size_t(cut.height)*cut.width*3);
        const auto stride = std::size_t(cut.width)*3;
        for (int y = 0; y < cut.height; ++y) {
            const auto offset = (std::size_t(cut.patch.y-area.y+y)*area.width + cut.patch.x-area.x)*3;
            if (nodus_tensor_read(print_.image,offset,pixels.data()+y*stride,stride) != std::int64_t(stride)) return 0;
        }
        const auto image = nodus_tensor_create(NODUS_DTYPE_U8,3,shape);
        if (image && nodus_tensor_write(image,0,pixels.data(),pixels.size()) != std::int64_t(pixels.size())) {
            nodus_tensor_destroy(image);
            return 0;
        }
        return image;
    }
    bool saved_patch(const PhotoPatch& patch) const {
        if (settings_.album.empty() || settings_.revision.empty() || settings_.every > 0) return false;
        const auto name=photo_file_name(patch.photo.data(),patch.side.data());
        std::error_code error;
        return std::filesystem::is_regular_file(album()/photo_layers(name,settings_.revision)/
                                                (std::to_string(patch.sequence)+".png"),error);
    }
    bool saved(const FacePhotoShot& shot) const {
        if (settings_.album.empty() || settings_.revision.empty()) return false;
        if (!shot.cuts.empty()) return std::ranges::all_of(shot.cuts, [this](const PhotoCut& c) { return saved_patch(c.patch); });
        if (shot.patch.sequence) return saved_patch(shot.patch);
        const auto name=photo_file_name(shot.print.name.data(),shot.print.side.data());
        std::ifstream file(album()/(name+".png"),std::ios::binary);
        if (!file) return false;
        const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file),{}};
        const auto image=png::read(bytes,false);
        return image && std::ranges::any_of(image->text,[this](const auto& entry) {
            return entry.first=="pose-revision" && entry.second==settings_.revision;
        });
    }
    void skip_saved() {
        while (next_<settings_.shots.size() && saved(settings_.shots[next_])) ++next_;
    }
    void ask(const ToolRowPortAccess& ports) {
        if (next_!=settings_.shots.size() && !sent_) sent_=send(ports,settings_.shots[next_].request);
    }
    static bool send(const ToolRowPortAccess& ports, std::span<const double> words) {
        if (!ports.can_publish(ports.host,0,1)) return false;
        const std::uint64_t shape[]{words.size()};
        const auto handle=nodus_tensor_create(NODUS_DTYPE_F64,1,shape);
        if (!handle) return false;
        const bool sent=nodus_tensor_write(handle,0,words.data(),words.size_bytes())==std::int64_t(words.size_bytes()) &&
                        ports.publish(ports.host,0,&handle,sizeof(handle));
        if (!sent) nodus_tensor_destroy(handle);
        return sent;
    }
    void advance() { ++next_; sent_ = false; if (!(settings_.every > 0)) skip_saved(); }
    FacePhotoSettings settings_;
    PhotoPrint print_{};
    std::size_t next_{}, cut_{};
    std::chrono::steady_clock::time_point began_{};      // when it began the present round
    bool sent_{}, checked_{};
};
}
}
HOUSE_ROW_PLUGIN(new studio::machines::FacePhoto)

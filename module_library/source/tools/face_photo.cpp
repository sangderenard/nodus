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
            if (has_bake()) { next_=settings_.shots.size(); return; }
            while (next_<settings_.shots.size() && has_layer(settings_.shots[next_])) ++next_;
        }
        const auto& ports = *ctx.row_ports;
        if (sent_) send(ports,{&photo_held,1}); else ask(ports);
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
    bool has_layer(const FacePhotoShot& shot) const {
        if (!shot.patch.sequence || settings_.album.empty() || settings_.revision.empty()) return false;
        const auto& base=settings_.shots.back().print;
        std::error_code error;
        return std::filesystem::is_regular_file(album()/photo_layers(photo_file_name(base.name.data(),base.side.data()),settings_.revision)/
                                                (std::to_string(shot.patch.sequence)+".png"),error);
    }
    bool has_bake() const {
        if (settings_.album.empty() || settings_.revision.empty() || settings_.shots.empty()) return false;
        const auto& base=settings_.shots.back().print;
        const auto name=photo_file_name(base.name.data(),base.side.data());
        std::ifstream file(album()/(name+".png"),std::ios::binary);
        if (!file) return false;
        const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file),{}};
        const auto image=png::read(bytes,false);
        if (!image || !std::ranges::any_of(image->text,[this](const auto& entry) {
            return entry.first=="pose-revision" && entry.second==settings_.revision;
        })) return false;
        return std::ranges::all_of(settings_.shots,[&](const auto& shot) { return !shot.patch.sequence || has_layer(shot); });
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
    void advance() { ++next_; sent_ = false; }
    FacePhotoSettings settings_;
    PhotoPrint print_{};
    std::size_t next_{};
    std::chrono::steady_clock::time_point began_{};      // when it began the present round
    bool sent_{}, checked_{};
};
}
}
HOUSE_ROW_PLUGIN(new studio::machines::FacePhoto)

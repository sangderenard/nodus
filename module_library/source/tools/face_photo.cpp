#include "house/face_photo.h"
#include "house/png_image.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "tool_api.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>

namespace studio::machines {
namespace {
// The fixed face camera takes its photograph on the renderer's normal turn.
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
        if (!ctx.row_ports || next_ == settings_.shots.size()) return;
        if (!checked_) {
            checked_=true;
            read_baked_faces();
            skip_baked_faces();
            if (next_ == settings_.shots.size()) return;
        }
        const auto& ports = *ctx.row_ports;
        ask(ports);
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
                        const auto failed = filename(shot);
                        do advance(); while (next_ < settings_.shots.size() && filename(settings_.shots[next_]) == failed);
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
    static std::string filename(const FacePhotoShot& shot) {
        return shot.patch.sequence
            ? photo_file_name(shot.patch.photo.data(), shot.patch.side.data())
            : photo_file_name(shot.print.name.data(), shot.print.side.data());
    }
    void read_baked_faces() {
        if (settings_.album.empty() || settings_.revision.empty()) return;
        const auto album=std::filesystem::path(std::u8string(settings_.album.begin(),settings_.album.end()));
        for (const auto& shot : settings_.shots) {
            if (shot.patch.sequence) continue;
            const auto name = filename(shot);
            std::ifstream file(album/(name+".png"),std::ios::binary);
            if (!file) continue;
            const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file),{}};
            const auto image=png::read(bytes,false);
            if (image && std::ranges::any_of(image->text,[this](const auto& entry) {
                return entry.first=="pose-revision" && entry.second==settings_.revision;
            })) baked_faces_.insert(name);
        }
        for (const auto& shot : settings_.shots) {
            if (!shot.patch.sequence) continue;
            const auto name = filename(shot);
            if (!baked_faces_.contains(name)) continue;
            const auto folder = album/photo_layers(name, settings_.revision);
            std::error_code error;
            if (!std::filesystem::is_regular_file(folder/(std::to_string(shot.patch.sequence)+".png"),error))
                baked_faces_.erase(name);
        }
    }
    void skip_baked_faces() {
        while (next_ < settings_.shots.size() && baked_faces_.contains(filename(settings_.shots[next_])))
            ++next_;
    }
    void ask(const ToolRowPortAccess& ports) {
        if (next_==settings_.shots.size() || sent_ || !ports.can_publish(ports.host,0,1)) return;
        const auto& request=settings_.shots[next_].request;
        const std::uint64_t shape[]{request.size()};
        const auto handle=nodus_tensor_create(NODUS_DTYPE_F64,1,shape);
        if (!handle) return;
        const auto bytes=request.size()*sizeof(double);
        sent_=nodus_tensor_write(handle,0,request.data(),bytes)==std::int64_t(bytes) &&
              ports.publish(ports.host,0,&handle,sizeof(handle));
        if (!sent_) nodus_tensor_destroy(handle);
    }
    void advance() { ++next_; sent_ = false; skip_baked_faces(); }
    FacePhotoSettings settings_;
    PhotoPrint print_{};
    std::set<std::string> baked_faces_;
    std::size_t next_{};
    bool sent_{}, checked_{};
};
}
}
HOUSE_ROW_PLUGIN(new studio::machines::FacePhoto)

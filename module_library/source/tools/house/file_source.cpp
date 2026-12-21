// A file as a source. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "file_source.h"

#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <vector>

namespace studio::machines {
namespace {
class FileSource final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "file_source"; }
    const char* name_cstr() const noexcept override { return "File source"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: the file's path (magic 'HFSR', version 1; FileSourceSettings::serialize).
    bool serialize(OutputArchive& out) const override { return FileSourceSettings{path_}.serialize(out); }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::string path;
        if (!house::open_settings(r, house::magic("HFSR"), 1) || !r(path).ok || path.size() > 4096) return false;
        path_ = std::move(path);
        delivered_=announced_=false;
        return true;
    }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin==1) return {ToolPortKind::Return,1.f,.8f,"delivered",1};
        return {ToolPortKind::Return,1.f,.5f,"file",sizeof(std::uint64_t)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (path_.empty() || !context.row_ports) return;
        // The file path is persistent. The tensor in a renderer is not.
        // Re-arm on a genuine power cycle and each fresh deserialization.
        if (delivered_ && context.object && context.object->field) {
            uint64_t count{}; const char* type{};
            const auto* boot=static_cast<const int64_t*>(context.object->field(context.object->host,"boot",&count,&type));
            if (boot && count==1 && type && std::string_view(type)=="int64" && *boot) delivered_=announced_=false;
        }
        const auto& ports = *context.row_ports;
        if (delivered_) { announce(ports); return; }
        if (!ports.can_publish(ports.host, 0, 1)) return;
        std::ifstream file(std::filesystem::path(std::u8string(path_.begin(), path_.end())), std::ios::binary | std::ios::ate);
        const auto length=static_cast<std::streamoff>(file.tellg());
        if (length<=0 || length>std::numeric_limits<std::streamsize>::max()) { context.succeeded=false; return; }
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
        if (!file.seekg(0) || !file.read(reinterpret_cast<char*>(bytes.data()),length)) {
            context.succeeded=false;
            return;
        }
        const std::uint64_t shape[]{bytes.size()};
        auto id = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
        if (id && nodus_tensor_write(id, 0, bytes.data(), bytes.size()) != std::int64_t(bytes.size())) {
            nodus_tensor_destroy(id);
            id = 0;
        }
        if (!id) { context.succeeded = false; return; }
        delivered_=ports.publish(ports.host,0,&id,sizeof(id))!=0;
        if (!delivered_) nodus_tensor_destroy(id);
        else announce(ports);
    }

private:
    std::string path_;
    bool delivered_{},announced_{};
    void announce(const ToolRowPortAccess& p) {
        if (announced_) return;
        const std::uint8_t written=1;
        announced_=!p.connected || !p.connected(p.host,1) ||
            (p.can_publish(p.host,1,1) && p.publish(p.host,1,&written,sizeof(written)));
    }
};
} // namespace

ITool* make_file_source() { return new FileSource; }
} // namespace studio::machines

// A file as a source. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "file_source.h"

#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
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
        return true;
    }
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t) const override { return {ToolPortKind::Return, 1.f, .5f, "file", sizeof(std::uint64_t)}; }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (path_.empty() || !context.row_ports) return;
        const auto& ports = *context.row_ports;
        if (!ports.can_publish(ports.host, 0, 1)) return;
        std::ifstream file(std::filesystem::path(std::u8string(path_.begin(), path_.end())), std::ios::binary);
        if (!file) { context.succeeded = false; return; }
        std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        if (bytes.empty()) { context.succeeded = false; return; }
        const std::uint64_t shape[]{bytes.size()};
        auto id = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
        if (id && nodus_tensor_write(id, 0, bytes.data(), bytes.size()) != std::int64_t(bytes.size())) {
            nodus_tensor_destroy(id);
            id = 0;
        }
        if (!id) { context.succeeded = false; return; }
        if (!ports.publish(ports.host, 0, &id, sizeof(id))) nodus_tensor_destroy(id);
    }

private:
    std::string path_;
};
} // namespace

ITool* make_file_source() { return new FileSource; }
} // namespace studio::machines

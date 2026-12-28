#include "house/cable_projection_board.h"
#include "house/row_settings.h"
#include "platform_library.h"

#include <cstdio>

namespace {
using Id = std::uint64_t;
using Board = nodus::house::CableProjectionBoard;
using Library = nodus::gpu::TensorStateLibraryTool;

struct Kernel {
    Id program{}, capacity{};
    std::uint8_t split{};
    std::string path;
};

struct LoadedKernel {
    void* module{};
    ITool* tool{};
    void (*destroy)(ITool*){};
    ~LoadedKernel() {
        if (tool) { tool->shutdown(); destroy(tool); }
        platform_library_close(module);
    }
};

struct Tensor {
    Id id{};
    explicit Tensor(Id id = 0): id(id) {}
    Tensor(const Tensor&) = delete;
    ~Tensor() { if (id) nodus_tensor_destroy(id); }
};

// Work is a U8 tensor with a ticket and link count, followed by contiguous
// F64 delta [n,3], rest [n,1], enabled [n,1] and mobility [n,1].
// Answer is ticket and link count (zero on refusal), then correction [n,3].
class BenchCableProjection final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "bench_cable_projection"; }
    const char* name_cstr() const noexcept override { return "Cable projection board"; }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t index) const override {
        if (index == 0) return {ToolPortKind::Argument, 0.f, .5f, "projection work", 8};
        if (index == 1) return {ToolPortKind::Return, 1.f, .5f, "projection reply", 8};
        return {};
    }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}

    bool serialize(OutputArchive& archive) const override {
        house::Writer writer{archive};
        if (!house::open_settings(writer, house::magic("BCPB"), 1)) return false;
        writer(static_cast<std::uint32_t>(settings_.size()));
        for (const auto& kernel : settings_)
            writer(kernel.program)(kernel.capacity)(kernel.split)(kernel.path);
        return writer.ok;
    }
    bool deserialize(InputArchive& archive) override {
        house::Reader reader{archive};
        std::uint32_t magic{}, version{}, count{};
        if (!reader(magic)(version)(count).ok || magic != house::magic("BCPB")
            || version != 1 || !count || count > 64) return false;
        std::vector<Kernel> settings(count);
        for (auto& k : settings) {
            if (!reader(k.program)(k.capacity)(k.split)(k.path).ok || !k.program ||
                !k.capacity || k.capacity > 1'000'000 || k.split > 1 || k.path.empty()) return false;
        }
        settings_ = std::move(settings);
        return true;
    }
    void initialize(const ToolInitContext&) override {
        shutdown();
        try {
            timing_.initialize({});
            board_ = std::make_unique<Board>(timing_);
            for (const auto& k : settings_) {
                auto loaded = std::make_unique<LoadedKernel>();
                loaded->module = platform_library_open(k.path.c_str());
                if (!loaded->module) throw std::runtime_error("Cannot load programmed cable row");
                using Create = ITool* (*)();
                const auto create = reinterpret_cast<Create>(platform_library_symbol(loaded->module, "create_tool"));
                loaded->destroy = reinterpret_cast<void (*)(ITool*)>(
                    platform_library_symbol(loaded->module, "destroy_tool"));
                if (!create || !loaded->destroy || !(loaded->tool = create()))
                    throw std::runtime_error("Programmed cable row does not export a tool");
                loaded->tool->initialize({});
                board_->fit({k.program, k.capacity, loaded->tool, k.split != 0});
                loaded_.push_back(std::move(loaded));
            }
        } catch (const std::exception& error) {
            std::fprintf(stderr, "[cable projection] %s\n", error.what());
            shutdown();
        }
    }
    void shutdown() override {
        if (pending_) nodus_tensor_destroy(std::exchange(pending_, 0));
        board_.reset();
        loaded_.clear();
        timing_.shutdown();
    }
    ~BenchCableProjection() override { shutdown(); }

    void execute_stack(ToolStackContext& ctx) override {
        if (!ctx.row_ports) return;
        const auto& ports = *ctx.row_ports;
        if (!ports.can_publish || !ports.can_publish(ports.host, 1, 1)) return;
        if (!pending_) {
            Id id{};
            size_t bytes{};
            if (!ports.consume(ports.host, 0, &id, sizeof(id), &bytes) || bytes != sizeof(id) || !id) return;
            Tensor work(id);
            std::array<Id, 2> header{};
            NodusTensorDesc desc{};
            if (nodus_tensor_describe(id, &desc) != NODUS_OK || desc.rank != 1 ||
                desc.dtype != NODUS_DTYPE_U8 || !read(id, 0, header.data(), sizeof(header)) || !header[0]) return;
            const auto [ticket, n] = header;
            Tensor result;
            if (board_ && n && n <= 1'000'000 && desc.total_bytes == sizeof(header) + n * 6 * sizeof(double)) {
                try {
                    result.id = project(id, sizeof(header), n);
                } catch (const std::exception& error) {
                    std::fprintf(stderr, "[cable projection] ticket %llu: %s\n",
                                 static_cast<unsigned long long>(ticket), error.what());
                }
            }
            header[1] = result.id ? n : 0;
            std::vector<std::uint8_t> answer(sizeof(header) + header[1] * 3 * sizeof(double));
            std::memcpy(answer.data(), header.data(), sizeof(header));
            if (result.id && !read(result.id, 0, answer.data() + sizeof(header), answer.size() - sizeof(header)))
                return;
            const Id size = answer.size();
            Tensor reply(nodus_tensor_create(NODUS_DTYPE_U8, 1, &size));
            if (!reply.id || nodus_tensor_write(reply.id, 0, answer.data(), size) != std::int64_t(size)) return;
            pending_ = std::exchange(reply.id, 0);
        }
        if (ports.publish(ports.host, 1, &pending_, sizeof(pending_))) pending_ = 0;
    }

private:
    static bool read(Id tensor, Id offset, void* data, Id bytes) {
        return nodus_tensor_read(tensor, offset, data, bytes) == std::int64_t(bytes);
    }
    Id project(Id packet, Id offset, Id n) {
        std::array<Tensor, 4> columns;
        std::vector<double> data(n * 3);
        for (size_t i = 0; i < columns.size(); ++i) {
            const Id shape[] = {n, i ? 1u : 3u};
            const Id bytes = shape[0] * shape[1] * sizeof(double);
            auto& column = columns[i];
            if (!read(packet, offset, data.data(), bytes)) throw std::runtime_error("Short cable projection column");
            column.id = nodus_tensor_create(NODUS_DTYPE_F64, 2, shape);
            if (!column.id || nodus_tensor_write(column.id, 0, data.data(), bytes) != std::int64_t(bytes))
                throw std::runtime_error("Cannot allocate cable projection column");
            offset += bytes;
        }
        return board_->project(columns[0].id, columns[1].id, columns[2].id, columns[3].id).output;
    }
    Library timing_{1ull << 28, {}, false};
    std::vector<Kernel> settings_;
    std::vector<std::unique_ptr<LoadedKernel>> loaded_;
    std::unique_ptr<Board> board_;
    Id pending_{};
};
}

HOUSE_ROW_PLUGIN(new BenchCableProjection)

// The fitted UPS simulation card clocks the native program on U1.
#include "house/row_settings.h"
#include "platform_library.h"
#include "tool_api.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using house::Reader;
using house::Writer;
using house::magic;
using house::open_settings;

class Chip {
public:
    Chip() = default;
    Chip(const Chip&) = delete;
    Chip& operator=(const Chip&) = delete;
    ~Chip() { platform_library_close(module_); }

    void load(const std::filesystem::path& directory, const std::string& library, const std::string& entry) {
        const std::filesystem::path file(library);
        if (library.empty() || file.filename() != file || entry.empty())
            throw std::runtime_error("Invalid UPS chip library identity");
        module_ = platform_library_open((directory / file).string().c_str());
        if (module_) tick_ = reinterpret_cast<Entry>(platform_library_symbol(module_, entry.c_str()));
        if (!tick_) throw std::runtime_error("Cannot load UPS chip " + library + " entry " + entry);
    }
    void add_buffer(const std::string& name, std::size_t extent) {
        if (!extent || extent > 4096 || storage_.contains(name))
            throw std::runtime_error("Invalid UPS chip socket " + name);
        positions_.emplace(name, pointers_.size());
        auto& buffer = storage_[name];
        buffer.resize(extent);
        pointers_.push_back(buffer.data());
    }
    std::size_t extent(const std::string& name) const { return storage_.at(name).size(); }
    void bind(const std::string& name, double* data, std::size_t size) {
        if (size < extent(name)) throw std::runtime_error("Short UPS chip socket " + name);
        pointers_.at(positions_.at(name)) = data;
    }
    bool has(const std::string& name) const { return positions_.contains(name); }
    void tick() { tick_(pointers_.data(), nullptr); }

private:
    using Entry = void (*)(void**, const std::int64_t*);
    void* module_{};
    Entry tick_{};
    std::map<std::string, std::vector<double>> storage_;
    std::map<std::string, std::size_t> positions_;
    std::vector<void*> pointers_;
};

struct Board {
    explicit Board(const std::string& manifest) {
        const std::filesystem::path path(manifest);
        std::ifstream in(path);
        std::string token;
        if (!(in >> token) || (token != "nodus.ups-board.v1" && token != "nodus.ups-board.v2"))
            throw std::runtime_error("Cannot read the UPS simulation board manifest");
        const bool legacy = token == "nodus.ups-board.v1";
        std::string image, entry;
        while (in >> token) {
            if (token == "period") in >> period;
            else if (token == "image" && !legacy && image.empty()) {
                in >> std::quoted(image) >> std::quoted(entry);
                if (image.empty() || std::filesystem::path(image).filename() != image || entry.empty())
                    throw std::runtime_error("Invalid U1 firmware image identity");
            } else if (token == "cycles" && legacy) in >> iterations;
            else if (token == "field") {
                std::string name;
                std::size_t index{};
                in >> name >> index;
                if (index >= 128 || !fields.emplace(name, index).second)
                    throw std::runtime_error("Invalid UPS state column " + name);
            } else if (token == "initial") {
                initial.resize(fields.size());
                for (double& value : initial) in >> value;
            } else if (token == "glyphs" && legacy) {
                glyphs.resize(10);
                for (double& glyph : glyphs) in >> glyph;
            } else if (token == "chip" && legacy) {
                std::string name, library, entry;
                in >> name >> std::quoted(library) >> std::quoted(entry);
                if (!chips.try_emplace(name).second) throw std::runtime_error("Duplicate UPS chip " + name);
                chips.at(name).load(path.parent_path(), library, entry);
            } else if (token == "buffer" && legacy) {
                std::string chip, name;
                std::size_t size{};
                in >> chip >> name >> size;
                chips.at(chip).add_buffer(name, size);
            } else throw std::runtime_error("Unknown UPS board record " + token);
            if (!in) throw std::runtime_error("Incomplete UPS board record " + token);
        }
        if (!(period > 0.) || !std::isfinite(period) || initial.empty() || initial.size() != fields.size())
            throw std::runtime_error("Incomplete UPS board");
        for (const auto& [name, index] : fields)
            if (index >= initial.size()) throw std::runtime_error("UPS column outside its state span: " + name);
        if (!legacy) {
            if (image.empty()) throw std::runtime_error("Missing U1 firmware image");
            module.reset(platform_library_open((path.parent_path() / image).string().c_str()));
            if (module) cycle = reinterpret_cast<ImageEntry>(platform_library_symbol(module.get(), entry.c_str()));
            if (!cycle) throw std::runtime_error("Cannot load U1 firmware image " + image);
            return;
        }
        if (iterations == 0 || iterations > 32 || glyphs.size() != 10)
            throw std::runtime_error("Incomplete legacy UPS board");
        components.resize(std::max(chips.at("ac").extent("components"), chips.at("dc").extent("components")));
        solution.resize(std::max(chips.at("ac").extent("rhs"), chips.at("dc").extent("rhs")));
        for (const auto* phase : phases) {
            auto& chip = chips.at(phase);
            if (chip.extent("state") != initial.size()) throw std::runtime_error("UPS firmware state layout mismatch");
            if (chip.has("components")) chip.bind("components", components.data(), components.size());
            if (chip.has("solution")) chip.bind("solution", solution.data(), solution.size());
            if (chip.has("glyphs")) chip.bind("glyphs", glyphs.data(), glyphs.size());
        }
        for (const auto* side : {"ac", "dc"}) {
            chips.at(side).bind("components", components.data(), components.size());
            chips.at(side).bind("rhs", solution.data(), solution.size());
        }
    }

    void bind_state(double* state) {
        if (cycle) return;
        for (const auto* phase : phases) chips.at(phase).bind("state", state, initial.size());
    }
    void half_cycle(double* state) {
        if (cycle) {
            cycle(state);
            return;
        }
        chips.at("fw_prepare").tick();
        for (std::size_t i = 0; i < iterations; ++i) {
            chips.at("fw_ac_input").tick();
            chips.at("ac").tick();
            chips.at("fw_ac_output").tick();
        }
        chips.at("fw_dc_input").tick();
        chips.at("dc").tick();
        chips.at("fw_finish").tick();
    }
    double& column(double* state, const char* name) { return state[fields.at(name)]; }

    double period{};
    std::size_t iterations{};
    std::vector<double> initial;

private:
    using ImageEntry = void (*)(double*);
    std::unique_ptr<void, decltype(&platform_library_close)> module{nullptr, platform_library_close};
    ImageEntry cycle{};
    static constexpr const char* phases[]{"fw_prepare", "fw_ac_input", "fw_ac_output", "fw_dc_input", "fw_finish"};
    std::vector<double> components, solution, glyphs;
    std::map<std::string, Chip> chips;
    std::map<std::string, std::size_t> fields;
};

class UpsSimulation final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "ups_simulation"; }
    const char* name_cstr() const noexcept override { return "UPS simulation card"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override { board_.reset(); }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override {
        Writer w{out};
        return open_settings(w, magic("UPSC"), 1) && w(manifest_).ok;
    }
    bool deserialize(InputArchive& in) override {
        Reader r{in};
        board_.reset();
        return open_settings(r, magic("UPSC"), 1) && r(manifest_).ok && !manifest_.empty();
    }
    void execute_stack(ToolStackContext& ctx) override {
        if (!ctx.object || !ctx.object->field) return;
        try {
            if (!board_) board_ = std::make_unique<Board>(manifest_);
            const auto field = [&](const char* name, std::string_view type, std::uint64_t minimum = 1) {
                std::uint64_t count{};
                const char* storage = nullptr;
                auto* result = ctx.object->field(ctx.object->host, name, &count, &storage);
                if (!result || !storage || type != storage || count < minimum)
                    throw std::runtime_error(std::string("Missing UPS table field ") + name);
                return result;
            };
            auto* state = static_cast<double*>(field("firmware_state", "float64", board_->initial.size()));
            auto& started = *static_cast<std::int64_t*>(field("firmware_started", "int64"));
            if (!started) {
                std::copy(board_->initial.begin(), board_->initial.end(), state);
                started = 1;
            }
            board_->bind_state(state);
            board_->column(state, "line") = *static_cast<double*>(field("line_v", "float64"));
            const auto rack_v = *static_cast<double*>(field("rack_v", "float64"));
            board_->column(state, "load") = rack_v >= 85. ? *static_cast<double*>(field("rated_load_w", "float64")) : 0.;
            auto& elapsed = board_->column(state, "period_remainder");
            const auto dt = *static_cast<double*>(field("period_s", "float64"));
            if (std::isfinite(dt) && dt > 0.) elapsed += dt;
            while (elapsed >= board_->period) {
                board_->half_cycle(state);
                elapsed -= board_->period;
            }
            *static_cast<double*>(field("output_v", "float64")) = board_->column(state, "output");
            ctx.succeeded = true;
        } catch (const std::exception& error) {
            if (!reported_) std::fprintf(stderr, "[UPS simulation card] %s\n", error.what());
            reported_ = true;
            ctx.succeeded = false;
        }
    }

private:
    std::string manifest_;
    std::unique_ptr<Board> board_;
    bool reported_{};
};
}

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new UpsSimulation(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }

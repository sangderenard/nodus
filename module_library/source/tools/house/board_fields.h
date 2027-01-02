#pragma once
// A board's numbers, in and out of its table's fields. A saved canvas keeps no field, so what a board has learned has to stand somewhere else:
//
//   fields_load   puts what its file holds into the fields, once, the first time it runs after the canvas was loaded. The file is read when the row
//                 is given its settings. A board that is only switched off and on again keeps what it has.
//   fields_save   writes the fields to its file when a count among them has moved on: first beside it, then over it, so there is always a whole one
//   fields_in     takes a line of numbers from a cable and puts the ones it is told of into fields, one each: how knobs reach a board
//
// All fields are float64. The file: "NFLD", 1, then for each field its name, its length and its numbers.
#include "common/tensors/abstraction/tensor_abi.h"
#include "row_settings.h"
#include "tool_api.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace studio::machines {

struct BoardFieldsFile {
    std::vector<std::pair<std::string, std::vector<double>>> fields;

    static BoardFieldsFile read(const std::filesystem::path& file) {
        std::ifstream in(file, std::ios::binary | std::ios::ate);
        const auto refuse = [&](const char* why) { throw std::runtime_error(file.string() + " " + why); };
        if (!in) refuse("cannot be read");
        std::uint64_t left = std::uint64_t(in.tellg());
        in.seekg(0);
        const auto take = [&](void* to, std::uint64_t bytes) { if (bytes > left || !in.read(static_cast<char*>(to), std::streamsize(bytes))) refuse("is not whole"); left -= bytes; };
        std::uint32_t head[3]{};
        take(head, sizeof(head));
        if (head[0] != house::magic("NFLD") || head[1] != 1 || head[2] > 256) refuse("holds no board's fields");
        BoardFieldsFile all;
        for (std::uint32_t k = 0; k < head[2]; ++k) {
            std::uint64_t size[2]{};
            take(size, sizeof(size));
            if (size[0] > 256 || size[1] > left / 8) refuse("is not whole");
            auto& [name, numbers] = all.fields.emplace_back();
            name.resize(std::size_t(size[0]));
            take(name.data(), size[0]);
            numbers.resize(std::size_t(size[1]));
            take(numbers.data(), size[1] * 8);
            for (const double x : numbers) if (!std::isfinite(x)) refuse("holds what is no number");
        }
        if (left) refuse("is longer than what it holds");
        return all;
    }
    static void write(const std::filesystem::path& file, const std::vector<std::pair<std::string, std::span<const double>>>& fields) {
        auto beside = file;
        beside += ".partial";
        {
            std::ofstream out(beside, std::ios::binary | std::ios::trunc);
            const std::uint32_t head[3] = {house::magic("NFLD"), 1, std::uint32_t(fields.size())};
            out.write(reinterpret_cast<const char*>(head), sizeof(head));
            for (const auto& [name, numbers] : fields) {
                const std::uint64_t size[2] = {name.size(), numbers.size()};
                out.write(reinterpret_cast<const char*>(size), sizeof(size));
                out.write(name.data(), std::streamsize(name.size()));
                out.write(reinterpret_cast<const char*>(numbers.data()), std::streamsize(numbers.size_bytes()));
            }
            out.close();
            if (!out) throw std::runtime_error("cannot write " + beside.string());
        }
        std::filesystem::rename(beside, file);
    }
};

struct BoardFieldsSettings {
    std::string file;                       // UTF-8
    std::vector<std::string> fields;        // what is saved (fields_save); what may be loaded: every one the file has
    std::string when;                       // the field whose moving on is news
    double every{1.};                       // by how much

    bool valid() const { return !file.empty() && !fields.empty() && fields.size() <= 256 && !when.empty() && every > 0.; }
    std::filesystem::path path() const { return std::filesystem::path(std::u8string(file.begin(), file.end())); }
    bool serialize(OutputArchive& out) const { house::Writer w{out}; return house::open_settings(w, house::magic("HBFS"), 1) && w(file)(fields)(when)(every).ok; }
    bool deserialize(InputArchive& in) { house::Reader r{in}; return house::open_settings(r, house::magic("HBFS"), 1) && r(file)(fields)(when)(every).ok && valid(); }
};

inline std::span<double> board_field(const ToolStackContext& ctx, const std::string& name) {
    std::uint64_t count{}; const char* storage{};
    auto* data = ctx.object && ctx.object->field ? ctx.object->field(ctx.object->host, name.c_str(), &count, &storage) : nullptr;
    if (!data || !storage || std::strcmp(storage, "float64")) return {};
    return {static_cast<double*>(data), std::size_t(count)};
}

template<bool Load> class BoardFieldsFileRow final : public ITool {
public:
    const char* id_cstr() const noexcept override { return Load ? "fields_load" : "fields_save"; }
    const char* name_cstr() const noexcept override { return Load ? "Fields from a file" : "Fields to a file"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        BoardFieldsSettings next;
        if (!next.deserialize(in)) return false;
        if constexpr (Load) {
            try { held_ = BoardFieldsFile::read(next.path()); }
            catch (const std::exception& e) { std::fprintf(stderr, "[fields load] %s\n", e.what()); return false; }
        }
        s_ = std::move(next);
        done_ = false;
        return true;
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = false;
        if (!s_.valid()) return;
        if constexpr (Load) {
            if (!done_) {
                for (const auto& [name, numbers] : held_.fields)          // all of them, or none
                    if (board_field(ctx, name).size() != numbers.size()) { std::fprintf(stderr, "[fields load] %s does not fit the field %s\n", s_.file.c_str(), name.c_str()); return; }
                for (const auto& [name, numbers] : held_.fields) std::memcpy(board_field(ctx, name).data(), numbers.data(), numbers.size() * 8);
                held_ = {};
                done_ = true;
            }
        } else {
            const auto now = board_field(ctx, s_.when);
            if (now.size() != 1) return;
            if (!done_) { done_ = true; last_ = now[0]; }                 // what it began with is in the file already
            if (now[0] - last_ >= s_.every) {
                std::vector<std::pair<std::string, std::span<const double>>> all;
                for (const auto& name : s_.fields) { const auto f = board_field(ctx, name); if (f.empty()) { std::fprintf(stderr, "[fields save] no field %s\n", name.c_str()); return; } all.emplace_back(name, f); }
                try { BoardFieldsFile::write(s_.path(), all); last_ = now[0]; }
                catch (const std::exception& e) { if (!told_) std::fprintf(stderr, "[fields save] %s\n", e.what()); told_ = true; return; }
                told_ = false;
            }
        }
        ctx.succeeded = true;
    }

private:
    BoardFieldsSettings s_;
    BoardFieldsFile held_;
    double last_{};
    bool done_{}, told_{};
};

// Settings: how many numbers a line has, and which of them go where. The newest line on the cable counts.
struct FieldsInSettings {
    struct Put { std::uint32_t from{}; std::string field; };
    std::uint32_t numbers{};
    std::vector<Put> puts;

    bool valid() const { if (!numbers || numbers > 4096 || puts.empty() || puts.size() > 256) return false; for (const auto& p : puts) if (p.from >= numbers || p.field.empty()) return false; return true; }
    bool serialize(OutputArchive& out) const { house::Writer w{out}; if (!house::open_settings(w, house::magic("HFLI"), 1)) return false; w(numbers)(std::uint32_t(puts.size())); for (const auto& p : puts) w(p.from)(p.field); return w.ok; }
    bool deserialize(InputArchive& in) {
        house::Reader r{in}; std::uint32_t n{};
        if (!house::open_settings(r, house::magic("HFLI"), 1) || !r(numbers)(n).ok || n > 256) return false;
        puts.assign(n, {});
        for (auto& p : puts) r(p.from)(p.field);
        return r.ok && valid();
    }
};

class FieldsIn final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "fields_in"; }
    const char* name_cstr() const noexcept override { return "Knobs to fields"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override { FieldsInSettings next; if (!next.deserialize(in)) return false; s_ = std::move(next); return true; }
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t pin) const override { return pin ? ToolRowPort{} : ToolRowPort{ToolPortKind::Argument, 0.f, .5f, "line", sizeof(std::uint64_t)}; }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = ctx.row_ports && s_.valid();
        if (!ctx.succeeded) return;
        std::vector<double> line(s_.numbers);
        bool came = false;
        std::uint64_t t{}; std::size_t got{};
        while (ctx.row_ports->consume(ctx.row_ports->host, 0, &t, sizeof(t), &got) && got == sizeof(t) && t) {
            NodusTensorDesc d{};
            const auto bytes = std::int64_t(line.size() * 8);
            came = (nodus_tensor_describe(t, &d) == NODUS_OK && d.dtype == NODUS_DTYPE_F64 && std::int64_t(d.total_bytes) == bytes && nodus_tensor_read(t, 0, line.data(), bytes) == bytes) || came;
            nodus_tensor_destroy(t);
        }
        if (!came) return;
        for (const auto& p : s_.puts) {
            const auto f = board_field(ctx, p.field);
            if (f.size() != 1) ctx.succeeded = false; else if (std::isfinite(line[p.from])) f[0] = line[p.from];
        }
    }

private:
    FieldsInSettings s_;
};

}  // namespace studio::machines

// A table's mail slot. Machine code: compiled with STUDIO_MACHINE_ROW, so no shell header opens here.
#include "field_mail.h"

#include "row_settings.h"
#include "tool_api.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <span>
#include <string_view>

namespace studio::machines {
namespace {

class FieldMailRow final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "field_mail"; }
    const char* name_cstr() const noexcept override { return "Mail slot"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return FieldMailSettings{drained_, watches_, packets_}.serialize(out); }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::uint32_t magic{}, version{};
        std::vector<std::string> drained;
        std::uint64_t count{};
        if (!r(magic)(version).ok || magic != house::magic("HFML") || (version != 1 && version != 2)
            || !r(drained)(count).ok || count > house::Reader::kMaxCount)
            return false;
        std::vector<FieldWatch> watches; watches.resize(std::size_t(count));
        for (auto& watch : watches) {
            std::uint64_t index{};
            r(watch.source)(index)(watch.target);
            watch.index = std::size_t(index);
        }
        std::vector<FieldPacket> packets;
        if (version == 2) {
            if (!r(count).ok || count > house::Reader::kMaxCount) return false;
            packets.resize(std::size_t(count));
            for (auto& packet : packets) r(packet.source)(packet.target);
        }
        if (!r.ok) return false;
        drained_ = std::move(drained);
        watches_ = std::move(watches);
        packets_ = std::move(packets);
        sent_.assign(watches_.size(), NAN);
        return true;
    }
    int32_t row_port_count() const override { return 4; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument, 0.f, .5f, "mail", sizeof(FieldMail)};
        if (pin == 1) return {ToolPortKind::Return, 1.f, .4f, "reports", sizeof(FieldReport)};
        if (pin == 2) return {ToolPortKind::Return, 1.f, .6f, "watched", sizeof(FieldMail)};
        return {ToolPortKind::Argument, 0.f, .7f, "watched in", sizeof(FieldMail)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        context.flow_taken = false;
        if (!context.row_ports || !context.object) return;
        const auto& ports = *context.row_ports;
        const auto& table = *context.object;
        const auto field = [&](const char* name, std::string_view storage) -> std::span<char> {
            std::uint64_t count{};
            const char* kind{};
            auto* data = static_cast<char*>(table.field(table.host, name, &count, &kind));
            if (!data || !kind || storage != kind) return {};
            const std::size_t width = storage == "uint8" ? 1 : storage == "int32" ? 4 : 8;
            return {data, std::size_t(count) * width};
        };
        std::size_t used{};
        for (int pin : {0, 3})
        for (FieldMail mail{}; ports.consume(ports.host, pin, &mail, sizeof(mail), &used);) {
            if (used != sizeof(mail)) continue;
            mail.field.back() = 0;
            const std::string_view text(mail.text.data(), std::min<std::size_t>(mail.length, mail.text.size()));
            bool done = false;
            if (mail.op == FieldMail::append_text || mail.op == FieldMail::set_text) {
                auto box = field(mail.field.data(), "uint8");
                if (!box.empty()) {
                    const auto at = mail.op == FieldMail::set_text ? 0 :
                        std::size_t(std::find(box.begin(), box.end(), 0) - box.begin());
                    if (at + text.size() < box.size()) {
                        if (mail.op == FieldMail::set_text) std::ranges::fill(box, 0);
                        std::ranges::copy(text, box.begin() + std::ptrdiff_t(at));
                        done = true;
                    }
                }
            } else if (mail.op == FieldMail::set_i64) {
                if (auto f = field(mail.field.data(), "int64"); f.size() >= 8) { std::memcpy(f.data(), &mail.i, 8); done = true; }
            } else if (mail.op == FieldMail::set_f64 && std::isfinite(mail.d)) {
                if (auto f = field(mail.field.data(), "float64"); f.size() >= 8) { std::memcpy(f.data(), &mail.d, 8); done = true; }
            } else if (mail.op == FieldMail::set_i32) {
                const auto v = std::int32_t(mail.i);
                if (auto f = field(mail.field.data(), "int32"); f.size() >= 4) { std::memcpy(f.data(), &v, 4); done = true; }
            } else if (mail.op == FieldMail::zero) {
                if (auto f = field(mail.field.data(), "uint8"); !f.empty()) { std::ranges::fill(f, 0); done = true; }
            } else if (mail.op == FieldMail::write_bytes && mail.i >= 0) {
                auto f = field(mail.field.data(), "uint8");
                if (std::size_t(mail.i) + text.size() <= f.size()) {
                    std::memcpy(f.data() + mail.i, text.data(), text.size());
                    done = true;
                }
            }
            if (!done) {
                FieldReport refusal{mail.field, FieldReport::refused, 0, mail.tag, {}};
                ports.publish(ports.host, 1, &refusal, sizeof(refusal));
            }
        }
        // The reply mailboxes, drained whole: cleared only once every piece is on the wire.
        for (const auto& name : drained_) {
            auto box = field(name.c_str(), "uint8");
            const auto length = std::size_t(std::find(box.begin(), box.end(), 0) - box.begin());
            if (!length) continue;
            const std::size_t pieces = (length + FieldReport{}.text.size() - 1) / FieldReport{}.text.size();
            if (!ports.can_publish(ports.host, 1, int32_t(pieces))) continue;
            for (std::size_t at = 0; at < length;) {
                FieldReport report{};
                std::strncpy(report.field.data(), name.c_str(), report.field.size() - 1);
                report.kind = FieldReport::drained;
                report.length = std::uint32_t(std::min(report.text.size(), length - at));
                std::memcpy(report.text.data(), box.data() + at, report.length);
                ports.publish(ports.host, 1, &report, sizeof(report));
                at += report.length;
            }
            std::ranges::fill(box, 0);
        }
        // The watched values, to the tables that take them.
        for (std::size_t w = 0; w < watches_.size(); ++w) {
            const auto& watch = watches_[w];
            double value = NAN;
            if (auto f = field(watch.source.c_str(), "float64"); f.size() >= (watch.index + 1) * 8)
                std::memcpy(&value, f.data() + watch.index * 8, 8);
            else if (auto b = field(watch.source.c_str(), "uint8"); b.size() >= (watch.index + 1) * 8)
                std::memcpy(&value, b.data() + watch.index * 8, 8);
            if (!std::isfinite(value) || value == sent_[w]) continue;
            FieldMail mail{};
            std::strncpy(mail.field.data(), watch.target.c_str(), mail.field.size() - 1);
            mail.op = FieldMail::set_f64;
            mail.d = value;
            if (ports.can_publish(ports.host, 2, 1) && ports.publish(ports.host, 2, &mail, sizeof(mail))) sent_[w] = value;
        }
        for (const auto& packet : packets_) {
            auto bytes = field(packet.source.c_str(), "uint8");
            FieldMail mail{};
            if (bytes.empty() || bytes.size() > mail.text.size() || packet.target.size() >= mail.field.size()
                || std::ranges::all_of(bytes, [](char value) { return value == 0; })) continue;
            std::memcpy(mail.field.data(), packet.target.data(), packet.target.size());
            std::memcpy(mail.text.data(), bytes.data(), bytes.size());
            mail.op = FieldMail::write_bytes;
            mail.length = std::uint32_t(bytes.size());
            if (ports.can_publish(ports.host, 2, 1) && ports.publish(ports.host, 2, &mail, sizeof(mail)))
                std::ranges::fill(bytes, 0);
        }
    }

private:
    std::vector<std::string> drained_;
    std::vector<FieldWatch> watches_;
    std::vector<FieldPacket> packets_;
    std::vector<double> sent_;
};

} // namespace

ITool* make_field_mail() { return new FieldMailRow(); }

} // namespace studio::machines

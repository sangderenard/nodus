// The unit register row (house/unit_register.h).
#include "unit_register.h"
#include "row_settings.h"

#include <algorithm>
#include <cstring>
#include <set>
#include <utility>

namespace studio::machines {
namespace {
template <std::size_t N> std::string field(const char (&text)[N]) {
    std::size_t n = 0;
    while (n < N && text[n]) ++n;
    return std::string(text, n);
}
template <std::size_t N> void put(char (&text)[N], const std::string& value) {
    std::memset(text, 0, N);
    std::memcpy(text, value.data(), std::min(value.size(), N - 1));
}

class UnitRegisterRow final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "unit_register"; }
    // Settings: the book, its next serial and every record (magic 'UNIT', version 1).
    bool serialize(OutputArchive& out) const override { return UnitRegisterSettings{next_, records_}.serialize(out); }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::uint64_t next{}, n{};
        if (!house::open_settings(r, house::magic("UNIT"), 1) || !r(next)(n).ok || next < 1 || n > unit_book_capacity)
            return false;
        std::vector<UnitRecord> records;
        std::set<std::uint64_t> serials;
        for (std::uint64_t i = 0; i < n; ++i) {
            UnitRecord u;
            if (!r(u.object)(u.make)(u.model)(u.version)(u.lot)(u.batch)(u.made_by)(u.order)(u.serial)(u.made).ok)
                return false;
            // a serial is issued once: a book that holds one twice, or one at or past the next, is not a book
            if (u.object.empty() || !unit_token(u.make) || !unit_token(u.model) || !unit_token(u.version) ||
                !unit_token(u.lot) || !unit_token(u.batch) || u.serial < 1 || u.serial >= next ||
                !serials.insert(u.serial).second)
                return false;
            records.push_back(std::move(u));
        }
        next_ = next;
        records_ = std::move(records);
        pending_.clear();
        return true;
    }
    const char* name_cstr() const noexcept override { return "Unit register"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument, 0.f, .5f, "unit orders", sizeof(UnitOrder)};
        return {ToolPortKind::Return, 1.f, .5f, "unit receipts", sizeof(UnitReceipt)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        while (!pending_.empty() && ports.can_publish(ports.host, 1, 1) &&
               ports.publish(ports.host, 1, &pending_.front(), sizeof(UnitReceipt)))
            pending_.erase(pending_.begin());
        // An order is read only while its receipt can leave on this turn.
        std::size_t used{};
        UnitOrder order{};
        while (pending_.empty() && ports.can_publish(ports.host, 1, 1) &&
               ports.consume(ports.host, 0, &order, sizeof(order), &used)) {
            if (used != sizeof(order)) continue;
            UnitReceipt receipt{order.ticket, 0, 0, {}};
            UnitRecord unit{field(order.object), field(order.make), field(order.model), field(order.version),
                            field(order.lot), field(order.batch), field(order.made_by), field(order.order), 0, order.made};
            if (unit.object.empty() || unit.object.find('@') != std::string::npos || !unit_token(unit.make) ||
                !unit_token(unit.model) || !unit_token(unit.version) || !unit_token(unit.lot) || !unit_token(unit.batch))
                receipt.result = 1;
            else if (records_.size() >= unit_book_capacity)
                receipt.result = 2;
            else {
                unit.serial = next_++;
                receipt.serial = unit.serial;
                put(receipt.code, unit_code(unit));
                records_.push_back(std::move(unit));
            }
            if (!ports.publish(ports.host, 1, &receipt, sizeof(receipt))) pending_.push_back(receipt);
        }
    }

private:
    std::uint64_t next_{1};
    std::vector<UnitRecord> records_;
    std::vector<UnitReceipt> pending_;
};
} // namespace

ITool* make_unit_register_row() { return new UnitRegisterRow(); }
} // namespace studio::machines

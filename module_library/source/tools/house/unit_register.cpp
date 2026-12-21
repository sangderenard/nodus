// The unit register row (house/unit_register.h).
#include "unit_register.h"
#include "row_settings.h"
#include "records_cabinet.h"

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

// The record a unit is in the records cabinet: its object's path with its unit segment, and every field.
CabinetRecordV1 cabinet_record(const UnitRecord& u, std::int64_t ticket) {
    CabinetRecordV1 r;
    r.ticket = ticket;
    r.kind = cabinet_unit;
    r.serial = u.serial;
    r.made = u.made;
    const std::string object = u.object + "@" + unit_code(u);
    cabinet_put(r.object, object);
    cabinet_put(r.make, u.make); cabinet_put(r.model, u.model); cabinet_put(r.version, u.version);
    cabinet_put(r.lot, u.lot); cabinet_put(r.batch, u.batch); cabinet_put(r.made_by, u.made_by); cabinet_put(r.order, u.order);
    return r;
}

class UnitRegisterRow final : public ITool {
public:
    UnitRegisterRow() { name_ports(); }
    const char* id_cstr() const noexcept override { return "unit_register"; }
    // Settings: the lanes, the book, its next serial and every record (magic 'UNIT', version 2; version 1 has no lanes).
    bool serialize(OutputArchive& out) const override { return UnitRegisterSettings{lanes_, next_, records_}.serialize(out); }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::uint32_t tag{}, version{}, lanes = 1;
        std::uint64_t next{}, n{};
        if (!r(tag)(version).ok || tag != house::magic("UNIT") || (version != 1 && version != 2) ||
            (version == 2 && (!r(lanes).ok || lanes < 1 || lanes > unit_register_max_lanes)) || !r(next)(n).ok ||
            next < 1 || n > unit_book_capacity)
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
        lanes_ = lanes;
        name_ports();
        next_ = next;
        records_ = std::move(records);
        pending_.assign(lanes, {});
        return true;
    }
    const char* name_cstr() const noexcept override { return "Unit register"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return int32_t(2 * lanes_ + 1); }
    ToolRowPort row_port(int32_t pin) const override {
        // the pin after the lanes: every unit issued, as a record for the records cabinet (cabinet_intake)
        if (pin == int32_t(2 * lanes_)) return {ToolPortKind::Return, 1.f, .95f, "units issued", sizeof(CabinetRecordV1)};
        const auto lane = std::uint32_t(pin / 2);
        const float y = (float(lane) + .5f) / float(lanes_);
        const auto& name = names_[std::size_t(pin)];
        if (pin % 2 == 0) return {ToolPortKind::Argument, 0.f, y, name.c_str(), sizeof(UnitOrder)};
        return {ToolPortKind::Return, 1.f, y, name.c_str(), sizeof(UnitReceipt)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        pending_.resize(lanes_);
        for (std::uint32_t lane = 0; lane < lanes_; ++lane) serve(ports, int(2 * lane), pending_[lane]);
        const int issued_pin = int(2 * lanes_);
        while (!issued_.empty()) {
            if (ports.can_publish(ports.host, issued_pin, 1) && ports.publish(ports.host, issued_pin, &issued_.front(), sizeof(CabinetRecordV1)))
                issued_.erase(issued_.begin());
            else if (ports.connected && !ports.connected(ports.host, issued_pin)) issued_.clear();   // nobody files them
            else break;
        }
    }

private:
    void name_ports() {
        names_.clear();
        for (std::uint32_t lane = 0; lane < lanes_; ++lane) {
            const std::string suffix = lane ? " " + std::to_string(lane) : std::string();
            names_.push_back("unit orders" + suffix);
            names_.push_back("unit receipts" + suffix);
        }
    }
    void serve(const ToolRowPortAccess& ports, int in, std::vector<UnitReceipt>& pending) {
        const int out = in + 1;
        while (!pending.empty() && ports.can_publish(ports.host, out, 1) &&
               ports.publish(ports.host, out, &pending.front(), sizeof(UnitReceipt)))
            pending.erase(pending.begin());
        // An order is read only while its receipt can leave on this turn.
        std::size_t used{};
        UnitOrder order{};
        while (pending.empty() && issued_.size() < 64 && ports.can_publish(ports.host, out, 1) &&
               ports.consume(ports.host, in, &order, sizeof(order), &used)) {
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
                issued_.push_back(cabinet_record(unit, order.ticket));
                records_.push_back(std::move(unit));
            }
            if (!ports.publish(ports.host, out, &receipt, sizeof(receipt))) pending.push_back(receipt);
        }
    }

    std::uint32_t lanes_{1};
    std::uint64_t next_{1};
    std::vector<UnitRecord> records_;
    std::vector<std::vector<UnitReceipt>> pending_ = std::vector<std::vector<UnitReceipt>>(1);
    std::vector<std::string> names_;
    std::vector<CabinetRecordV1> issued_;
};
} // namespace

ITool* make_unit_register_row() { return new UnitRegisterRow(); }
} // namespace studio::machines

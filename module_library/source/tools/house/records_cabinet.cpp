// The records cabinet's rows (house/records_cabinet.h): one duty each, on the drawers of their table.
#include "records_cabinet.h"
#include "field_mail.h"

#include "row_settings.h"
#include <iomanip>
#include <sstream>

namespace studio::machines {
namespace {

template <class T> bool publish(const ToolRowPortAccess& ports, int pin, const T& packet) {
    return ports.publish && ports.publish(ports.host, pin, &packet, sizeof(T)) != 0;
}
bool room(const ToolRowPortAccess& ports, int pin) {
    return !ports.can_publish || ports.can_publish(ports.host, pin, 1) != 0;
}

// A row of the cabinet. Without its table's object, or while the drawers hold no database, a row takes an empty turn
// (a BIOS row, formatting, is the one that makes the database).
class CabinetRow : public ITool {
public:
    CabinetRow(const char* id, const char* name, const char* tag) : id_(id), name_(name), tag_(tag) {}
    const char* id_cstr() const noexcept override { return id_; }
    const char* name_cstr() const noexcept override { return name_; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: a row with nothing to configure saves its magic and version (house::open_settings).
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w, tag32(), 1);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        return house::open_settings(r, tag32(), 1);
    }
    int32_t row_port_count() const override { return 0; }
    ToolRowPort row_port(int32_t) const override { return {}; }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        Drawers d;
        if (!d.open(context.object)) return;
        if (needs_database() && !d.formatted()) return;
        work(d, context);
    }

protected:
    virtual bool needs_database() const { return true; }
    virtual void work(Drawers&, ToolStackContext&) = 0;
    std::uint32_t tag32() const {
        return std::uint32_t(std::uint8_t(tag_[0])) | std::uint32_t(std::uint8_t(tag_[1])) << 8 |
               std::uint32_t(std::uint8_t(tag_[2])) << 16 | std::uint32_t(std::uint8_t(tag_[3])) << 24;
    }
    const char *id_, *name_, *tag_;
};

// A record into the next slot of the pipeline; false when no slot is free.
bool admit(Drawers& d, const CabinetRecord& r) {
    if (d.free_slots() <= 0) return false;
    CabinetSlot slot{};
    slot.rec = r;
    d.store_slot(d.s(s_admitted), slot);
    ++d.s(s_admitted);
    return true;
}

// A record into the drawers and indexes at once (the recovery's way, outside the slots). 0 stored, else a receipt result.
int file_now(Drawers& d, const CabinetRecord& r, std::uint64_t& rowid) {
    std::uint8_t enc[cabinet_max_encoded];
    const std::size_t len = cabinet_valid(r) ? cabinet_encode(r, enc, sizeof(enc)) : 0;
    if (!len) return 2;
    if (d.filed(r)) return 1;
    if (std::size_t(d.h(h_records)) >= d.index_capacity()) return 3;
    if (const int rc = d.page_append(enc, len, rowid)) return rc;
    d.index_record(r, rowid);
    ++(r.kind == cabinet_unit ? d.h(h_units) : d.h(h_stocks));
    return 0;
}

// ---- the database file -------------------------------------------------------------------------------------------
// A canvas save keeps a table's class (its layout) but not the values of its object's fields, so the cabinet's file is
// this row's saved settings: serialize writes the drawers as they stand (read from the table object the row last ran
// on), and deserialize holds what it read until the row's turn, when it puts every field back. The first BIOS row: on the
// turn the cabinet comes on it puts the drawers back before format and recover look at them; until then it keeps what it
// read, so a save of a cabinet that has not come on writes the file it was loaded with.
constexpr const char* kFileFields[] = {"header", "stage", "receipts", "slots", "journal", "data", "indexes", "active"};

class File final : public CabinetRow {
public:
    File() : CabinetRow("cabinet_file", "Cabinet: the database file", "CFIL") {}
    // Settings: the fields of the drawers, each its name and bytes (magic 'CFIL', version 1).
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        if (!house::open_settings(w, tag32(), 1)) return false;
        if (have_object_) {
            std::vector<std::pair<std::string, std::string>> fields;
            for (const char* name : kFileFields) {
                std::uint64_t count{};
                const char* storage{};
                const auto* data = static_cast<const char*>(object_.field(object_.host, name, &count, &storage));
                if (!data || !storage) { fields.clear(); break; }
                fields.emplace_back(name, std::string(data, std::size_t(count) * (std::string(storage) == "int64" ? 8 : 1)));
            }
            if (!fields.empty()) { write(w, fields); return w.ok; }
        }
        write(w, blob_);
        return w.ok;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::uint64_t n{};
        if (!house::open_settings(r, tag32(), 1) || !r(n).ok || n > 64) return false;
        std::vector<std::pair<std::string, std::string>> fields;
        fields.resize(std::size_t(n));
        for (auto& [name, bytes] : fields) r(name)(bytes);
        if (!r.ok) return false;
        blob_ = std::move(fields);
        return true;
    }
private:
    static void write(house::Writer& w, const std::vector<std::pair<std::string, std::string>>& fields) {
        w(std::uint64_t(fields.size()));
        for (const auto& [name, bytes] : fields) w(name)(bytes);
    }
    bool needs_database() const override { return false; }
    void work(Drawers&, ToolStackContext&) override {}
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.object || !context.object->field) return;
        object_ = *context.object;
        have_object_ = true;
        if (blob_.empty()) return;
        // all or nothing: every field must be there, of the size it was saved at
        for (const auto& [name, bytes] : blob_) {
            std::uint64_t count{};
            const char* storage{};
            const auto* data = object_.field(object_.host, name.c_str(), &count, &storage);
            if (!data || !storage || std::size_t(count) * (std::string(storage) == "int64" ? 8 : 1) != bytes.size()) { blob_.clear(); return; }
        }
        for (const auto& [name, bytes] : blob_) {
            std::uint64_t count{};
            const char* storage{};
            std::memcpy(object_.field(object_.host, name.c_str(), &count, &storage), bytes.data(), bytes.size());
        }
        blob_.clear();
    }
    std::vector<std::pair<std::string, std::string>> blob_;   // read from a saved canvas, not yet put back
    ToolTableObject object_{};
    bool have_object_ = false;
};

// ---- BIOS ---------------------------------------------------------------------------------------------------------
class Format final : public CabinetRow {
public:
    Format() : CabinetRow("cabinet_format", "Cabinet: format drawers", "CFMT") {}
private:
    bool needs_database() const override { return false; }
    void work(Drawers& d, ToolStackContext&) override { if (!d.formatted()) d.format(); }
};

class Recover final : public CabinetRow {
public:
    Recover() : CabinetRow("cabinet_recover", "Cabinet: recover journal", "CRCV") {}
private:
    // Journal entries beyond what the pages hold were written ahead and never applied: apply them now, then move the
    // slot counters past them so the pipeline does not apply them twice.
    void work(Drawers& d, ToolStackContext&) override {
        if (d.h(h_journal_head) == d.h(h_journal_tail) || d.h(h_journal_seq) <= d.h(h_applied_seq)) return;
        std::int64_t last = d.h(h_applied_seq);
        d.journal_each([&](std::int64_t seq, const std::uint8_t* bytes, std::size_t len) {
            if (seq <= d.h(h_applied_seq)) return;
            CabinetRecord r;
            std::uint64_t rowid{};
            if (cabinet_decode(bytes, len, r)) file_now(d, r, rowid);
            last = std::max(last, seq);
        });
        d.h(h_applied_seq) = last;
        for (auto which : {s_journaled, s_applied, s_indexed}) d.s(which) = std::max(d.s(which), last);
        for (auto which : {s_encoded, s_admitted}) d.s(which) = std::max(d.s(which), last);
        d.journal_empty();
    }
};

class Load final : public CabinetRow {
public:
    Load() : CabinetRow("cabinet_load", "Cabinet: first power-on load", "CLOD") {}
    // Settings: the records the house starts with (magic 'CLOD', versions 1 and 2).
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::uint64_t n{};
        std::uint32_t tag{}, version{};
        if (!r(tag)(version)(n).ok || tag != house::magic("CLOD") || (version != 1 && version != 2) ||
            n > house::Reader::kMaxCount) return false;
        CabinetLoadSettings next;
        next.records.assign(std::size_t(n), CabinetRecord{});
        for (auto& rec : next.records) {
            if (version == 1) r(static_cast<CabinetRecordV1&>(rec));
            else r(rec);
        }
        if (!r.ok) return false;
        settings_ = std::move(next);
        return true;
    }
private:
    void work(Drawers& d, ToolStackContext&) override {
        if (d.h(h_loaded) == 1) return;
        cabinet_bulk_load(d, settings_.records);
        d.h(h_loaded) = 1;
    }
    CabinetLoadSettings settings_;
};

// ---- the work rows, in the table's order --------------------------------------------------------------------------
class Intake final : public CabinetRow {
public:
    Intake() : CabinetRow("cabinet_intake", "Cabinet: intake", "CINT") {}
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t) const override { return {ToolPortKind::Argument, 0.f, .5f, "records in", sizeof(CabinetRecordV1)}; }
private:
    void work(Drawers& d, ToolStackContext& context) override {
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        while (d.free_slots() > 0) {
            CabinetRecord r{};
            if (!ports.consume(ports.host, 0, &r, sizeof(r), &used)) break;
            if (used != sizeof(CabinetRecord) && used != sizeof(CabinetRecordV1)) continue;
            if (!cabinet_valid(r) || (d.legacy_slots() && r.stock.form_key[0])) {
                ++d.h(h_malformed);
                d.put_receipt({r.ticket, 2, r.serial, 0});
                continue;
            }
            admit(d, r);
        }
    }
};

class MillCert final : public CabinetRow {
public:
    MillCert() : CabinetRow("cabinet_mill_cert", "Cabinet: mill certificate", "MILL") {}
    // Settings: the mill's materials and stock forms (magic 'MILL', versions 1 and 2).
    bool serialize(OutputArchive& out) const override { return mill_.serialize(out); }
    bool deserialize(InputArchive& in) override { return mill_.deserialize(in); }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument, 0.f, .3f, "stock arrivals in", sizeof(StockArrival)};
        return {ToolPortKind::Argument, 0.f, .7f, "office stock arrivals", sizeof(FieldReport)};
    }
private:
    void certificate(Drawers& d, const StockArrival& a) {
        CabinetRecord r;
        if (!mill_certificate(mill_, a, r) || !cabinet_valid(r) || (d.legacy_slots() && r.stock.form_key[0])) {
            ++d.h(h_malformed);
            d.put_receipt({a.ticket, 2, 0, 0});
            return;
        }
        admit(d, r);
    }
    void work(Drawers& d, ToolStackContext& context) override {
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        while (d.free_slots() > 0) {
            StockArrival a{};
            if (!ports.consume(ports.host, 0, &a, sizeof(a), &used)) break;
            if (used != sizeof(a) && used != sizeof(StockArrivalV1)) continue;
            certificate(d, a);
        }
        // One purchase mailbox message is one complete arrival, from the Fabricator Server card.
        FieldReport report{};
        while (d.free_slots() > 0 && ports.consume(ports.host, 1, &report, sizeof(report), &used)) {
            if (used != sizeof(report) || report.kind != FieldReport::drained ||
                std::string(report.field.data(), 14) != "stock_arrivals" || report.length > report.text.size()) continue;
            std::istringstream line(std::string(report.text.data(), report.length));
            StockArrival a{};
            std::string material, heat, batch, form, object;
            line >> a.ticket >> std::quoted(material) >> std::quoted(heat) >> std::quoted(batch) >> a.quantity >> a.received >>
                std::quoted(form) >> std::quoted(object);
            if (!line || !cabinet_put(a.material, material) || !cabinet_put(a.heat, heat) || !cabinet_put(a.batch, batch) ||
                !cabinet_put(a.form_key, form) || !cabinet_put(a.object, object)) {
                ++d.h(h_malformed);
                d.put_receipt({a.ticket, 2, 0, 0});
                continue;
            }
            certificate(d, a);
        }
    }
    MillTable mill_;
};

class Encode final : public CabinetRow {
public:
    Encode() : CabinetRow("cabinet_encode", "Cabinet: record encoder", "CENC") {}
private:
    void work(Drawers& d, ToolStackContext&) override {
        for (; d.s(s_encoded) < d.s(s_admitted); ++d.s(s_encoded)) {
            auto slot = d.load_slot(d.s(s_encoded));
            slot.enc_len = cabinet_valid(slot.rec) ? std::uint32_t(cabinet_encode(slot.rec, slot.enc, sizeof(slot.enc))) : 0;
            slot.result = slot.enc_len ? 0 : 2;
            d.store_slot(d.s(s_encoded), slot);
        }
    }
};

class Journal final : public CabinetRow {
public:
    Journal() : CabinetRow("cabinet_journal", "Cabinet: journal", "CJNL") {}
private:
    // Append-only: every record is written here before it is applied. Once everything journaled is applied the journal
    // is checkpointed (emptied); a record that does not fit waits for the next turn.
    void work(Drawers& d, ToolStackContext&) override {
        if (d.s(s_applied) == d.s(s_journaled)) d.journal_empty();
        for (; d.s(s_journaled) < d.s(s_encoded); ++d.s(s_journaled)) {
            const auto slot = d.load_slot(d.s(s_journaled));
            if (slot.result == 0 && !d.journal_append(slot.enc, slot.enc_len, d.s(s_journaled) + 1)) return;
        }
    }
};

class Insert final : public CabinetRow {
public:
    Insert() : CabinetRow("cabinet_insert", "Cabinet: page store insert", "CINS") {}
private:
    void work(Drawers& d, ToolStackContext&) override {
        for (; d.s(s_applied) < d.s(s_journaled); ++d.s(s_applied)) {
            const auto n = d.s(s_applied);
            auto slot = d.load_slot(n);
            if (slot.result == 0) {
                bool duplicate = d.filed(slot.rec);
                for (auto m = d.s(s_indexed); m < n && !duplicate; ++m) {       // filed this turn, not yet indexed
                    const auto other = d.load_slot(m);
                    duplicate = other.result == 0 && other.rec.kind == slot.rec.kind &&
                                (slot.rec.kind == cabinet_unit ? other.rec.serial == slot.rec.serial
                                                               : cabinet_text(other.rec.lot) == cabinet_text(slot.rec.lot));
                }
                if (duplicate) { slot.result = 1; ++d.h(h_duplicates); }
                else if (std::size_t(d.h(h_records)) >= d.index_capacity()) { slot.result = 3; ++d.h(h_full); }
                else if (const int rc = d.page_append(slot.enc, slot.enc_len, slot.rowid)) {
                    slot.result = rc;
                    if (rc == 3) ++d.h(h_full);
                } else
                    ++(slot.rec.kind == cabinet_unit ? d.h(h_units) : d.h(h_stocks));
            } else
                ++d.h(h_malformed);
            d.store_slot(n, slot);
            d.put_receipt({slot.rec.ticket, slot.result, slot.rec.serial, slot.result == 0 ? slot.rowid : 0});
            d.h(h_applied_seq) = n + 1;
        }
    }
};

class IndexRow final : public CabinetRow {
public:
    IndexRow() : CabinetRow("cabinet_index", "Cabinet: sorted indexes", "CIDX") {}
private:
    void work(Drawers& d, ToolStackContext&) override {
        for (; d.s(s_indexed) < d.s(s_applied); ++d.s(s_indexed)) {
            const auto slot = d.load_slot(d.s(s_indexed));
            if (slot.result == 0) d.index_record(slot.rec, slot.rowid);
        }
    }
};

class Query final : public CabinetRow {
public:
    Query() : CabinetRow("cabinet_query", "Cabinet: query", "CQRY") {}
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w, tag32(), legacy_ ? 1 : 2);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::uint32_t tag{}, version{};
        if (!r(tag)(version).ok || tag != tag32() || (version != 1 && version != 2)) return false;
        legacy_ = version == 1;
        return true;
    }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument, 0.f, .5f, "queries in", sizeof(CabinetQuery)};
        return {ToolPortKind::Return, 1.f, .5f, "answers out", std::uint32_t(legacy_ ? sizeof(CabinetAnswerV1) : sizeof(CabinetAnswer))};
    }
private:
    bool legacy_{false};
    void answer(const ToolRowPortAccess& ports, const CabinetAnswer& a) const {
        if (legacy_) {
            CabinetAnswerV1 old{a.ticket, a.result, a.index, a.total, static_cast<const CabinetRecordV1&>(a.record)};
            publish(ports, 1, old);
        } else publish(ports, 1, a);
    }
    void work(Drawers& d, ToolStackContext& context) override {
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        auto a = d.load_active();
        for (;;) {
            if (!a.live) {
                if (!room(ports, 1)) break;
                CabinetQuery q;
                std::size_t used{};
                if (!ports.consume(ports.host, 0, &q, sizeof(q), &used)) break;
                if (used != sizeof(q)) continue;
                a = ActiveQuery{};
                a.query = q;
                std::size_t which{};
                std::uint64_t lo{}, hi{};
                if (!d.query_plan(q, which, lo, hi)) {
                    CabinetAnswer refused;
                    refused.ticket = q.ticket;
                    refused.result = 2;
                    answer(ports, refused);
                    continue;
                }
                a.live = 1;
                a.position = d.index_lower(which, lo);
                ++d.h(h_queries);
            }
            std::size_t which{};
            std::uint64_t lo{}, hi{};
            d.query_plan(a.query, which, lo, hi);
            const std::uint32_t limit = a.query.limit == 0 ? 64 : std::min<std::uint32_t>(a.query.limit, 4096);
            while (a.live) {
                if (!room(ports, 1)) { d.store_active(a); return; }
                CabinetAnswer answer;
                answer.ticket = a.query.ticket;
                bool found = false;
                if (a.position < d.index_size(which) && a.emitted < limit) {
                    const auto e = d.index_at(which, std::size_t(a.position));
                    if (e.key <= hi) {
                        ++a.position;
                        found = true;
                        CabinetRecord r;
                        if (!d.page_read(e.rowid, r) || !Drawers::matches(a.query, r)) continue;
                        answer.result = 0;
                        answer.index = a.emitted++;
                        answer.record = r;
                        this->answer(ports, answer);
                    }
                }
                if (!found) {
                    answer.result = 1;
                    answer.index = a.emitted;
                    this->answer(ports, answer);
                    a.live = 0;
                }
            }
        }
        d.store_active(a);
    }
};

class Receipt final : public CabinetRow {
public:
    Receipt() : CabinetRow("cabinet_receipt", "Cabinet: receipts", "CRCT") {}
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t) const override { return {ToolPortKind::Return, 1.f, .5f, "receipts out", sizeof(CabinetReceipt)}; }
private:
    void work(Drawers& d, ToolStackContext& context) override {
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        CabinetReceipt r;
        while (d.peek_receipt(r)) {
            if (room(ports, 0) && publish(ports, 0, r)) d.pop_receipt();
            else if (ports.connected && !ports.connected(ports.host, 0)) d.pop_receipt();   // nobody reads them: drop
            else break;
        }
    }
};

} // namespace

ITool* make_cabinet_file() { return new File; }
ITool* make_cabinet_format() { return new Format; }
ITool* make_cabinet_recover() { return new Recover; }
ITool* make_cabinet_load() { return new Load; }
ITool* make_cabinet_intake() { return new Intake; }
ITool* make_cabinet_mill_cert() { return new MillCert; }
ITool* make_cabinet_encode() { return new Encode; }
ITool* make_cabinet_journal() { return new Journal; }
ITool* make_cabinet_insert() { return new Insert; }
ITool* make_cabinet_index() { return new IndexRow; }
ITool* make_cabinet_query() { return new Query; }
ITool* make_cabinet_receipt() { return new Receipt; }
} // namespace studio::machines

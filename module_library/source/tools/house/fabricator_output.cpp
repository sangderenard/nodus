// The fabricator output row (house/fabricator_output.h).
#include "fabricator_output.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <map>
#include <optional>
#include <string_view>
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
inline void put(char* text, std::size_t n, const std::string& value) {
    std::memset(text, 0, n);
    std::memcpy(text, value.data(), std::min(value.size(), n - 1));
}
constexpr std::size_t held_edits_max = 4096;

class FabricatorOutputRow final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "fabricator_output"; }
    // Settings: FabricatorOutputSettings (magic 'FOUT', version 1).
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        FabricatorOutputSettings s;
        std::uint64_t n{}, k{};
        if (!house::open_settings(r, house::magic("FOUT"), 1) || !r(s.made_by)(s.marking)(s.clock_field)(s.ticket_base)(n).ok ||
            n > 4096)
            return false;
        for (std::uint64_t i = 0; i < n; ++i) {
            FabricatorProduct p;
            if (!r(p.key)(p.make)(p.model)(p.version)(p.lot)(p.revision).ok) return false;
            s.products.push_back(std::move(p));
        }
        if (!r(k).ok || k > 4096) return false;
        for (std::uint64_t i = 0; i < k; ++i) {
            FabricatorWatch w;
            if (!r(w.field)(w.lane)(w.product).ok) return false;
            s.watches.push_back(std::move(w));
        }
        if (s.made_by.size() >= sizeof(UnitOrder::made_by) || s.marking.size() >= sizeof(FabricatorMark::strategy) ||
            s.ticket_base > (std::uint64_t(1) << 62))
            return false;
        for (const auto& p : s.products)
            if (p.key.empty() || p.key.size() >= sizeof(FabricatorJobDone::product) || !unit_token(p.make) ||
                (p.model != "*" && !unit_token(p.model)) || !unit_token(p.version) || !unit_token(p.lot) ||
                p.revision.empty() || p.revision.find('\t') != std::string::npos ||
                p.revision.size() + 1 + sizeof(UnitReceipt::code) > sizeof(InventoryEdit::text))
                return false;
        for (const auto& w : s.watches)
            if (w.field.empty() || std::none_of(s.products.begin(), s.products.end(), [&](const auto& p) { return p.key == w.product; }))
                return false;
        s_ = std::move(s);
        reset();
        return true;
    }
    const char* name_cstr() const noexcept override { return "Fabricator output"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 7; }
    ToolRowPort row_port(int32_t pin) const override {
        switch (pin) {
        case 0: return {ToolPortKind::Argument, 0.f, .15f, "jobs done", sizeof(FabricatorJobDone)};
        case 1: return {ToolPortKind::Return, 1.f, .15f, "unit orders", sizeof(UnitOrder)};
        case 2: return {ToolPortKind::Argument, 0.f, .4f, "unit receipts", sizeof(UnitReceipt)};
        case 3: return {ToolPortKind::Return, 1.f, .4f, "inventory edits", sizeof(InventoryEdit)};
        case 4: return {ToolPortKind::Return, 1.f, .65f, "marks", sizeof(FabricatorMark)};
        case 5: return {ToolPortKind::Argument, 0.f, .85f, "clock", sizeof(ClockSample)};
        default: return {ToolPortKind::Argument, 0.f, .95f, "bend records", sizeof(BendRecord)};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        context.flow_taken = false;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};

        for (ClockSample sample{}; ports.consume(ports.host, 5, &sample, sizeof(sample), &used);)
            if (used == sizeof(sample) && std::isfinite(sample.seconds)) clock_ = sample.seconds;
        if (const auto* seconds = table_doubles(context, s_.clock_field.c_str()); seconds && std::isfinite(*seconds)) clock_ = *seconds;

        // The brake's bends since the last finished job.
        for (BendRecord bend{}; ports.consume(ports.host, 6, &bend, sizeof(bend), &used);)
            if (used == sizeof(bend)) {
                if (!bends_) first_stroke_ = bend.stroke;
                last_stroke_ = bend.stroke;
                bend_tool_ = field(bend.tool);
                ++bends_;
            }

        // Finished jobs the machine's own table counts: a counted lane rising.
        for (std::size_t w = 0; w < s_.watches.size(); ++w) {
            const auto value = lane(context, s_.watches[w]);
            if (!value) continue;
            if (!seeded_[w]) { seen_[w] = *value; seeded_[w] = 1; continue; }   // a count already there is not a new job
            const auto fresh = std::min<double>(std::floor(*value - seen_[w]), double(fabricator_batch_jobs_max));
            for (double i = 0; i < fresh; ++i) enqueue(s_.watches[w].product, {}, {}, {}, 1);
            if (*value > seen_[w]) seen_[w] = *value;
        }
        // Finished jobs the machine's job row reports.
        for (FabricatorJobDone done{}; ports.consume(ports.host, 0, &done, sizeof(done), &used);)
            if (used == sizeof(done))
                enqueue(field(done.product), field(done.model), field(done.lot), field(done.order),
                        std::min<std::uint64_t>(std::max<std::uint64_t>(done.count, 1), fabricator_batch_jobs_max));

        // Orders, while the register's lane has room.
        while (!jobs_.empty() && ports.can_publish(ports.host, 1, 1)) {
            const auto job = jobs_.front();
            const auto* product = find(job.product);
            const auto model = product ? (product->model == "*" ? job.model : product->model) : std::string();
            const auto lot = !job.lot.empty() ? job.lot : product ? product->lot : std::string();
            if (s_.made_by.empty() || !product || !unit_token(model) || !unit_token(lot)) { jobs_.pop_front(); ++refused_; continue; }
            UnitOrder order{};
            order.ticket = std::int64_t(s_.ticket_base + ++tickets_);
            order.made = clock_;
            put(order.object, s_.made_by + "/" + product->key);
            put(order.make, product->make);
            put(order.model, model);
            put(order.version, product->version);
            put(order.lot, lot);
            put(order.batch, std::to_string(job.batch));
            put(order.made_by, s_.made_by);
            put(order.order, job.order.empty() ? "job-" + std::to_string(job.batch) : job.order);
            if (!ports.publish(ports.host, 1, &order, sizeof(order))) break;
            inflight_.emplace(order.ticket, Issued{job, field(order.object), order.made});
            jobs_.pop_front();
        }

        // Receipts: each is the part, put into the inventory with the unit code, and its mark.
        for (UnitReceipt receipt{}; ports.consume(ports.host, 2, &receipt, sizeof(receipt), &used);) {
            if (used != sizeof(receipt)) continue;
            const auto found = inflight_.find(receipt.ticket);
            if (found == inflight_.end()) continue;           // another machine's, or none of ours
            const auto issued = std::move(found->second);
            inflight_.erase(found);
            if (receipt.result != 0) { ++refused_; continue; }
            const auto* product = find(issued.job.product);
            const auto code = field(receipt.code);
            InventoryEdit edit{};
            edit.kind = InventoryEdit::append;
            put(edit.text.data(), sizeof(edit.text), product->revision + "\t" + code);
            if (edits_.size() >= held_edits_max) { edits_.pop_front(); ++dropped_; }
            edits_.push_back(edit);
            FabricatorMark mark{};
            mark.ticket = receipt.ticket;
            mark.serial = receipt.serial;
            mark.made = issued.made;
            put(mark.strategy, s_.marking);
            put(mark.code, code);
            put(mark.object, issued.object);
            marks_.push_back(mark);
        }
        while (!edits_.empty() && ports.can_publish(ports.host, 3, 1) && ports.publish(ports.host, 3, &edits_.front(), sizeof(InventoryEdit)))
            edits_.pop_front();
        // A mark nobody takes is not kept: the unit's record is the register's.
        while (!marks_.empty()) {
            if (!ports.can_publish(ports.host, 4, 1) || !ports.publish(ports.host, 4, &marks_.front(), sizeof(FabricatorMark))) ++dropped_;
            marks_.pop_front();
        }
    }

private:
    struct Job { std::string product, model, lot, order; std::uint64_t batch{}; };
    struct Issued { Job job; std::string object; double made{}; };

    void reset() {
        seen_.assign(s_.watches.size(), 0.);
        seeded_.assign(s_.watches.size(), 0);
        jobs_.clear();
        bends_ = 0;
        inflight_.clear();
        edits_.clear();
        marks_.clear();
    }
    void enqueue(const std::string& product, const std::string& model, const std::string& lot, const std::string& order,
                 std::uint64_t pieces) {
        const auto batch = ++batches_;
        auto document = order;
        if (document.empty() && bends_) {
            document = "stroke-" + std::to_string(first_stroke_) + (last_stroke_ > first_stroke_ ? "-" + std::to_string(last_stroke_) : std::string()) +
                       ":" + bend_tool_;
            document.resize(std::min(document.size(), sizeof(UnitOrder::order) - 1));
            bends_ = 0;
        }
        for (std::uint64_t i = 0; i < pieces; ++i) jobs_.push_back({product, model, lot, document, batch});
    }
    const FabricatorProduct* find(const std::string& key) const {
        const auto at = std::find_if(s_.products.begin(), s_.products.end(), [&](const auto& p) { return p.key == key; });
        return at == s_.products.end() ? nullptr : &*at;
    }
    // The count in a lane of a table field: float64 values, int32 or int64 counts (the fabricator server's `completed` is
    // an int32), or the doubles a byte field holds.
    static std::optional<double> lane(const ToolStackContext& context, const FabricatorWatch& watch) {
        if (!context.object || !context.object->field) return {};
        std::uint64_t count{};
        const char* kind{};
        auto* data = static_cast<const char*>(context.object->field(context.object->host, watch.field.c_str(), &count, &kind));
        if (!data || !kind) return {};
        const std::string_view storage(kind);
        if (storage == "int32" || storage == "int64") {
            if (watch.lane >= count) return {};
            if (storage == "int32") { std::int32_t v{}; std::memcpy(&v, data + std::size_t(watch.lane) * 4, 4); return double(v); }
            std::int64_t v{};
            std::memcpy(&v, data + std::size_t(watch.lane) * 8, 8);
            return double(v);
        }
        const std::uint64_t doubles = storage == "float64" ? count : storage == "uint8" ? count / 8 : 0;
        if (watch.lane >= doubles) return {};
        double value{};
        std::memcpy(&value, data + std::size_t(watch.lane) * 8, 8);
        return std::isfinite(value) ? std::optional<double>(value) : std::nullopt;
    }

    FabricatorOutputSettings s_;
    std::vector<double> seen_;
    std::vector<char> seeded_;
    std::deque<Job> jobs_;
    std::map<std::int64_t, Issued> inflight_;
    std::deque<InventoryEdit> edits_;
    std::deque<FabricatorMark> marks_;
    std::uint64_t batches_{}, tickets_{}, refused_{}, dropped_{};
    std::uint64_t bends_{}, first_stroke_{}, last_stroke_{};   // the bend records since the last finished job
    std::string bend_tool_;
    double clock_{};
};
} // namespace

ITool* make_fabricator_output() { return new FabricatorOutputRow(); }
} // namespace studio::machines

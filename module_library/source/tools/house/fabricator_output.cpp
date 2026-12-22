// The fabricator output row (house/fabricator_output.h).
#include "fabricator_output.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <map>
#include <optional>
#include <set>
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
    // FOUT v1 has no authored pickup bindings.
    bool serialize(OutputArchive& out) const override {
        auto saved = s_;
        saved.pending_bends.assign(bends_.begin(), bends_.end());
        saved.pending_edits.assign(edits_.begin(), edits_.end());
        saved.seen = seen_;
        saved.seeded = seeded_;
        saved.pending_jobs.assign(jobs_.begin(),jobs_.end());
        for (const auto& [ticket,job] : inflight_) saved.pending_jobs.push_back(job);
        return saved.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        FabricatorOutputSettings s;
        std::uint64_t n{}, k{};
        std::uint32_t magic{},version{};
        if (!r(magic)(version).ok || magic != house::magic("FOUT") || version < 1 || version > 6 ||
            !r(s.made_by)(s.marking)(s.clock_field)(s.ticket_base)(n).ok ||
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
            if (version >= 2 && !r(w.recipe).ok) return false;
            s.watches.push_back(std::move(w));
        }
        if (version >= 2) {
            if (!r(s.bends_per_job)(k).ok || k > house::Reader::kMaxCount) return false;
            std::set<std::string> recipes;
            for (std::uint64_t i = 0; i < k; ++i) {
                FabricatorPickup p;
                if (!r(p.recipe)(p.revision)(p.index).ok || p.index < 0 || p.recipe.empty() ||
                    !recipes.insert(p.recipe).second || p.revision.find('\t') != std::string::npos ||
                    p.revision.size()+1+sizeof(UnitReceipt::code) > sizeof(InventoryEdit::text)) return false;
                s.pickups.push_back(std::move(p));
            }
        }
        if (version >= 3) {
            std::uint8_t sends{}, receives{};
            if (!r(sends)(receives)(s.batches)(s.tickets)(s.blanks)(s.pending_bends)(s.pending_edits).ok ||
                sends+receives > 1) return false;
            s.forwards_blanks = sends;
            s.receives_blanks = receives;
            for (const auto& blank : s.blanks)
                if (!blank.serial || !unit_token(field(blank.lot))) return false;
        }
        if (version >= 4) {
            if (!r(s.seen)(s.seeded)(k).ok || k > house::Reader::kMaxCount ||
                s.seen.size() != s.seeded.size() || (!s.seen.empty() && s.seen.size() != s.watches.size())) return false;
            std::set<std::int64_t> tickets;
            for (std::uint64_t i=0; i<k; ++i) {
                FabricatorPendingJob j;
                if (!r(j.product)(j.model)(j.lot)(j.order)(j.batch)(j.recipe)(j.parent)(j.ticket)(j.object)(j.made).ok ||
                    !std::isfinite(j.made) || j.ticket < 0 || (j.ticket && (!tickets.insert(j.ticket).second ||
                    std::none_of(s.products.begin(),s.products.end(),[&](const auto& p){return p.key==j.product;})))) return false;
                s.pending_jobs.push_back(std::move(j));
            }
        }
        if (version >= 5) {
            if (!r(k).ok || k > s.batches || k > unit_book_capacity) return false;
            std::set<std::uint64_t> used;
            for (const auto& blank : s.blanks) if (!used.insert(blank.serial).second) return false;
            for (std::uint64_t i=0; i<k; ++i) {
                FormingRecord record;
                if (!r(record.blank)(record.batch)(record.strokes).ok ||
                    !record.blank.serial || !unit_token(field(record.blank.lot)) || !used.insert(record.blank.serial).second ||
                    !record.batch || record.batch > s.batches || record.strokes.empty() ||
                    (s.bends_per_job && record.strokes.size()!=s.bends_per_job)) return false;
                s.forming.push_back(std::move(record));
            }
        }
        if (version >= 6) {
            std::uint8_t certifies{}, certified{};
            if (!r(certifies)(s.selected_blank)(certified)(s.unfit_blanks).ok || certifies>1 || certified>1 ||
                (certifies&&!s.receives_blanks) || (certified&&!s.selected_blank) ||
                (!certifies&&(s.selected_blank||certified||!s.unfit_blanks.empty()))) return false;
            s.certifies_blanks=certifies;
            s.selected_certified=certified;
            const auto held=[&](std::uint64_t serial){return std::ranges::any_of(s.blanks,[&](const auto& b){return b.serial==serial;});};
            if (s.selected_blank&&!held(s.selected_blank)) return false;
            std::set<std::uint64_t> unfit;
            for (const auto serial:s.unfit_blanks)
                if (!held(serial)||serial==s.selected_blank||!unfit.insert(serial).second) return false;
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
    int32_t row_port_count() const override { return s_.certifies_blanks ? 11 : s_.receives_blanks ? 9 : s_.forwards_blanks ? 8 : 7; }
    ToolRowPort row_port(int32_t pin) const override {
        switch (pin) {
        case 0: return {ToolPortKind::Argument, 0.f, .15f, "jobs done", sizeof(FabricatorJobDone)};
        case 1: return {ToolPortKind::Return, 1.f, .15f, "unit orders", sizeof(UnitOrder)};
        case 2: return {ToolPortKind::Argument, 0.f, .4f, "unit receipts", sizeof(UnitReceipt)};
        case 3: return {ToolPortKind::Return, 1.f, .4f, "inventory edits", sizeof(InventoryEdit)};
        case 4: return {ToolPortKind::Return, 1.f, .65f, "marks", sizeof(FabricatorMark)};
        case 5: return {ToolPortKind::Argument, 0.f, .85f, "clock", sizeof(ClockSample)};
        case 7: return {ToolPortKind::Return, 1.f, .9f, "cover blanks", sizeof(SheetBlank)};
        case 8: return {ToolPortKind::Argument, 0.f, .9f, "cover stock", sizeof(SheetBlank)};
        case 9: return {ToolPortKind::Return, 1.f, .95f, "selected blank", sizeof(SheetBlank)};
        case 10: return {ToolPortKind::Argument, 0.f, .95f, "sheet certificate receipt", sizeof(SheetCertificateReceipt)};
        default: return {ToolPortKind::Argument, 0.f, .95f, "bend records", 0}; // the edge sets the version's record size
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
        for (BendRecord bend{}; ports.consume(ports.host, 6, &bend, sizeof(bend), &used); bend = {})
            if (used == sizeof(bend) || used == v2_bend_record_size || used == legacy_bend_record_size)
                bends_.push_back(bend);

        if (s_.receives_blanks) {
            const auto* folded = find("sheet/folded-case");
            auto* available = table_doubles(context,"available");
            const auto* completed = table_doubles(context,"completed");
            const auto watch = std::ranges::find_if(s_.watches,[](const auto& w) { return w.product=="sheet/folded-case"; });
            if (!available || !completed || !folded || !std::isfinite(*completed) || *completed<0. || watch==s_.watches.end()) {
                context.succeeded=false;
                return;
            }
            for (SheetBlank blank{}; ports.consume(ports.host,8,&blank,sizeof(blank),&used);) {
                if (used != sizeof(blank) || !blank.serial || !unit_token(field(blank.lot)) || !folded) {
                    context.succeeded = false;
                    return;
                }
                if (std::ranges::any_of(s_.blanks,[&](const auto& queued){return queued.serial==blank.serial;}) ||
                    std::ranges::any_of(s_.forming,[&](const auto& record){return record.blank.serial==blank.serial;}) ||
                    std::ranges::any_of(jobs_,[&](const auto& job){return job.parent==blank.serial;}) ||
                    std::ranges::any_of(inflight_,[&](const auto& entry){return entry.second.parent==blank.serial;})) continue;
                s_.blanks.push_back(blank);
            }
            // Keep all registered blanks under custody, including stock whose heat this brake cannot yet use.
            // Only blanks from its configured, certified heat authorize motion. A raw cutter count cannot do so.
            const auto processed=seen_[std::size_t(watch-s_.watches.begin())];
            if (s_.certifies_blanks) {
                for (SheetCertificateReceipt receipt{};ports.consume(ports.host,10,&receipt,sizeof(receipt),&used);) {
                    if (used!=sizeof(receipt)||receipt.accepted>1||receipt.blank.serial!=s_.selected_blank||s_.selected_certified) continue;
                    const auto selected=std::ranges::find(s_.blanks,s_.selected_blank,&SheetBlank::serial);
                    if (selected==s_.blanks.end()||field(receipt.blank.lot)!=field(selected->lot)) continue;
                    if (receipt.accepted) s_.selected_certified=true;
                    else {
                        s_.unfit_blanks.push_back(s_.selected_blank);
                        s_.selected_blank=0;
                    }
                }
                if (!s_.selected_blank&&ports.can_publish(ports.host,9,1)) {
                    const auto next=std::ranges::find_if(s_.blanks,[&](const auto& blank){
                        return std::ranges::find(s_.unfit_blanks,blank.serial)==s_.unfit_blanks.end();});
                    if (next!=s_.blanks.end()&&ports.publish(ports.host,9,&*next,sizeof(SheetBlank))) s_.selected_blank=next->serial;
                }
                *available=std::min(*completed,processed)+double(s_.selected_certified);
            } else {
                const auto usable=std::ranges::count_if(s_.blanks,[&](const auto& blank){return field(blank.lot)==folded->lot;});
                *available=std::min(*completed,processed)+double(usable);
            }
        }
        // Finished jobs the machine's own table counts: a counted lane rising.
        for (std::size_t w = 0; w < s_.watches.size(); ++w) {
            const auto value = lane(context, s_.watches[w]);
            if (!value) continue;
            if (!seeded_[w]) { seen_[w] = *value; seeded_[w] = 1; continue; }   // a count already there is not a new job
            const auto fresh = std::min<double>(std::floor(*value - seen_[w]), double(fabricator_batch_jobs_max));
            for (double i = 0; i < fresh; ++i) {
                // A certificate reply or the final stroke can still be in flight at job completion.
                if (bends_.size() < s_.bends_per_job) break;
                if (s_.receives_blanks) {
                    const auto* product=find(s_.watches[w].product);
                    if (!product) break;
                    const auto usable=std::ranges::find_if(s_.blanks,[&](const auto& blank){
                        return s_.certifies_blanks ? s_.selected_certified&&blank.serial==s_.selected_blank : field(blank.lot)==product->lot;});
                    if (usable==s_.blanks.end()) break;
                    const auto blank = *usable;
                    enqueue(s_.watches[w].product, {}, field(blank.lot), {}, 1, s_.watches[w].recipe,blank.serial);
                    s_.blanks.erase(usable);
                    if (s_.certifies_blanks) {s_.selected_blank=0;s_.selected_certified=false;}
                } else enqueue(s_.watches[w].product, {}, {}, {}, 1, s_.watches[w].recipe);
                ++seen_[w];
            }
        }
        // Finished jobs the machine's job row reports.
        for (FabricatorJobDone done{}; ports.consume(ports.host, 0, &done, sizeof(done), &used);)
            if (used == sizeof(done))
                enqueue(field(done.product), field(done.model), field(done.lot), field(done.order),
                        std::min<std::uint64_t>(std::max<std::uint64_t>(done.count, 1), fabricator_batch_jobs_max));

        // Orders, while the register's lane has room.
        while (!jobs_.empty() && ports.can_publish(ports.host, 1, 1)) {
            auto& job = jobs_.front();
            const auto* product = find(job.product);
            const auto model = product ? (product->model == "*" ? job.model : product->model) : std::string();
            const auto lot = !job.lot.empty() ? job.lot : product ? product->lot : std::string();
            if (s_.made_by.empty() || !product || !unit_token(model) || !unit_token(lot)) { jobs_.pop_front(); ++refused_; continue; }
            UnitOrder order{};
            order.ticket = std::int64_t(s_.ticket_base + ++s_.tickets);
            order.made = clock_;
            put(order.object, s_.made_by + (job.parent ? "/from-SN"+std::to_string(job.parent) : "") + "/" + product->key);
            put(order.make, product->make);
            put(order.model, model);
            put(order.version, product->version);
            put(order.lot, lot);
            put(order.batch, std::to_string(job.batch));
            put(order.made_by, s_.made_by);
            put(order.order, job.order.empty() ? "job-" + std::to_string(job.batch) : job.order);
            if (!ports.publish(ports.host, 1, &order, sizeof(order))) break;
            job.ticket = order.ticket;
            job.object = field(order.object);
            job.made = order.made;
            inflight_.emplace(order.ticket, std::move(job));
            jobs_.pop_front();
        }

        // Receipts: each is the part, put into the inventory with the unit code, and its mark.
        for (UnitReceipt receipt{}; edits_.size() < held_edits_max && ports.consume(ports.host, 2, &receipt, sizeof(receipt), &used);) {
            if (used != sizeof(receipt)) continue;
            const auto found = inflight_.find(receipt.ticket);
            if (found == inflight_.end()) continue;           // another machine's, or none of ours
            const auto issued = std::move(found->second);
            inflight_.erase(found);
            if (receipt.result != 0) { ++refused_; continue; }
            const auto* product = find(issued.product);
            const auto code = field(receipt.code);
            InventoryEdit edit{};
            edit.kind = InventoryEdit::append;
            auto revision = product->revision;
            for (const auto& pickup : s_.pickups) if (pickup.recipe == issued.recipe) {
                edit.kind = InventoryEdit::release;
                edit.index = pickup.index;
                if (!pickup.revision.empty()) revision = pickup.revision;
                break;
            }
            put(edit.text.data(), sizeof(edit.text), revision + "\t" + code);
            if (s_.forwards_blanks && product->key == "sheet/cover-blank") {
                SheetBlank blank{receipt.serial};
                put(blank.lot,issued.lot.empty() ? product->lot : issued.lot);
                s_.blanks.push_back(blank);
            } else edits_.push_back(edit);
            FabricatorMark mark{};
            mark.ticket = receipt.ticket;
            mark.serial = receipt.serial;
            mark.made = issued.made;
            put(mark.strategy, s_.marking);
            put(mark.code, code);
            put(mark.object, issued.object);
            marks_.push_back(mark);
        }
        while (s_.forwards_blanks && !s_.blanks.empty() && ports.can_publish(ports.host,7,1) &&
               ports.publish(ports.host,7,&s_.blanks.front(),sizeof(SheetBlank))) s_.blanks.erase(s_.blanks.begin());
        while (!edits_.empty() && ports.can_publish(ports.host, 3, 1) && ports.publish(ports.host, 3, &edits_.front(), sizeof(InventoryEdit)))
            edits_.pop_front();
        // A mark nobody takes is not kept: the unit's record is the register's.
        while (!marks_.empty()) {
            if (!ports.can_publish(ports.host, 4, 1) || !ports.publish(ports.host, 4, &marks_.front(), sizeof(FabricatorMark))) ++dropped_;
            marks_.pop_front();
        }
    }

private:
    void reset() {
        seen_ = std::move(s_.seen);
        seeded_ = std::move(s_.seeded);
        seen_.resize(s_.watches.size(), 0.);
        seeded_.resize(s_.watches.size(), 0);
        jobs_.clear();
        bends_.assign(s_.pending_bends.begin(),s_.pending_bends.end());
        s_.pending_bends.clear();
        inflight_.clear();
        for (auto& j : s_.pending_jobs) {
            if (j.ticket) inflight_.emplace(j.ticket,std::move(j));
            else jobs_.push_back(std::move(j));
        }
        s_.pending_jobs.clear();
        edits_.assign(s_.pending_edits.begin(),s_.pending_edits.end());
        s_.pending_edits.clear();
        marks_.clear();
    }
    void enqueue(const std::string& product, const std::string& model, const std::string& lot, const std::string& order,
                 std::uint64_t pieces, const std::string& recipe = {}, std::uint64_t parent = 0) {
        const auto batch = ++s_.batches;
        auto document = order;
        auto result_product = product;
        if (!bends_.empty()) {
            const auto count = s_.bends_per_job ? std::min<std::uint64_t>(s_.bends_per_job,bends_.size()) : bends_.size();
            const auto first = bends_.front().stroke;
            std::set<std::uint64_t> cracks;
            for (std::size_t i = 0; i < count; ++i) {
                const auto& b = bends_[i];
                if (b.cracked) cracks.insert(b.station ? b.station : i+1);
            }
            const auto last = bends_[count-1];
            if (parent) {
                auto& record=s_.forming.emplace_back();
                record.blank.serial=parent;
                put(record.blank.lot,lot);
                record.batch=batch;
                record.strokes.assign(bends_.begin(),bends_.begin()+std::ptrdiff_t(count));
            }
            bends_.erase(bends_.begin(),bends_.begin()+std::ptrdiff_t(count));
            if (!cracks.empty()) {
                std::string damage = "crack";
                for (const auto line : cracks) damage += "-" + std::to_string(line);
                for (std::uint64_t i = 0; i < pieces; ++i) {
                    for (std::size_t n = 1; n <= cracks.size()+1; ++n) {
                        const auto part = damage + "/" + std::to_string(n);
                        const auto history = part + ":" + std::to_string(first) + "-" + std::to_string(last.stroke) + ":" + field(last.tool);
                        jobs_.push_back({"sheet/cracked-blank", model, lot, order.empty() ? history : order, batch, recipe + "/" + part, parent});
                    }
                }
                return;
            }
            if (document.empty()) document = "stroke-" + std::to_string(first) +
                (last.stroke > first ? "-" + std::to_string(last.stroke) : std::string()) + ":" + field(last.tool);
        }
        for (std::uint64_t i = 0; i < pieces; ++i) jobs_.push_back({result_product, model, lot, document, batch, recipe, parent});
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
    std::deque<FabricatorPendingJob> jobs_;
    std::map<std::int64_t, FabricatorPendingJob> inflight_;
    std::deque<InventoryEdit> edits_;
    std::deque<FabricatorMark> marks_;
    std::uint64_t refused_{}, dropped_{};
    std::deque<BendRecord> bends_;
    double clock_{};
};
} // namespace

ITool* make_fabricator_output() { return new FabricatorOutputRow(); }
} // namespace studio::machines

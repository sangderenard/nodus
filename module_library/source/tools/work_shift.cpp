// work_shift: runs a chain of rows for its table and hands a stretch of it, bit by bit, to a row worker, here or on the far
// end of a link (row_worker.cpp). Ports: "in" and "out" carry the chain's tensors, "orders" and "results" the worker's
// records; "state" says how things stand (thirteen doubles, see State below).
//
// Which stretch: it measures what every row costs here and how many bytes stand between each two. It starts with the row
// that costs most and grows the stretch a row at a time, back along the chain to the point where the least data has to
// leave this machine, and forward to where the least comes back. A row joins once the worker has built it from its source.
//
// How much: a new stretch first proves itself: `proofs` items run on both sides and must agree. After that one item may be
// away at a time, and one more for every answer that comes in time; an answer that is late, missing or wrong halves that.
// An item with no room away runs here, so nothing waits for the far side, and one whose answer does not come is run here
// from the inputs that were kept. One item in 64 is still compared. Items leave in the order they came.
//
// Which items go (the route setting): route 0 sends one whenever there is room away. Route 1 sends it by expected wait: with
// n items of this run already kept here ahead of it, it would be done here after (n + 1) times what the stretch costs here,
// away after what an answer takes (which holds the trip), and it goes away when the first, times `lean`, is the longer. So
// with 5 ms here and 50 ms away the first ten of a burst run here and the eleventh goes. Until an answer has been measured
// a stretch proving itself behaves as in route 0. The row takes everything waiting on "in" each run, up to `pending`.
#include "row_program.h"
#include "row_chain.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <future>
#include <set>

namespace nodus::work {

class WorkShiftTool final : public ITool {
    using Clock = std::chrono::steady_clock;
    enum State { kFrom, kTo, kWindow, kAway, kSent, kAgreed, kLate, kWrong, kAwayMs, kHereMs, kWaiting, kRanHere, kSentAway, kStateSize };   // the last three: the last run that took items
public:
    ~WorkShiftTool() override { shutdown(); }
    const char* id_cstr() const noexcept override { return "nodus.work.shift"; }
    const char* name_cstr() const noexcept override { return "Work shift"; }
    ToolCaps caps() const override { return ToolCaps::None; }
    void initialize(const ToolInitContext& ctx) override {
        if (ctx.serialized_path && ctx.serialized_path[0]) { FileInputArchive in(ctx.serialized_path); if (in.ok()) deserialize(in); }
    }
    void shutdown() override {
        for (auto& i : items_) for (auto t : i.done) nodus_tensor_destroy(t);
        items_.clear(); rows_.clear(); known_.clear(); barred_.clear(); refused_ = false;
        opened_ = described_ = grew_back_ = false;
        from_ = to_ = 0; window_ = away_ms_ = pack_ms_ = 0; proofs_ = wrong_ = since_check_ = 0; proved_ = 0;
        for (auto& s : state_) s = 0;
    }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        WorkShiftSettings s;
        if (!s.deserialize(in)) return false;
        // The same stretch with another route or lean keeps what it has learned: only those two numbers change.
        if (opened_ && s.same_stretch(settings_)) { settings_.route = s.route; settings_.lean = s.lean; return true; }
        shutdown();
        settings_ = std::move(s);
        return true;
    }
    int32_t port_count() const override { return 0; }
    ToolPortSpec port_spec(int32_t) const override { return {}; }
    int32_t row_port_count() const override { return 5; }
    ToolRowPort row_port(int32_t i) const override {
        if (i == 0) return {ToolPortKind::Argument, 0.f, .25f, "in", 8};
        if (i == 1) return {ToolPortKind::Return, 1.f, .25f, "out", 8};
        if (i == 2) return {ToolPortKind::Return, 1.f, .5f, "orders", 8};
        if (i == 3) return {ToolPortKind::Argument, 0.f, .5f, "results", 8};
        if (i == 4) return {ToolPortKind::Return, 1.f, .75f, "state", uint32_t(kStateSize * sizeof(double))};
        return {};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        const auto* ports = ctx.row_ports;
        if (!ports || !ports->consume || !ports->publish || settings_.rows.empty() || !open()) return;
        ports_ = ports; dt_ = ctx.dt;
        for (uint64_t h = 0; take(3, h); h = 0) { answered(link::tensor_of(h)); nodus_tensor_destroy(h); }
        arrange();
        const auto now = Clock::now();
        for (auto& i : items_) if (i.away && now > i.until) { ++state_[kLate]; slower(); here(i); }
        release();
        size_t waiting = 0, kept = 0, sent = 0;
        for (uint64_t h = 0; items_.size() < settings_.pending && take(0, h); h = 0) {
            ++waiting;
            const Where where = accept(h, kept);
            if (where == Where::Here) ++kept; else if (where == Where::Away) ++sent;
            release();
        }
        if (waiting) { state_[kWaiting] = double(waiting); state_[kRanHere] = double(waiting - sent); state_[kSentAway] = double(sent); }
        report();
        ports_ = nullptr;
    }

private:
    struct Item {
        uint64_t id = 0;
        size_t from = 0, to = 0;
        bool away = false, check = false, bad = false;
        std::vector<uint64_t> done;                           // what the chain left, once it is through
        std::vector<TensorBytes> kept, here;                  // the stretch's inputs, and what it made here
        Clock::time_point sent{}, until{};
    };
    struct Known {                                            // a row, as the worker knows it
        std::future<std::pair<RowParcel, std::string>> packing;
        RowParcel parcel;
        uint64_t key = 0, asked = 0;                          // asked: the order whose answer is awaited
        bool sent_source = false, there = false;
        Clock::time_point when{};
    };
    bool take(int pin, uint64_t& h) const { size_t n = 0; return ports_->consume(ports_->host, pin, &h, sizeof(h), &n) && n == sizeof(h) && h; }
    bool order(const WorkItem& w) const {
        const uint64_t h = link::handle_of(bytes_tensor(link::encode_work(w)));
        if (h && ports_->publish(ports_->host, 2, &h, sizeof(h))) return true;
        if (h) nodus_tensor_destroy(h);
        return false;
    }
    bool open() {
        if (opened_ || refused_) return opened_;
        const size_t n = settings_.rows.size();
        for (const auto& r : settings_.rows) {
            std::string why;
            auto row = CarriedRow::open(r.library, r.settings, why);
            if (!row) { std::fprintf(stderr, "[work shift] %s: %s\n", r.name.c_str(), why.c_str()); rows_.clear(); refused_ = true; return false; }
            rows_.push_back(std::move(row));
        }
        cost_.assign(n, 0); runs_.assign(n, 0); bytes_.assign(n + 1, 0);
        known_.clear();
        for (size_t k = 0; k < n; ++k) known_.emplace_back();
        return opened_ = true;
    }
    // Rows [from, to) here, on `stack`; what they cost and what stands between them is measured.
    bool run(std::vector<uint64_t>& stack, size_t from, size_t to) {
        const auto weigh = [&](size_t at) {
            double b = 0;
            for (const auto t : stack) { NodusTensorDesc d{}; if (nodus_tensor_describe(t, &d) == NODUS_OK) b += double(d.total_bytes) + 64; }
            bytes_[at] += (b - bytes_[at]) * (bytes_[at] > 0 ? .1 : 1.);
        };
        if (from < to) weigh(from);
        for (size_t i = from; i < to; ++i) {
            const auto began = Clock::now();
            if (!rows_[i]->run(stack, dt_)) return false;
            const double ms = std::chrono::duration<double, std::milli>(Clock::now() - began).count();
            cost_[i] += (ms - cost_[i]) * (runs_[i]++ ? .1 : 1.);
            weigh(i + 1);
        }
        return true;
    }
    static std::vector<TensorBytes> read(const std::vector<uint64_t>& stack) { std::vector<TensorBytes> v; for (const auto t : stack) v.push_back(link::tensor_of(t)); return v; }
    static std::vector<uint64_t> made(const std::vector<TensorBytes>& v) { std::vector<uint64_t> s; for (const auto& t : v) s.push_back(link::handle_of(t)); return s; }
    static void drop(std::vector<uint64_t>& s) { for (const auto t : s) nodus_tensor_destroy(t); s.clear(); }

    enum class Where { Here, Away };
    // `kept`: how many of this run's items were already kept here ahead of this one.
    Where accept(uint64_t h, size_t kept) {
        size_t away = 0;
        for (const auto& x : items_) away += x.away;
        items_.emplace_back();
        Item& i = items_.back();
        i.id = ++last_; i.from = from_; i.to = to_;
        std::vector<uint64_t> stack{h};
        const bool ready = to_ > from_ && stretch_there(from_, to_);
        const bool proving = ready && proofs_ < settings_.proofs;
        const bool goes = ready && (proving ? away == 0 : worth() && double(away) < window_ && sooner_away(kept));
        if (!goes) { finish(i, stack, run(stack, 0, rows_.size())); return Where::Here; }
        if (!run(stack, 0, i.from)) { finish(i, stack, false); return Where::Here; }
        const auto began = Clock::now();
        i.kept = read(stack);
        WorkItem w;
        w.id = i.id; w.definition = kRunRows;
        RowProgram p;
        for (size_t k = i.from; k < i.to; ++k) p.rows.push_back({known_[k].key, settings_.rows[k].settings});
        w.inputs.push_back(bytes_tensor(encode_program(p)));
        for (const auto& t : i.kept) w.inputs.push_back(t);
        const bool sent = order(w);
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - began).count();
        pack_ms_ += (ms - pack_ms_) * (pack_ms_ > 0 ? .1 : 1.);
        if (!sent) { finish(i, stack, run(stack, i.from, rows_.size())); return Where::Here; }
        ++state_[kSent];
        i.away = true; i.check = proving || ++since_check_ >= 64;
        i.sent = Clock::now();
        i.until = i.sent + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(away_ms_ > 0 ? std::max(250., 4 * away_ms_) : 10000.));
        if (i.check) {
            since_check_ = 0;
            if (run(stack, i.from, i.to)) i.here = read(stack);
            else i.bad = true;
        }
        drop(stack);
        return Where::Away;
    }
    void finish(Item& i, std::vector<uint64_t>& stack, bool good) {
        if (!good) drop(stack);                               // a row refused this item: it leaves nothing, as in a table
        i.done = std::move(stack); i.away = false; i.kept.clear(); i.here.clear();
    }
    // The stretch, and what follows it, from what was kept.
    void here(Item& i) {
        if (i.bad) { std::vector<uint64_t> none; finish(i, none, false); return; }
        auto stack = made(i.check ? i.here : i.kept);
        finish(i, stack, run(stack, i.check ? i.to : i.from, rows_.size()));
    }
    void release() {
        while (!items_.empty() && !items_.front().away) {
            auto& d = items_.front().done;
            size_t n = 0;
            while (n < d.size() && ports_->publish(ports_->host, 1, &d[n], sizeof(uint64_t))) ++n;
            d.erase(d.begin(), d.begin() + std::ptrdiff_t(n));
            if (!d.empty()) return;
            items_.pop_front();
        }
    }

    // ---- what the worker says ----
    void answered(const TensorBytes& t) {
        WorkOutputs out;
        if (t.dtype != NODUS_DTYPE_U8 || !link::decode_outputs(t.bytes, out) || !out.id) return;
        const std::string says(out.row_output.bytes.begin(), out.row_output.bytes.end());
        if (out.id == describe_id_) {
            if (out.status != kRowDone) return;
            const auto at = says.find("threads=");
            threads_ = at == std::string::npos ? 1 : std::clamp(std::atoi(says.c_str() + at + 8), 1, 4096);
            described_ = true;
            std::fprintf(stderr, "[work shift] a worker answers: %s\n", says.c_str());
            return;
        }
        for (size_t k = 0; k < known_.size(); ++k) if (known_[k].asked == out.id) {
            auto& r = known_[k];
            r.asked = 0;
            if (out.status == kRowDone) r.there = true;
            else if (out.status == kRowMissing && !r.sent_source) r.sent_source = true;   // its source goes next
            else bar(k, "the worker could not build it: " + says);
            return;
        }
        for (auto& i : items_) if (i.id == out.id) {
            if (!i.away) return;                              // it came too late, and was run here
            if (out.status == kRowMissing) {                  // the worker is another one, or lost its rows: ask again
                for (size_t k = i.from; k < i.to; ++k) known_[k].there = known_[k].sent_source = false;
                slower(); here(i); return;
            }
            std::vector<TensorBytes> got;
            const bool sound = out.status == kRowDone && decode_tensors(out.row_output.bytes, got);
            if (!sound || (i.check && !i.bad && !agree(i.here, got))) {
                ++state_[kWrong]; slower();
                if (i.from == from_ && i.to == to_) { proofs_ = 0; if (++wrong_ >= 2) { wrong_ = 0; shrink(); } }
                here(i); return;
            }
            const double ms = std::chrono::duration<double, std::milli>(Clock::now() - i.sent).count();
            away_ms_ += (ms - away_ms_) * (away_ms_ > 0 ? .1 : 1.);
            if (i.from == from_ && i.to == to_) {             // an answer for an earlier stretch proves nothing of this one
                if (i.check) { ++state_[kAgreed]; ++proofs_; wrong_ = 0; }
                ++proved_;
            }
            window_ = std::min(window_ < 1 ? 1. : window_ + 1. / window_, std::min(double(settings_.pending), threads_ * 4.));
            auto stack = made(got);
            finish(i, stack, run(stack, i.to, rows_.size()));
            return;
        }
    }
    bool agree(const std::vector<TensorBytes>& a, const std::vector<TensorBytes>& b) const {
        if (a.size() != b.size()) return false;
        for (size_t k = 0; k < a.size(); ++k) {
            if (a[k].dtype != b[k].dtype || a[k].shape != b[k].shape || a[k].bytes.size() != b[k].bytes.size()) return false;
            const auto close = [&](auto zero) {
                using T = decltype(zero);
                const size_t n = a[k].bytes.size() / sizeof(T);
                const T *x = reinterpret_cast<const T*>(a[k].bytes.data()), *y = reinterpret_cast<const T*>(b[k].bytes.data());
                double most = 0;
                for (size_t i = 0; i < n; ++i) if (std::isfinite(x[i])) most = std::max(most, std::abs(double(x[i])));
                for (size_t i = 0; i < n; ++i)
                    if (!(x[i] == y[i]) && !(std::isnan(x[i]) && std::isnan(y[i])) &&
                        !(std::abs(double(x[i]) - double(y[i])) <= settings_.tolerance * most)) return false;
                return true;
            };
            if (a[k].dtype == NODUS_DTYPE_F64 ? !close(0.) : a[k].dtype == NODUS_DTYPE_F32 ? !close(0.f) : a[k].bytes != b[k].bytes) return false;
        }
        return true;
    }
    void slower() { window_ = window_ > 2 ? window_ / 2 : 1; }

    // ---- which stretch ----
    bool stretch_there(size_t from, size_t to) const {
        if (!described_) return false;
        for (size_t k = from; k < to; ++k) if (!known_[k].there) return false;
        return true;
    }
    // Route 1: whether staying here behind `kept` others would take longer than the answer from away. Without a measured answer
    // there is nothing to weigh, and the item goes as route 0 has it.
    bool sooner_away(size_t kept) const {
        return settings_.route != 1 || away_ms_ <= 0 || double(kept + 1) * here_ms() * settings_.lean > away_ms_;
    }
    double here_ms() const { double ms = 0; for (size_t k = from_; k < to_; ++k) ms += cost_[k]; return ms; }
    // Handing an item over costs this machine its packing; a stretch that costs less than that is better kept.
    bool worth() const { return here_ms() > pack_ms_ && (settings_.patience_ms <= 0 || away_ms_ <= settings_.patience_ms); }
    void bar(size_t k, const std::string& why) {
        std::fprintf(stderr, "[work shift] %s stays here: %s\n", settings_.rows[k].name.c_str(), why.c_str());
        barred_.insert(k);
        if (k >= from_ && k < to_) { from_ = to_ = 0; proofs_ = 0; proved_ = 0; window_ = 0; }
    }
    void shrink() {                                           // the last row to join is the one to doubt
        if (to_ - from_ <= 1) { if (to_ > from_) bar(from_, "its results differ there"); return; }
        const size_t k = grew_back_ ? from_ : to_ - 1;
        barred_.insert(k);
        std::fprintf(stderr, "[work shift] %s stays here: results differ with it there\n", settings_.rows[k].name.c_str());
        if (grew_back_) ++from_; else --to_;
        proofs_ = 0; proved_ = 0; window_ = 0;
    }
    void arrange() {
        const size_t n = rows_.size();
        const auto now = Clock::now();
        if (!described_ && now >= next_ask_) {
            WorkItem w; w.id = describe_id_ = ++last_; w.definition = kDescribeWorker;
            order(w);
            next_ask_ = now + std::chrono::seconds(3);
        }
        if (!described_ || std::any_of(runs_.begin(), runs_.end(), [](uint64_t r) { return r < 3; })) return;
        if (from_ == to_) {
            size_t most = n;
            for (size_t k = 0; k < n; ++k) if (!barred_.count(k) && (most == n || cost_[k] > cost_[most])) most = k;
            if (most == n) return;
            from_ = most; to_ = most + 1; proofs_ = 0; proved_ = 0; window_ = 0;
        }
        // The cuts to grow towards: where least data crosses, no farther than a row that has to stay.
        size_t back = from_, ahead = to_, low = from_, high = to_;
        while (low > 0 && !barred_.count(low - 1)) { --low; if (bytes_[low] <= bytes_[back]) back = low; }
        while (high < n && !barred_.count(high)) { ++high; if (bytes_[high] <= bytes_[ahead]) ahead = high; }
        for (size_t k = back; k < ahead; ++k) fetch(k, now);
        // A row joins when the stretch as it is has proved itself, and the worker has the row.
        if (stretch_there(from_, to_) && proofs_ >= settings_.proofs) {
            const bool can_back = back < from_ && known_[from_ - 1].there, can_ahead = ahead > to_ && known_[to_].there;
            if (can_back || can_ahead) {
                grew_back_ = can_back;
                if (can_back) --from_; else ++to_;
                proofs_ = 0; proved_ = 0;
            }
        }
    }
    // Gets row k to the worker: its key first, in case it has it, then its source.
    void fetch(size_t k, Clock::time_point now) {
        auto& r = known_[k];
        if (r.there || barred_.count(k) || (r.asked && now - r.when < std::chrono::minutes(5))) return;
        if (!r.key) {
            if (!r.packing.valid()) {
                r.packing = std::async(std::launch::async, [repo = settings_.repo, version = settings_.rows[k].version] {
                    std::string why;
                    auto p = parcel_of_version(repo, version, why);
                    return std::make_pair(std::move(p), why);
                });
                return;
            }
            if (r.packing.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
            auto packed = r.packing.get();
            if (!packed.first.ok()) { bar(k, packed.second); return; }
            r.parcel = std::move(packed.first); r.key = r.parcel.key();
        }
        WorkItem w;
        w.id = ++last_; w.definition = kBuildRow;
        w.inputs.push_back(link::tensor1(NODUS_DTYPE_U64, std::vector<uint64_t>{r.key}));
        if (r.sent_source) w.inputs.push_back(bytes_tensor(r.parcel.encode()));
        if (order(w)) { r.asked = w.id; r.when = now; }
    }
    void report() {
        double away = 0;
        for (const auto& i : items_) away += i.away;
        state_[kFrom] = double(from_); state_[kTo] = double(to_); state_[kWindow] = window_;
        state_[kAway] = away; state_[kAwayMs] = away_ms_; state_[kHereMs] = here_ms();
        if (std::memcmp(state_, told_, sizeof(state_)) != 0 && ports_->publish(ports_->host, 4, state_, sizeof(state_))) std::memcpy(told_, state_, sizeof(state_));
    }

    WorkShiftSettings settings_;
    std::vector<std::unique_ptr<CarriedRow>> rows_;
    std::vector<double> cost_, bytes_;                        // ms of each row; bytes before each row, and after the last
    std::vector<uint64_t> runs_;
    std::deque<Known> known_;
    std::set<size_t> barred_;
    std::deque<Item> items_;
    const ToolRowPortAccess* ports_ = nullptr;
    double dt_ = 0, window_ = 0, away_ms_ = 0, pack_ms_ = 0, state_[kStateSize] = {}, told_[kStateSize] = {};
    uint64_t last_ = 0, describe_id_ = 0, proved_ = 0;
    size_t from_ = 0, to_ = 0;
    uint32_t proofs_ = 0, wrong_ = 0, since_check_ = 0;
    int threads_ = 1;
    bool opened_ = false, refused_ = false, described_ = false, grew_back_ = false;
    Clock::time_point next_ask_{};
};

}  // namespace nodus::work

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new nodus::work::WorkShiftTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* t) { delete t; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }

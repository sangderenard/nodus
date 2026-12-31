#pragma once
// Interactive graph reporting. The graph's own clock offers copied snapshots at its boundaries.
// A diagnostic-only thread formats and writes those bytes. It never sees or advances a graph.
#include "nodus_graph_dump.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <type_traits>
#include <utility>

namespace nodus::diagnostics {

class GraphRunReport {
public:
    using Clock = std::chrono::steady_clock;
    using Snapshot = canvas_hook::TimingSnapshot;
    using Connection = decltype(canvas_hook::TimingLink::connection);

    GraphRunReport(std::string path, std::string id, std::string label)
        : path_(std::move(path)), id_(std::move(id)), label_(std::move(label)) {
        // Record an unfinished session even if loading the graph later fails or is interrupted.
        latest_.store(std::make_shared<const Sample>(), std::memory_order_release);
        writer_ = std::thread([this] { write_loop(); });
    }
    ~GraphRunReport() { finish(false); }
    bool has_file() const { return !path_.empty(); }
    GraphRunReport(const GraphRunReport&) = delete;
    GraphRunReport& operator=(const GraphRunReport&) = delete;

    // Called by the graph scheduler before its first observed tick, for
    // either native stepped execution or its autonomous clock.
    bool start_clock(Clock::time_point now, uint64_t ticks = 0) {
        if (started_) return false;
        started_ = true;
        start_ = now;
        next_ = now;
        boundary_ = now;
        start_ticks_ = ticks;
        return true;
    }
    bool started() const { return started_; }
    Clock::time_point boundary() const { return boundary_; }
    bool due(Clock::time_point now, bool force = false) {
        boundary_ = now;
        if (!force && now < next_) return false;
        // Looks are spaced unevenly, never later than asked for, so that they do not fall in step with the graph; and by as
        // much as keeps them under a share of the time, whatever was asked for. With nobody looking they grow rarer.
        phase_ += .6180339887; phase_ -= std::floor(phase_);
        const auto gap = std::max(every_, std::min<Clock::duration>(std::chrono::nanoseconds(cost_ns_ * share), rarest));
        next_ = now + std::chrono::duration_cast<Clock::duration>(gap * (.75 + .25 * phase_));
        if (!window_ && !force) every_ = std::min<Clock::duration>(every_ * 2, rarest);
        return true;
    }
    // A named window over part of the run (the edge meter's): its own entry on the page, its table times and ticks
    // counted from its first sample. The same name in one run replaces its entry. While one is open the run's own
    // entry waits, so there is still one page write per sample.
    void begin_window(std::string name) { window_ = std::make_shared<Window>(); window_->name = std::move(name); every_ = usual; }
    void end_window() { window_.reset(); every_ = usual; }
    // How often a sample is taken while the window is open; a shorter wait begins at once.
    void window_every(Clock::duration every) {
        if (window_ && every < every_) next_ = std::min(next_, boundary_ + every);
        if (window_) every_ = every;
    }
    void offer(Snapshot snapshot, Clock::time_point now, uint64_t ticks) {
        const double seconds = std::chrono::duration<double>(now - start_).count();
        const uint64_t run_ticks = ticks - start_ticks_;
        cost_ns_ = std::min<uint64_t>(snapshot.observe_ns, 1000000000ull);
        const bool opens = window_ && !window_->opened;
        if (opens) { window_->opened = true; window_->seconds = seconds; window_->ticks = run_ticks; }
        for (auto& t : snapshot.tables) {
            const auto key = std::make_pair(t.head.canvas, t.head.module);
            const bool timed = (t.head.flags & canvas_hook::timing_table_measured) != 0;
            // Timing is lent and taken back, and counts on from where it was: the run's own entry has the times only of a
            // table that was timed all along,
            const auto all_along = timed_.try_emplace(key, timed).first;
            all_along->second = all_along->second && timed;
            if (!window_) {
                if (!all_along->second) { t.head.flags &= ~uint32_t(canvas_hook::timing_table_measured); t.head.runs = 0; t.head.wall_seconds = 0.; }
                continue;
            }
            // and a window's from the first sample that has this table timed.
            if (!timed) continue;
            const auto [was, first] = window_->tables.try_emplace(key, Began{t.head.uuid, t.head.runs, t.head.wall_seconds});
            if (!first && was->second.uuid != t.head.uuid) was->second = {t.head.uuid, t.head.runs, t.head.wall_seconds};
            t.head.runs -= std::min(t.head.runs, was->second.runs);
            t.head.wall_seconds = std::max(0., t.head.wall_seconds - was->second.seconds);
        }
        if (opens) return;
        std::erase_if(peers_, [&](const auto& p) { return Clock::now() - p.second.came > quiet; });
        auto sample = std::make_shared<const Sample>(Sample{std::move(snapshot),
            seconds - (window_ ? window_->seconds : 0.), run_ticks - (window_ ? window_->ticks : 0), window_ ? window_->name : "", peers_});
        // There is at most one waiting sample. A slow disk never queues up work on the clock
        // or causes it to wait. The writer retains the frame it has taken until its write completes.
        latest_.store(std::move(sample), std::memory_order_release);
        wake_.notify_one();
    }

    // A linked instance's snapshot (graph_peer.h), shown beside this graph's from the next page on. Its counters are taken
    // from the first one that came, over that instance's own clock: two hosts' ticks are not comparable. One that starts
    // its counting again, or whose graph changed, is measured from there. Quiet peers release their snapshot space.
    bool offer_peer(const std::string& name, Snapshot snapshot, house_load::GraphPeerLink link,
                    std::optional<Connection> play = {}) {
        // A late answer in a queue must not restore a seat the portal has disarmed.
        if (play && (*play == Connection{} || !link.via.empty())) return false;
        const auto at = peers_.find(name);
        // One this instance sees for itself, or already hears of from another, is not taken from here too.
        if (at != peers_.end() && !link.via.empty() && at->second.link.via != link.via && Clock::now() - at->second.came <= quiet) return true;
        const bool baseline = at == peers_.end() || !at->second.first || at->second.play != play ||
            !follows(*at->second.first, snapshot) || (at->second.last && !follows(*at->second.last, snapshot));
        const auto size = snapshot_bytes(snapshot);
        const auto retained = size + (baseline ? size : at->second.baseline_bytes);
        if (at == peers_.end() || at->second.retained_bytes != retained) {
            auto used = retained;
            const auto now = Clock::now();
            for (const auto& [other, held] : peers_)
                if (other != name && now - held.came <= quiet) used += held.retained_bytes;
            if (used > peer_snapshot_budget) return false;
        }
        auto& peer = peers_[name];
        if (baseline) {
            peer.first = std::make_shared<const Snapshot>(snapshot), peer.link_first = link;
            peer.baseline_bytes = size;
        }
        peer.retained_bytes = retained;
        peer.play = play;
        peer.last = std::make_shared<const Snapshot>(std::move(snapshot));
        peer.link = link;
        peer.came = Clock::now();
        return true;
    }
    void drop_peer(const std::string& name) { peers_.erase(name); }
    // The endpoint keeps its last connection during transport silence. Only
    // revocation, expiry, or reuse of this seat replaces that identity.
    void observe_play_seat(const std::string& name, int32_t table, const Connection& current) {
        const auto it = peers_.find(name);
        if (it != peers_.end() && it->second.link.here == table && it->second.play && *it->second.play != current)
            peers_.erase(it);
    }
    // How many peers there are now; the one at `which`, in name order, is put in `out`.
    // Those another passed on come after all this instance sees for itself. `except`: only the latter, and not the one whose
    // link's table here is that.
    int32_t peer(int32_t which, nodus::graph_peer::Peer& out, std::optional<int32_t> except = {}) {
        std::erase_if(peers_, [&](const auto& p) { return Clock::now() - p.second.came > quiet; });
        int32_t n = 0;
        for (const bool passed : {false, true}) {
            if (passed && except) break;
            for (const auto& [name, held] : peers_) {
                if (held.link.via.empty() == passed || (except && held.link.here == *except)) continue;
                if (n++ == which) out = {name, held.link, *held.last};
            }
        }
        return n;
    }

    // The latest reading as the page's data (nodus_graph_dump.h entry), with a number that is another for each; {0, null}
    // before the first. A report without a file is this alone.
    std::pair<uint64_t, std::shared_ptr<const std::string>> reading() const {
        std::lock_guard<std::mutex> lock(read_);
        return {version_, reading_};
    }

    // Only after the normal clock stop. This joins a diagnostic writer, never a graph scheduler.
    // If the process dies before finish, the last successfully replaced page says partial.
    void finish(bool complete) {
        if (!writer_.joinable()) return;
        finished_.store(complete ? 2 : 1, std::memory_order_release);
        wake_.notify_one();
        writer_.join();
    }

private:
    struct Peer {
        std::shared_ptr<const Snapshot> first, last;
        house_load::GraphPeerLink link_first, link;
        Clock::time_point came{};
        std::optional<Connection> play;
        size_t baseline_bytes{}, retained_bytes{};
    };
    // Cap retained work by graph size, so a browser with a few tables does
    // not consume the same report capacity as a large world.
    static constexpr size_t peer_snapshot_budget = 64u * 1024u * 1024u;
    static size_t snapshot_bytes(const Snapshot& snapshot) {
        const auto bytes = [](const auto& records) {
            return records.size() * sizeof(typename std::decay_t<decltype(records)>::value_type);
        };
        auto total = sizeof(Snapshot) + sizeof(Peer) + bytes(snapshot.canvases) + bytes(snapshot.tables) +
            bytes(snapshot.rows) + bytes(snapshot.edges) + bytes(snapshot.wires) + bytes(snapshot.edge_readings) +
            bytes(snapshot.wire_readings) + bytes(snapshot.canvas_meter_ns) + bytes(snapshot.links) +
            bytes(snapshot.kits) + bytes(snapshot.copies) + bytes(snapshot.units);
        for (const auto& table : snapshot.tables) total += table.name.size();
        for (const auto& row : snapshot.rows) total += row.name.size();
        for (const auto& kit : snapshot.kits)
            total += bytes(kit.tables) + bytes(kit.ends) + kit.name.size() + kit.peer.size() + kit.said.size();
        for (const auto& copy : snapshot.copies) total += copy.name.size() + copy.said.size();
        for (const auto& unit : snapshot.units)
            total += bytes(unit.members) + bytes(unit.holders) + bytes(unit.ports);
        total += snapshot.fusing.now.size() + bytes(snapshot.fusing.members);
        return total;
    }
    static constexpr Clock::duration quiet = std::chrono::seconds(30);
    std::map<std::string, Peer> peers_;   // the graph's own thread only; a sample carries shared copies to the writer
    struct Sample { Snapshot snapshot; double seconds{}; uint64_t ticks{}; std::string window; std::map<std::string, Peer> peers; };

    // The same graph, counted on from `was`.
    static bool follows(const Snapshot& was, const Snapshot& now) {
        if (now.header.monotonic_ns < was.header.monotonic_ns || now.canvases.size() != was.canvases.size() ||
            now.tables.size() != was.tables.size() || now.edges.size() != was.edges.size() || now.wires.size() != was.wires.size() ||
            now.edge_readings.size() != was.edge_readings.size() || now.wire_readings.size() != was.wire_readings.size()) return false;
        for (size_t i = 0; i < now.tables.size(); ++i)
            if (now.tables[i].name != was.tables[i].name || now.tables[i].head.runs < was.tables[i].head.runs) return false;
        for (size_t i = 0; i < now.edges.size(); ++i)
            if (std::memcmp(&now.edges[i], &was.edges[i], sizeof(now.edges[i]))) return false;
        for (size_t i = 0; i < now.edge_readings.size(); ++i) if (now.edge_readings[i].feeds < was.edge_readings[i].feeds) return false;
        for (size_t i = 0; i < now.wire_readings.size(); ++i) if (now.wire_readings[i].feeds < was.wire_readings[i].feeds) return false;
        return true;
    }
    static house_load::GraphPeer since(const std::string& name, const Peer& peer) {
        house_load::GraphPeer out{name, 0., 0, peer.link, *peer.last};
        const auto& was = *peer.first;
        auto& now = out.snapshot;
        out.seconds = double(now.header.monotonic_ns - was.header.monotonic_ns) * 1e-9;
        const auto less = [](auto& value, auto before) { value -= std::min(value, before); };
        out.ticks = now.ticks - std::min(now.ticks, was.ticks);
        for (size_t i = 0; i < out.link.counts.size(); ++i) less(out.link.counts[i], peer.link_first.counts[i]);
        for (auto& link : now.links) {
            const auto old = std::find_if(was.links.begin(), was.links.end(), [&](const auto& l) { return l.connection == link.connection; });
            if (old != was.links.end())
                for (size_t i = 0; i < link.counts.size(); ++i) less(link.counts[i], old->counts[i]);
        }
        for (size_t i = 0; i < now.tables.size(); ++i) {
            less(now.tables[i].head.runs, was.tables[i].head.runs);
            less(now.tables[i].head.wall_seconds, was.tables[i].head.wall_seconds);
        }
        const auto paths = [&](auto& readings, const auto& before) {
            for (size_t i = 0; i < readings.size(); ++i) {
                auto& r = readings[i]; const auto& b = before[i];
                less(r.feeds, b.feeds); less(r.writes, b.writes); less(r.reads, b.reads); less(r.bytes, b.bytes);
                less(r.refused, b.refused); less(r.dropped, b.dropped); less(r.occupancy_sum, b.occupancy_sum);
                less(r.full_ticks, b.full_ticks); less(r.turns, b.turns); less(r.several, b.several); less(r.left, b.left);
                less(r.found, b.found); less(r.taken, b.taken);
            }
        };
        paths(now.edge_readings, was.edge_readings);
        paths(now.wire_readings, was.wire_readings);
        for (size_t i = 0; i < now.canvas_meter_ns.size() && i < was.canvas_meter_ns.size(); ++i)
            less(now.canvas_meter_ns[i], was.canvas_meter_ns[i]);
        less(now.wires_meter_ns, was.wires_meter_ns);
        return out;
    }
    struct Began { decltype(canvas_hook::TimingTableHead{}.uuid) uuid{}; uint64_t runs{}; double seconds{}; };
    struct Window {
        std::string name;
        bool opened = false;
        double seconds{};
        uint64_t ticks{};
        std::map<std::pair<int32_t, int32_t>, Began> tables;   // at its start
    };
    std::shared_ptr<Window> window_;
    const std::string path_, id_, label_;
    Clock::time_point start_{}, next_{}, boundary_{};
    static constexpr Clock::duration usual = std::chrono::seconds(2);
    static constexpr Clock::duration rarest = std::chrono::seconds(64);
    static constexpr uint64_t share = 200;     // a look takes at most one part in this of the time
    Clock::duration every_ = usual;
    uint64_t cost_ns_{};                        // what the last look took of the graph's own thread
    double phase_{};
    std::map<std::pair<int32_t, int32_t>, bool> timed_;     // in every sample of the run so far
    uint64_t start_ticks_{};
    bool started_{};
    std::atomic<std::shared_ptr<const Sample>> latest_{};
    std::atomic<int> finished_{0};
    std::mutex wait_;
    std::condition_variable wake_;
    std::thread writer_;
    mutable std::mutex read_;
    uint64_t version_{uint64_t(std::chrono::system_clock::now().time_since_epoch().count())};   // of another run, never the same
    std::shared_ptr<const std::string> reading_;

    void write_loop() noexcept {
        std::shared_ptr<const Sample> last;
        bool warned = false, retry = false;
        for (;;) {
            const int finished = finished_.load(std::memory_order_acquire);
            auto next = latest_.exchange({}, std::memory_order_acq_rel);
            const bool changed = bool(next);
            if (changed) last = std::move(next);
            if ((changed || finished || retry) && last) {
                bool written = false;
                try {
                    std::vector<house_load::GraphPeer> peers;
                    for (const bool passed : {false, true})     // whoever passed one on is there before it
                        for (const auto& [name, peer] : last->peers) if (peer.link.via.empty() != passed) peers.push_back(since(name, peer));
                    const std::string id = last->window.empty() ? id_ : id_ + "/" + last->window;
                    auto entry = std::make_shared<const std::string>(house_load::GraphDump::snapshot_entry(id,
                        last->window.empty() ? label_ : last->window, finished == 2 || !last->window.empty(),
                                                                     last->seconds, last->ticks, last->snapshot, peers));
                    if (!entry->empty() && !path_.empty()) written = house_load::GraphDump::write_entry(path_.c_str(), id, *entry);
                    else written = !entry->empty();
                    if (!entry->empty()) { std::lock_guard<std::mutex> lock(read_); ++version_; reading_ = std::move(entry); }
                } catch (...) { /* Reporting cannot bring the graph down. */ }
                if (!written && !warned) {
                    std::fprintf(stderr, "Nodus graph report: cannot update %s; preserving previous checkpoint\n", path_.c_str());
                    warned = true;
                }
                if (written) warned = false;
                retry = !written;
            }
            if (finished) return;
            std::unique_lock<std::mutex> lock(wait_);
            // The notification does not take the clock's lock. A bounded polling wait also
            // covers a wakeup arriving between exchange and wait.
            wake_.wait_for(lock, retry ? std::chrono::milliseconds(250) : std::chrono::milliseconds(50), [this] {
                return latest_.load(std::memory_order_acquire) || finished_.load(std::memory_order_acquire);
            });
        }
    }
};

} // namespace nodus::diagnostics

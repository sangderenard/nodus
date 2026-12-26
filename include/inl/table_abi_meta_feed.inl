// Meta edges as listeners (included by src/table_abi.cpp after table_abi_edge_io.inl).
//
// A meta group "behaves like an edge" (GP_MetaGroup::fifo). Here it listens: once per scheduler tick
// (ThreadManager::run_loop, after the tick's rows have run) gp_table_meta_feed_tick appends one fixed-size record per
// member edge to the group FIFO. A record is an observation of the member's FIFO header (sequence numbers, occupancy,
// refusals); it never copies member data and nothing in this file writes to a member edge. The group FIFO is a ring that
// no reader holds back (it is never subscribed to by the feed), so it is drop-oldest in effect; if a consumer subscribes
// and lets it fill, the push is refused, counted in GP_MetaGroup::feed_refused, and the feed carries on.
// Record layout: include/table_abi.h (GP_MetaRecordWord).
#include <chrono>

namespace {

constexpr size_t kMetaFeedSlots = 1024;  // records kept per group FIFO

uint64_t meta_steady_ns() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

bool meta_feed_configure(GP_MetaGroup* mg) {
    if (!mg) return false;
    EdgeTensorFifo& f = mg->fifo;
    if (f.impl && f.impl->configured && f.impl->stride == GP_META_RECORD_WORDS && f.impl->elem_size == sizeof(uint64_t)) return true;
    try {
        f.configure(std::vector<int32_t>{GP_META_RECORD_WORDS}, kMetaFeedSlots, /*topk=*/0, sizeof(uint64_t));
    } catch (...) { return false; }
    return f.impl && f.impl->configured;
}

// Derive the distinct member ropes of the group from its vertices (caller holds feed_mu).
void meta_sync_members(GP_TableContext* ctx, GP_MetaGroup* mg) {
    if (mg->members_built_for == mg->vertices.size()) return;
    std::vector<GP_MetaGroup::MetaMember> next;
    for (const auto& v : mg->vertices) {
        uint64_t rid = v.rope_id;
        if (rid == 0ull && v.rope_idx >= 0 && static_cast<size_t>(v.rope_idx) < ctx->rope_ids.size()) rid = ctx->rope_ids[static_cast<size_t>(v.rope_idx)];
        if (rid == 0ull) continue;
        bool seen = false;
        for (const auto& m : next) if (m.rope_id == rid) { seen = true; break; }
        if (seen) continue;
        GP_MetaGroup::MetaMember m;
        m.rope_id = rid;
        for (const auto& old : mg->members) if (old.rope_id == rid) { m = old; break; }   // keep running deltas
        next.push_back(m);
    }
    mg->members = std::move(next);
    mg->members_built_for = mg->vertices.size();
}

// The table edge a persistent rope id names (rope_ids is indexed by table edge), -1 when the edge is gone.
int32_t meta_member_edge(GP_TableContext* ctx, GP_MetaGroup::MetaMember& m) {
    const size_t n = ctx->rope_ids.size();
    if (m.edge_idx >= 0 && static_cast<size_t>(m.edge_idx) < n && ctx->rope_ids[static_cast<size_t>(m.edge_idx)] == m.rope_id) return m.edge_idx;
    for (size_t i = 0; i < n; ++i) if (ctx->rope_ids[i] == m.rope_id) { m.edge_idx = static_cast<int32_t>(i); return m.edge_idx; }
    m.edge_idx = -1;
    return -1;
}

bool meta_read_ring_record(EdgeTensorFifo& f, uint64_t seq, uint64_t* out) {
    if (!f.impl || !f.impl->configured || f.impl->stride != GP_META_RECORD_WORDS || f.impl->elem_size != sizeof(uint64_t)) return false;
    const size_t slot = static_cast<size_t>(seq % static_cast<uint64_t>(f.impl->slots));
    if (f.impl->slot_seq[slot].load(std::memory_order_acquire) != seq + 1) return false;
    const size_t bytes = GP_META_RECORD_WORDS * sizeof(uint64_t);
    gp_mem_backend_handle_t sh = f.impl->storage_handle;
    if (!sh) return false;
    const gp_mem_backend_vtable_t* vt = gp_mem_backend_get_vtable(sh);
    if (vt && vt->copy_from_backend) {
        if (!vt->copy_from_backend(sh, slot * bytes, out, bytes)) return false;
    } else {
        void* m = gp_mem_backend_map_or_null(sh);
        if (!m) return false;
        std::memcpy(out, reinterpret_cast<const uint8_t*>(m) + slot * bytes, bytes);
        gp_mem_backend_unmap(sh);
    }
    return f.impl->slot_seq[slot].load(std::memory_order_acquire) == seq + 1;   // not overwritten while reading
}

// How far a reader got between two looks: what it was moved past, overwritten unread, it did not take. One that was not
// there at the last look may stand anywhere, so only what it is ahead by counts.
uint64_t meta_taken(bool reads, bool read_before, uint64_t was, uint64_t now, uint64_t dropped) {
    if (!reads) return 0;
    const uint64_t ahead = now >= was ? now - was : 0;
    // The writer moves the reader first and counts the drop after, so one look may see only the first: the next evens it.
    return read_before ? ahead - dropped : ahead - std::min(ahead, dropped);
}

// Counting what the reading table's runs take, from zero, or no longer.
void count_runs(EdgeTensorFifo::Impl& i, bool on) {
    auto& r = i.runs;
    if (on == r.on.load(std::memory_order_relaxed)) return;   // a joined wire's store is in two tables
    if (on) {
        for (auto* v : {&r.turns, &r.several, &r.left, &r.found, &r.taken}) v->store(0, std::memory_order_relaxed);
        r.most.store(0, std::memory_order_relaxed);
        r.run = r.held = r.got = 0;
    }
    r.on.store(on, std::memory_order_release);
}

void meter_mark_runs(GP_MetaGroup::MeterMark& mark, const EdgeTensorFifo::Impl& i) {
    mark.turns = i.runs.turns.load(std::memory_order_relaxed);
    mark.several = i.runs.several.load(std::memory_order_relaxed);
    mark.left = i.runs.left.load(std::memory_order_relaxed);
    mark.found = i.runs.found.load(std::memory_order_relaxed);
    mark.taken = i.runs.taken.load(std::memory_order_relaxed);
}

// One tick of the edge meter (caller holds feed_mu): the same FIFO header a member's record reads, kept as totals.
void edge_meter_feed(GP_TableContext* ctx, GP_MetaGroup* mg) {
    const size_t count = std::min(mg->totals.size(), ctx->edge_fifos.size());
    const auto* payload = ctx->payload_meter.load(std::memory_order_acquire);
    static const ValueTypeId tensor_type = ValueTypeRegistry::global().builtin(VT_ABSTRACT_TENSOR);
    for (size_t e = 0; e < count; ++e) {
        auto& t = mg->totals[e];
        auto& was = mg->marks[e];
        auto& f = ctx->edge_fifos[e];
        ++t.feeds;
        t.flags = 0;
        if (!f.impl) { t.flags = GP_META_FLAG_LOST; continue; }
        if (!f.impl->configured) continue;
        auto& i = *f.impl;
        t.flags = GP_META_FLAG_CONFIGURED;
        const uint64_t head = i.write_seq.load(std::memory_order_acquire);
        t.slots = static_cast<uint32_t>(i.limit);
        const uint64_t refused = i.refused_pushes.load(std::memory_order_relaxed);
        const uint64_t dropped = i.dropped_pushes.load(std::memory_order_relaxed);
        // A reseated wire is another FIFO, its counters from zero: the totals go on from what the old one had. One that is
        // listened to already is another table's too, and counts here from now on.
        const bool fresh = was.fifo != &i, counting = i.runs.on.load(std::memory_order_relaxed);
        if (fresh) {
            was = {};
            if (counting) { was.head = was.read = head; was.refused = refused; was.dropped = dropped; }
        }
        if (fresh || !counting) {
            count_runs(i, true);
            meter_mark_runs(was, i);
        }
        // The readers' table is walked only where something moved or is waiting: a quiet, drained edge costs a few loads.
        uint64_t read = head;
        const bool readers = (!fresh && was.readers && head == was.head && was.read == head) || f.slowest_reader(head, read);
        // A new contract starts the same FIFO's packets again from zero, and keeps what it refused and dropped.
        const bool again = head < was.head;
        const uint64_t written = again ? head : head - was.head, lost = dropped - was.dropped;
        t.writes += written;
        t.reads += meta_taken(readers, was.readers && !again, again ? 0 : was.read, read, lost);
        t.refused += refused - was.refused;
        t.dropped += lost;
        const auto runs_before = was;
        meter_mark_runs(was, i);
        t.turns += was.turns - runs_before.turns;
        t.several += was.several - runs_before.several;
        t.left += was.left - runs_before.left;   // may go down by one: a run seen half way
        t.found += was.found - runs_before.found;
        t.taken += was.taken - runs_before.taken;
        t.most = std::max(t.most, i.runs.most.load(std::memory_order_relaxed));
        was.head = head; was.read = read; was.refused = refused; was.dropped = dropped;
        was.fifo = &i; was.readers = readers;
        if (readers) t.flags |= GP_META_FLAG_READERS;
        t.occupancy = static_cast<uint32_t>(std::min<uint64_t>(head - read, i.slots));
        t.occupancy_sum += t.occupancy;
        if (t.occupancy >= t.slots) { ++t.full_ticks; t.flags |= GP_META_FLAG_FULL; }
        if (i.type_id == tensor_type && payload && e < payload->bytes.size()) {
            t.flags |= GP_EDGE_METER_TENSOR;
            t.bytes = payload->bytes[e].load(std::memory_order_relaxed);
        } else t.bytes += written * i.stride * i.elem_size;
    }
}

GP_MetaGroup* edge_meter_group(GP_TableContext* ctx) {
    for (auto& mg : ctx->meta_groups) if (mg && mg->meter) return mg.get();
    return nullptr;
}

}  // namespace

extern "C" int32_t gp_table_meter_edges(GP_TableContext* ctx, int32_t on) {
    if (!ctx) return 0;
    GP_MetaGroup* mg = edge_meter_group(ctx);
    if (!on) {
        ctx->payload_meter.store(nullptr, std::memory_order_release);
        for (size_t e = 0; mg && e < ctx->edge_fifos.size(); ++e)
            if (auto& f = ctx->edge_fifos[e]; f.impl) count_runs(*f.impl, false);
        if (mg) gp_table_meta_destroy(ctx, mg);
        return 0;
    }
    ensure_edge_fifos(ctx);
    const size_t edges = ctx->edges.size();
    if (mg && mg->totals.size() == edges) return static_cast<int32_t>(edges);
    if (!edges) return 0;
    if (!mg) {
        mg = gp_table_meta_create(ctx);
        if (!mg) return 0;
        mg->meter = true;
        mg->channel_group = INT32_MIN;   // no channel's reader finds it
    }
    std::lock_guard<std::mutex> lk(mg->feed_mu);
    // Edges added since keep the others' totals; the tensor counters continue from what was counted.
    // Listened to again after a while, the last ones begin from zero: a loan leaves nothing behind.
    if (!ctx->payload_meter.load(std::memory_order_acquire) && !ctx->payload_meters.empty() && ctx->payload_meters.back()->bytes.size() == edges)
        for (auto& bytes : ctx->payload_meters.back()->bytes) bytes.store(0, std::memory_order_relaxed);
    else ctx->payload_meters.push_back(std::make_unique<GP_TableContext::PayloadMeter>(edges));
    auto* counters = ctx->payload_meters.back().get();
    if (const auto* old = ctx->payload_meter.load(std::memory_order_acquire))
        for (size_t e = 0; e < std::min(edges, old->bytes.size()); ++e)
            counters->bytes[e].store(old->bytes[e].load(std::memory_order_relaxed), std::memory_order_relaxed);
    mg->totals.resize(edges);
    for (size_t e = mg->marks.size(); e < edges; ++e) {   // counted from here on
        GP_MetaGroup::MeterMark mark;
        if (const auto& f = ctx->edge_fifos[e]; f.impl && f.impl->configured) {
            mark.head = mark.read = f.impl->write_seq.load(std::memory_order_acquire);
            mark.refused = f.impl->refused_pushes.load(std::memory_order_relaxed);
            mark.dropped = f.impl->dropped_pushes.load(std::memory_order_relaxed);
            mark.readers = f.slowest_reader(mark.head, mark.read);
            mark.fifo = f.impl.get();
            count_runs(*f.impl, true);
            meter_mark_runs(mark, *f.impl);
        }
        mg->marks.push_back(mark);
    }
    ctx->payload_meter.store(ctx->payload_meters.back().get(), std::memory_order_release);
    return static_cast<int32_t>(edges);
}

extern "C" int32_t gp_table_sample_edges(GP_TableContext* ctx, int32_t columns) {
    auto* meter = ctx ? ctx->payload_meter.load(std::memory_order_acquire) : nullptr;
    if (!meter || columns < nodus::edge_samples::kLeast || columns > nodus::edge_samples::kMost) return 0;
    meter->tasting.store(static_cast<uint32_t>(columns), std::memory_order_release);
    for (auto& taste : meter->tastes) {
        uint32_t idle = 0;
        taste.state.compare_exchange_strong(idle, 1, std::memory_order_acq_rel);
    }
    return static_cast<int32_t>(meter->tastes.size());
}

extern "C" int32_t gp_table_take_edge_sample(GP_TableContext* ctx, int32_t edge, void* out) {
    auto* meter = ctx ? ctx->payload_meter.load(std::memory_order_acquire) : nullptr;
    if (!meter || !out || edge < 0 || static_cast<size_t>(edge) >= meter->tastes.size()) return 0;
    auto& taste = meter->tastes[static_cast<size_t>(edge)];
    if (taste.state.load(std::memory_order_acquire) != 3) return 0;
    *static_cast<nodus::edge_samples::Taken*>(out) = std::move(taste.taken);
    taste.state.store(0, std::memory_order_release);
    return 1;
}

extern "C" uint64_t gp_table_meter_own_ns(GP_TableContext* ctx) {
    GP_MetaGroup* mg = ctx ? edge_meter_group(ctx) : nullptr;
    if (!mg) return 0;
    std::lock_guard<std::mutex> lk(mg->feed_mu);
    return mg->meter_own_ns;
}

extern "C" int32_t gp_table_meter_read(GP_TableContext* ctx, GP_EdgeMeterTotals* out, int32_t capacity) {
    if (!ctx || !out || capacity <= 0) return 0;
    GP_MetaGroup* mg = edge_meter_group(ctx);
    if (!mg) return 0;
    std::lock_guard<std::mutex> lk(mg->feed_mu);
    const size_t n = std::min(mg->totals.size(), static_cast<size_t>(capacity));
    std::copy_n(mg->totals.begin(), n, out);
    return static_cast<int32_t>(n);
}

extern "C" void gp_table_meter_begin_tick(GP_TableContext* ctx) {
    GP_MetaGroup* mg = ctx && !ctx->meta_groups.empty() && ctx->payload_meter.load(std::memory_order_acquire) ? edge_meter_group(ctx) : nullptr;
    if (!mg) return;
    std::lock_guard<std::mutex> lk(mg->feed_mu);
    const auto began = std::chrono::steady_clock::now();
    const size_t count = std::min(mg->totals.size(), ctx->edge_fifos.size());
    for (size_t e = 0; e < count; ++e) {
        auto& t = mg->totals[e];
        const auto& was = mg->marks[e];
        const auto& f = ctx->edge_fifos[e];
        if (!t.feeds || !was.readers || !f.impl || f.impl.get() != was.fifo) continue;
        const uint64_t head = f.impl->write_seq.load(std::memory_order_acquire);
        if (head == was.head) continue;                 // nothing came since: counted at the tick's end
        uint64_t read = head;
        if (!f.slowest_reader(head, read)) continue;
        const uint64_t lying = std::min<uint64_t>(head - read, f.impl->slots);
        if (lying > t.occupancy) { t.occupancy_sum += lying - t.occupancy; t.occupancy = static_cast<uint32_t>(lying); }
    }
    mg->meter_own_ns += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - began).count());
}

extern "C" int32_t gp_table_meta_feed_tick(GP_TableContext* ctx, uint64_t tick_id) {
    if (!ctx || ctx->meta_groups.empty()) return 0;   // no groups: the scheduler pays one branch
    const uint64_t now = meta_steady_ns();
    int32_t groups = 0;
    for (auto& up : ctx->meta_groups) {
        GP_MetaGroup* mg = up.get();
        if (mg && mg->meter) {
            std::lock_guard<std::mutex> lk(mg->feed_mu);
            const auto began = std::chrono::steady_clock::now();
            edge_meter_feed(ctx, mg);
            mg->meter_own_ns += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - began).count());
            ++groups;
            continue;
        }
        if (!mg || mg->vertices.empty()) continue;
        std::lock_guard<std::mutex> lk(mg->feed_mu);
        meta_sync_members(ctx, mg);
        if (mg->members.empty() || !meta_feed_configure(mg)) continue;
        const uint64_t dt_ns = mg->feed_last_ns ? now - mg->feed_last_ns : 0;
        mg->feed_last_ns = now;
        uint32_t ordinal = 0;
        for (auto& m : mg->members) {
            uint64_t rec[GP_META_RECORD_WORDS] = {};
            const int32_t ei = meta_member_edge(ctx, m);
            uint64_t flags = 0, dropped_delta = 0;
            rec[GP_META_REC_TICK] = tick_id;
            rec[GP_META_REC_TIME_NS] = now;
            rec[GP_META_REC_DT_NS] = dt_ns;
            rec[GP_META_REC_ORDINAL] = ordinal++;
            rec[GP_META_REC_EDGE_IDX] = ei >= 0 ? static_cast<uint64_t>(ei) : ~0ull;
            rec[GP_META_REC_ROPE_ID] = m.rope_id;
            EdgeTensorFifo* ef = (ei >= 0 && static_cast<size_t>(ei) < ctx->edge_fifos.size()) ? &ctx->edge_fifos[static_cast<size_t>(ei)] : nullptr;
            if (!ef || !ef->impl) {
                flags |= GP_META_FLAG_LOST;
            } else if (ef->impl->configured) {
                auto* impl = ef->impl.get();
                flags |= GP_META_FLAG_CONFIGURED;
                const uint64_t refused = impl->refused_pushes.load(std::memory_order_relaxed);
                const uint64_t dropped = impl->dropped_pushes.load(std::memory_order_relaxed);
                const uint64_t head = impl->write_seq.load(std::memory_order_acquire);
                uint64_t tail = head;
                const bool readers = ef->slowest_reader(head, tail);
                const uint64_t slots = static_cast<uint64_t>(impl->limit);
                const uint64_t occupancy = std::min<uint64_t>(head >= tail ? head - tail : 0, slots);
                if (readers) flags |= GP_META_FLAG_READERS;
                if (occupancy >= slots) flags |= GP_META_FLAG_FULL;
                const uint64_t wd = m.primed ? head - std::min(head, m.last_write_seq) : 0;
                dropped_delta = m.primed ? dropped - std::min(dropped, m.last_dropped) : 0;
                uint64_t rd = m.primed ? meta_taken(readers, false, m.last_read_seq, tail, dropped_delta) : 0;
                rec[GP_META_REC_WRITE_SEQ] = head;
                rec[GP_META_REC_WRITE_DELTA] = wd;
                rec[GP_META_REC_READ_SEQ] = tail;
                rec[GP_META_REC_READ_DELTA] = rd;
                rec[GP_META_REC_OCCUPANCY] = occupancy;
                rec[GP_META_REC_SLOTS] = slots;
                rec[GP_META_REC_REFUSED_TOTAL] = refused;
                rec[GP_META_REC_REFUSED_DELTA] = m.primed ? refused - std::min(refused, m.last_refused) : 0;
                rec[GP_META_REC_BYTES_DELTA] = wd * static_cast<uint64_t>(impl->stride) * static_cast<uint64_t>(impl->elem_size);
                m.last_write_seq = head; m.last_read_seq = tail; m.last_refused = refused; m.last_dropped = dropped;
                m.primed = true;
            }
            rec[GP_META_REC_FLAGS] = flags | (dropped_delta << 8);
            std::memcpy(m.latest, rec, sizeof(rec));
            m.has_latest = true;
            bool dropped_oldest = false;
            if (!mg->fifo.push(/*edge_id=*/0, /*writer_id=*/mg->id ? mg->id : 1ull, rec, sizeof(rec), &dropped_oldest)) ++mg->feed_refused;
        }
        ++groups;
    }
    return groups;
}

extern "C" GP_MetaGroup* gp_table_meta_create_over_edges(GP_TableContext* ctx, const int32_t* edge_indices, int32_t count, int32_t channel_group) {
    if (!ctx || !edge_indices || count <= 0) return nullptr;
    std::vector<uint64_t> rids;
    for (int32_t i = 0; i < count; ++i) {
        const int32_t ei = edge_indices[i];
        if (ei < 0 || static_cast<size_t>(ei) >= ctx->edges.size() || static_cast<size_t>(ei) >= ctx->rope_ids.size() || ctx->rope_ids[static_cast<size_t>(ei)] == 0ull) return nullptr;
        rids.push_back(ctx->rope_ids[static_cast<size_t>(ei)]);
    }
    GP_MetaGroup* mg = gp_table_meta_create(ctx);
    if (!mg) return nullptr;
    // Membership only: the vertices are recorded, never registered with the rope simulator, so a listening group
    // applies no confinement or spring force to the ropes it listens to.
    for (int32_t i = 0; i < count; ++i) {
        GP_MetaVertex mv{};
        mv.rope_id = rids[static_cast<size_t>(i)];
        auto it = ctx->rope_id_to_sim_idx.find(mv.rope_id);
        mv.rope_idx = it != ctx->rope_id_to_sim_idx.end() ? it->second : edge_indices[i];
        mv.vertex_idx = 0;
        mv.u = -1.0f;
        mg->vertices.push_back(mv);
    }
    mg->channel_group = channel_group;
    meta_feed_configure(mg);
    return mg;
}

extern "C" int32_t gp_table_meta_get_member_count(GP_TableContext* ctx, GP_MetaGroup* mg) {
    if (!ctx || !mg) return 0;
    std::lock_guard<std::mutex> lk(mg->feed_mu);
    meta_sync_members(ctx, mg);
    return static_cast<int32_t>(mg->members.size());
}

extern "C" int32_t gp_table_meta_get_member(GP_TableContext* ctx, GP_MetaGroup* mg, int32_t ordinal, int32_t* out_edge_idx, uint64_t* out_rope_id) {
    if (!ctx || !mg || ordinal < 0) return 0;
    std::lock_guard<std::mutex> lk(mg->feed_mu);
    meta_sync_members(ctx, mg);
    if (static_cast<size_t>(ordinal) >= mg->members.size()) return 0;
    auto& m = mg->members[static_cast<size_t>(ordinal)];
    if (out_edge_idx) *out_edge_idx = meta_member_edge(ctx, m);
    if (out_rope_id) *out_rope_id = m.rope_id;
    return 1;
}

// A replica's records (docs/MESH_CANVAS_UP_PORTS_2026-11-21.md): records another node's feed took of its own members,
// carried over the link with that node's canvas state, appended to this group as they were. Each record becomes its
// member's latest (by rope id) and enters the group FIFO in order, so every reader of this group (edge_introspect, the
// link metrics row, gp_table_meta_read_records) sees the other node's traffic. Nothing here touches a member edge. A
// replica is never stepped, so its own feed never mixes records of its idle copies in. Returns records appended.
extern "C" int32_t gp_table_meta_append_records(GP_TableContext* ctx, GP_MetaGroup* mg, const uint64_t* words, int32_t count) {
    if (!ctx || !mg || !words || count <= 0) return 0;
    std::lock_guard<std::mutex> lk(mg->feed_mu);
    meta_sync_members(ctx, mg);
    if (!meta_feed_configure(mg)) return 0;
    int32_t n = 0;
    for (int32_t i = 0; i < count; ++i) {
        const uint64_t* rec = words + static_cast<size_t>(i) * GP_META_RECORD_WORDS;
        for (auto& m : mg->members) {
            if (m.rope_id != rec[GP_META_REC_ROPE_ID]) continue;
            std::memcpy(m.latest, rec, sizeof(m.latest));
            m.has_latest = true;
            break;
        }
        bool dropped_oldest = false;
        if (!mg->fifo.push(/*edge_id=*/0, /*writer_id=*/mg->id ? mg->id : 1ull, rec, GP_META_RECORD_WORDS * sizeof(uint64_t),
                           &dropped_oldest)) { ++mg->feed_refused; continue; }
        ++n;
    }
    return n;
}

extern "C" int32_t gp_table_meta_get_latest_records(GP_TableContext* ctx, GP_MetaGroup* mg, uint64_t* out_words, int32_t max_records) {
    if (!ctx || !mg || !out_words || max_records <= 0) return 0;
    std::lock_guard<std::mutex> lk(mg->feed_mu);
    meta_sync_members(ctx, mg);
    int32_t n = 0;
    for (const auto& m : mg->members) {
        if (n >= max_records) break;
        if (!m.has_latest) continue;
        std::memcpy(out_words + static_cast<size_t>(n) * GP_META_RECORD_WORDS, m.latest, sizeof(m.latest));
        ++n;
    }
    return n;
}

extern "C" int32_t gp_table_meta_read_records(GP_TableContext* ctx, GP_MetaGroup* mg, uint64_t from_seq, uint64_t* out_words, int32_t max_records, uint64_t* out_write_seq) {
    if (!ctx || !mg) return 0;
    EdgeTensorFifo& f = mg->fifo;
    if (!f.impl || !f.impl->configured) { if (out_write_seq) *out_write_seq = 0; return 0; }
    const uint64_t head = f.impl->write_seq.load(std::memory_order_acquire);
    if (out_write_seq) *out_write_seq = head;
    if (!out_words || max_records <= 0) return 0;
    const uint64_t oldest = head > f.impl->slots ? head - f.impl->slots : 0;
    uint64_t seq = std::max(from_seq, oldest);
    int32_t n = 0;
    for (; seq < head && n < max_records; ++seq) {
        if (meta_read_ring_record(f, seq, out_words + static_cast<size_t>(n) * GP_META_RECORD_WORDS)) ++n;
    }
    return n;
}

// 64-bit snapshot of a group: GP_MetaSnapshotWord header, then each member's latest record (zeros before its first tick).
extern "C" int32_t gp_table_meta_snapshot_u64(GP_TableContext* ctx, GP_MetaGroup* mg, uint64_t* out_words, int32_t capacity) {
    if (!ctx || !mg || !out_words || capacity < GP_META_SNAPSHOT_HEADER_WORDS) return 0;
    std::lock_guard<std::mutex> lk(mg->feed_mu);
    meta_sync_members(ctx, mg);
    out_words[GP_META_SNAP_ID] = mg->id;
    out_words[GP_META_SNAP_CHANNEL] = static_cast<uint64_t>(static_cast<int64_t>(mg->channel_group));
    out_words[GP_META_SNAP_VERTICES] = mg->vertices.size();
    out_words[GP_META_SNAP_MEMBERS] = mg->members.size();
    out_words[GP_META_SNAP_RECORDS] = mg->fifo.impl ? mg->fifo.impl->write_seq.load(std::memory_order_acquire) : 0ull;
    out_words[GP_META_SNAP_FEED_REFUSED] = mg->feed_refused;
    out_words[GP_META_SNAP_SLOTS] = mg->fifo.impl ? mg->fifo.impl->slots : 0ull;
    out_words[GP_META_SNAP_RECORD_WORDS] = GP_META_RECORD_WORDS;
    int32_t pos = GP_META_SNAPSHOT_HEADER_WORDS;
    for (const auto& m : mg->members) {
        if (pos + GP_META_RECORD_WORDS > capacity) break;
        if (m.has_latest) std::memcpy(out_words + pos, m.latest, sizeof(m.latest));
        else {
            std::memset(out_words + pos, 0, sizeof(m.latest));
            out_words[pos + GP_META_REC_ROPE_ID] = m.rope_id;
            out_words[pos + GP_META_REC_EDGE_IDX] = m.edge_idx >= 0 ? static_cast<uint64_t>(m.edge_idx) : ~0ull;
        }
        pos += GP_META_RECORD_WORDS;
    }
    return pos;
}

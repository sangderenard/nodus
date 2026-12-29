// The house check and interactive session's time-shaded graph dump (HOUSE_RUN_GRAPH=<file.html>): every canvas of the tree as nested boxes, a
// table's box sized by the wall time spent in it and in the canvases its rows hold, shaded by its own time, with its
// mode, runs and rows, its canvas's edges and the tree's wires. One self-contained page; nothing is fetched. The page
// keeps every run written to it, and any two can be shown side by side or one against the other.
#pragma once
#include "nodus_headless_abi.h"
#include "canvas_timing_snapshot.h"
#include "graph_cluster.h"
#include "graph_peer.h"
#include "nodus_graph_buds_page.h"
#include "nodus_graph_edges_page.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace house_load {

inline std::string json_text(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { out += '\\'; out += char(c); }
        // The value lives inside a script element, so an identity cannot close the script.
        else if (c < 0x20 || c == '<' || c == '>' || c == '&') { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); out += b; }
        else out += char(c);
    }
    return out + "\"";
}

// A short, process-independent writer lock. A busy writer refuses a checkpoint; the live report
// offers a later sample. The old page survives both a failed write and an abruptly terminated process.
class GraphPageLock {
public:
    explicit GraphPageLock(std::filesystem::path path) {
        path += ".lock";
#if defined(_WIN32)
        lock_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
#else
        lock_ = ::open(path.c_str(), O_CREAT | O_RDWR, 0666);
        if (lock_ >= 0 && flock(lock_, LOCK_EX | LOCK_NB)) { ::close(lock_); lock_ = -1; }
#endif
    }
    ~GraphPageLock() {
#if defined(_WIN32)
        if (held()) CloseHandle(lock_);
#else
        if (held()) ::close(lock_);
#endif
    }
    bool held() const {
#if defined(_WIN32)
        return lock_ != INVALID_HANDLE_VALUE;
#else
        return lock_ >= 0;
#endif
    }
    GraphPageLock(const GraphPageLock&) = delete;
    GraphPageLock& operator=(const GraphPageLock&) = delete;
private:
#if defined(_WIN32)
    HANDLE lock_ = INVALID_HANDLE_VALUE;
#else
    int lock_ = -1;
#endif
};

inline std::string graph_report_time() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char stamp[64]{};
    std::strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S %Z", &local);
    return stamp;
}

using GraphPeerLink = nodus::graph_peer::Link;

// A linked instance's graph (graph_peer.h), its counters over `seconds` and `ticks` of its own clock.
struct GraphPeer {
    std::string name;
    double seconds = 0.;
    uint64_t ticks = 0;
    GraphPeerLink link;
    nodus::canvas_hook::TimingSnapshot snapshot;
};

struct GraphDump {
    std::map<NodusHeadlessGraph*, int> ids;
    std::string canvases;   // JSON objects, in id order

    std::string module_name(NodusHeadlessGraph* g, int32_t m) const {
        char id[256] = {};
        if (nodus_headless_module_identity(g, m, id, sizeof id) && id[0]) return id;
        return "#" + std::to_string(m);
    }
    int canvas(NodusHeadlessGraph* g) {
        const int id = int(ids.size());
        ids[g] = id;
        std::string tables;
        for (int32_t m = 0, modules = nodus_headless_get_module_count(g); m < modules; ++m) {
            int32_t mode = -1;
            std::uint64_t runs = 0;
            double seconds = 0.0;
            nodus_headless_get_module_exec_mode(g, m, &mode);
            nodus_headless_get_module_timing(g, m, &runs, &seconds);
            std::string rows, kids;
            for (int32_t r = 0, count = nodus_headless_get_module_row_count(g, m); r < count; ++r) {
                GP_CanvasModuleRowInfo info{};
                char plugin[160] = {};
                nodus_headless_get_module_row(g, m, r, &info, plugin, sizeof plugin);
                rows += (rows.empty() ? "" : ",") + json_text(plugin[0] ? plugin : (info.kind == 0 ? "IN" : info.kind == 2 ? "OUT" : "row"));
                if (auto* nested = nodus_headless_row_canvas(g, m, r); nested && nested != g && !ids.count(nested))
                    kids += (kids.empty() ? "" : ",") + std::to_string(canvas(nested));
            }
            char numbers[160];
            std::snprintf(numbers, sizeof numbers, "\"mode\":%d,\"runs\":%llu,\"s\":%.6f", mode, (unsigned long long)runs, seconds);
            tables += (tables.empty() ? "" : ",") + std::string("{\"name\":") + json_text(module_name(g, m)) + "," + numbers +
                      ",\"rows\":[" + rows + "],\"kids\":[" + kids + "]}";
        }
        std::string edges;
        for (int32_t e = 0, count = nodus_headless_get_edge_count(g); e < count; ++e) {
            GP_CanvasEdgeDesc d{};
            int32_t type = 0;
            if (!nodus_headless_get_edge(g, e, &d, &type)) continue;
            edges += (edges.empty() ? "" : ",") + ("[" + std::to_string(d.a_module) + "," + std::to_string(d.b_module) + "]");
        }
        while (canvases_by_id.size() <= std::size_t(id)) canvases_by_id.emplace_back();
        canvases_by_id[std::size_t(id)] = "{\"id\":" + std::to_string(id) + ",\"tables\":[" + tables + "],\"edges\":[" + edges + "]}";
        return id;
    }
    std::vector<std::string> canvases_by_id;

    // The page keeps every run written to it: the pages already in the file stay (each a PAGES.push line between the
    // markers) and this run is added after them, labelled by HOUSE_RUN_LABEL or the time it was written.
    bool write(NodusHeadlessGraph* top, double run_seconds, const char* path) {
        canvas(top);
        std::string wires;
        for (int32_t w = 0, count = nodus_headless_wire_count(top); w < count; ++w) {
            NodusHeadlessGraph *from = nullptr, *to = nullptr;
            int32_t fm = -1, fc = -1, tm = -1, tc = -1;
            if (!nodus_headless_wire_ends(top, w, &from, &fm, &fc, &to, &tm, &tc) || !ids.count(from) || !ids.count(to)) continue;
            wires += (wires.empty() ? "" : ",") + ("[" + std::to_string(ids[from]) + "," + std::to_string(fm) + "," +
                                                     std::to_string(ids[to]) + "," + std::to_string(tm) + "]");
        }
        std::string list;
        for (const auto& c : canvases_by_id) list += (list.empty() ? "" : ",") + c;
        const char* label = std::getenv("HOUSE_RUN_LABEL");
        return write_page(path, "", label && *label ? label : graph_report_time(), "complete",
                          run_seconds, 0, list, wires, false);
    }

    // The live runtime provides a copied, immutable TimingSnapshot. The diagnostic writer never
    // receives a graph pointer and performs the JSON conversion and disk operations on its own thread.
    static std::string snapshot_entry(const std::string& id, const std::string& label, bool complete,
                               double run_seconds, uint64_t ticks, const nodus::canvas_hook::TimingSnapshot& snapshot,
                               const std::vector<GraphPeer>& peers = {}) {
        Parts own;
        if (!parts(snapshot, own)) return {};
        std::string joined;
        for (const auto& peer : peers) {
            Parts p;
            if (!parts(peer.snapshot, p)) continue;
            char seconds[48];
            std::snprintf(seconds, sizeof seconds, "%.3f", peer.seconds);
            std::string counts;
            for (const auto n : peer.link.counts) counts += (counts.empty() ? "" : ",") + std::to_string(n);
            joined += (joined.empty() ? "" : ",") + std::string("{\"name\":") + json_text(peer.name) + ",\"run\":" + seconds + ",\"ticks\":" + std::to_string(peer.ticks) +
                      ",\"here\":" + std::to_string(peer.link.here) + ",\"there\":" + std::to_string(peer.snapshot.asked_by) + ",\"link\":[" + counts + "]" +
                      (peer.link.via.empty() ? "" : ",\"via\":" + json_text(peer.link.via)) +
                      ",\"canvases\":[" + p.canvases + "],\"wires\":[" + p.wires + "]," + p.looking + "}";
        }
        return entry(id, label, complete ? "complete" : "partial", run_seconds, ticks, own.canvases, own.wires,
                          (snapshot.header.flags & nodus::canvas_hook::timing_topology_partial) != 0,
                          own.looking + (joined.empty() ? "" : ",\"peers\":[" + joined + "]"));
    }

    struct Parts { std::string canvases, wires, looking; };
    static bool parts(const nodus::canvas_hook::TimingSnapshot& snapshot, Parts& out) {
        using namespace nodus::canvas_hook;
        if (!snapshot.canvases.empty() && !valid_timing_topology(snapshot)) return false;
        std::vector<std::vector<std::string>> kids(snapshot.canvases.size());
        for (size_t ci = 0; ci < snapshot.canvases.size(); ++ci) kids[ci].resize(snapshot.canvases[ci].module_count);
        const auto add = [](std::string& destination, const std::string& value) {
            if (!destination.empty()) destination += ',';
            destination += value;
        };
        for (size_t ci = 1; ci < snapshot.canvases.size(); ++ci) {
            const auto& c = snapshot.canvases[ci];
            add(kids[size_t(c.parent_canvas)][size_t(c.parent_module)], std::to_string(ci));
        }
        std::vector<std::string> tables(snapshot.canvases.size()), edges(snapshot.canvases.size());
        size_t row = 0, table_index = 0;
        // The measuring is taken out of each table's time and given beside it: "s" is the code, "o" the looking.
        const auto measuring = measuring_ns(snapshot);
        for (const auto& table : snapshot.tables) {
            const auto& t = table.head;
            const double looking = std::min(measuring[table_index++] * 1e-9, t.wall_seconds);
            std::string rows;
            for (uint32_t k = 0; k < t.row_count; ++k) {
                const auto& r = snapshot.rows[row++];
                add(rows, json_text(r.name.empty() ? (r.head.kind == 0 ? "IN" : r.head.kind == 2 ? "OUT" : "row") : r.name));
            }
            char numbers[224]{};
            std::snprintf(numbers, sizeof numbers, "\"mode\":%d,\"runs\":%llu,\"s\":%.9f,\"o\":%.9f,\"measured\":%s",
                          t.mode, (unsigned long long)t.runs, t.wall_seconds - looking, looking,
                          t.flags & timing_table_measured ? "true" : "false");
            add(tables[size_t(t.canvas)], "{\"name\":" + json_text(table.name.empty() ? "#" + std::to_string(t.module) : table.name) +
                "," + numbers + (t.flags & timing_table_supercanvas_member ? ",\"supercanvasMember\":true" : "") +
                (t.flags & timing_table_paused ? ",\"paused\":true" : "") +
                (t.flags & timing_table_python ? ",\"python\":true" : "") +
                (t.flags & timing_table_python_callout ? ",\"pythonCallout\":true" : "") +
                (t.flags & timing_table_gpu_work ? ",\"gpuWork\":true" : "") +
                (t.flags & timing_table_capsule ? ",\"capsule\":" + json_text(
                    t.flags & timing_table_capsule_failed ? "failed" :
                    t.flags & timing_table_capsule_waking ? "waking" :
                    t.flags & timing_table_capsule_dormant ? "dormant" : "running") : "") +
                ",\"rows\":[" + rows + "],\"kids\":[" + kids[size_t(t.canvas)][size_t(t.module)] + "]}");
        }
        // With the edge meter on, each edge and wire also carries [contact from, contact to, readings]; a page without
        // them has only the ends.
        const bool metered = snapshot.edge_readings.size() == snapshot.edges.size() &&
                             snapshot.wire_readings.size() == snapshot.wires.size() &&
                             snapshot.edges.size() + snapshot.wires.size() > 0;
        const auto reading = [&](const PathReading& r, int32_t from, int32_t to) {
            char text[640]{};
            std::snprintf(text, sizeof text, ",%d,%d,[%d,%llu,%llu,%llu,%llu,%llu,%llu,%.3f,%llu,%u,%u,%d,%d,%d,%d,%llu,%llu,%llu,%llu,%llu,%u]", from, to,
                (r.metered ? 1 : 0) | (r.tensor ? 2 : 0) | (r.joined ? 4 : 0) | (r.unread ? 8 : 0) | (r.ssbo ? 16 : 0), (unsigned long long)r.feeds,
                (unsigned long long)r.writes, (unsigned long long)r.reads, (unsigned long long)r.bytes,
                (unsigned long long)r.refused, (unsigned long long)r.dropped,
                r.feeds ? double(r.occupancy_sum) / double(r.feeds) : 0., (unsigned long long)r.full_ticks,
                r.occupancy, r.slots, r.keep, r.on_change, r.empty, r.delay,
                (unsigned long long)r.turns, (unsigned long long)r.several, (unsigned long long)r.left,
                (unsigned long long)r.found, (unsigned long long)r.taken, r.most);
            return std::string(text);
        };
        for (size_t i = 0; i < snapshot.edges.size(); ++i) {
            const auto& e = snapshot.edges[i];
            add(edges[size_t(e.canvas)], "[" + std::to_string(e.from_module) + "," + std::to_string(e.to_module) +
                (metered ? reading(snapshot.edge_readings[i], e.from_contact, e.to_contact) : "") + "]");
        }
        std::string list, wires;
        for (size_t i = 0; i < tables.size(); ++i)
            add(list, "{\"id\":" + std::to_string(i) + ",\"tables\":[" + tables[i] + "],\"edges\":[" + edges[i] + "]}");
        for (size_t i = 0; i < snapshot.wires.size(); ++i) {
            const auto& w = snapshot.wires[i];
            // A pulled wire is given only with readings, so it can be seen and plugged back; its number is the house's own.
            if ((!w.plugged && !metered) || w.from_canvas < 0 || w.to_canvas < 0) continue;
            add(wires, "[" + std::to_string(w.from_canvas) + "," + std::to_string(w.from_module) + "," +
                std::to_string(w.to_canvas) + "," + std::to_string(w.to_module) +
                (metered ? reading(snapshot.wire_readings[i], w.from_contact, w.to_contact) + "," + std::to_string(i) + "," +
                           std::to_string(w.plugged) : "") + "]");
        }
        // All of the measuring in the run: what is in the root's tables, their second clock reads, and the listening at
        // the root and on the wires. An observation is made every two seconds, between ticks.
        double all = double(snapshot.wires_meter_ns) + (snapshot.canvas_meter_ns.empty() ? 0. : double(snapshot.canvas_meter_ns[0]));
        for (size_t t = 0; t < snapshot.tables.size() && snapshot.tables[t].head.canvas == 0; ++t)
            all += measuring[t] + double(snapshot.tables[t].head.runs) * snapshot.clock_ns;
        char looking[160]{};
        std::snprintf(looking, sizeof looking, "\"looking\":{\"s\":%.9f,\"observe\":%.9f,\"tensor_ns\":%.1f,\"clock_ns\":%.1f}",
                      all * 1e-9, double(snapshot.observe_ns) * 1e-9, snapshot.tensor_ns, snapshot.clock_ns);
        // Units and groups that would do well as one (graph_cluster.h): [canvas, [tables, as taken in], packets a tick inside,
        // across, cables across, the table that stands for them or -1, the link they went over, packets a tick that really passed
        // among them]. "joinable": how many tables could be part of one at all.
        std::string groups;
        for (const auto& g : nodus::graph_cluster::found_in(snapshot)) {
            std::string members;
            for (const int32_t t : g.tables) add(members, std::to_string(t));
            char numbers[96]{};
            std::snprintf(numbers, sizeof numbers, "%.3f,%.3f,%d,%d", g.inside, g.across, g.cables, g.unit);
            char moving[32]{};
            std::snprintf(moving, sizeof moving, ",%.3f", g.moving);
            add(groups, "[" + std::to_string(g.canvas) + ",[" + members + "]," + numbers + "," + json_text(g.to) + moving + "]");
        }
        // The tables compiled into one row that stand for others (canvas_timing_snapshot.h TimingUnit), across canvases too:
        // [[canvas, table], the tables inside, the canvas rows stopped with them, its cables: [contact, which table inside, out]].
        std::string units;
        for (const auto& u : snapshot.units) {
            std::string lists[3];
            for (const auto& t : u.members) add(lists[0], "[" + std::to_string(t.canvas) + "," + std::to_string(t.module) + "]");
            for (const auto& t : u.holders) add(lists[1], "[" + std::to_string(t.canvas) + "," + std::to_string(t.module) + "]");
            for (const auto& p : u.ports) add(lists[2], "[" + std::to_string(p.contact) + "," + std::to_string(p.member) + "," + std::to_string(p.output) + "]");
            add(units, "[[" + std::to_string(u.table.canvas) + "," + std::to_string(u.table.module) + "],[" + lists[0] + "],[" + lists[1] + "],[" + lists[2] + "]]");
        }
        // The graph compiling itself (TimingFusing): what is being done, for how long, and to which tables.
        std::string fusing;
        if (!snapshot.fusing.now.empty()) {
            std::string members;
            for (const auto& t : snapshot.fusing.members) add(members, "[" + std::to_string(t.canvas) + "," + std::to_string(t.module) + "]");
            fusing = ",\"fusing\":{\"stage\":" + std::to_string(snapshot.fusing.stage) + ",\"for\":" + std::to_string(snapshot.fusing.seconds) + ",\"now\":" + json_text(snapshot.fusing.now) + ",\"tables\":[" + members + "]}";
        }
        // This instance's kits (kit_records.h), as far as each has really got: the group, then a port each: [its table, out,
        // root linked, tensors across]. A kit of this instance also says "local" and its own table, in the group's canvas.
        std::string kits;
        for (const auto& k : snapshot.kits) {
            std::string members, ends;
            for (const int32_t t : k.tables) add(members, std::to_string(t));
            for (const auto& e : k.ends) add(ends, "[" + std::to_string(e.table) + "," + std::to_string(e.output) + "," + std::to_string(e.up) + "," + std::to_string(e.moved) + "," + std::to_string(e.root) + "]");
            add(kits, "{\"canvas\":" + std::to_string(k.canvas) + ",\"tables\":[" + members + "],\"ends\":[" + ends + "],\"stage\":" + std::to_string(k.stage) +
                          ",\"handed\":" + std::to_string(k.handed) + ",\"lifted\":" + std::to_string(k.lifted) + ",\"name\":" + json_text(k.name) +
                          ",\"peer\":" + json_text(k.peer) + ",\"said\":" + json_text(k.said) +
                          (k.local ? ",\"local\":1,\"table\":" + std::to_string(k.table) : std::string()) +
                          (k.parts ? ",\"parts\":[" + std::to_string(k.parts) + "," + std::to_string(k.packed) + "," + std::to_string(k.built) + "]" : std::string()) + "}");
        }
        // The copies of this whole instance (kit_records.h CopyStage), as far as each has really got.
        std::string copies;
        for (const auto& c : snapshot.copies)
            add(copies, "{\"name\":" + json_text(c.name) + ",\"stage\":" + std::to_string(c.stage) + ",\"rows\":" + std::to_string(c.libraries) + ",\"done\":" + std::to_string(c.done) +
                            ",\"built\":" + std::to_string(c.built) + ",\"child\":" + std::to_string(c.child) + ",\"pid\":" + std::to_string(c.pid) + ",\"said\":" + json_text(c.said) + "}");
        std::string links;
        for (const auto& link : snapshot.links) {
            constexpr char hex[] = "0123456789abcdef";
            std::string connection, counts;
            for (const auto byte : link.connection) { connection += hex[byte >> 4]; connection += hex[byte & 15]; }
            for (const auto count : link.counts) add(counts, std::to_string(count));
            add(links, "{\"table\":" + std::to_string(link.table) + ",\"role\":" + std::to_string(link.role) +
                       ",\"connection\":" + json_text(connection) + ",\"counts\":[" + counts + "]}");
        }
        out = {std::move(list), std::move(wires), looking + std::string(",\"groups\":[") + groups + "],\"units\":[" + units + "]" + fusing + ",\"kits\":[" + kits + "],\"copies\":[" + copies + "],\"joinable\":" +
               std::to_string(std::count_if(snapshot.tables.begin(), snapshot.tables.end(), [](const auto& t) { return (t.head.flags & timing_table_joinable) != 0; })) +
               (links.empty() ? "" : ",\"connections\":[" + links + "]")};
        return true;
    }

    // One stable id is updated in place while an interactive session runs. Older pages have no id and
    // keep their original bytes. The replacement file is completed before moving it over the old one.
    static bool write_page(const char* path, const std::string& id, const std::string& label, const char* status,
                           double run_seconds, uint64_t ticks, const std::string& list, const std::string& wires,
                           bool partial_topology, const std::string& extra = "") {
        const std::string reading = entry(id, label, status, run_seconds, ticks, list, wires, partial_topology, extra);
        return !reading.empty() && write_entry(path, id, reading);
    }
    // One run's data as the page holds it: a JSON object, or nothing for a run that has no time.
    static std::string entry(const std::string& id, const std::string& label, const char* status, double run_seconds, uint64_t ticks,
                             const std::string& list, const std::string& wires, bool partial_topology, const std::string& extra = "") {
        if (!std::isfinite(run_seconds) || run_seconds < 0.) return {};
        char seconds[48];
        std::snprintf(seconds, sizeof seconds, "%.3f", run_seconds);
        return (id.empty() ? "{" : "{\"id\":" + json_text(id) + ",") +
            "\"label\":" + json_text(label) + ",\"status\":" + json_text(status) + ",\"checkpoint\":" + json_text(graph_report_time()) +
            ",\"ticks\":" + std::to_string(ticks) + ",\"partial_topology\":" + (partial_topology ? "true" : "false") +
            ",\"run\":" + seconds + ",\"canvases\":[" + list + "],\"wires\":[" + wires + "]" + (extra.empty() ? "" : "," + extra) + "}";
    }
    static bool write_entry(const char* path, const std::string& id, const std::string& reading) {
        if (!path || !*path) return false;
        const std::string prefix = "PAGES.push({\"id\":" + json_text(id) + ",";
        const std::string page = "PAGES.push(" + reading + ");\n";
        const std::filesystem::path target(path);
        GraphPageLock lock(target);
        if (!lock.held()) return false;
        std::string kept;
        std::error_code error;
        if (std::filesystem::exists(target, error)) {
            std::ifstream in(target, std::ios::binary);
            if (!in) return false;
            const std::string old(std::istreambuf_iterator<char>(in), {});
            if (in.bad()) return false;
            const auto a = old.find(pages_begin), b = old.find(pages_end);
            if (a == std::string::npos || b == std::string::npos || b < a + std::strlen(pages_begin)) return false;
            kept = old.substr(a + std::strlen(pages_begin), b - a - std::strlen(pages_begin));
        } else if (error) return false;
        if (!id.empty()) {
            size_t at = 0;
            bool replaced = false;
            for (size_t end = 0; at < kept.size(); at = end) {
                const auto newline = kept.find('\n', at);
                end = newline == std::string::npos ? kept.size() : newline + 1;
                if (kept.compare(at, prefix.size(), prefix)) continue;
                kept.replace(at, end - at, page);
                replaced = true;
                break;
            }
            if (!replaced) kept += page;
        } else {
            kept += page;
        }
        auto temporary = target;
        temporary += ".tmp";
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out << page_head << pages_begin << kept << pages_end << graph_edges_page << graph_buds_page << page_tail;
        out.close();
        if (!out) return false;
#if defined(_WIN32)
        return MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
        std::filesystem::rename(temporary, target, error);
        return !error;
#endif
    }

    static constexpr const char* pages_begin = "const PAGES=[];\n// pages begin\n";
    static constexpr const char* pages_end = "// pages end\n";

    static constexpr const char* page_head = R"HTML(<!DOCTYPE html>
<html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Nodus graph, time shaded</title>
<style>
body{margin:0;font:12px system-ui,sans-serif;background:#111;color:#ddd}
#bar{padding:6px 10px;background:#1b1b1b;border-bottom:1px solid #333;display:flex;gap:14px;align-items:center;flex-wrap:wrap}
#bar select{background:#222;color:#ddd;border:1px solid #444;font:12px system-ui}
#legend{color:#aaa}
#info{white-space:pre-wrap;font:12px ui-monospace,monospace;padding:6px 10px;background:#181818;border-bottom:1px solid #333;min-height:4.5em}
#maps{display:flex}
#full{position:fixed;right:8px;top:6px;z-index:9;background:#222;color:#ddd;border:1px solid #555;border-radius:4px;padding:5px 9px;font:12px system-ui}
body.full #bar,body.full #info{display:none}
svg{display:block}
.t{stroke:#000;stroke-width:.6}.free{stroke:#fff;stroke-dasharray:4 2;stroke-width:1.4}
text{pointer-events:none;fill:#000;font-size:10px}
.cap{fill:#ddd;font-size:12px}
.link{stroke:#0ff;stroke-width:1.2;fill:none;opacity:.8}.wire{stroke:#f0f}
</style></head><body>
<div id="bar">
 <label>A <select id="a"></select></label>
 <label>B <select id="b"></select></label>
 <label>View <select id="view"><option value="a">A</option><option value="b">B</option><option value="ab">A beside B</option><option value="diff">B against A</option><option value="edgesa">Edges of A</option><option value="edges">Edges of B</option><option value="edgeworka">Work gradient of A</option><option value="edgework">Work gradient of B</option><option value="edgediff">Edges, B against A</option></select></label>
 <span id="legend"></span>
</div>
<button id="full">Full screen</button><div id="info">Hover a table.</div><div id="maps"></div>
<script>
)HTML";

    static constexpr const char* page_tail = R"HTML(
const NS='http://www.w3.org/2000/svg', MODE={'-1':'inherit (Pooled)',0:'Sequential',1:'Pooled',2:'Slip',3:'Free'};
// Each page: its tables flattened, keyed by name (a repeated name gets #2, #3 ...) so pages can be matched.
const prepare=p=>{ join(p); p.all=[]; p.byKey={}; const seen={};
  p.canvases.forEach(c=>c.tables.forEach((t,i)=>{ t.canvas=c.id; t.index=i; seen[t.name]=(seen[t.name]||0)+1;
    t.key=seen[t.name]>1?t.name+' #'+seen[t.name]:t.name; p.all.push(t); p.byKey[t.key]=t; }));
  p.total=p.all.reduce((a,t)=>a+t.s,0); };
PAGES.forEach(prepare);
const selA=document.getElementById('a'), selB=document.getElementById('b'), selV=document.getElementById('view');
let feeds=new Map();
function selected(id){
  const feed=feeds.get(id);
  if(!feed) return PAGES[Number(id)];
  if(!feed.page){
    feed.page={...structuredClone(feed.reading),label:feed.title,live:true};
    prepare(feed.page);
  }
  return feed.page;
}
PAGES.forEach((p,i)=>{ const text=(i+1)+'. '+p.label+' ('+p.run.toFixed(1)+' s)'+(p.status==='partial'?' [partial checkpoint]':'');
  selA.add(new Option(text,i)); selB.add(new Option(text,i)); });
selA.value=Math.max(0,PAGES.length-2); selB.value=PAGES.length-1;
if(PAGES.length>1 && PAGES[PAGES.length-1].all.length) selV.value='diff';
else if(PAGES.length) selA.value=PAGES.length-1;
// A run with edge readings opens on its cables, coloured from the inputs to the outputs.
if(metered(PAGES[PAGES.length-1])) selV.value='edgework';
// The last run has no edge readings yet and an earlier one has: that one's cables, not squares.
else for(let i=PAGES.length-2;i>=0;--i) if(metered(PAGES[i])){ selB.value=i; selV.value='edgework'; break; }
function ramp(x,stops){ x=Math.max(0,Math.min(1,x));
  for(let i=1;i<stops.length;i++) if(x<=stops[i][0]){const [a,ca]=stops[i-1],[b,cb]=stops[i],f=(x-a)/(b-a||1);
    return 'rgb('+ca.map((v,k)=>Math.round(v+(cb[k]-v)*f)).join(',')+')';}
  return 'rgb('+stops[stops.length-1][1].join(',')+')'; }
const HEAT=[[0,[40,60,140]],[.4,[40,160,160]],[.65,[230,220,60]],[.85,[240,130,30]],[1,[220,30,30]]];
const SPLIT=[[0,[40,110,230]],[.5,[70,70,70]],[1,[230,50,40]]];
function share(t,p){ const run=(t.inst||p).run; return run>0 && t.measured!==false ? t.s/run : 0; }
function heat(t,p){ const s=share(t,p); return s<=0?'#2a2a2a':ramp((Math.log10(s)+5)/5,HEAT); }
// B against A: each table of B coloured by how its share of one core changed; blue less, red more, grey the same
// (a factor of 10 either way is the end of the scale); violet: a table only B has.
function change(t,p,other){ const o=other.byKey[t.key]; if(!o) return 'rgb(170,80,220)';
  if(t.measured===false || o.measured===false || p.run<=0 || other.run<=0) return '#2a2a2a';
  const a=share(o,other)+1e-7, b=share(t,p)+1e-7; return ramp(.5+Math.log10(b/a)/2,SPLIT); }
function render(p,w,h,colour,caption,peer){
  const svg=document.createElementNS(NS,'svg'); svg.setAttribute('width',w); svg.setAttribute('height',h);
  if(!p.canvases.length || !p.all.length){
    const note=document.createElementNS(NS,'text'); note.setAttribute('x',12); note.setAttribute('y',24);
    note.setAttribute('class','cap'); note.textContent=(caption?caption+' - ':'')+'No timing snapshot was recorded yet.';
    svg.appendChild(note); return svg; }
  const floor=p.total>0?p.total*0.0004:1, boxes=new Map();
  const weight=t=>{ if(t.w!==undefined) return t.w; let x=Math.max(t.s,floor); t.kids.forEach(k=>p.canvases[k].tables.forEach(c=>x+=weight(c))); return t.w=x; };
  p.all.forEach(t=>{ delete t.w; }); p.all.forEach(weight);
  const top=caption?16:0;
  if(caption){ const c=document.createElementNS(NS,'text'); c.setAttribute('x',4); c.setAttribute('y',12); c.setAttribute('class','cap'); c.textContent=caption; svg.appendChild(c); }
  const layer=document.createElementNS(NS,'g');
  function lay(row,x,y,w,h,scale,place){ const s=row.reduce((a,t)=>a+t.w*scale,0);
    if(w>=h){ const cw=s/h; let cy=y; row.forEach(t=>{const ch=t.w*scale/cw; place(t,x,cy,cw,ch); cy+=ch;}); return [x+cw,y,w-cw,h]; }
    const ch=s/w; let cx=x; row.forEach(t=>{const c=t.w*scale/ch; place(t,cx,y,c,ch); cx+=c;}); return [x,y+ch,w,h-ch]; }
  function squarify(items,x,y,w,h,place){
    items=items.slice().sort((a,b)=>b.w-a.w); const sum=items.reduce((a,t)=>a+t.w,0); if(!sum||w<=0||h<=0) return;
    const scale=w*h/sum; let row=[], rest=items;
    const worst=(r,side)=>{ const s=r.reduce((a,t)=>a+t.w*scale,0); let m=0; r.forEach(t=>{const a=t.w*scale; m=Math.max(m,side*side*a/(s*s),s*s/(side*side*a));}); return m; };
    while(rest.length){ const side=Math.min(w,h), next=rest[0];
      if(!row.length||worst(row.concat([next]),side)<=worst(row,side)){ row.push(next); rest=rest.slice(1); continue; }
      [x,y,w,h]=lay(row,x,y,w,h,scale,place); row=[]; }
    if(row.length) lay(row,x,y,w,h,scale,place); }
  function draw(t,x,y,w,h){ boxes.set(t,[x,y,w,h]);
    const r=document.createElementNS(NS,'rect'); r.setAttribute('x',x);r.setAttribute('y',y);r.setAttribute('width',Math.max(0,w));r.setAttribute('height',Math.max(0,h));
    r.setAttribute('fill',colour(t)); r.setAttribute('class',t.mode===3?'t free':'t'); r.onmouseenter=()=>focus(t); svg.appendChild(r);
    if(w>60&&h>12){ const tx=document.createElementNS(NS,'text'); tx.setAttribute('x',x+2); tx.setAttribute('y',y+10);
      tx.textContent=t.name.split('/').pop().slice(0,Math.floor(w/6)); svg.appendChild(tx); }
    if(t.kids.length&&w>8&&h>8){ const pad=Math.min(3,w/8,h/8), head=(w>60&&h>24)?12:pad, inner=[];
      t.kids.forEach(k=>p.canvases[k].tables.forEach(c=>inner.push(c)));
      squarify(inner,x+pad,y+head,w-2*pad,h-head-pad,draw); } }
  squarify(p.canvases[0].tables,0,top,w,h-top,draw);
  svg.appendChild(layer);
  const centre=t=>{ const b=boxes.get(t); return b?[b[0]+b[2]/2,b[1]+b[3]/2]:null; };
  function describe(t,q,tag){ if(!t) return tag+': not in this page';
    if(t.measured===false) return tag+': mode '+MODE[t.mode]+'   timing unavailable';
    return tag+': mode '+MODE[t.mode]+'   runs '+t.runs+'   '+t.s.toFixed(4)+' s ('+(100*share(t,q)).toFixed(3)+'% of elapsed interval)   '+
      (t.runs?(1e6*t.s/t.runs).toFixed(1)+' us/run':''); }
  function focus(t){ while(layer.firstChild) layer.removeChild(layer.firstChild);
    let text=t.name+'\n'+describe(t,p,caption?caption.split(' ')[0]:'this');
    if(peer) text+='\n'+describe(peer.byKey[t.key],peer,'other');
    document.getElementById('info').textContent=text+'\nrows: '+t.rows.join(' | ');
    const c=p.canvases[t.canvas], here=centre(t); if(!here) return;
    const line=(other,cls)=>{ const q=centre(other); if(!q) return; const l=document.createElementNS(NS,'line');
      l.setAttribute('x1',here[0]);l.setAttribute('y1',here[1]);l.setAttribute('x2',q[0]);l.setAttribute('y2',q[1]);l.setAttribute('class',cls); layer.appendChild(l); };
    c.edges.forEach(([a,b])=>{ if(a===t.index&&c.tables[b]) line(c.tables[b],'link'); if(b===t.index&&c.tables[a]) line(c.tables[a],'link'); });
    p.wires.forEach(([fc,fm,tc,tm])=>{ if(fc===t.canvas&&fm===t.index) line(p.canvases[tc].tables[tm],'link wire');
      if(tc===t.canvas&&tm===t.index) line(p.canvases[fc].tables[fm],'link wire'); }); }
  return svg; }
function summary(p){ return p.all.length+' tables, '+p.canvases.length+' canvases, '+p.all.filter(t=>t.mode===3).length+' Free, '+
  p.total.toFixed(2)+' s of table time in '+p.run.toFixed(1)+' s'+
  (p.status==='partial'?' — partial checkpoint (the session may have stopped abruptly)':'')+
  (p.checkpoint?' at '+p.checkpoint:'')+(p.ticks?' — '+p.ticks+' ticks':'')+
  (p.partial_topology?' — some topology unavailable':'')+
  (p.unmatchedLinks?.length?' — Remote graph unavailable for '+p.unmatchedLinks.join(', '):'')+lookingText(p); }
// The cost of the measuring, already taken out of every table's time.
function lookingText(p){ const l=p.looking, f=p.fusing, doing=f?' · FUSING ITSELF: '+fusingName(f):''; if(!l||!p.ticks) return doing;
  return doing+' — measuring took '+(1e6*l.s/p.ticks).toFixed(0)+' us a tick ('+(p.run>0?100*l.s/p.run:0).toFixed(2)+'% of the time), not counted in the tables, and '+(1e3*l.observe).toFixed(1)+' ms a reading, between ticks'; }
// Served by a graph host: its readings, over and over. What the host gives counts from when the looking
// began, so each picture is one sample less an earlier one: the last, or the one an average's length ago.
function between(a,b){ const p=structuredClone(b); deduct(p,a);
  // A linked instance counts from its own beginning; one that began again since is left as it is.
  (p.kits||[]).forEach(k=>{ const o=(a.kits||[]).find(x=>x.name===k.name); if(o) k.ends.forEach((e,i)=>{ if(o.ends[i]) e[3]=Math.max(0,e[3]-o.ends[i][3]); }); });
  (p.peers||[]).forEach(q=>{ const o=(a.peers||[]).find(x=>x.name===q.name); if(!o||q.run<=o.run||q.ticks<o.ticks||q.canvases.length!==o.canvases.length) return; deduct(q,o); q.link=q.link.map((v,i)=>Math.max(0,v-o.link[i])); }); return p; }
function deduct(p,a){ const b=p, less=(v,w)=>Math.max(0,v-w);
  p.run=less(b.run,a.run); p.ticks=less(b.ticks,a.ticks); if(p.looking&&a.looking) p.looking.s=less(b.looking.s,a.looking.s);
  const before=new Map((a.connections||[]).map(x=>[x.connection,x.counts]));
  for(const link of p.connections||[]){ const counts=before.get(link.connection); if(counts) link.counts=link.counts.map((n,i)=>less(n,counts[i])); }
  const path=(e,o,at)=>{ const r=e[at],q=o&&o[at]; if(!r||!q||r[1]<q[1]) return; const mean=r[7]*r[1]-q[7]*q[1]; [1,2,3,4,5,6,8,15,16,17,18,19].forEach(i=>r[i]=less(r[i],q[i])); r[7]=r[1]?Math.max(0,mean/r[1]):0; };
  p.canvases.forEach((c,i)=>{ const o=a.canvases[i]; if(!o) return; c.tables.forEach((t,m)=>{ const u=o.tables[m]; if(u&&u.name===t.name){ t.s=less(t.s,u.s); t.o=less(t.o||0,u.o||0); t.runs=less(t.runs,u.runs); } });
    c.edges.forEach((e,k)=>path(e,o.edges[k],4)); }); p.wires.forEach((w,k)=>path(w,a.wires[k],6)); }
)HTML"
R"HTML(
// A and B can select the combined graph, one live feed, or a held reading.
function live(){ const legend=document.getElementById('legend'), hold=document.createElement('button'), bar=document.getElementById('bar'); let past=[], version='', timer=0, turn=0;
  const choice=(name,values,text)=>{ const l=document.createElement('label'), s=document.createElement('select'); l.append(name+' ',s); bar.insertBefore(l,legend); values.forEach(v=>s.add(new Option(text(v),v)));
    try{ const kept=localStorage.getItem('graph '+name); if(values.includes(+kept)&&kept!==null) s.value=kept; }catch(e){} s.addEventListener('change',()=>{ try{ localStorage.setItem('graph '+name,s.value); }catch(e){} clearTimeout(timer); look(); }); return s; };
  const long=v=>v<60?v+' s':v/60+' min', every=choice('Update every',[2,5,10,30,60,300],long), over=choice('Average over',[0,10,30,60,300,900],v=>v?'the last '+long(v):'each update');
  nameSwitches(bar,legend);
  if(location.pathname==='/marble-studio/graph'){
    const join=document.createElement('button'), reserved=document.createElement('button'),
          worlds=document.createElement('select'), mode=document.createElement('select'), player=document.createElement('section'),
          close=document.createElement('button'), frame=document.createElement('iframe');
    join.type=reserved.type=close.type='button';join.textContent='Join';close.textContent='Close player';
    join.hidden=reserved.hidden=worlds.hidden=mode.hidden=player.hidden=true;frame.title='Marble Studio player';
    worlds.setAttribute('aria-label','Playable network');
    mode.setAttribute('aria-label','Play mode');
    mode.add(new Option('Shaders','shaders'));
    mode.add(new Option('Text adventure','text'));
    frame.style.cssText='width:100%;height:75vh;border:0';
    player.append(close,frame);bar.after(player);
    for(const element of [worlds,mode,join,reserved])bar.insertBefore(element,legend);
    let offers=[];
    const eligible=(offer,kind)=>offer[kind+'_slots']>0||offer[kind+'_rejoin']===true;
    function matchFeed(offer,reading){
      const id=reading?.id, window='/'+reading?.label;
      const instance=typeof id==='string'?(id.endsWith(window)?id.slice(0,-window.length):id)+'/live page':null;
      return reading && (id===offer.graph || instance===offer.graph ||
        (reading.name && reading.there!==undefined && reading.connections?.some(link=>
          link.table===reading.there && offer.connections?.includes(link.connection))));
    }
    function playable(){
      const focused=[selA.value,selB.value].find(key=>key!=='live'&&feeds.has(key));
      const candidates=focused?[feeds.get(focused)]:Array.from(feeds,([key,feed])=>key==='live'?null:feed).filter(Boolean);
      if(!candidates.length&&feeds.has('live'))candidates.push(feeds.get('live'));
      return offers.flatMap(offer=>{
        if(typeof offer.graph!=='string'||!(offer.text||offer.shaders)||
           !(eligible(offer,'public')||eligible(offer,'reserved')))return [];
        const feed=candidates.find(({reading})=>matchFeed(offer,reading));
        return feed?[{...offer,label:feed.reading.name||feed.title}]:[];
      });
    }
    function openPlayer(kind){
      const current=playable().find(offer=>offer.graph===worlds.value);
      if(!current||!eligible(current,kind))return;
      // The route comes from the registered gateway offer, never from the feed's label.
      const path=typeof current.gateway==='string'&&/^[a-z0-9][a-z0-9-]*$/.test(current.gateway)?
        `/marble-studio/instances/${current.gateway}/`:'/marble-studio/';
      const joinLink=new URLSearchParams({[kind==='reserved'?'reserve':'join']:current.graph});
      if(current.text&&(!current.shaders||mode.value==='text'))joinLink.set('mode','text');
      frame.src=path+'#'+joinLink;
      player.hidden=false;
    }
    join.onclick=()=>openPlayer('public');
    reserved.onclick=()=>openPlayer('reserved');
    close.onclick=()=>{frame.removeAttribute('src');player.hidden=true;};
    const showOffer=()=>{
      const previous=worlds.value, available=playable();
      worlds.replaceChildren(...available.map(offer=>new Option(offer.label,offer.graph)));
      if(available.some(offer=>offer.graph===previous))worlds.value=previous;
      worlds.hidden=available.length<2;
      const current=available.find(offer=>offer.graph===worlds.value);
      mode.hidden=!(current?.text&&current?.shaders);
      join.hidden=!current||!eligible(current,'public');
      reserved.hidden=!current||!eligible(current,'reserved');
      if(!join.hidden)join.textContent=current.public_rejoin===true?'Rejoin '+current.label:
        'Join '+current.label+' ('+current.public_slots+' open)';
      if(!reserved.hidden)reserved.textContent=(current.reserved_rejoin===true?'Rejoin reserved seat in ':'Join reserved seat in ')+current.label;
    };
    worlds.addEventListener('change',showOffer);
    selA.addEventListener('change',showOffer);selB.addEventListener('change',showOffer);
    const spawn=document.createElement('form'), profiles=document.createElement('select'),
          start=document.createElement('button'), spawnStatus=document.createElement('output');
    spawn.hidden=true;
    profiles.setAttribute('aria-label','Instance to start');
    start.type='submit';start.textContent='New instance';
    spawnStatus.setAttribute('role','status');
    spawn.append(profiles,start,spawnStatus);bar.insertBefore(spawn,legend);
    const launchApi='/api/nodus/own-graph/play/';
    async function readProfiles(){
      try{
        const response=await fetch(launchApi+'profiles',{cache:'no-store',signal:AbortSignal.timeout(2500)});
        if(!response.ok)return;
        const {profiles:available}=await response.json();
        if(!Array.isArray(available))return;
        profiles.replaceChildren(...available.filter(x=>typeof x.instance==='string'&&typeof x.label==='string')
          .map(x=>new Option(x.label,x.instance)));
        spawn.hidden=!profiles.options.length&&!spawnStatus.textContent;
      }catch(_){}
    }
    spawn.onsubmit=async event=>{
      event.preventDefault();
      if(start.disabled||!profiles.value)return;
      start.disabled=true;
      try{
        const reply=await fetch(launchApi+'new',{method:'POST',headers:{'Content-Type':'application/json'},
          body:JSON.stringify({instance:profiles.value}),signal:AbortSignal.timeout(5000)});
        const result=await reply.json();
        if(!reply.ok)throw Error(result.error||'Instance launch was refused');
        spawnStatus.textContent='Launch requested. The instance will appear when its graph connects.';
        await readProfiles();
      }catch(error){spawnStatus.textContent=error.message;}
      finally{start.disabled=false;}
    };
    readProfiles();
    async function readOffer(){
      try{
        const options={cache:'no-store',signal:AbortSignal.timeout(2500)};
        let response=await fetch('/marble-studio/api/play/offers',options);
        if(response.status===404)response=await fetch('/marble-studio/api/play',options);
        const result=response.ok?await response.json():null;
        offers=result?(Array.isArray(result.offers)?result.offers:[result]):[];
      }catch(_){offers=[];}
      showOffer();setTimeout(readOffer,3000);
    }
    readOffer();
  }
  // The samples an average may start from, about a fifteenth of its length apart. The newest one old enough is the start;
  // until there is one, the average is over what there is.
  const step=p=>{ const w=+over.value; if(past.length&&(p.id!==past[0].id||p.ticks<past[past.length-1].ticks)) past=[];
    while(past.length>1&&p.run-past[1].run>=w) past.shift(); const from=past[0];
    if(past.length>1&&past[past.length-1].run-past[past.length-2].run<w/15) past.pop(); past.push(p); return from&&p.ticks>from.ticks?between(from,p):structuredClone(p); };
  const list=(a,b)=>[selA,selB].forEach((s,i)=>{
    s.length=0;
    for(const [id,feed] of feeds) s.add(new Option('\u25cf '+feed.title,id));
    PAGES.forEach((p,k)=>s.add(new Option(p.label,k)));
    const wanted=[a,b][i];
    s.value=Array.from(s.options).some(o=>o.value===wanted)?wanted:'live';
  });
  const roster=live=>JSON.stringify(Array.from(live,([id,feed])=>[id,feed.title]));
  function updateFeeds(reading){
    const {peers,...local}=reading;
    const next=new Map([['live',{title:'All live feeds',reading}]]);
    if(peers?.length){
      next.set('home',{title:'This instance',reading:local});
      for(const peer of peers){
        const id='peer:'+JSON.stringify([peer.via||'',peer.name]);
        next.set(id,{title:peer.name,reading:peer});
      }
    }
    const changed=roster(next)!==roster(feeds);
    feeds=next;
    if(changed) list(selA.value,selB.value);
  }
  // Hold the selected live feed as A and keep watching that same feed as B.
  hold.textContent='Hold this reading as A'; hold.disabled=true; bar.insertBefore(hold,legend); legend.textContent='Waiting for live graph readings...';
  hold.onclick=()=>{
    const source=feeds.has(selA.value)?selA.value:feeds.has(selB.value)?selB.value:'live';
    const page=selected(source);
    PAGES.push({...page,live:false,label:'Held '+page.label+' · '+new Date().toLocaleTimeString()});
    if(PAGES.length>9) PAGES.shift();
    list(String(PAGES.length-1),source); selV.value='edgediff'; show();
  };
  // The host can stop while its last reading is on the screen: say so over it, until it answers again.
  const gone=document.createElement('div'); gone.style.cssText='position:fixed;top:64px;left:50%;transform:translateX(-50%);z-index:9;padding:8px 18px;border-radius:6px;background:#a3182a;color:#fff;font:600 15px system-ui;box-shadow:0 2px 12px #000a'; gone.hidden=true; gone.setAttribute('role','alert'); document.body.append(gone);
  let since=0; const away=(down,why)=>{ if(!down){ if(away.on){ away.on=false; gone.hidden=true; since=0; if(feeds.size) show(); } return; } if(!since) since=Date.now()-1000*(down===true?0:+down);
    const s=Math.round((Date.now()-since)/1000); gone.textContent=why+' for '+(s<90?s+' s':Math.round(s/60)+' min')+(feeds.size?'. This is its last reading.':'.'); gone.hidden=false; if(!away.on){ away.on=true; if(feeds.size) show(); } }; live.away=away;
  async function look(){ const mine=++turn; try{ if(!document.hidden){ const r=await fetch(LIVE+'?every='+every.value+'&have='+version,{cache:'no-store'});
        if(mine!==turn) return;
        if(r.status===202){ const told=await r.json(); away(told.down===null||told.down===undefined?false:String(told.down),'The graph host has been down'); } else away(r.headers.get('X-Graph-Down')||(r.status>=500),'The graph host has been down');
        if(r.status===200){ const shell=r.headers.get('X-Graph-Shell'); if(shell&&typeof SHELL!=='undefined'&&shell!==SHELL){ location.reload(); return; }
          version=r.headers.get('X-Graph-Version'); kept.mayEdit=r.headers.get('X-Graph-Edit')==='1'; const p=await r.json();
          const next=step(p); if(next.ticks){ updateFeeds(next); hold.disabled=false; if(shown().some(page=>page?.live)) show(); } }
        else if(r.status!==204&&!feeds.size) legend.textContent=r.status===202?'The host is collecting graph readings...':'No live graph readings available.'; } }
    catch(e){ away(true,'The server has not answered'); }
    if(mine===turn) timer=setTimeout(look,document.hidden?3000:1500); }
  PAGES.length=0; list('live','live'); selV.value='edgesa'; look(); }
// The runs the chosen view draws, the one it is laid out by first.
function shown(){ const A=selected(selA.value), B=selected(selB.value); return {a:[A],edgesa:[A],edgeworka:[A],b:[B],edges:[B],edgework:[B]}[selV.value]||(selV.value==='ab'?[A,B]:[B,A]); }
const escapeText=text=>text.replace(/[&<>]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;'})[c]);
function tagged(name,p){
  if(typeof LIVE==='undefined') return '';
  const down=p.live&&live.away?.on, colour=p.live?(down?'#ff7a7a':'#5fe08a'):'#ffc46b';
  const status=p.live?(down?'LAST READING · ':'\u25cf LIVE · '):'';
  return '<b style="color:'+colour+'">'+name+': '+status+escapeText(p.label)+'</b> over '+p.run.toFixed(p.run<10?1:0)+' s  ';
}
function show(){ stopEdges(); const maps=document.getElementById('maps');
  const A=selected(selA.value), B=selected(selB.value), v=selV.value, W=window.innerWidth, H=window.innerHeight-(document.body.classList.contains('full')?0:100);
  const legend=document.getElementById('legend');
  if(!A || !B) { legend.textContent='No graph runs recorded.'; return; }
  kept.canEdit=kept.mayEdit&&shown()[0]===feeds.get('live')?.page; const both=tagged('A',A)+tagged('B',B);
  if(/^edge/.test(v)){ const ofA=v==='edgesa'||v==='edgeworka', main=ofA?A:B, other=v==='edgediff'?A:null, grad=/^edgework/.test(v)&&metered(main)?graded(main):null; legend.innerHTML=(other?both:tagged(ofA?'A':'B',main))+(grad?gradLegend(main):edgeLegend(main,other));
    const made=renderEdges(main,other,document.documentElement.clientWidth,Math.max(320,window.innerHeight-maps.getBoundingClientRect().top-2),grad);
    if(maps.firstChild!==made||maps.childNodes.length>1) maps.replaceChildren(made); return; }
  maps.innerHTML='';
  if(v==='a'||v==='b'){ const P=v==='a'?A:B; maps.appendChild(render(P,W,H,t=>heat(t,P),'',null));
    legend.textContent=v.toUpperCase()+': '+summary(P)+'. Area: time in the table and what it holds. Colour: table wall time divided by elapsed time, 1e-5 (blue) to 1 (red). Timings can overlap. Dashed: Free.'; }
  else if(v==='ab'){ maps.appendChild(render(A,W/2-2,H,t=>heat(t,A),'A '+A.label,B)); maps.appendChild(render(B,W/2-2,H,t=>heat(t,B),'B '+B.label,A));
    legend.textContent='A: '+summary(A)+'.  B: '+summary(B)+'. Same colour scale both sides.'; }
  else { maps.appendChild(render(B,W,H,t=>change(t,B,A),'',A));
    const gone=A.all.filter(t=>!B.byKey[t.key]).length;
    legend.textContent='A: '+summary(A)+'. B: '+summary(B)+'. B laid out by its own time, coloured by its change from A: blue less, grey the same, red more (10x at the ends); violet only in B. '+gone+' of A\'s tables are not in B.'; } }
[selA,selB,selV].forEach(s=>s.onchange=show); window.onresize=show; if(typeof LIVE==='undefined') show(); else live();
</script></body></html>
)HTML";
};

}  // namespace house_load

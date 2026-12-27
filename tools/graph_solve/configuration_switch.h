#pragma once

#include "graph_policy.h"
#include "house/graph_view_model.h"
#include "nodus_headless_abi.h"

#include <chrono>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>
#include <utility>

namespace nodus::configuration_switch {
struct Segment {
    std::string phase, profile;
    int ticks{};
};
struct Plan {
    using Identity = std::pair<int, int>;
    struct Change { std::string table; graph_policy::Table setting; };
    std::map<std::string, std::map<Identity, Change>> profiles;
    std::vector<Segment> segments;
    std::vector<std::string> supply;
    std::string video;
};

inline bool read_plan(const std::filesystem::path& path, Plan& plan) {
    std::ifstream input(path);
    for (std::string line; std::getline(input, line);) {
        std::istringstream fields(line);
        std::string kind;
        if (!(fields >> kind) || kind.starts_with('#')) continue;
        if (kind == "supply" || kind == "video") {
            std::string name;
            if (!(fields >> std::quoted(name)) || name.empty()) return false;
            if (kind == "supply") plan.supply.push_back(std::move(name));
            else plan.video = std::move(name);
        } else if (kind == "segment") {
            Segment segment;
            if (!(fields >> segment.phase >> segment.profile >> segment.ticks) ||
                segment.ticks < 1 || segment.ticks > 600) return false;
            plan.segments.push_back(std::move(segment));
        } else if (kind == "table") {
            std::string profile;
            Plan::Change change;
            auto& t = change.setting;
            if (!(fields >> profile >> t.canvas >> t.module >> std::quoted(change.table) >> t.mode
                >> t.skip >> t.clock >> t.batch >> t.workers) || !graph_policy::valid(t) || profile == "original") return false;
            const Plan::Identity id{t.canvas, t.module};
            if (!plan.profiles[profile].emplace(id, std::move(change)).second) return false;
        } else return false;
        if (!(fields >> std::ws).eof()) return false;
    }
    return !plan.video.empty() && !plan.segments.empty() && plan.segments.size() <= 512 &&
        std::ranges::all_of(plan.segments, [&](const auto& s) { return s.profile == "original" || plan.profiles.contains(s.profile); });
}

inline bool reading(NodusHeadlessGraph* graph, studio::graph_view::Reading& out) {
    std::vector<std::uint8_t> bytes(1 << 20);
    auto size = nodus_headless_timing_reading(graph, bytes.data(), bytes.size());
    if (size > std::int64_t(bytes.size())) {
        bytes.resize(std::size_t(size));
        size = nodus_headless_timing_reading(graph, bytes.data(), bytes.size());
    }
    canvas_hook::Result head;
    canvas_hook::TimingSnapshot snapshot;
    if (size <= 0 || size > std::int64_t(bytes.size()) ||
        !canvas_hook::decode_timing_snapshot(bytes.data(), std::size_t(size), head, snapshot) ||
        snapshot.edge_readings.size() != snapshot.edges.size()) return false;
    out = studio::graph_view::read(snapshot);
    return true;
}

inline bool current_policy(NodusHeadlessGraph* graph, graph_policy::Policy& policy) {
    const auto request = graph_policy::encode({});
    std::vector<std::uint8_t> bytes(1 << 20);
    auto count = nodus_headless_graph_policy(graph, request.data(), request.size(), bytes.data(), bytes.size());
    if (count > std::int64_t(bytes.size())) {
        bytes.resize(std::size_t(count));
        count = nodus_headless_graph_policy(graph, request.data(), request.size(), bytes.data(), bytes.size());
    }
    constexpr auto prefix = sizeof(graph_policy::Receipt);
    return count > std::int64_t(prefix) && count <= std::int64_t(bytes.size()) &&
        graph_policy::decode(bytes.data() + prefix, std::size_t(count) - prefix, policy);
}

template<class Step>
bool run(NodusHeadlessGraph* graph, const std::filesystem::path& file, Step&& step, bool& healthy) {
    namespace gp = graph_policy;
    using studio::graph_view::Reading;
    std::ofstream out(file.string() + ".tsv");
    const auto fail = [&](const char* reason) { out << "error\t" << reason << std::endl; return false; };
    Plan plan;
    if (!out || !read_plan(file, plan)) return fail("invalid configuration switch plan");
    int ticks = 0;
    for (const auto& s : plan.segments) ticks += s.ticks;
    if (nodus_headless_meter_edges(graph, ticks + 600, "whole configuration switching") < 0) return fail("edge meter refused");
    step(); // start the meter on the copy host's normal scheduled tick
    gp::Policy original;
    Reading measured;
    if (!healthy || !current_policy(graph, original) || !reading(graph, measured))
        return fail("could not read original policy and graph");
    std::map<Plan::Identity, std::string> names;
    for (const auto& t : measured.tables) if (!t.inst) names[{t.canvas, t.module}] = t.name;
    std::map<std::string, gp::Policy> policies{{"original", original}};
    for (const auto& [profile, changes] : plan.profiles) {
        auto& policy = policies[profile] = original;
        std::size_t matched = 0;
        for (auto& t : policy.tables) {
            const Plan::Identity id{t.canvas, t.module};
            const auto it = changes.find(id);
            if (it == changes.end()) continue;
            if (!names.contains(id) || names.at(id) != it->second.table) return fail("profile table identity changed");
            const auto& patch = it->second.setting;
            const auto set = [](int& field, int value) { if (value != gp::kLeave) field = value; };
            set(t.mode, patch.mode); set(t.skip, patch.skip); set(t.clock, patch.clock);
            set(t.batch, patch.batch); set(t.workers, patch.workers);
            ++matched;
        }
        if (matched != changes.size()) return fail("profile does not fit the original copy");
    }
    const auto supply = [&](const std::string& name) { return std::ranges::find(plan.supply, name) != plan.supply.end(); };
    const auto cables = [](const Reading& graph) {
        std::vector<std::array<int,12>> order;
        for (const auto& p : graph.paths) {
            if (p.inst || p.link) continue;
            const auto& a = graph.tables[std::size_t(p.a)];
            const auto& b = graph.tables[std::size_t(p.b)];
            order.push_back({p.canvas,a.canvas,a.module,p.from,b.canvas,b.module,p.to,p.plugged,
                             p.r.keep,p.r.on_change,p.r.empty,p.r.delay});
        }
        std::ranges::sort(order);
        return order;
    };
    const auto original_cables = cables(measured);
    auto topology = original.head.topology;
    const gp::Policy* current = &original;
    const auto switch_to = [&](const gp::Policy& next, gp::Receipt& receipt) {
        auto difference = gp::differing(*current, next);
        if (difference.tables.empty() && difference.paths.empty()) { current = &next; return true; }
        difference.head.command = std::uint32_t(gp::Command::apply);
        difference.head.topology = topology;
        const auto bytes = gp::encode(std::move(difference));
        const auto count = nodus_headless_graph_policy(graph, bytes.data(), bytes.size(), &receipt, sizeof receipt);
        if (count < std::int64_t(sizeof receipt) || receipt.status != int(gp::Status::done)) return false;
        current = &next;
        return true;
    };
    using Clock = std::chrono::steady_clock;
    const auto seconds = [](auto duration) { return std::chrono::duration<double>(duration).count(); };
    std::size_t segment = 0;
    bool complete = true;
    for (const auto& s : plan.segments) {
        gp::Receipt change;
        Reading begin, end;
        if (!switch_to(policies.at(s.profile), change)) { complete = false; break; }
        const int prior_tables = nodus_headless_get_module_count(graph);
        int fused = -1;
        if (s.phase == "fused") {
            const auto* repo = std::getenv("NODUS_TUNER_FUSION_ROOT");
            if (!repo) { out << "fusion_error\t" << s.profile << "\tmissing checkout\n"; complete = false; break; }
            char reason[16384]{};
            fused = nodus_headless_fuse_group(graph,nullptr,nullptr,0,repo,nullptr,2,reason,sizeof reason);
            if (fused < 0) {
                out << "fusion_error\t" << s.profile << '\t' << std::string(reason).substr(0,std::string(reason).find('\n')) << std::endl;
                continue;
            }
            out << "fusion\t" << s.profile << '\t' << fused << '\t' << nodus_headless_fused_units(graph) << std::endl;
        }
        const auto apart = [&] {
            if (fused < 0) return true;
            if (!nodus_headless_unfuse_tables(graph,fused)) {
                out << "restore_error\tunfuse refused\n";
                return false;
            }
            if (fused == prior_tables && nodus_headless_get_module_count(graph) == prior_tables + 1) {
                char reason[1024]{};
                if (!nodus_headless_remove_last_module(graph,reason,sizeof reason)) {
                    out << "restore_error\t" << reason << '\n';
                    return false;
                }
            }
            gp::Policy restored;
            Reading shape;
            if (!current_policy(graph,restored) || !reading(graph,shape)) return false;
            if (restored.tables.size() != current->tables.size() ||
                !std::equal(restored.tables.begin(),restored.tables.end(),current->tables.begin(),
                    [](const auto& a,const auto& b) { return a.canvas == b.canvas && a.module == b.module; }) ||
                !gp::differing(*current,restored).tables.empty() || cables(shape) != original_cables) {
                out << "restore_error\tsettings or cable endpoints changed\n";
                return false;
            }
            topology = restored.head.topology;
            return true;
        };
        if (s.phase == "fused" || s.phase == "unfused")
            for (int i = 0; i < 8 && healthy; ++i) step();
        const auto start = Clock::now();
        if (!reading(graph, begin)) { healthy &= apart(); complete = false; break; }
        const auto measure_start = Clock::now();
        double tick_wall = 0.;
        for (int i = 0; i < s.ticks && healthy; ++i) tick_wall += step();
        const auto measure_end = Clock::now();
        if (!healthy || !reading(graph, end) || !begin.same_graph(end) || begin.loan != end.loan) {
            healthy &= apart(); complete = false; break;
        }
        auto window = studio::graph_view::between(begin, std::move(end));
        std::uint64_t frames = 0, refused = 0, dropped = 0;
        bool video_metered = false;
        for (const auto& p : window.paths) {
            if (p.inst || p.link || !p.r.metered) continue;
            const auto& source = window.tables[std::size_t(p.a)].name;
            const auto& sink = window.tables[std::size_t(p.b)].name;
            if (supply(source) || supply(sink)) continue;
            if (sink == plan.video) { frames += p.r.reads; video_metered = true; }
            if (!p.r.keep) { refused += p.r.refused; dropped += p.r.dropped; }
            if (!(p.r.reads || p.r.refused || p.r.dropped)) continue;
            out << "edge\t" << segment << '\t' << p.canvas << '\t' << p.index << '\t' << source << '\t' << p.from
                << '\t' << sink << '\t' << p.to << '\t' << p.r.reads << '\t' << p.r.dropped << '\t'
                << p.r.refused << '\t' << p.r.occupancy_sum << '\t' << p.r.keep << '\n';
        }
        out << "segment\t" << segment++ << '\t' << s.phase << '\t' << s.profile << '\t' << window.ticks << '\t'
            << window.run << '\t' << 1e3 * tick_wall << '\t' << seconds(Clock::now() - start)
            << '\t' << change.apply_ns << '\t' << change.tables_changed << '\t' << frames << '\t'
            << video_metered << '\t' << refused << '\t' << dropped << '\t'
            << std::chrono::duration_cast<std::chrono::microseconds>(measure_start.time_since_epoch()).count() << '\t'
            << std::chrono::duration_cast<std::chrono::microseconds>(measure_end.time_since_epoch()).count() << std::endl;
        if (!apart()) { healthy = false; return fail("could not restore topology after native fusion"); }
    }
    gp::Receipt repair;
    if (!switch_to(original, repair)) { healthy = false; return fail("could not restore the original configuration"); }
    if (!complete) return fail("configuration or timing snapshot refused during run");
    out << "complete\t" << segment << std::endl;
    return bool(out);
}
}

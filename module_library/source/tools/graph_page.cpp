// graph_page: serves the graph viewer's page over HTTP, for whoever looks at this canvas and the instances linked to it.
// Any instance can hold this row, so any of them can be the one that serves (owner, 2026-12-25: "give it the row and let it
// host"; "we could make ourselves indifferent to who serves"). It only shows: nothing sent here changes a graph.
//
//   GET /graph       the page. It is in this library, so it loads whatever the graph is doing.
//   GET /api/graph   the graph's latest reading as JSON; ?every=<seconds> between readings, ?have=<version> gives 204 while
//                    that is the latest. Any path before these two is ignored, so a front may put the page where it likes.
//                    ?look=all, here or feed:<a linked instance's name> says what a viewer has on the page (204), every few
//                    seconds: an instance that rests until it is watched goes on for its own viewers only (graph_rest.cpp).
//   GET /graph-data  what the cables carry right now (edge_samples.h) as JSON; ?columns=<16 to 512>, ?have=<version> as above. This
//                    slows the graph and shows its packets, so it is for this machine only: whatever a front passed on is
//                    refused, and a front that checks who asks (Meowdoku, for signed-in people) asks for it itself.
//
// Ports: "answers" in and "requests" out, cabled to a hook port of the top canvas (canvas_hook.h GraphPage). While somebody
// looks it asks for the next reading; when nobody has for a while it asks for nothing, and the meter's lease runs out.
// The page's port is on this machine only; a front (Apache) gives it to the world. Its table is Free with a clock of its
// own. No call here waits.
#include "canvas_hook.h"
#include "contract_listener.h"
#include "edge_samples.h"
#include "graph_peer.h"
#include "nodus_graph_dump.h"
#include "nodus_graph_policy_page.h"
#include "nodus_graph_samples_page.h"
#include "nodus_link.h"
#include "nodus_work_records.h"
#include "tool_registry.h"

#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nodus::work {

// The page's end with the samples' script (nodus_graph_samples_page.h) and the administrator's (nodus_graph_policy_page.h) as the last of it.
inline std::string with_samples(std::string tail) {
    const auto end = tail.rfind("</script>");
    return end == std::string::npos ? tail : tail.insert(end, std::string(house_load::graph_samples_page) + house_load::graph_policy_page);
}

class GraphPageTool final : public ITool {
    using Clock = std::chrono::steady_clock;
    using Wire = contracts::WireSocket;
    using Bytes = std::shared_ptr<const std::string>;
public:
    GraphPageTool() {
        const std::string before = std::string(house_load::GraphDump::page_head), after = std::string(house_load::GraphDump::pages_end) +
            house_load::graph_edges_page + house_load::graph_buds_page + with_samples(house_load::GraphDump::page_tail);
        uint64_t name = 1469598103934665603ull;     // the page's own script, named by what it is: a page open since another build loads itself again
        for (const auto* s : {&before, &after}) for (const char c : *s) name = (name ^ uint8_t(c)) * 1099511628211ull;
        char hex[24];
        std::snprintf(hex, sizeof hex, "%016llx", (unsigned long long)name);
        shell_ = hex;
        page_ = std::make_shared<const std::string>(before + "const LIVE='api/graph', SHELL='" + shell_ + "';\n" + house_load::GraphDump::pages_begin + after);
    }
    ~GraphPageTool() override { close(); }
    const char* id_cstr() const noexcept override { return "nodus.graph.page"; }
    const char* name_cstr() const noexcept override { return "Graph page"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override { close(); }
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}

    // Saved as text: "nodus graph page 1", then "port <n>".
    bool serialize(OutputArchive& out) const override {
        const std::string all = "nodus graph page 1\nport " + std::to_string(port_) + "\n";
        const uint64_t n = all.size();
        return out.write(&n, sizeof(n)) && out.write(all.data(), all.size());
    }
    bool deserialize(InputArchive& in) override {
        uint64_t n = 0;
        if (!in.read(&n, sizeof(n)) || n > 4096) return false;
        std::string all(size_t(n), '\0');
        const std::string head = "nodus graph page 1\nport ";
        if (!in.read(all.data(), all.size()) || all.compare(0, head.size(), head)) return false;
        const long port = std::strtol(all.c_str() + head.size(), nullptr, 10);
        if (port < 1 || port > 65535) return false;
        if (int(port) != port_) close();
        port_ = int(port);
        return true;
    }
    int32_t port_count() const override { return 0; }
    ToolPortSpec port_spec(int32_t) const override { return {}; }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t i) const override {
        if (i == 0) return {ToolPortKind::Argument, 0.f, .5f, "answers", 8};
        if (i == 1) return {ToolPortKind::Return, 1.f, .5f, "requests", 8};
        return {};
    }

    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded = true;
        const auto* ports = ctx.row_ports;
        if (!ports || !ports->consume || !ports->publish || !port_) return;
        hear(*ports);
        listen_here();
        serve();
        ask(*ports);
        ask_samples(*ports);
    }

private:
    static constexpr size_t most_visits = 64, most_head = 8192, most_a_turn = 4u << 20;
    static constexpr auto patience = std::chrono::seconds(30), looking = std::chrono::seconds(10), quiet = std::chrono::seconds(8);
    struct Visit { SOCKET s = INVALID_SOCKET; Clock::time_point came{}; std::string head, answer; Bytes body; size_t sent = 0; };

    std::string shell_;
    Bytes page_, reading_;
    int port_ = 0;
    SOCKET listener_ = INVALID_SOCKET;
    Clock::time_point retry_{};
    bool refused_ = false;
    std::vector<Visit> visits_;
    std::map<int, Clock::time_point> wanted_;       // the seconds between readings each viewer asked for, and when last
    std::map<std::string, Clock::time_point> on_page_;   // what viewers have on the page: "all", "here", "feed <name>"; when last said
    Clock::time_point began_{};
    uint64_t version_ = 0, tag_ = 0, held_ = 0;
    bool asked_ = false;
    Clock::time_point asked_at_{}, answered_{};
    Bytes samples_;                                 // what the cables carry, while somebody looks at that
    int columns_ = 0;
    uint64_t sample_version_ = 0, sample_tag_ = 0;
    bool sampling_ = false;
    Clock::time_point sampled_at_{}, sampled_for_{};

    void close() {
        for (auto& v : visits_) contracts::platform::close_socket(v.s);
        visits_.clear();
        if (listener_ != INVALID_SOCKET) contracts::platform::close_socket(listener_);
        listener_ = INVALID_SOCKET;
        if (held_) nodus_tensor_destroy(held_);
        held_ = 0; asked_ = false;
    }

    // ---- the graph ---------------------------------------------------------------------------------------------------
    void hear(const ToolRowPortAccess& ports) {
        uint64_t h = 0;
        for (size_t n = 0; ports.consume(ports.host, 0, &h, sizeof(h), &n) && n == sizeof(h) && h;) {
            const auto given = link::tensor_of(h);
            nodus_tensor_destroy(h);
            canvas_hook::Result r;
            if (given.dtype != NODUS_DTYPE_U8 || given.bytes.size() < sizeof(r)) continue;
            std::memcpy(&r, given.bytes.data(), sizeof(r));
            if (r.op == uint32_t(canvas_hook::Op::EdgeSamples)) {
                if (r.tag != sample_tag_ || !sampling_) continue;
                sampling_ = false;
                std::vector<edge_samples::Feed> feeds;
                if (r.status != 1 || !edge_samples::decode(given.bytes.data() + sizeof(r), given.bytes.size() - sizeof(r), feeds)) continue;
                samples_ = std::make_shared<const std::string>(edge_samples::to_json(feeds));
                ++sample_version_;
                continue;
            }
            if (r.tag != tag_ || !asked_) continue;
            asked_ = false;
            answered_ = Clock::now();
            if (r.status != 1 || r.value != 1 || given.bytes.size() <= sizeof(r) + sizeof(uint64_t)) continue;   // 0: nothing newer
            std::memcpy(&version_, given.bytes.data() + sizeof(r), sizeof(version_));
            reading_ = std::make_shared<const std::string>(given.bytes.begin() + sizeof(r) + sizeof(version_), given.bytes.end());
        }
    }
    // A viewer that says nothing of it (an older page, a program) has everything on it; one that just came is about to say.
    std::string looked_at(Clock::time_point now) {
        std::erase_if(on_page_, [&](const auto& l) { return now - l.second > looking; });
        std::string all;
        for (const auto& [l, at] : on_page_) all += l + "\n";
        return all.empty() && now - began_ > std::chrono::seconds(4) ? "all\n" : all;
    }
    void ask(const ToolRowPortAccess& ports) {
        if (held_) { if (ports.publish(ports.host, 1, &held_, sizeof(held_))) held_ = 0; return; }
        const auto now = Clock::now();
        if (asked_ && now - asked_at_ < quiet) return;                       // one that was lost is asked again
        std::erase_if(wanted_, [&](const auto& w) { return now - w.second > std::max<Clock::duration>(looking, std::chrono::seconds(2 * w.first)); });
        if (wanted_.empty() || now - asked_at_ < std::chrono::milliseconds(250)) return;
        const auto bytes = canvas_hook::request(canvas_hook::Op::GraphPage, ++tag_, -1, -1, wanted_.begin()->first * 1000, -1, looked_at(now), &version_, sizeof(version_));
        held_ = graph_peer::tensor_of(bytes.data(), bytes.size());
        asked_ = held_ != 0; asked_at_ = now;
        if (held_ && ports.publish(ports.host, 1, &held_, sizeof(held_))) held_ = 0;
    }
    // Asked for only while somebody has just asked here, and one at a time, however many they are.
    void ask_samples(const ToolRowPortAccess& ports) {
        const auto now = Clock::now();
        if (!columns_) return;
        if (now - sampled_for_ > std::chrono::seconds(3)) { columns_ = 0; samples_.reset(); return; }
        if (held_ || (sampling_ && now - sampled_at_ < std::chrono::seconds(3)) || now - sampled_at_ < std::chrono::milliseconds(200)) return;
        const auto bytes = canvas_hook::request(canvas_hook::Op::EdgeSamples, ++sample_tag_, -1, -1, columns_, 1, {}, nullptr, 0);
        const uint64_t h = graph_peer::tensor_of(bytes.data(), bytes.size());
        sampled_at_ = now;
        sampling_ = h && ports.publish(ports.host, 1, &h, sizeof(h));
        if (h && !sampling_) nodus_tensor_destroy(h);
    }

    // ---- the visitors ------------------------------------------------------------------------------------------------
    void listen_here() {
        if (listener_ != INVALID_SOCKET || Clock::now() < retry_) return;
        contracts::ensure_sockets();
        const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in a{};
        a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = htons(contracts::listen_here(uint16_t(port_)));
        if (s != INVALID_SOCKET && contracts::platform::reuse_listen_port(s) && bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0 &&
            listen(s, 16) == 0 && contracts::platform::set_nonblocking(s)) { listener_ = s; refused_ = false; return; }
        if (s != INVALID_SOCKET) contracts::platform::close_socket(s);
        if (!refused_) std::fprintf(stderr, "[graph page] port %d is taken; waits for it\n", port_);
        refused_ = true; retry_ = Clock::now() + std::chrono::seconds(2);
    }
    void serve() {
        while (listener_ != INVALID_SOCKET && visits_.size() < most_visits) {
            const SOCKET c = accept(listener_, nullptr, nullptr);
            if (c == INVALID_SOCKET) break;
            if (!contracts::platform::set_nonblocking(c)) { contracts::platform::close_socket(c); continue; }
            const int room = 1 << 20;
            setsockopt(c, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&room), sizeof(room));
            visits_.push_back({c, Clock::now()});
        }
        for (size_t i = 0; i < visits_.size();) {
            if (!attend(visits_[i])) { ++i; continue; }
            contracts::platform::close_socket(visits_[i].s);
            visits_.erase(visits_.begin() + ptrdiff_t(i));
        }
    }
    // True when the visit is over.
    bool attend(Visit& v) {
        if (Clock::now() - v.came > patience) return true;
        if (v.answer.empty()) {
            char buffer[2048];
            for (;;) {
                const int n = ::recv(v.s, buffer, sizeof(buffer), 0);
                if (n == 0 || (n < 0 && !contracts::platform::would_block())) return true;
                if (n < 0) return false;
                v.head.append(buffer, size_t(n));
                if (const auto end = v.head.find("\r\n\r\n"); end != std::string::npos) { v.head.resize(end + 2); break; }
                if (v.head.size() > most_head) return true;
            }
            reply(v);
        }
        const size_t whole = v.answer.size() + (v.body ? v.body->size() : 0);
        for (size_t turn = 0; v.sent < whole && turn < most_a_turn;) {
            const bool head = v.sent < v.answer.size();
            const auto& from = head ? v.answer : *v.body;
            const size_t at = head ? v.sent : v.sent - v.answer.size();
            const int n = ::send(v.s, from.data() + at, int(std::min<size_t>(from.size() - at, 1u << 20)), link::platform::kSendFlags);
            if (n < 0 && contracts::platform::would_block()) return false;
            if (n <= 0) return true;
            v.sent += size_t(n); turn += size_t(n);
        }
        if (v.sent < whole) return false;
        // The last bytes are on their way: the other side closes, or a while later this one does.
        ::shutdown(v.s, 1);
        char rest[256];
        const int n = ::recv(v.s, rest, sizeof(rest), 0);
        return n == 0 || (n < 0 && !contracts::platform::would_block());
    }
    static void say(Visit& v, const char* status, const char* kind, Bytes body, const std::string& more = {}) {
        v.answer = std::string("HTTP/1.1 ") + status + "\r\nCache-Control: no-store\r\nConnection: close\r\nX-Content-Type-Options: nosniff\r\n" + more +
                   (body || std::string(status) != "204 No Content" ? "Content-Type: " + std::string(kind) + "\r\nContent-Length: " + std::to_string(body ? body->size() : 0) + "\r\n" : "") + "\r\n";
        v.body = std::move(body);
    }
    void reply(Visit& v) {
        const auto text = [](std::string s) { return std::make_shared<const std::string>(std::move(s)); };
        static constexpr auto vertex =
#include "nodus_graph_edges_vs.inc"
            ;
        static constexpr auto fragment = "precision highp float;\n"
#include "nodus_graph_edges_fs.inc"
            ;
        const auto first = v.head.substr(0, v.head.find("\r\n"));
        if (first.rfind("GET ", 0)) return say(v, "405 Method Not Allowed", "application/json", text("{\"error\":\"This page only shows\"}"));
        std::string target = first.substr(4, first.find(' ', 4) - 4), query;
        if (const auto q = target.find('?'); q != std::string::npos) { query = "&" + target.substr(q + 1); target.resize(q); }
        const auto ends = [&](const std::string& end) { return target.size() >= end.size() && !target.compare(target.size() - end.size(), end.size(), end); };
        if (ends("/api/graph")) return reading(v, query);
        if (target == "/graph-shader/edge.vert") return say(v, "200 OK", "text/plain; charset=utf-8", text(vertex));
        if (target == "/graph-shader/edge.frag") return say(v, "200 OK", "text/plain; charset=utf-8", text(fragment));
        if (target == "/graph-data") return samples(v, query);
        if (ends("/graph") || target == "/") return say(v, "200 OK", "text/html; charset=utf-8", page_,
            "Cross-Origin-Opener-Policy: same-origin\r\nCross-Origin-Embedder-Policy: require-corp\r\n");
        say(v, "404 Not Found", "application/json", text("{\"error\":\"Not here\"}"));
    }
    static std::string plain(const std::string& s) {                         // %20 and its like, and + for a space
        std::string out;
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] == '%' && i + 2 < s.size() && std::isxdigit(uint8_t(s[i + 1])) && std::isxdigit(uint8_t(s[i + 2]))) { out += char(std::stoi(s.substr(i + 1, 2), nullptr, 16)); i += 2; }
            else out += s[i] == '+' ? ' ' : s[i];
        }
        return out;
    }
    static std::string asked_for(const std::string& query, const char* name) {
        const auto at = query.find(std::string("&") + name + "=");
        if (at == std::string::npos) return {};
        const auto from = at + std::strlen(name) + 2;
        return query.substr(from, query.find('&', from) - from);
    }
    void samples(Visit& v, const std::string& query) {
        const auto text = [](const char* s) { return std::make_shared<const std::string>(s); };
        std::string head = v.head;
        for (char& c : head) c = char(std::tolower(uint8_t(c)));
        for (const char* passed : {"\r\nx-forwarded-", "\r\nforwarded:", "\r\nvia:", "\r\norigin:"})
            if (head.find(passed) != std::string::npos) return say(v, "403 Forbidden", "application/json", text("{\"error\":\"Only on this machine\"}"));
        const auto wide = asked_for(query, "columns");
        const int columns = wide.empty() ? 256 : std::atoi(wide.c_str());
        if (columns < edge_samples::kLeast || columns > edge_samples::kMost) return say(v, "400 Bad Request", "application/json", text("{\"error\":\"16 to 512 columns\"}"));
        columns_ = columns_ ? std::max(columns_, columns) : columns;
        sampled_for_ = Clock::now();
        const auto now = sampled_for_;
        if (wanted_.empty()) { wanted_[2] = now; began_ = now; }                               // the meter it is copied by goes on with a reader
        if (!samples_) return say(v, "202 Accepted", "application/json", text("{\"state\":\"starting\"}"));
        const auto version = std::to_string(sample_version_);
        if (asked_for(query, "have") == version) return say(v, "204 No Content", "", {});
        say(v, "200 OK", "application/json", samples_, "X-Graph-Version: " + version + "\r\n");
    }
    void reading(Visit& v, const std::string& query) {
        const auto asked = [&](const char* name) { return asked_for(query, name); };
        const auto every = asked("every");
        const int seconds = every.empty() ? 2 : std::atoi(every.c_str());
        if (seconds < 1 || seconds > 300)
            return say(v, "400 Bad Request", "application/json", std::make_shared<const std::string>("{\"error\":\"Ask for readings 1 to 300 seconds apart\"}"));
        const auto now = Clock::now();
        const bool began = wanted_.empty();
        if (const auto look = plain(asked("look")); !look.empty()) {
            const std::string line = look.rfind("feed:", 0) == 0 ? "feed " + look.substr(5) : look;
            const bool good = (look == "all" || look == "here" || (line.size() > 5 && line.size() <= 205 && line[4] == ' ')) && line.find('\n') == std::string::npos;
            if (!good) return say(v, "400 Bad Request", "application/json", std::make_shared<const std::string>("{\"error\":\"Look at all, here or feed:<name>\"}"));
            const bool fresh = !on_page_.count(line);
            if (!fresh || on_page_.size() < 64) on_page_[line] = now;
            if (fresh) asked_at_ = {};                                       // it is told at once
            return say(v, "204 No Content", "", {});
        }
        if (began) began_ = now;
        wanted_[seconds] = now;
        if (began) answered_ = now;                                          // it was not listening: that silence is not the graph's
        std::string away;
        if (now - answered_ > quiet + std::chrono::seconds(2)) away = "X-Graph-Down: " + std::to_string(std::chrono::duration_cast<std::chrono::seconds>(now - answered_).count()) + "\r\n";
        if (!reading_) return say(v, "202 Accepted", "application/json", std::make_shared<const std::string>("{\"state\":\"starting\",\"down\":null}"), away);
        const auto version = std::to_string(version_);
        if (asked("have") == version) return say(v, "204 No Content", "", {}, away);
        say(v, "200 OK", "application/json", reading_, "X-Graph-Version: " + version + "\r\nX-Graph-Edit: 0\r\nX-Graph-Shell: " + shell_ + "\r\n" + away);
    }
};

}  // namespace nodus::work

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new nodus::work::GraphPageTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* tool) { delete tool; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }

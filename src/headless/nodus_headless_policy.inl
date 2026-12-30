// How this instance fuses and encapsidates itself, and the orders it passes to the instances it looks at
// (include/instance_policy.h, canvas_hook.h InstancePolicy and PeerPolicy). Included by nodus_headless_abi.cpp.
// Nothing here waits for another instance: an order is left, and its answer is asked for later.
#include "instance_policy.h"

namespace {
constexpr size_t kPeerOrders = 16;
constexpr uint64_t kOrderAnswer = 10'000'000'000ull;      // ns an order may go unanswered before the next one is given

std::string one_line(std::string s) {
    for (auto& c : s) if (static_cast<unsigned char>(c) < 32) c = ' ';
    return s;
}

struct PolicyCapsule { NodusHeadlessGraph* canvas; int32_t ordinal, module, row; nodus::instance_policy::CapsulePolicy policy; bool made = false; };   // made: by "capsules on"
std::vector<PolicyCapsule> capsules_of(const std::vector<NodusHeadlessGraph*>& tree) {
    std::vector<PolicyCapsule> out;
    for (size_t c = 0; c < tree.size(); ++c)
        for (int32_t m = 0, tables = nodus_headless_get_module_count(tree[c]); m < tables; ++m)
            for (int32_t r = 0, rows = nodus_headless_get_module_row_count(tree[c], m); r < rows; ++r) {
                const auto* tool = static_cast<const ITool*>(gp_canvas_module_row_tool(tree[c]->ctx, m, r));
                if (!tool || (tool->caps() & ToolCaps::Capsule) == ToolCaps::None) continue;
                PolicyCapsule is{tree[c], int32_t(c), m, r, {}};
                if (gp_canvas_get_module_capsule(tree[c]->ctx, m, &is.policy)) { is.made = true; out.push_back(is); continue; }
                size_t bytes = 0;
                if (nodus_headless_get_row_state(tree[c], m, r, reinterpret_cast<uint8_t*>(&is.policy), sizeof(is.policy), &bytes) && bytes == sizeof(is.policy) && is.policy.ok())
                    out.push_back(is);
            }
    return out;
}

// The checkout and builder this instance may fuse with: its table's own, else what its host gave it.
std::pair<std::string, std::string> fuse_tools(NodusHeadlessGraph* top, int32_t keeper) {
    std::pair<std::string, std::string> out;
    if (keeper >= 0) {
        std::istringstream in(keeper_says(top, keeper));
        for (std::string l; std::getline(in, l);) {
            if (l.rfind("repo ", 0) == 0) out.first = l.substr(5);
            else if (l.rfind("builder ", 0) == 0) out.second = l.substr(8);
        }
    }
    if (out.first.empty() || out.second.empty()) out = {top->fuse_checkout, top->fuse_builder};
    return out;
}

std::string policy_stands(NodusHeadlessGraph* top, const std::vector<NodusHeadlessGraph*>& tree) {
    const int32_t keeper = module_by_label(top, kKeeperTable);
    int32_t paused = 1;
    if (keeper >= 0) nodus_headless_get_module_paused(top, keeper, &paused);
    const auto tools = fuse_tools(top, keeper);
    std::string out = std::string("fusing ") + (keeper < 0 ? "none" : paused ? "off" : "on") + "\nable " + (tools.first.empty() || tools.second.empty() ? "0" : "1") + "\n";
    if (keeper >= 0) {
        std::istringstream in(keeper_says(top, keeper));
        for (std::string l; std::getline(in, l);) {
            if (l.rfind("now ", 0) == 0) out += l + "\n";
            for (const char* name : nodus::instance_policy::kNumbers) if (l.rfind(std::string(name) + " ", 0) == 0) out += "number " + l + "\n";
        }
    }
    for (size_t c = 0; c < tree.size(); ++c)
        for (int32_t m = 0, n = nodus_headless_get_module_count(tree[c]); m < n; ++m) {
            FusedTable was;
            int32_t still = 0;
            nodus_headless_get_module_paused(tree[c], m, &still);
            if (!still && read_fused(tree[c], m, false, was))
                out += "fused " + std::to_string(c) + " " + std::to_string(m) + " " + std::to_string(was.places.size()) + " " + one_line(label_of(tree[c], m)) + "\n";
        }
    const auto& next = top->capsule_periods;
    out += "periods " + std::to_string(next.fast_ms) + " " + std::to_string(next.slow_ms) + " " + std::to_string(next.idle_ms) + "\n";
    static constexpr const char* kStates[] = {"dormant", "waking", "running", "failed"};
    for (const auto& c : capsules_of(tree)) {
        out += "capsule " + std::to_string(c.ordinal) + " " + std::to_string(c.module) + " " + kStates[std::min(c.policy.state, 3u)] + (c.policy.awake ? " awake " : " auto ") +
               std::to_string(c.policy.fast_ms) + " " + std::to_string(c.policy.slow_ms) + " " + std::to_string(c.policy.idle_ms) + " " + one_line(label_of(c.canvas, c.module)) + "\n";
        if (c.made) out += "made " + std::to_string(c.ordinal) + " " + std::to_string(c.module) + " " +
                           one_line(nodus::row_capsule_says(static_cast<const ITool*>(gp_canvas_module_row_tool(c.canvas->ctx, c.module, c.row)))) + "\n";
    }
    for (size_t c = 0; c < tree.size(); ++c)
        for (int32_t m = 0, n = nodus_headless_get_module_count(tree[c]); m < n; ++m) {
            int32_t still = 0;
            nodus_headless_get_module_paused(tree[c], m, &still);
            if (!still && gp_canvas_module_may_be_capsule(tree[c]->ctx, m)) out += "could " + std::to_string(c) + " " + std::to_string(m) + " " + one_line(label_of(tree[c], m)) + "\n";
        }
    return out;
}

// "asked N", the order's number; then, once it has been answered, "answered N 1|0" and all that instance said.
std::string peer_order_stands(const std::deque<PeerOrder>& orders, uint64_t number) {
    std::string out = "asked " + std::to_string(number) + "\n";
    for (const auto& o : orders) if (o.number == number && o.answered) out += "answered " + std::to_string(number) + (o.good ? " 1\n" : " 0\n") + o.answer;
    return out;
}

// "at NAME" and an order for that linked instance, or "answer N": how its order N stands.
int32_t order_peer(NodusHeadlessGraph* top, const std::string& name, const std::string& order, std::string& said) {
    auto& orders = top->peer_orders[name];
    if (order.rfind("answer ", 0) == 0) {
        said = peer_order_stands(orders, std::strtoull(order.c_str() + 7, nullptr, 10));
        return 1;
    }
    bool there = false;
    nodus::graph_peer::Peer peer;
    for (int32_t i = 0, n = top->graph_report ? top->graph_report->peer(-1, peer) : 0; i < n && !there; ++i) {
        top->graph_report->peer(i, peer);
        there = peer.link.via.empty() && peer.name == name;
    }
    if (!there) { said = "no linked instance of that name answers here now"; return -1; }
    while (orders.size() >= kPeerOrders && orders.front().answered) orders.pop_front();
    if (orders.size() >= kPeerOrders) { said = "too many orders wait for that instance"; return -1; }
    PeerOrder o;
    o.number = ++top->order_number; o.left_ns = steady_ns(); o.text = order;
    orders.push_back(std::move(o));
    said = peer_order_stands(orders, top->order_number);
    return 1;
}

int32_t run_instance_policy(NodusHeadlessGraph* g, const std::string& text, std::string& said) {
    using nodus::instance_policy::CapsulePolicy;
    if (g->parent) { said = "ask the top canvas"; return -1; }
    if (text.empty() || text.size() > nodus::instance_policy::kMostOrder) { said = "an order is 1 to 4096 bytes"; return -1; }
    if (text.rfind("at ", 0) == 0) {
        const auto end = text.find('\n');
        if (end == std::string::npos || end + 1 >= text.size() || end == 3) { said = "which instance, and on the next lines what for"; return -1; }
        return order_peer(g, text.substr(3, end - 3), text.substr(end + 1), said);
    }
    if (text == "stop") { g->stop_asked = true; said = "stopping\n"; return 1; }
    std::vector<NodusHeadlessGraph*> tree;
    { PolicySuspension held; tree = PolicyTopology(g, held).canvases; if (!held.ok) { said = "its tables did not stand still for it"; return -1; } }

    // Read whole before any of it is done: an order that has a mistake in it changes nothing.
    int32_t fusing = -1;
    bool apart = false;
    std::vector<std::pair<int32_t, int32_t>> apart_these;
    std::map<std::string, int32_t> numbers;
    auto capsules = capsules_of(tree);
    std::vector<bool> told(capsules.size(), false);
    auto periods = g->capsule_periods;
    std::vector<std::pair<int32_t, int32_t>> engage, release;
    std::istringstream in(text);
    for (std::string l; std::getline(in, l);) {
        std::istringstream words(l);
        std::vector<std::string> w;
        for (std::string one; words >> one;) w.push_back(one);
        if (w.empty() || (w.size() == 1 && w[0] == "say")) continue;
        const auto bad = [&](const std::string& why) { said = why + ": " + one_line(l); return -1; };
        const auto whole = [](const std::string& s, int32_t& out) {
            const auto r = std::from_chars(s.data(), s.data() + s.size(), out);
            return r.ec == std::errc{} && r.ptr == s.data() + s.size();
        };
        if (w.size() < 2) return bad("not an order");
        if (w[0] == "fusing") {
            int32_t a = 0, b = 0;
            if (w.size() == 2 && (w[1] == "on" || w[1] == "off")) fusing = w[1] == "on";
            else if (w[1] == "apart" && w.size() == 2) apart = true;
            else if (w[1] == "apart" && w.size() == 4 && whole(w[2], a) && whole(w[3], b) && a >= 0 && size_t(a) < tree.size() && b >= 0) apart_these.push_back({a, b});
            else if (w[1] == "set" && w.size() == 4 && whole(w[3], a) && a >= 0 &&
                     std::any_of(std::begin(nodus::instance_policy::kNumbers), std::end(nodus::instance_policy::kNumbers), [&](const char* n) { return w[2] == n; })) numbers[w[2]] = a;
            else return bad("not an order for fusing");
        } else if (w[0] == "capsules") {
            int32_t canvas = -1, table = -1, ms = 0;
            if (w.size() > 3 && w[w.size() - 3] == "at") {
                if (!whole(w[w.size() - 2], canvas) || !whole(w.back(), table) || canvas < 0 || table < 0) return bad("no such table");
                w.resize(w.size() - 3);
            }
            if (w.size() == 2 && w[1] == "on") {
                if (table >= 0) {
                    if (size_t(canvas) >= tree.size() || table >= nodus_headless_get_module_count(tree[size_t(canvas)])) return bad("no such table");
                    engage.push_back({canvas, table});
                } else for (size_t c = 0; c < tree.size(); ++c) for (int32_t m = 0, n = nodus_headless_get_module_count(tree[c]); m < n; ++m) {
                    FusedTable was;
                    int32_t still = 0;
                    nodus_headless_get_module_paused(tree[c], m, &still);
                    if (!still && gp_canvas_module_may_be_capsule(tree[c]->ctx, m) && read_fused(tree[c], m, false, was)) engage.push_back({int32_t(c), m});
                }
                if (engage.empty()) return bad("no fused table here can be encapsidated");
                continue;
            }
            if (w.size() == 2 && w[1] == "off") {
                const size_t before = release.size();
                for (const auto& c : capsules) if (c.made && (table < 0 || (c.ordinal == canvas && c.module == table))) release.push_back({c.ordinal, c.module});
                if (release.size() == before) return bad(table >= 0 ? "that table was not encapsidated by an order" : "no table was encapsidated by an order");
                continue;
            }
            const bool timing = w.size() == 4 && w[1] == "set" && (w[2] == "fast" || w[2] == "slow" || w[2] == "idle") && whole(w[3], ms) && ms > 0;
            if (!timing && !(w.size() == 2 && (w[1] == "auto" || w[1] == "awake" || w[1] == "rest" || w[1] == "again"))) return bad("not an order for encapsidated tables");
            bool any = false;
            if (timing && table < 0) { (w[2] == "fast" ? periods.fast_ms : w[2] == "slow" ? periods.slow_ms : periods.idle_ms) = uint32_t(ms); any = true; }
            for (size_t i = 0; i < capsules.size(); ++i) {
                auto& c = capsules[i];
                if (table >= 0 && (c.ordinal != canvas || c.module != table)) continue;
                any = true; told[i] = true;
                c.policy.changed = 1;
                if (timing) (w[2] == "fast" ? c.policy.fast_ms : w[2] == "slow" ? c.policy.slow_ms : c.policy.idle_ms) = uint32_t(ms);
                else if (w[1] == "again") c.policy.now = CapsulePolicy::again;
                else { c.policy.awake = w[1] == "awake"; if (w[1] == "rest") c.policy.now = CapsulePolicy::rest; }
            }
            if (!any) return bad(table >= 0 ? "that table is not encapsidated" : "nothing here is encapsidated");
        } else return bad("not an order");
    }
    if (!periods.ok()) { said = "the periods must rise: fast, slow, idle, up to an hour for slow and a day for idle"; return -1; }
    for (size_t i = 0; i < capsules.size(); ++i)
        if (told[i] && !capsules[i].policy.ok()) { said = "the periods must rise: fast, slow, idle, up to an hour for slow and a day for idle"; return -1; }
    int32_t keeper = module_by_label(g, kKeeperTable);
    const auto tools = fuse_tools(g, keeper);
    if ((fusing == 1 || !numbers.empty()) && (tools.first.empty() || tools.second.empty())) {
        said = "it was started without what fusing needs, a Nodus checkout and the row builder (--may-fuse)";
        return -1;
    }

    if (fusing == 0 && keeper >= 0) nodus_headless_set_module_paused(g, keeper, 1);        // before anything is taken apart
    if (fusing == 1 || !numbers.empty()) {
        int32_t paused = 1;
        if (keeper >= 0) nodus_headless_get_module_paused(g, keeper, &paused);
        if (!numbers.empty() || keeper < 0) {
            // The settings as they are, without how it stands, and the new numbers after them: the last one counts.
            std::string settings;
            std::istringstream was(keeper >= 0 ? keeper_says(g, keeper) : "nodus fuse keeper 1\nrepo " + tools.first + "\nbuilder " + tools.second + "\n");
            for (std::string l; std::getline(was, l);) if (l.rfind("now ", 0) != 0) settings += l + "\n";
            for (const auto& [name, value] : numbers) settings += name + " " + std::to_string(value) + "\n";
            keeper = lay_keeper(g, settings, said);
            if (keeper < 0) return -1;
        }
        const bool off = fusing < 0 ? paused != 0 : fusing == 0;                             // numbers alone switch nothing
        nodus_headless_set_module_paused(g, keeper, off ? 1 : 0);
    }
    std::string stuck;
    if (apart) for (size_t c = 0; c < tree.size(); ++c) for (int32_t m = 0, n = nodus_headless_get_module_count(tree[c]); m < n; ++m) {
        FusedTable was;
        int32_t still = 0;
        nodus_headless_get_module_paused(tree[c], m, &still);
        if (!still && read_fused(tree[c], m, false, was)) apart_these.push_back({int32_t(c), m});
    }
    for (const auto& [c, m] : apart_these)
        if (!nodus_headless_unfuse_tables(tree[size_t(c)], m)) stuck += (stuck.empty() ? "" : ", ") + one_line(label_of(tree[size_t(c)], m));
        else ++g->fuse_epoch;
    for (size_t i = 0; i < capsules.size(); ++i) if (told[i]) {
        const auto& c = capsules[i];
        WorkersStand still(c.canvas);
        if (c.made ? !gp_canvas_set_module_capsule(c.canvas->ctx, c.module, &c.policy, nullptr, 0) :
            !nodus_headless_set_row_state(c.canvas, c.module, c.row, reinterpret_cast<const uint8_t*>(&c.policy), sizeof(c.policy)))
            stuck += (stuck.empty() ? "" : ", ") + one_line(label_of(c.canvas, c.module));
    }
    const bool timed = periods.fast_ms != g->capsule_periods.fast_ms || periods.slow_ms != g->capsule_periods.slow_ms || periods.idle_ms != g->capsule_periods.idle_ms;
    g->capsule_periods = periods;
    auto made_now = periods;
    made_now.now = nodus::instance_policy::CapsulePolicy::again;
    for (const bool on : {false, true}) for (const auto& [c, m] : on ? engage : release) {
        auto* canvas = tree[size_t(c)];
        WorkersStand still(canvas);
        char why[256] = {};
        if (!gp_canvas_set_module_capsule(canvas->ctx, m, on ? &made_now : nullptr, why, int(sizeof(why)))) stuck += (stuck.empty() ? "" : ", ") + one_line(label_of(canvas, m)) + ": " + why;
        else ++g->fuse_epoch;
    }
    if (timed || !engage.empty() || !release.empty() || fusing >= 0 || !numbers.empty() || !apart_these.empty() || std::find(told.begin(), told.end(), true) != told.end()) {
        ++g->policy_told;
        std::fprintf(stderr, "[policy] told: %s%s%s\n", one_line(text).c_str(), stuck.empty() ? "" : "; not done for ", stuck.c_str());
    }
    said = policy_stands(g, tree);
    if (!stuck.empty()) { said = "not done for " + stuck; return -1; }
    return 1;
}

// Op::PeerPolicy, for the row that looks at that instance: the next order for it, or its answer to one.
int32_t run_peer_policy(NodusHeadlessGraph* g, const nodus::canvas_hook::RequestHead& h, const std::string& name, const uint8_t* data, std::string& said) {
    const auto at = g->peer_orders.find(name);
    if (g->parent || h.b < 0 || h.b > 1) return -1;
    if (at == g->peer_orders.end()) return h.b ? -1 : 0;
    const uint64_t now = steady_ns();
    if (h.b == 1) {
        nodus::canvas_hook::Result r;
        if (h.data_bytes < sizeof(r) || h.data_bytes > (4u << 20)) return -1;
        std::memcpy(&r, data, sizeof(r));
        for (auto& o : at->second) if (o.number == h.tag && !o.answered && o.given_ns) {
            o.answered = true; o.good = r.status == 1;
            o.answer.assign(reinterpret_cast<const char*>(data) + sizeof(r), size_t(h.data_bytes) - sizeof(r));
            return 1;
        }
        return -1;
    }
    for (auto& o : at->second) {
        if (o.answered) continue;
        if (o.given_ns && now - o.given_ns < kOrderAnswer) return 0;          // one at a time
        if (o.given_ns || now - o.left_ns > 3 * kOrderAnswer) {               // late is not done: it must not happen when nobody expects it
            o.answered = true; o.good = false; o.answer = "it did not answer";
            continue;
        }
        o.given_ns = now;
        said = o.text;
        return int32_t(o.number);
    }
    return 0;
}
} // namespace

extern "C" int32_t nodus_headless_instance_policy(NodusHeadlessGraph* g, const char* order, char* out, int32_t capacity) {
    if (!g || !g->ctx || !order || !out || capacity < 1) return 0;
    std::string said;
    const int32_t done = run_instance_policy(g, order, said);
    std::snprintf(out, size_t(capacity), "%s", said.c_str());
    return done > 0 ? 1 : 0;
}
extern "C" int32_t nodus_headless_stop_asked(NodusHeadlessGraph* g) { return g && g->stop_asked ? 1 : 0; }
extern "C" uint64_t nodus_headless_policy_told(NodusHeadlessGraph* g) { return g ? g->policy_told : 0; }
extern "C" int32_t nodus_headless_may_fuse(NodusHeadlessGraph* g, const char* repo, const char* builder) {
    if (!g || g->parent || !repo || !*repo || !builder || !*builder || std::strpbrk(repo, "\r\n") || std::strpbrk(builder, "\r\n")) return 0;
    g->fuse_checkout = repo; g->fuse_builder = builder;
    return 1;
}

// This instance as another one tunes it (include/graph_tuning.h). Included by nodus_headless_abi.cpp, after its copies.
//
// The full kit is a copy of the state alone (nodus_headless_copy.inl), read into memory by a thread of its own, and the row
// libraries this instance runs. It is asked for a part at a time, so no boundary does more than hand over a megabyte.
#include "graph_tuning.h"

struct InstanceKit {
    struct Piece { std::string name, path, hash; uint64_t bytes = 0; };
    std::string folder, viewer_key;
    std::vector<Piece> pieces;                              // the state first, then the libraries
    std::vector<uint8_t> state;
    std::string why;
    std::future<void> reading;
    std::atomic<bool> ready{false};
};

namespace {
constexpr const char* kKitCopy = "Tuning-copy";
constexpr const char* kKitViewer = "copy.Tuning-copy";
constexpr const char* kKitViewerKey = "copy-graph.key";

std::string kit_hash(const std::vector<uint8_t>& bytes) { return nodus::graph_tuning::piece_hash(bytes.data(), bytes.size()); }
bool whole_file(const std::filesystem::path& path, std::vector<uint8_t>& out) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return false;
    out.resize(size_t(in.tellg()));
    in.seekg(0);
    return out.empty() || bool(in.read(reinterpret_cast<char*>(out.data()), std::streamsize(out.size())));
}

// The written state into one piece and off the disk again, and each library's size and hash.
void read_instance_kit(std::shared_ptr<InstanceKit> kit, std::vector<std::string> libraries) {
    namespace fs = std::filesystem;
    const fs::path root(kit->folder);
    nodus::link::Writer w;
    std::vector<uint8_t> bytes;
    std::vector<fs::path> files{root / "copy.canvas", root / "start.args"};
    std::error_code e;
    for (const auto& f : fs::recursive_directory_iterator(root / "copy.canvas.modules", e)) if (f.is_regular_file(e)) files.push_back(f.path());
    w.u(nodus::graph_tuning::kKitMagic, 4);
    w.u(files.size() + !kit->viewer_key.empty());
    if (!kit->viewer_key.empty()) {
        if (!whole_file(kit->viewer_key, bytes) || bytes.size() != 32) kit->why = "its copy link key could not be read";
        w.str(kKitViewerKey);
        w.blob(bytes);
    }
    for (const auto& f : files) {
        if (!whole_file(f, bytes)) { kit->why = "its state could not be read back"; break; }
        w.str(f.lexically_relative(root).generic_string());
        w.blob(bytes);
    }
    kit->state = std::move(w.b);
    kit->pieces.push_back({nodus::graph_tuning::kStateName, "", kit_hash(kit->state), kit->state.size()});
    for (const auto& library : libraries) {
        if (!whole_file(library, bytes)) { kit->why = "a row library could not be read: " + library; break; }
        kit->pieces.push_back({fs::path(library).filename().generic_string(), library, kit_hash(bytes), bytes.size()});
    }
    fs::remove(root / "copy.canvas", e);
    fs::remove(root / "start.args", e);
    fs::remove_all(root / "copy.canvas.modules", e);
    kit->ready = true;
}

// Hook InstanceKit: the answer's value, and what comes after it.
int32_t run_instance_kit_request(NodusHeadlessGraph* g, const nodus::canvas_hook::RequestHead& h, const std::string& text, std::string& said) {
    if (g->parent) { said = "a kit is of the whole instance: ask its top canvas"; return -1; }
    auto& kit = g->instance_kit;
    if (h.a == 0) {
        if (text.empty()) { said = "no folder to write it in"; return -1; }
        if (kit && kit->reading.valid() && !kit->ready) { said = "the last one is still being read"; return -1; }
        const auto viewer = std::find_if(g->link_hosts.begin(), g->link_hosts.end(), [](const auto& link) { return link.id == kKitViewer; });
        const std::string viewer_key = viewer == g->link_hosts.end() ? "" : viewer->key_file;
        nodus::link::EndpointReport endpoint;
        if (!viewer_key.empty() && (!nodus::link::link_endpoint_report(kKitViewer, &endpoint) || !endpoint.listen_port)) {
            said = "the copy graph link is not listening";
            return -1;
        }
        // The kit's host arguments are the same graph-sharing arguments a native linked copy uses.
        const std::string args = viewer_key.empty() ? "" :
            "--keep-link\n" + std::string(kKitViewer) + ":ws:127.0.0.1:" + std::to_string(endpoint.listen_port) +
            ":" + viewer->name + ":" + kKitViewerKey + "\n--share-graph\n" + kKitViewer + "\n";
        char why[1024] = {};
        if (!nodus_headless_copy_instance(g, kKitCopy, text.c_str(), "", "", "", 2 | 4, args.c_str(), why, sizeof(why))) { said = why; return -1; }
        kit = std::make_shared<InstanceKit>();
        kit->folder = std::filesystem::absolute(text).generic_string();
        kit->viewer_key = viewer_key;
        return 1;
    }
    if (!kit) { said = "no kit was asked for"; return -1; }
    if (h.a == 3) { if (!kit->reading.valid() || kit->ready) kit.reset(); return 1; }
    if (!kit->reading.valid()) {
        const auto copy = copy_named(g, kKitCopy);
        if (!copy || copy->stage == nodus::work::kCopyRefused) {
            said = "its state could not be written";
            if (copy) { std::lock_guard<std::mutex> lock(copy->mu); said += ": " + copy->why; }
            return -1;
        }
        if (copy->stage < nodus::work::kCopyWritten) return 0;
        kit->reading = std::async(std::launch::async, read_instance_kit, kit, copy->libraries);
        return 0;
    }
    if (!kit->ready) return 0;
    if (!kit->why.empty()) { said = kit->why; return -1; }
    if (h.a == 1) {
        said = nodus::graph_tuning::platform() + "\n";
        for (const auto& p : kit->pieces) said += std::to_string(p.bytes) + " " + p.hash + " " + p.name + "\n";
        return int32_t(kit->pieces.size());
    }
    if (h.a != 2 || h.row < 0 || size_t(h.row) >= kit->pieces.size() || h.b < 0) { said = "no such part"; return -1; }
    const auto& p = kit->pieces[size_t(h.row)];
    constexpr uint64_t part = nodus::graph_tuning::kPartBytes;
    const uint64_t from = uint64_t(h.b) * part, parts = std::max<uint64_t>(1, (p.bytes + part - 1) / part);
    if (from >= std::max<uint64_t>(p.bytes, 1)) { said = "no such part"; return -1; }
    said.resize(size_t(std::min(part, p.bytes - from)));
    if (p.path.empty()) std::memcpy(said.data(), kit->state.data() + from, said.size());
    else {
        std::ifstream in(p.path, std::ios::binary);
        if (!in.seekg(std::streamoff(from)) || !in.read(said.data(), std::streamsize(said.size()))) { said = "a row library could not be read"; return -1; }
    }
    return int32_t(parts);
}

// ---- standing still ------------------------------------------------------------------------------------------------------
void end_tuning_hold(NodusHeadlessGraph* g) {
    for (const auto& s : std::exchange(g->held_for_tuning, {})) {
        GP_CanvasModuleDesc d{};
        if (nodus_headless_get_module_desc(s.canvas, s.module, &d) && s.label == d.label) nodus_headless_set_module_paused(s.canvas, s.module, 0);
    }
}
void serve_tuning_hold(NodusHeadlessGraph* g) {
    if (!g->held_for_tuning.empty() && std::chrono::steady_clock::now() >= g->tuning_hold_until) end_tuning_hold(g);
}
// Hook Hold: every table of the top canvas stands still but the links' own, and those that have the word on it: whatever is
// cabled to the row that offers the tuning. A canvas a table holds stands still with it. value = the seconds it is lent for.
int32_t run_hold_request(NodusHeadlessGraph* g, const nodus::canvas_hook::RequestHead& h, const std::string& link, std::string& said) {
    const int32_t offer = g->parent || link.empty() ? -1 : module_by_label(g, "link " + link + " tuning");
    if (offer < 0) { said = "nobody here offers that"; return -1; }
    if (h.a <= 0) { end_tuning_hold(g); return 0; }
    const int32_t seconds = std::min(h.a, nodus::graph_tuning::kLongestLease);
    g->tuning_hold_until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    if (!g->held_for_tuning.empty()) return seconds;
    const int32_t root = nodus_headless_canvas_root_module(g);
    std::set<int32_t> go_on{offer};
    if (root >= 0) go_on.insert(root);
    int32_t word = -1;                                      // the canvas port the program gives its word on
    for (int32_t i = 0; i < nodus_headless_canvas_port_count(g); ++i) {
        char name[128] = {};
        int32_t direction = 0, contact = 0, up = 0;
        if (nodus_headless_canvas_port_at(g, i, name, sizeof(name), &direction, &contact, &up) && link + ".may_hold" == name) word = contact;
    }
    for (int32_t k = 0, n = nodus_headless_get_edge_count(g); k < n; ++k) {
        GP_CanvasEdgeDesc d{};
        int32_t type_id = 0;
        if (!nodus_headless_get_edge(g, k, &d, &type_id)) continue;
        if (d.b_module == offer || (d.b_module == root && d.b_contact_idx == word && word >= 0)) go_on.insert(d.a_module);
        if (d.a_module == offer) go_on.insert(d.b_module);
    }
    for (int32_t m = 0, n = nodus_headless_get_module_count(g); m < n; ++m) {
        int32_t paused = 1;
        const auto label = label_of(g, m);
        if (go_on.count(m) || label.rfind("link ", 0) == 0) continue;
        if (nodus_headless_get_module_paused(g, m, &paused) && !paused && nodus_headless_set_module_paused(g, m, 1)) g->held_for_tuning.push_back({g, m, label});
    }
    return seconds;
}
}  // namespace

extern "C" int32_t nodus_headless_offer_tuning(NodusHeadlessGraph* g, const char* link_id, const char* folder, int32_t may_hold, int32_t keep, int32_t most_seconds) {
    if (!g || !g->ctx || g->parent || !link_id || !link_name_ok(link_id, 60) || !folder || !*folder || may_hold < 0 || may_hold > 2 || most_seconds < 0 || most_seconds > 86400) return 0;
    const std::string id = link_id;
    std::error_code e;
    const auto where = std::filesystem::absolute(std::filesystem::path(folder), e).generic_string();
    if (where.find_first_of("\"\r\n") != std::string::npos || (!std::filesystem::create_directories(where, e) && e)) return 0;
    nodus::link::Writer w;                                  // module_library/source/tools/tune_offer.cpp
    for (const uint32_t v : {0x314F544Eu, uint32_t(may_hold), uint32_t(keep != 0), uint32_t(most_seconds), uint32_t(id.size()), uint32_t(where.size()), 0u}) w.u(v, 4);
    w.b.insert(w.b.end(), id.begin(), id.end());
    w.b.insert(w.b.end(), where.begin(), where.end());
    if (!lay_link_worker(g, link_id, " tuning", "nodus.tune.offer", w.b.data(), w.b.size())) return 0;
    const int32_t table = module_by_label(g, "link " + id + " tuning"), row = row_of(g, table, "nodus.tune.offer");
    const int32_t at = GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE;
    NodusHeadlessFifoConfig fifo{};
    fifo.token_bytes = 8; fifo.slots = 4; fifo.type_id = nodus_headless_abstract_tensor_type_id();
    fifo.layout = 2; fifo.dtype = 16;
    const auto cable = [&](const char* name, int direction, int32_t pin, bool in) {
        const int32_t port = nodus_headless_declare_canvas_port(g, (id + name).c_str(), direction, 1);
        const int32_t root = nodus_headless_canvas_root_module(g);
        const GP_CanvasEdgeDesc d = in ? GP_CanvasEdgeDesc{root, port, table, at + pin} : GP_CanvasEdgeDesc{table, at + pin, root, port};
        if (port < 0) return false;
        if (has_cable(g, d)) return true;
        const int32_t edge = nodus_headless_add_edge(g, &d, 0);
        return edge >= 0 && nodus_headless_configure_edge_fifo(g, edge, &fifo) != 0;
    };
    // It has work that no arrival announces, and nothing it reads is worth waiting for.
    bool laid = cable(".tuning", GP_CANVAS_PORT_HOOK, 2, false) && cable(".tuning", GP_CANVAS_PORT_HOOK, 3, true) &&
                cable(".may_hold", GP_CANVAS_PORT_IN, 4, true) && cable(".held", GP_CANVAS_PORT_OUT, 5, false) && cable(".findings", GP_CANVAS_PORT_OUT, 6, false);
    for (const int32_t pin : {0, 3, 4}) laid = laid && nodus_headless_set_port_empty(g, table, at + pin, nodus::kPortEmptySkip);
    if (!laid || !nodus_headless_set_module_empty_input(g, table, 1)) return 0;
    const auto viewer = std::find_if(g->link_hosts.begin(), g->link_hosts.end(), [](const auto& link) { return link.id == kKitViewer; });
    if (viewer == g->link_hosts.end()) {
        const auto key = (std::filesystem::path(where) / kKitViewerKey).generic_string();
        uint8_t bytes[32];
        nodus::link::random_bytes(bytes, sizeof(bytes));
        std::ofstream file(key, std::ios::binary);
        file.write(reinterpret_cast<const char*>(bytes), sizeof(bytes));
        file.close();
        if (!file || nodus_headless_open_link_host(g, kKitViewer, kKitViewer, 0, 0, key.c_str()) <= 0) return 0;
    }
    // Both halves are laid before the kit is written, so installing the same link in the child preserves the table addresses.
    return nodus_headless_share_graph(g, kKitViewer) &&
           nodus_headless_view_graph(g, kKitViewer, kKitCopy, 500) ? 1 : 0;
}

extern "C" int64_t nodus_headless_tuning_findings(NodusHeadlessGraph* g, const char* link_id, char* out, int64_t capacity) {
    const int32_t table = g && g->ctx && link_id ? module_by_label(g, std::string("link ") + link_id + " tuning") : -1;
    const int32_t row = table < 0 ? -1 : row_of(g, table, "nodus.tune.offer");
    size_t n = 0;
    if (row < 0) return -1;
    nodus_headless_get_row_state(g, table, row, nullptr, 0, &n);
    std::vector<uint8_t> b(n);
    uint32_t head[7]{};
    if (n < sizeof(head) || !nodus_headless_get_row_state(g, table, row, b.data(), b.size(), &n)) return -1;
    std::memcpy(head, b.data(), sizeof(head));
    const size_t from = sizeof(head) + head[4] + head[5], length = from + head[6] <= b.size() ? head[6] : 0;
    if (out && capacity > 0) {
        const size_t take = std::min(length, size_t(capacity - 1));
        std::memcpy(out, b.data() + from, take);
        out[take] = 0;
    }
    return int64_t(length);
}

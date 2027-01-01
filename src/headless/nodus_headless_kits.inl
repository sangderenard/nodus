// Kits (kit_records.h): a group of tables, compiled as one row, that another instance lays and runs as a table of its
// own. Part of nodus_headless_abi.cpp, after the fusing it builds on.
//
// The instance that makes a kit keeps it in a planter table, "kits to <link>", beside the link its orders go over. Each
// cable the group has with the rest of its canvas becomes a root: a link of its own, opened the way that link is and
// offered over the same hub, standing in the group's canvas. Until the kit is handed over those links stand unused and
// the group runs here as before. Handing it over plugs the group's cables into the roots and stops the group's tables;
// taking it back undoes exactly that.
//
// A kit can also be one whose place is this instance (no link named: "kits here" is its planter). Its table, the group's one
// row, is laid at once in the group's own canvas, beside the group and cabled to nothing, so the group runs as before.
// Handing it over plugs the group's cables into its table's ports and stops the group's tables; taking it back undoes that;
// lifting stops its table. It is laid and moved by the same code as fused tables (lay_group_table, move_ports).
namespace {

NodusHeadlessGraph* top_of(NodusHeadlessGraph* g) { while (g && g->parent) g = g->parent; return g; }
// The planter of the kits for a link; with no link, the planter of the kits whose place is this instance.
int32_t planter_of(NodusHeadlessGraph* top, const std::string& link) { return module_by_label(top, link.empty() ? std::string("kits here") : "kits to " + link); }

// A row's saved state, made once (gp_canvas_row_state_take): a planter's holds every kit it keeps, and a canvas row's
// is a save of the canvas under it. False when the row has none to give.
bool row_state_once(NodusHeadlessGraph* g, int32_t table, int32_t row, std::vector<uint8_t>& out) {
    out.clear();
    const auto take = [](void* user, const uint8_t* bytes, size_t size) { static_cast<std::vector<uint8_t>*>(user)->assign(bytes, bytes + size); };
    return g && g->ctx && gp_canvas_row_state_take(g->ctx, table, row, take, &out) != 0;
}

bool read_kits(NodusHeadlessGraph* top, int32_t table, nodus::work::KitPlantSettings& s) {
    std::vector<uint8_t> b;
    if (!row_state_once(top, table, 0, b) || b.empty()) return b.empty();   // a new planter holds none
    MemoryInputArchive in(b);
    return s.deserialize(in);
}
bool write_kits(NodusHeadlessGraph* top, int32_t table, const nodus::work::KitPlantSettings& s) {
    MemoryOutputArchive out;
    return s.serialize(out, false) && nodus_headless_set_row_state(top, table, 0, out.bytes.data(), out.bytes.size());
}
// A root's link, as each side calls it: the name it is offered under, and the other side's own name for its end.
std::string root_link(uint64_t key, size_t i) { return "k" + nodus::work::kit_name(key).substr(8) + "." + std::to_string(i); }
std::string root_there(const std::string& offered) { return offered + ".r"; }
bool linked(const std::string& link) {
    nodus::link::EndpointReport r;
    return nodus::link::link_endpoint_report(link, &r) && r.state == nodus::link::EndpointState::Linked;
}
bool has_cable(NodusHeadlessGraph* g, const GP_CanvasEdgeDesc& c) {
    for (int32_t k = 0, n = nodus_headless_get_edge_count(g); k < n; ++k) {
        GP_CanvasEdgeDesc d{};
        int32_t type = 0;
        if (nodus_headless_get_edge(g, k, &d, &type) && d.a_module == c.a_module && d.a_contact_idx == c.a_contact_idx &&
            d.b_module == c.b_module && d.b_contact_idx == c.b_contact_idx) return true;
    }
    return false;
}
// Every cable at that end carries tensor handles, so it can cross a link; false with none there.
bool end_carries_tensors(NodusHeadlessGraph* g, int32_t module, int32_t contact, bool output) {
    int found = 0;
    for (int32_t k = 0, n = nodus_headless_get_edge_count(g); k < n; ++k) {
        GP_CanvasEdgeDesc d{};
        int32_t type = 0;
        if (!nodus_headless_get_edge(g, k, &d, &type)) continue;
        if ((output ? d.a_module : d.b_module) != module || (output ? d.a_contact_idx : d.b_contact_idx) != contact) continue;
        NodusHeadlessFifoConfig fifo{};
        if (!nodus_headless_get_edge_fifo_config(g, k, &fifo) || fifo.token_bytes != 8 || fifo.type_id != nodus_headless_abstract_tensor_type_id()) return false;
        ++found;
    }
    return found > 0;
}

struct KitAt { std::string link; int32_t table = -1; size_t index = 0; };
// The planter that holds kit `key`, its settings read into `s`.
bool find_kit(NodusHeadlessGraph* top, const std::string& link, uint64_t key, nodus::work::KitPlantSettings& s, KitAt& at) {
    at.link = link; at.table = planter_of(top, link);
    if (at.table < 0 || !read_kits(top, at.table, s)) return false;
    for (at.index = 0; at.index < s.kits.size(); ++at.index) if (s.kits[at.index].key == key) return true;
    return false;
}

// The hook port a row worker asks its canvas through, cabled both ways (graph_peer_row does the same for its rows).
bool cable_worker_hook(NodusHeadlessGraph* g, const std::string& link, int32_t table, int32_t row) {
    const int32_t port = nodus_headless_declare_canvas_port(g, (link + ".kits").c_str(), GP_CANVAS_PORT_HOOK, 0);
    const int32_t root = nodus_headless_canvas_root_module(g);
    if (port < 0 || root < 0) return false;
    const int32_t at = GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE;
    NodusHeadlessFifoConfig fifo{};
    fifo.token_bytes = 8; fifo.slots = 16; fifo.type_id = nodus_headless_abstract_tensor_type_id();
    fifo.layout = 2; fifo.dtype = 16;
    for (const GP_CanvasEdgeDesc cable : {GP_CanvasEdgeDesc{table, at + 2, root, port}, GP_CanvasEdgeDesc{root, port, table, at + 3}}) {
        if (has_cable(g, cable)) continue;
        const int32_t edge = nodus_headless_add_edge(g, &cable, 0);
        if (edge < 0 || !nodus_headless_configure_edge_fifo(g, edge, &fifo)) return false;
    }
    return true;
}

// This instance's kits as a reading gives them: the canvas each is in, by the reading's own numbering.
void see_kits(NodusHeadlessGraph* top, const std::map<NodusHeadlessGraph*, int32_t>& ordinals, nodus::canvas_hook::TimingSnapshot& s) {
    if (top->parent) return;
    for (int32_t m = 0, n = nodus_headless_get_module_count(top); m < n; ++m) {
        const std::string label = label_of(top, m);
        const bool here = label == "kits here";
        if ((!here && label.rfind("kits to ", 0) != 0) || row_of(top, m, "nodus.kit.plant") != 0) continue;
        nodus::work::KitPlantSettings held;
        if (!read_kits(top, m, held)) continue;
        std::string hub;
        if (!here) for (const auto& o : top->link_offers) if (o.id == label.substr(8)) hub = o.hub;
        for (const auto& k : held.kits) {
            NodusHeadlessGraph* canvas = nullptr;
            if (nodus_headless_find_place(top, k.place.c_str(), &canvas) < 0 || !ordinals.count(canvas)) continue;
            nodus::canvas_hook::TimingKit seen;
            seen.canvas = ordinals.at(canvas); seen.tables = k.tables; seen.stage = k.stage; seen.handed = k.handed; seen.lifted = k.lifted;
            seen.name = nodus::work::kit_name(k.key); seen.peer = hub; seen.said = k.said.substr(0, 400);
            if (k.carried) { seen.packed = uint32_t(k.packed()); seen.parts = uint32_t(k.packed() + k.wants.size()); seen.built = k.stage >= nodus::work::kKitBuilt && k.stage != nodus::work::kKitRefused ? seen.parts : std::min(k.built, seen.packed); }
            if (seen.said.empty()) { std::lock_guard<std::mutex> lock(top->kit_mu); if (const auto note = top->kit_notes.find(k.key); note != top->kit_notes.end()) seen.said = note->second; }
            if (k.local) {   // its table is in the group's own canvas, and it has got as far as that table is there
                seen.local = 1; seen.table = module_by_label(canvas, "kit " + seen.name);
                if (seen.table < 0) seen.stage = nodus::work::kKitPlanned;
                for (size_t p = 0; p < k.ends.size(); ++p) seen.ends.push_back({k.ends[p].module, uint8_t(k.ends[p].output), uint8_t(seen.table >= 0), uint16_t(p), 0});
                s.kits.push_back(std::move(seen));
                continue;
            }
            for (size_t p = 0; p < k.ends.size(); ++p) {
                nodus::link::EndpointReport r;
                const bool known = nodus::link::link_endpoint_report(k.plan.ports[p].link, &r);
                const auto dot = k.plan.ports[p].link.rfind('.');
                seen.ends.push_back({k.ends[p].module, uint8_t(k.ends[p].output), uint8_t(known && r.state == nodus::link::EndpointState::Linked),
                                     uint16_t(dot == std::string::npos ? p : std::strtoul(k.plan.ports[p].link.c_str() + dot + 1, nullptr, 10)),
                                     known ? (k.ends[p].output ? r.bulk_tensors_received : r.bulk_tensors_sent) : 0});
            }
            s.kits.push_back(std::move(seen));
        }
    }
}

// Hook LayKit, from the row worker of the link named by its hook port: a table of the kit's one row, set as the plan says,
// with a cable for each port. `library` is the row as the worker built it. The kit's table, or -1 with why.
// ---- kits carried whole (kit_records.h) ----------------------------------------------------------------------------
uint64_t text_key(const std::string& s) { uint64_t h = 1469598103934665603ull; for (const unsigned char c : s) { h ^= c; h *= 1099511628211ull; } return h ? h : 1; }
// Whether a canvas is held, at any depth, by table `holder` of `g`.
bool held_under(NodusHeadlessGraph* c, NodusHeadlessGraph* g, int32_t holder) {
    while (c) {
        int32_t m = -1;
        NodusHeadlessGraph* p = nodus_headless_canvas_parent(c, &m, nullptr);
        if (p == g && m == holder) return true;
        c = p;
    }
    return false;
}
// A table's place under the kit's table: the tables holding each canvas down to it, then its own. Each is named by
// its identity where it has one ("@<identity>", nodus_headless_find_place), and by its label where not: a label is
// held in 63 characters, and tables of one canvas whose names run longer can share them.
std::string place_under(NodusHeadlessGraph* c, int32_t m, NodusHeadlessGraph* g, int32_t holder) {
    const auto named = [](NodusHeadlessGraph* canvas, int32_t module) {
        const auto id = canvas->module_identity.find(module);
        return id != canvas->module_identity.end() ? "@" + id->second : label_of(canvas, module);
    };
    std::string out = named(c, m);
    for (;;) {
        int32_t pm = -1;
        NodusHeadlessGraph* p = nodus_headless_canvas_parent(c, &pm, nullptr);
        if (!p) return {};
        if (p == g && pm == holder) return out;
        out = named(p, pm) + "|" + out;
        c = p;
    }
}
// The wire a carried kit's end names, in its tree's wires, or -1.
int32_t wire_of(NodusHeadlessGraph* top, const nodus::work::KitEnd& e) {
    NodusHeadlessGraph *oc = nullptr, *ic = nullptr;
    const int32_t om = nodus_headless_find_place(top, e.outer.c_str(), &oc), im = nodus_headless_find_place(top, e.inner.c_str(), &ic);
    if (om < 0 || im < 0) return -1;
    for (size_t w = 0; w < top->tree_wire_ends.size(); ++w) {
        const auto& x = top->tree_wire_ends[w];
        if (!x.from) continue;
        NodusHeadlessGraph *fc = e.output ? ic : oc, *tc = e.output ? oc : ic;
        const int32_t fm = e.output ? im : om, tm = e.output ? om : im, fa = e.output ? e.inner_contact : e.outer_contact, ta = e.output ? e.outer_contact : e.inner_contact;
        if (x.from == fc && x.from_module == fm && x.from_contact == fa && x.to == tc && x.to_module == tm && x.to_contact == ta) return int32_t(w);
    }
    return -1;
}
// Where a cable of bytes meets a root: a table of the one row bytes_as_tensor between the cable and the root's link table,
// since a link carries tensors only (owner, 2026-12-23: "you can just call a byte string a tensor"). `send`: bytes in at
// its row port 0, tensors on to the link; else tensors from the link, bytes out at its row port 1. Laid once; -1 if not.
int32_t byte_end(NodusHeadlessGraph* g, const std::string& link, bool send, uint32_t bytes, uint32_t slots) {
    const std::string label = "link " + link + (send ? " bytes send" : " bytes receive");
    int32_t table = module_by_label(g, label);
    if (table >= 0) return table;
    const int32_t end = module_by_label(g, "link " + link + (send ? " bulk send" : " bulk receive"));
    if (end < 0) return -1;
    nodus::link::register_shared_rows(tool_registry_global());
    GP_CanvasModuleDesc d{};
    d.x = 320; d.y = 220 + 180 * (nodus_headless_get_module_count(g) / 6); d.w = 220; d.h = 80;
    std::snprintf(d.label, sizeof(d.label), "%s", label.c_str());
    table = nodus_headless_add_module(g, &d);
    const GP_CanvasModuleRowDesc row{1, 0, 0, 1, "nodus.bytes.as_tensor"};
    const uint32_t state[3] = {0x31544142u, bytes, send ? 0u : 1u};
    if (table < 0 || !nodus_headless_set_module_rows(g, table, &row, 1) ||
        !nodus_headless_set_row_state(g, table, 0, reinterpret_cast<const uint8_t*>(state), sizeof(state))) return -1;
    nodus_headless_set_port_empty(g, table, kRowPorts, nodus::kPortEmptySkip);
    GP_CanvasEdgeDesc cable{};
    cable.a_module = send ? table : end; cable.a_contact_idx = send ? kRowPorts + 1 : 0;
    cable.b_module = send ? end : table; cable.b_contact_idx = send ? 0 : kRowPorts;
    NodusHeadlessFifoConfig fifo{};
    fifo.token_bytes = 8; fifo.slots = int32_t(slots); fifo.type_id = nodus_headless_abstract_tensor_type_id(); fifo.layout = 2; fifo.dtype = 16;
    const int32_t edge = nodus_headless_add_edge(g, &cable, 0);
    if (edge < 0 || !nodus_headless_configure_edge_fifo(g, edge, &fifo)) return -1;
    gp_canvas_set_module_batch(g->ctx, send ? end : table, int32_t(slots));
    return table;
}
// A wire handed to its root, or taken back: the root takes the wire's own end (wire_end_to), so the wire is not moved.
// `root`, `contact`: the link table's contact 0, or for a wire of bytes the row port of its byte_end table.
bool wire_to_root(NodusHeadlessGraph* top, NodusHeadlessGraph* canvas, int32_t root, int32_t contact, const nodus::work::KitEnd& e, bool hand, uint32_t slots) {
    return wire_end_to(top, canvas, root, contact, wire_of(top, e), e.output, hand, slots);
}
// What waits on the wires into a carried kit, which a change of hands would pass by; and those wires pinched, so the
// tables that write them stand still while it is used up.
int64_t wires_waiting(NodusHeadlessGraph* top, const nodus::work::Kit& k, bool pinch, bool pinched) {
    int64_t waiting = 0;
    for (const auto& e : k.ends) {
        if (e.inner.empty() || e.output) continue;
        const int32_t at = wire_of(top, e);
        if (at < 0) continue;
        int32_t edge = -1;
        GP_TableContext* fifo = wire_fifo(top, top->tree_wire_ends[size_t(at)], &edge);
        if (pinch) gp_table_edge_pinch(fifo, edge, pinched ? 1 : 0);
        waiting += std::max(0, gp_table_edge_waiting(fifo, edge));
    }
    return waiting;
}

// A cable between a root's end and a table inside a carried kit: the first end writes, the second reads. Two tables' own
// Inputs or Outputs take a joined wire; an end that is a row's port takes a direct one, as the wires of a laid house are.
bool lay_between(NodusHeadlessGraph* ac, int32_t am, int32_t aa, NodusHeadlessGraph* bc, int32_t bm, int32_t ba, const NodusHeadlessFifoConfig& fifo) {
    char said[256] = {};
    if (aa < kRowPorts && ba < kRowPorts) return nodus_headless_join_wire(ac, am, aa, bc, bm, ba, &fifo) >= 0;
    // One end is a row's own port: a direct wire. Its other end may be a link's table, whose declared port would hide it.
    const int32_t wire = nodus_headless_connect_across(ac, am, aa, bc, bm, ba, "", &fifo, said, sizeof(said));
    NodusHeadlessGraph* top = top_of(ac);
    return wire >= 0 && (aa >= kRowPorts || wire_shares_own_cable(top, ac, am, aa, wire)) && (ba >= kRowPorts || wire_shares_own_cable(top, bc, bm, ba, wire));
}

// A carried kit's table laid here: each row library it needs loaded, the table's rows as they were, its canvas set from
// their state, a root for each cable, and each wire joined to the table inside that it reached at home.
int32_t lay_carried(NodusHeadlessGraph* g, const std::string& hub, const std::string& label, const nodus::work::KitPlan& plan, const std::string& libraries, std::string& why) {
    std::istringstream paths(libraries);
    for (std::string path; std::getline(paths, path);) {
        char made[1024] = {};
        if (!path.empty() && !gp_plugin_load_from_path(path.c_str(), made, sizeof(made))) { why = "a row of its canvas cannot be loaded here: " + path; return -1; }
    }
    PolicySuspension held;
    held.hold(g);
    if (!held.ok) { why = "the canvas's workers did not stop"; return -1; }
    for (const auto& p : plan.ports) {
        const std::string mine = root_there(p.link);
        if (!link_name_ok(mine, 60)) { why = "a root's link has no usable name"; return -1; }
        if (std::find(g->registered_links.begin(), g->registered_links.end(), mine) == g->registered_links.end() && !nodus_headless_hub_cable(g, hub.c_str(), mine.c_str(), p.link.c_str())) { why = "no cable " + p.link + " over " + hub; return -1; }
    }
    std::set<std::string> absent;      // rows this side could not build (kit_records.h, capacity)
    for (const auto& a : plan.absent) absent.insert(a.second);
    std::vector<std::string> ids;
    for (const auto& r : plan.rows) {
        ids.push_back(r.id.empty() ? std::string() : tool_registry_global().resolve(r.id));
        if (!r.id.empty() && !tool_registry_global().find(ids.back())) { why = "row " + r.id + " is not known here"; return -1; }
    }
    std::vector<GP_CanvasModuleRowDesc> rows;
    for (size_t r = 0; r < plan.rows.size(); ++r) rows.push_back({plan.rows[r].kind, plan.rows[r].tool, plan.rows[r].attachments, plan.rows[r].origin, ids[r].empty() ? nullptr : ids[r].c_str()});
    GP_CanvasModuleDesc d{};
    d.x = 40; d.y = 220 + 180 * (nodus_headless_get_module_count(g) / 6); d.w = 260; d.h = 60 + 20 * float(plan.ports.size());
    std::snprintf(d.label, sizeof(d.label), "%s", label.c_str());
    const int32_t table = nodus_headless_add_module(g, &d);
    if (table < 0 || !nodus_headless_set_module_rows(g, table, rows.data(), int32_t(rows.size()))) { why = "its table could not be laid"; return -1; }
    for (size_t r = 0; r < plan.rows.size(); ++r) {
        if (!plan.rows[r].state.empty() && !nodus_headless_set_row_state(g, table, int32_t(r), plan.rows[r].state.data(), plan.rows[r].state.size())) { why = "row " + plan.rows[r].id + " would not take its state"; return -1; }
        nodus_headless_row_canvas(g, table, int32_t(r));      // a canvas it holds learns its place, and the row its ports
    }
    const NodusHeadlessFifoConfig tensors{8, 64, 0, nodus_headless_abstract_tensor_type_id(), 2, 16, 0};
    const auto inside = [&](const std::string& place, NodusHeadlessGraph** canvas) { return nodus_headless_find_place(g, (label + "|" + place).c_str(), canvas); };
    for (const auto& port : plan.ports) {
        const std::string mine = root_there(port.link);
        if (port.inner.empty()) {
            if (!nodus_headless_cross_cable(g, mine.c_str(), table, port.contact, port.output ? 1 : 0, int32_t(port.slots))) { why = "a root could not be cabled"; return -1; }
            continue;
        }
        NodusHeadlessGraph* canvas = nullptr;
        const int32_t m = inside(port.inner, &canvas);
        // A wire of bytes meets the root at its byte_end table's row port: what leaves the kit goes in at port 0, what comes for it out at port 1.
        const int32_t end = port.bytes ? byte_end(g, mine, port.output, port.bytes, port.slots) : module_by_label(g, "link " + mine + (port.output ? " bulk send" : " bulk receive"));
        const int32_t at = !port.bytes ? 0 : port.output ? kRowPorts : kRowPorts + 1;
        NodusHeadlessFifoConfig fifo = tensors;
        if (port.bytes) fifo = NodusHeadlessFifoConfig{int32_t(port.bytes), 64, 0, 0, 0, 0, 0};
        fifo.slots = int32_t(port.slots);
        if (m < 0 || end < 0 || canvas == g) { why = "no table " + port.inner + " in its canvas for root " + port.link; return -1; }
        const bool laid = port.output ? lay_between(canvas, m, port.contact, g, end, at, fifo) : lay_between(g, end, at, canvas, m, port.contact, fifo);
        if (!laid) { why = "root " + port.link + " could not be joined to " + port.inner; return -1; }
        if (port.output && !port.bytes) gp_canvas_set_module_batch(g->ctx, end, int32_t(port.slots));
    }
    // Capacity (kit_records.h): a wire this machine cannot lay (it carries GPU memory and there is none here, or a table
    // at its end is not here) does not refuse the kit. It stays unlaid, and the tables at its ends stand stopped.
    size_t unlaid = 0;
    std::string first_unlaid;
    g->kit_dead.erase(label);
    std::set<std::pair<NodusHeadlessGraph*, int32_t>> starved;
    for (const auto& x : plan.wires) {
        NodusHeadlessGraph *from = nullptr, *to = nullptr;
        const int32_t fm = inside(x.from, &from), tm = inside(x.to, &to);
        NodusCableContract c{};
        char said[256] = {};
        std::string reason;
        if (fm < 0 || tm < 0) reason = "a table at its end is not here";
        else if (!nodus_cable_contract_parse(x.contract.c_str(), &c, said, sizeof(said))) reason = std::string("its contract cannot be read: ") + said;
        else {
            const int32_t wire = x.joined ? nodus_headless_join_wire(from, fm, x.from_contact, to, tm, x.to_contact, &c.fifo)
                                          : nodus_headless_connect_across(from, fm, x.from_contact, to, tm, x.to_contact, "", &c.fifo, said, sizeof(said));
            c.plugged = 1;
            if (wire < 0) reason = c.fifo.backend_type == GP_MEM_BACKEND_VULKAN && (!from->vulkan_backend || !to->vulkan_backend) ? "it carries GPU memory, and this machine has none"
                                 : said[0] ? std::string(said) : std::string("its ends would not join");
            else if (!nodus_headless_set_wire_contract(g, wire, &c)) reason = "its contract would not be set";
        }
        if (reason.empty()) continue;
        ++unlaid;
        if (fm >= 0) starved.insert({from, fm});
        if (tm >= 0) starved.insert({to, tm});
        if (first_unlaid.empty()) first_unlaid = x.from + " > " + x.to + ": " + reason;
        std::fprintf(stderr, "[kit] %s: the wire %s (contact %d) > %s (contact %d) is not laid here: %s\n", label.c_str(), x.from.c_str(), x.from_contact, x.to.c_str(), x.to_contact, reason.c_str());
    }
    nodus_headless_set_module_exec_mode(g, table, plan.mode); nodus_headless_set_module_free_clock(g, table, plan.clock); nodus_headless_set_module_exec_skip_count(g, table, plan.skip);
    // Dead portions: a table that holds a row this side could not build would run with a hole in it, so it stands stopped.
    size_t dead = 0, in_all = 0;
    for (const auto& [c, m] : starved) { nodus_headless_set_module_paused(c, m, 1); g->kit_dead[label].insert({c, m}); }
    if (unlaid) {
        why = std::to_string(unlaid) + " of " + std::to_string(plan.wires.size()) + " wires inside are not laid here, and the " + std::to_string(starved.size()) + " tables at their ends stand stopped (first: " + first_unlaid + ")";
        if (why.size() > 420) why = why.substr(0, 420);
    }
    if (!absent.empty()) {
        const PolicyTopology tree(top_of(g), held);
        for (auto* c : tree.canvases) {
            if (!held_under(c, g, table)) continue;
            for (int32_t m = 0, n = nodus_headless_get_module_count(c); m < n; ++m) {
                ++in_all;
                bool lacks = false;
                for (int32_t r = 0, rows_here = nodus_headless_get_module_row_count(c, m); r < rows_here && !lacks; ++r) {
                    GP_CanvasModuleRowInfo info{};
                    char id[512] = {};
                    lacks = nodus_headless_get_module_row(c, m, r, &info, id, sizeof(id)) && id[0] && absent.count(row_base(id)) != 0;
                }
                if (lacks) { nodus_headless_set_module_paused(c, m, 1); g->kit_dead[label].insert({c, m}); ++dead; }
            }
        }
        std::string names;
        for (const auto& a : absent) if (names.size() < 200) names += (names.empty() ? "" : ", ") + a;
        why = std::to_string(dead) + " of " + std::to_string(in_all) + " tables stand stopped here: they hold rows that could not be built here (" + names + ")" + (why.empty() ? "" : "; " + why);
    }
    std::fprintf(stderr, "[kit] %s laid here whole: %zu rows, %zu row libraries, %zu roots over %s\n", label.c_str(), plan.rows.size(), plan.needs.size(), plan.ports.size(), hub.c_str());
    return table;
}

int32_t lay_kit(NodusHeadlessGraph* g, const std::string& port_name, const std::string& library, const uint8_t* data, size_t bytes, bool standing, std::string& why) {
    nodus::work::KitPlan plan;
    const size_t tail = port_name.rfind(".kits");
    if (g->parent || tail == std::string::npos || tail + 5 != port_name.size()) { why = "only a row worker's own canvas lays a kit"; return -1; }
    if (!data || !plan.decode({data, data + bytes})) { why = "that is no kit's plan"; return -1; }
    const std::string link = port_name.substr(0, tail), label = "kit " + nodus::work::kit_name(plan.key);
    // Its roots come over the hub the worker's own link came over; a link that came by itself is its own hub.
    std::string hub = link;
    for (const auto& c : g->link_cables) if (c.id == link) hub = c.hub;
    if (const int32_t there = module_by_label(g, label); there >= 0) {
        // Laid before, and lifted since: its roots' ends here were closed with it (lift_kit), and are opened again.
        for (const auto& p : plan.ports) {
            const std::string mine = root_there(p.link);
            if (std::find(g->registered_links.begin(), g->registered_links.end(), mine) != g->registered_links.end()) continue;
            if (!nodus_headless_hub_cable(g, hub.c_str(), mine.c_str(), p.link.c_str())) { why = "no cable " + p.link + " over " + hub; return -1; }
            for (int32_t m = 0, n = nodus_headless_get_module_count(g); m < n; ++m)
                if (label_of(g, m).rfind("link " + mine + " ", 0) == 0) nodus_headless_set_module_paused(g, m, 0);
        }
        nodus_headless_set_module_paused(g, there, 0);
        return there;
    }
    if (standing) { why = "it does not stand here"; return -2; }      // asked only whether it stands: the plan is its head
    if (plan.carried()) return lay_carried(g, hub, label, plan, library, why);
    char made[1024] = {};
    if (!gp_plugin_load_from_path(library.c_str(), made, sizeof(made))) { why = "its row cannot be loaded here"; return -1; }
    const std::string row = tool_registry_global().resolve(row_base(made));
    if (void* handle = platform_library_open(library.c_str())) {      // the row and the plan agree on the ports
        const auto make = reinterpret_cast<ITool* (*)()>(platform_library_symbol(handle, "create_tool"));
        const auto end = reinterpret_cast<void (*)(ITool*)>(platform_library_symbol(handle, "destroy_tool"));
        bool same = false;
        if (ITool* r = make && end ? make() : nullptr) {
            same = size_t(r->row_port_count()) == plan.ports.size();
            for (size_t p = 0; same && p < plan.ports.size(); ++p) same = (r->row_port(int32_t(p)).kind == ToolPortKind::Return) == plan.ports[p].output;
            end(r);
        }
        platform_library_close(handle);
        if (!same) { why = "its row and its plan disagree about the ports"; return -1; }
    }
    PolicySuspension held;
    held.hold(g);
    if (!held.ok) { why = "the canvas's workers did not stop"; return -1; }
    for (const auto& p : plan.ports) {
        const std::string mine = root_there(p.link);
        if (!link_name_ok(mine, 60)) { why = "a root's link has no usable name"; return -1; }
        if (std::find(g->registered_links.begin(), g->registered_links.end(), mine) == g->registered_links.end() && !nodus_headless_hub_cable(g, hub.c_str(), mine.c_str(), p.link.c_str())) { why = "no cable " + p.link + " over " + hub; return -1; }
    }
    GP_CanvasModuleDesc d{};
    d.x = 40; d.y = 220 + 180 * (nodus_headless_get_module_count(g) / 6); d.w = 260; d.h = 60 + 20 * float(plan.ports.size());
    std::snprintf(d.label, sizeof(d.label), "%s", label.c_str());
    const int32_t table = nodus_headless_add_module(g, &d);
    const GP_CanvasModuleRowDesc one{1, 0, 0, 1, row.c_str()};
    if (table < 0 || !nodus_headless_set_module_rows(g, table, &one, 1) || !nodus_headless_set_row_state(g, table, 0, plan.state.data(), plan.state.size())) { why = "its table could not be laid"; return -1; }
    for (size_t p = 0; p < plan.ports.size(); ++p) {
        const auto& port = plan.ports[p];
        if (!port.output) nodus_headless_set_port_empty(g, table, kRowPorts + int32_t(p), nodus::kPortEmptySkip);
        if (!nodus_headless_cross_cable(g, root_there(port.link).c_str(), table, kRowPorts + int32_t(p), port.output ? 1 : 0, int32_t(port.slots))) { why = "a root could not be cabled"; return -1; }
    }
    nodus_headless_set_module_exec_mode(g, table, plan.mode); nodus_headless_set_module_free_clock(g, table, plan.clock); nodus_headless_set_module_exec_skip_count(g, table, plan.skip);
    std::fprintf(stderr, "[kit] %s laid here: %zu ports, its roots over %s\n", label.c_str(), plan.ports.size(), hub.c_str());
    return table;
}
int32_t lift_kit(NodusHeadlessGraph* g, const std::string& name) {
    const int32_t table = g->parent ? -1 : module_by_label(g, "kit " + name);
    if (table < 0 || !nodus_headless_set_module_paused(g, table, 1)) return -1;
    // Its roots' ends here ("k<name's last 8>.<i>.r") are links of this canvas: ended with the kit.
    const std::string roots = "k" + name.substr(name.size() > 8 ? 8 : 0) + ".";
    for (const auto id : std::vector<std::string>(g->registered_links))
        if (id.rfind(roots, 0) == 0 && id.size() > 2 && id.compare(id.size() - 2, 2, ".r") == 0) nodus_headless_close_link(g, id.c_str());
    return table;
}

// Hook StandKit (kit_records.h kDutyKit; docs/TWIN_DUTY.md): which tables of a kit carried whole run here. Every table
// under the kit's own that holds no canvas is stopped, but those the duty names; one that holds a canvas hands its tick
// down only while a table under it runs, the kit's own table too. Nothing is changed when a table it names is not here, or was laid stopped for what this machine lacks
// (lay_carried). The tables that run, or -1 with why; -2: the kit does not stand here.
int32_t stand_kit(NodusHeadlessGraph* g, const std::string& name, const uint8_t* data, size_t bytes, std::string& said) {
    const std::string label = "kit " + name;
    const int32_t table = g->parent ? -1 : module_by_label(g, label);
    if (table < 0) { said = "it does not stand here"; return -2; }
    nodus::work::KitDuty duty;
    if (!data || !duty.decode({data, data + bytes})) { said = "that is no duty"; return -1; }
    PolicySuspension held;
    held.hold(g);
    if (!held.ok) { said = "the canvas's workers did not stop"; return -1; }
    const auto dead = g->kit_dead.find(label);
    std::set<std::pair<NodusHeadlessGraph*, int32_t>> run;
    size_t unknown = 0, lacking = 0;
    for (const auto& place : duty.run) {
        NodusHeadlessGraph* c = nullptr;
        const int32_t m = nodus_headless_find_place(g, (label + "|" + place).c_str(), &c);
        if (m < 0 || !c) ++unknown;
        else if (dead != g->kit_dead.end() && dead->second.count({c, m})) ++lacking;
        else run.insert({c, m});
    }
    if (unknown || lacking) {
        said = std::to_string(unknown + lacking) + " of the " + std::to_string(duty.run.size()) + " tables named cannot run here: " + std::to_string(unknown) + " are not here, " +
               std::to_string(lacking) + " stand stopped for rows or wires this machine lacks";
        return -1;
    }
    // A table that holds a canvas hands its tick down only while something under it runs: a canvas that is ticked wakes
    // its own scheduler every tick, stopped tables or not (measured 2026-12-24: 100 canvases of stopped tables at 200
    // ticks a second took two processors).
    size_t running = 0, standing = 0, quiet = 0;
    const std::function<bool(NodusHeadlessGraph*, int32_t)> stand = [&](NodusHeadlessGraph* c, int32_t m) {
        bool holds = false, under = false;
        for (int32_t r = 0, rows = nodus_headless_get_module_row_count(c, m); r < rows; ++r)
            if (NodusHeadlessGraph* in = nodus_headless_row_canvas(c, m, r)) {
                holds = true;
                for (int32_t i = 0, n = nodus_headless_get_module_count(in); i < n; ++i) under = stand(in, i) || under;
            }
        const bool lacks = dead != g->kit_dead.end() && dead->second.count({c, m});
        const bool on = !lacks && (holds ? under : run.count({c, m}) != 0);
        nodus_headless_set_module_paused(c, m, on ? 0 : 1);
        if (holds) quiet += !on; else if (on) ++running; else ++standing;
        return on;
    };
    stand(g, table);
    said = std::to_string(running) + " tables run here, " + std::to_string(standing) + " stand stopped, and " + std::to_string(quiet) + " canvases are not ticked";
    std::fprintf(stderr, "[kit] %s duty: %s\n", label.c_str(), said.c_str());
    return int32_t(running);
}

// Hook LiftKit with a = 1 (kit_records.h kLiftKit, cleared): the kit leaves this canvas. Its roots are closed, and its
// table, the tables of its roots and everything under them are taken out (nodus_headless_remove_last_module), as far as
// they are the canvas's last tables. One with another's table laid after it stays, stopped. 0, or -1 with why.
int32_t clear_kit(NodusHeadlessGraph* g, const std::string& name, std::string& why) {
    if (g->parent) { why = "only a row worker's own canvas holds kits"; return -1; }
    const std::string label = "kit " + name, roots = "link k" + name.substr(name.size() > 8 ? 8 : 0) + ".";
    if (module_by_label(g, label) < 0) { why = "it was not here"; return 0; }
    lift_kit(g, name);
    PolicySuspension held;
    held.hold(g);
    if (!held.ok) { why = "the canvas's workers did not stop"; return -1; }
    size_t out = 0;
    for (int32_t last = nodus_headless_get_module_count(g) - 1; last >= 0; last = nodus_headless_get_module_count(g) - 1) {
        const std::string here = label_of(g, last);
        if (here != label && here.rfind(roots, 0) != 0) break;
        char said[256] = {};
        if (!nodus_headless_remove_last_module(g, said, sizeof(said))) { why = here + " would not leave: " + said; return -1; }
        ++out;
    }
    if (module_by_label(g, label) >= 0) { why = "it stands stopped, and stays: a table laid after it keeps its place"; return 0; }
    why = "cleared there: " + std::to_string(out) + (out == 1 ? " table" : " tables") + " taken out";
    std::fprintf(stderr, "[kit] %s cleared from this canvas: %zu tables taken out, %d left\n", label.c_str(), out, nodus_headless_get_module_count(g));
    return 0;
}

// How the link a kit's orders go over is held, which says how each of its roots is made: offered over the same hub, held the same way.
// How the link a kit goes over is held. Copies: opening a root adds to the very lists these were found in.
struct KitLink {
    std::optional<NodusHeadlessGraph::LinkOfferRecord> offer;
    std::optional<NodusHeadlessGraph::LinkDialRecord> dial;
    std::optional<NodusHeadlessGraph::LinkHostRecord> host;
};
bool kit_link(NodusHeadlessGraph* top, const std::string& link, KitLink& how, std::string& why) {
    for (const auto& o : top->link_offers) if (o.id == link) how.offer = o;
    if (!how.offer) { why = "link " + link + " is not one this instance offers over a hub"; return false; }
    for (const auto& r : top->link_dials) if (r.id == link) how.dial = r;
    for (const auto& r : top->link_hosts) if (r.id == link) how.host = r;
    if (!how.host && !(how.dial && how.dial->transport == "udp-host")) { why = "link " + link + " is not held in a way a root can copy"; return false; }
    return true;
}
// The planter table of a link's kits, laid if it is not there yet; -1 with why.
// The packer beside a planter (kit_pack.cpp): a Free table of its own, cabled to the planter's "pack" and "parts"
// ports. Its orders port is an "any" port (port_empty.h): its worker runs when an order waits or a part it could not
// write has room again, and sleeps at every other time. Laid once; a planter from before packers gets one here, and
// a packer from before this rule (its port ran it without input, a whole core's worth) is set to it.
bool lay_packer(NodusHeadlessGraph* top, int32_t planter, const std::string& link) {
    const std::string label = "kits packed for " + link;
    int32_t packer = module_by_label(top, label);
    NodusHeadlessFifoConfig fifo{};
    fifo.token_bytes = 8; fifo.slots = 4; fifo.type_id = nodus_headless_abstract_tensor_type_id(); fifo.layout = 2; fifo.dtype = 16;
    const bool fresh = packer < 0;
    if (fresh) {
        nodus::link::register_shared_rows(tool_registry_global());
        GP_CanvasModuleDesc d{};
        d.x = 300; d.y = 220 + 180 * (nodus_headless_get_module_count(top) / 6); d.w = 220; d.h = 80;
        std::snprintf(d.label, sizeof(d.label), "%s", label.c_str());
        packer = nodus_headless_add_module(top, &d);
        const GP_CanvasModuleRowDesc row{1, 0, 0, 1, "nodus.kit.pack"};
        if (packer < 0 || !nodus_headless_set_module_rows(top, packer, &row, 1)) return false;
    }
    if (int32_t rule = 0; !nodus_headless_get_port_empty(top, packer, kRowPorts, &rule, nullptr) || rule != nodus::kPortEmptyAny)
        nodus_headless_set_port_empty(top, packer, kRowPorts, nodus::kPortEmptyAny);
    for (const GP_CanvasEdgeDesc cable : {GP_CanvasEdgeDesc{planter, kRowPorts + 2, packer, kRowPorts}, GP_CanvasEdgeDesc{packer, kRowPorts + 1, planter, kRowPorts + 3}}) {
        if (has_cable(top, cable)) continue;
        const int32_t edge = nodus_headless_add_edge(top, &cable, 0);
        if (edge < 0 || !nodus_headless_configure_edge_fifo(top, edge, &fifo)) return false;
    }
    // Free last: a Free table's worker runs from the moment it is one, and its cables must be laid by then.
    if (fresh) nodus_headless_set_module_exec_mode(top, packer, 3);
    return true;
}
int32_t lay_planter(NodusHeadlessGraph* top, const std::string& link, bool local, std::string& why) {
    int32_t planter = planter_of(top, link);
    if (planter >= 0) {
        if (!local && !lay_packer(top, planter, link)) { why = "no packer could be laid beside the planter of link " + link; return -1; }
        return planter;
    }
    nodus::link::register_shared_rows(tool_registry_global());      // the planter's row, where no link has brought it yet
    GP_CanvasModuleDesc d{};
    d.x = 40; d.y = 220 + 180 * (nodus_headless_get_module_count(top) / 6); d.w = 220; d.h = 120;
    std::snprintf(d.label, sizeof(d.label), "%s", local ? "kits here" : ("kits to " + link).c_str());
    planter = nodus_headless_add_module(top, &d);
    const GP_CanvasModuleRowDesc row{1, 0, 0, 1, "nodus.kit.plant"};
    if (planter < 0 || !nodus_headless_set_module_rows(top, planter, &row, 1) ||
        (!local && (!nodus_headless_cross_cable(top, link.c_str(), planter, kRowPorts, 1, 64) || !nodus_headless_cross_cable(top, link.c_str(), planter, kRowPorts + 1, 0, 64)))) {
        why = local ? std::string("no planter could be laid for the kits of this instance") : "no planter could be laid beside link " + link;
        return -1;
    }
    if (!local && !lay_packer(top, planter, link)) { why = "no packer could be laid beside the planter of link " + link; return -1; }
    return planter;
}
// The first `count` roots of a kit, each a link of its own in the kit's canvas, offered over the hub.
bool open_roots(NodusHeadlessGraph* g, NodusHeadlessGraph* top, uint64_t key, size_t count, const KitLink& how, std::string& why) {
    for (size_t i = 0; i < count; ++i) {
        const std::string root = root_link(key, i);
        if (std::find(g->registered_links.begin(), g->registered_links.end(), root) != g->registered_links.end()) {
            // Open already. Its offer may still be missing (a save that lost it): offered again, as it was opened.
            const auto offered = [&](const auto& list) { return std::any_of(list.begin(), list.end(), [&](const auto& o) { return o.id == root; }); };
            if (offered(top->link_offers) || offered(top->link_offers_waiting)) continue;
            uint16_t port = how.dial ? how.offer->port : 0;
            for (const auto& r : g->link_hosts) if (r.id == root) port = r.port;
            if (!port || !nodus_headless_hub_offer(top, how.offer->hub.c_str(), root.c_str(), how.dial ? "udp" : how.offer->transport.c_str(), how.offer->host.c_str(), port)) { why = "root " + root + " is open but could not be offered"; return false; }
            continue;
        }
        if (how.dial) {
            const std::string name = how.dial->name + "." + root;
            if (!link_name_ok(name, 60) || !nodus_headless_open_link_dial(g, root.c_str(), "udp-host", how.dial->host.c_str(), how.dial->port, name.c_str(), how.dial->key_file.c_str()) ||
                !nodus_headless_hub_offer(top, how.offer->hub.c_str(), root.c_str(), "udp", how.offer->host.c_str(), how.offer->port)) { why = "root " + root + " could not be opened"; return false; }
        } else {
            const int32_t port = nodus_headless_open_link_host(g, root.c_str(), root.c_str(), 0, 0, how.host->key_file.c_str());
            if (port <= 0 || !nodus_headless_hub_offer(top, how.offer->hub.c_str(), root.c_str(), how.offer->transport.c_str(), how.offer->host.c_str(), uint16_t(port))) { why = "root " + root + " could not be opened"; return false; }
        }
        // A root closed before (close_roots) left its tables stopped: they are this one's again.
        for (int32_t m = 0, n = nodus_headless_get_module_count(g); m < n; ++m)
            if (label_of(g, m).rfind("link " + root + " ", 0) == 0) nodus_headless_set_module_paused(g, m, 0);
    }
    return true;
}
// A kit's roots, closed: a plant that failed part way, or a kit lifted. Each is a link of its own, ended for good
// (nodus_headless_close_link); opened again when the kit is planted or handed over again.
void close_roots(NodusHeadlessGraph* g, uint64_t key, size_t count) {
    for (size_t i = 0; i < count; ++i) nodus_headless_close_link(g, root_link(key, i).c_str());
}
size_t root_count(const nodus::work::Kit& k) {
    std::set<std::string> roots;
    for (const auto& p : k.plan.ports) roots.insert(p.link);
    return roots.size();
}

} // namespace

extern "C" int32_t nodus_headless_plant_canvas_kit(NodusHeadlessGraph* g, int32_t module, const char* repo, const char* link_id, uint64_t* out_key,
                                                   char* error, int32_t error_capacity) {
    const auto fail = [&](const std::string& why) {
        if (error && error_capacity > 0) std::snprintf(error, size_t(error_capacity), "%s", why.c_str());
        return -1;
    };
    NodusHeadlessGraph* top = top_of(g);
    if (!g || !g->ctx || module < 0 || module >= nodus_headless_get_module_count(g) || !repo || !link_id || !link_name_ok(link_id, 60))
        return fail("a table that holds a canvas, the checkout its rows' sources are in, and a link");
    const std::string link = link_id, label = label_of(g, module);
    KitLink how;
    std::string why;
    if (!kit_link(top, link, how, why)) return fail(why);
    // The table's rows as they are now, and every row library it and its canvases use.
    nodus::work::Kit kit;
    kit.carried = true;
    std::map<std::string, std::string> libraries;      // each one, and a row it makes
    const auto rows_at = [&](NodusHeadlessGraph* c, int32_t m, bool kept) {
        for (int32_t r = 0, n = nodus_headless_get_module_row_count(c, m); r < n; ++r) {
            GP_CanvasModuleRowInfo info{};
            char id[512] = {};
            if (!nodus_headless_get_module_row(c, m, r, &info, id, sizeof(id))) continue;
            const std::string base = row_base(id);
            // The library this row runs, not the newest of its name: another version may have been loaded since.
            const auto* entry = id[0] ? tool_registry_global().find(id) : nullptr;
            if (id[0] && !entry) entry = tool_registry_global().find(tool_registry_global().resolve(base));
            if (entry && !entry->library_path.empty()) libraries[entry->library_path] = base;
            if (!kept) continue;
            nodus::work::KitRow row;
            row.kind = info.kind; row.tool = info.tool; row.attachments = info.attachment_count; row.origin = info.tool_origin; row.id = base;
            if (id[0] && !row_state_once(c, m, r, row.state)) row.state.clear();
            kit.plan.rows.push_back(std::move(row));
        }
    };
    // The workers stand still only while the canvases are read. Which libraries the tree uses, and whether each has its
    // history, is all that is asked of them here: a canvas tree may use hundreds, the asker gives every one that lacks a
    // history one before asking again (so they are named together, as many as a refusal holds), and reading each one's
    // source out of Git is the packer's work afterwards, on its own Free table, with everything running (kit_pack.cpp).
    PolicySuspension held;
    const PolicyTopology tree(top, held);
    held.hold(g);
    if (!held.ok) return fail("the canvas's workers did not stop");
    std::set<NodusHeadlessGraph*> under;
    for (auto* c : tree.canvases) if (held_under(c, g, module)) under.insert(c);
    if (under.empty()) return fail(label + " holds no canvas");
    for (auto* c : under) for (int32_t m = 0, n = nodus_headless_get_module_count(c); m < n; ++m) rows_at(c, m, false);
    rows_at(g, module, false);
    std::string lacking, needs;
    for (const auto& [library, row] : libraries) {
        const std::string version = nodus::plugin_versions::version_of(library);
        if (version.size() == 40 && version.find_first_not_of("0123456789abcdef") == std::string::npos) { kit.wants.push_back({version, row}); needs += version; continue; }
        if (lacking.size() + row.size() > 380) break;
        lacking += (lacking.empty() ? "" : ", ") + row;
    }
    if (!lacking.empty()) return fail(lacking + ": the row has no version record");
    libraries.clear();
    rows_at(g, module, true);      // the rows' settings as they are at this moment
    if (kit.wants.empty() || kit.plan.rows.empty()) return fail(label + " has no row whose source can be sent");
    kit.repo = repo;
    kit.place = place_text(g, module);
    if (kit.place.empty()) return fail("the table has no place");
    kit.key = kit.plan.key = text_key(kit.place + "\n" + needs);

    // A root for each cable at the table, and for each wire that reaches a table inside straight from outside.
    const int32_t tensor = nodus_headless_abstract_tensor_type_id();
    size_t ins = 0, outs = 0;
    std::set<std::pair<int32_t, bool>> cabled;
    for (int32_t e = 0, n = nodus_headless_get_edge_count(g); e < n; ++e) {
        GP_CanvasEdgeDesc d{};
        int32_t type = 0;
        if (!nodus_headless_get_edge(g, e, &d, &type) || d.a_module == d.b_module) continue;
        for (const bool output : {true, false}) {
            if ((output ? d.a_module : d.b_module) != module) continue;
            const int32_t contact = output ? d.a_contact_idx : d.b_contact_idx;
            if (!cabled.insert({contact, output}).second) continue;
            if (!end_carries_tensors(g, module, contact, output)) return fail("the cable at contact " + std::to_string(contact) + " of " + label + " carries no tensors, so it cannot cross");
            nodus::work::KitEnd end;
            end.module = module; end.contact = contact; end.output = output;
            nodus::work::KitPort port;
            port.output = output; port.link = root_link(kit.key, output ? outs++ : ins++); port.contact = contact;
            kit.ends.push_back(end); kit.plan.ports.push_back(port);
        }
    }
    for (size_t i = 0; i < top->tree_wire_ends.size(); ++i) {
        const auto& w = top->tree_wire_ends[i];
        if (!w.from || !w.plugged) continue;
        const bool from_in = under.count(w.from) != 0, to_in = under.count(w.to) != 0;
        if (!from_in && !to_in) continue;
        NodusCableContract c{};
        char text[512] = {};
        if (!nodus_headless_get_wire_contract(top, int32_t(i), &c) || nodus_cable_contract_format(&c, text, sizeof(text)) < 0) return fail("a wire's contract cannot be read");
        if (from_in && to_in) {
            kit.plan.wires.push_back({place_under(w.from, w.from_module, g, module), place_under(w.to, w.to_module, g, module), w.from_contact, w.to_contact, w.joined, text});
            continue;
        }
        NodusHeadlessGraph *in_canvas = from_in ? w.from : w.to, *out_canvas = from_in ? w.to : w.from;
        const int32_t in_module = from_in ? w.from_module : w.to_module, out_module = from_in ? w.to_module : w.from_module;
        const bool bytes = c.fifo.token_bytes != 8 || c.fifo.type_id != tensor;      // carried across as byte-string tensors
        if (bytes && (c.fifo.token_bytes < 1 || c.fifo.token_bytes > (1 << 20)))
            return fail("the wire between " + label_of(out_canvas, out_module) + " and " + label_of(in_canvas, in_module) + " has no token size to carry");
        nodus::work::KitEnd end;
        end.module = module; end.contact = -1; end.output = from_in;
        end.outer = place_text(out_canvas, out_module); end.outer_contact = from_in ? w.to_contact : w.from_contact;
        end.inner = place_text(in_canvas, in_module); end.inner_contact = from_in ? w.from_contact : w.to_contact;
        nodus::work::KitPort port;
        port.output = from_in; port.link = root_link(kit.key, from_in ? outs++ : ins++); port.slots = uint32_t(std::max(1, c.fifo.slots));
        port.contact = end.inner_contact; port.inner = place_under(in_canvas, in_module, g, module);
        if (bytes) port.bytes = uint32_t(c.fifo.token_bytes);
        if (end.outer.empty() || end.inner.empty() || port.inner.empty()) return fail("a wire's table has no place");
        kit.ends.push_back(end); kit.plan.ports.push_back(port);
    }
    nodus_headless_get_module_exec_mode(g, module, &kit.plan.mode); nodus_headless_get_module_free_clock(g, module, &kit.plan.clock); nodus_headless_get_module_exec_skip_count(g, module, &kit.plan.skip);
    if (kit.plan.clock < 0) kit.plan.clock = 1;      // what a linked clock follows stays here

    int32_t planter = planter_of(top, link);
    if (const std::string taker = link_taker(top, link, planter); !taker.empty()) return fail("link " + link + " already answers to \"" + taker + "\"");
    nodus::work::KitPlantSettings held_kits;
    if (planter >= 0 && !read_kits(top, planter, held_kits)) return fail("the planter's kits cannot be read");
    for (const auto& k : held_kits.kits) if (k.key == kit.key) { if (out_key) *out_key = kit.key; return planter; }   // asked again
    held.hold(top);
    if (!held.ok) return fail("the canvas's workers did not stop");
    if ((planter = lay_planter(top, link, false, why)) < 0) return fail(why);
    // Nothing half planted: roots opened for a kit that is then refused are closed again.
    const auto undone = [&](const std::string& text) { close_roots(g, kit.key, std::max(ins, outs)); return fail(text); };
    if (!open_roots(g, top, kit.key, std::max(ins, outs), how, why)) return undone(why);
    for (const auto& port : kit.plan.ports)      // a wire of bytes: what goes into the kit is sent, what comes out of it received
        if (port.bytes && byte_end(g, port.link, !port.output, port.bytes, port.slots) < 0) return undone("root " + port.link + " could not be given a table for its bytes");
    kit.tables = {module};
    const size_t libraries_wanted = kit.wants.size();
    held_kits.kits.push_back(kit);
    if (!write_kits(top, planter, held_kits)) return undone("the planter would not take the kit");
    if (out_key) *out_key = kit.key;
    std::fprintf(stderr, "[kit] %s planted whole for %s: %s with %zu canvases, %zu row libraries to pack, %zu in and %zu out (%zu of them wires), %zu wires inside\n",
                 nodus::work::kit_name(kit.key).c_str(), link.c_str(), label.c_str(), under.size(), libraries_wanted, ins, outs,
                 size_t(std::count_if(kit.ends.begin(), kit.ends.end(), [](const auto& e) { return !e.inner.empty(); })), kit.plan.wires.size());
    return planter;
}

extern "C" int32_t nodus_headless_plant_kit(NodusHeadlessGraph* g, const int32_t* modules, int32_t count, const char* repo, const char* library,
                                            const char* link_id, uint64_t* out_key, char* error, int32_t error_capacity) {
    const auto fail = [&](const std::string& why) {
        if (error && error_capacity > 0) std::snprintf(error, size_t(error_capacity), "%s", why.c_str());
        return -1;
    };
    NodusHeadlessGraph* top = top_of(g);
    const bool local = !link_id || !*link_id;      // no link: the kit's place is this instance
    if (!g || !g->ctx || !modules || count < 1 || !repo || !library || !*library || (!local && !link_name_ok(link_id, 60))) return fail("a group, its built library and a link, or none for a kit of this instance");
    const std::string link = local ? std::string() : std::string(link_id);
    KitLink how;
    std::string id, why;
    if (!local && !kit_link(top, link, how, why)) return fail(why);

    FusePlan plan;
    if (fuse_text(g, modules, count, repo, Look::whole, plan, id, why).empty()) return fail(why);
    if (!tool_registry_global().find(tool_registry_global().resolve(id))) {
        char made[1024] = {};
        if (!gp_plugin_load_from_path(library, made, sizeof(made))) return fail(std::string("cannot load ") + library);
        if (row_base(made) != id) return fail("that library is another group's: " + row_base(made));
    }
    const auto* entry = tool_registry_global().find(tool_registry_global().resolve(id));
    nodus::work::Kit kit;
    const auto parcel = nodus::work::parcel_of_version(repo, nodus::plugin_versions::version_of(entry->library_path), why);
    if (!parcel.ok()) return fail("its source cannot be packed: " + why);
    kit.parcel = parcel.encode();
    kit.key = kit.plan.key = parcel.key();
    if (!local) for (const auto& o : plan.outer) {      // only what crosses a link must be tensors
        const int32_t wire = wire_at(g, o.module, o.contact, o.output);
        NodusCableContract c{};
        const bool tensors = wire < 0 ? end_carries_tensors(g, o.module, o.contact, o.output)
                                      : nodus_headless_get_wire_contract(top, wire, &c) && c.fifo.token_bytes == 8 && c.fifo.type_id == nodus_headless_abstract_tensor_type_id();
        if (!tensors) return fail("the cable at table " + std::to_string(o.module) + " carries no tensors, so it cannot cross");
    }

    int32_t planter = planter_of(top, link);
    if (const std::string taker = local ? std::string() : link_taker(top, link, planter); !taker.empty()) return fail("link " + link + " already answers to \"" + taker + "\"");
    nodus::work::KitPlantSettings held_kits;
    if (planter >= 0 && !read_kits(top, planter, held_kits)) return fail("the planter's kits cannot be read");
    for (const auto& k : held_kits.kits) if (k.key == kit.key) { if (out_key) *out_key = kit.key; return planter; }   // asked again

    PolicySuspension held;
    held.hold(g); held.hold(top);
    if (!held.ok) return fail("the canvas's workers did not stop");
    if (local) {     // its table, laid beside the group, cabled to nothing: the group runs as it did
        const std::string label = "kit " + nodus::work::kit_name(kit.key);
        if (module_by_label(g, label) < 0 && lay_group_table(g, plan, id, label, false, why) < 0) return fail(why);
    }
    if ((planter = lay_planter(top, link, local, why)) < 0) return fail(why);
    char place[2048] = {};
    if (nodus_headless_place_of(g, modules[0], place, sizeof(place)) < 0) return fail("the group has no place");
    kit.place = place;
    kit.local = local;
    kit.tables.assign(modules, modules + count);
    std::sort(kit.tables.begin(), kit.tables.end());
    size_t ins = 0, outs = 0;
    for (const auto& o : plan.outer) {
        nodus::work::KitEnd end;
        end.module = o.module; end.contact = o.contact; end.output = o.output;
        if (const int32_t wire = local ? -1 : wire_at(g, o.module, o.contact, o.output); wire >= 0) {      // a wire: the root takes its own FIFO
            const auto& w = top->tree_wire_ends[size_t(wire)];
            end.inner = place_text(g, o.module); end.inner_contact = o.contact;
            end.outer = place_text(o.output ? w.to : w.from, o.output ? w.to_module : w.from_module); end.outer_contact = o.output ? w.to_contact : w.from_contact;
        }
        kit.ends.push_back(end);
        kit.plan.ports.push_back({o.output, root_link(kit.key, o.output ? outs++ : ins++), 64});
    }
    kit.plan.state = plan.state; kit.plan.mode = plan.mode; kit.plan.clock = plan.clock < 0 ? 1 : plan.clock;   // what a linked clock follows stays here
    kit.plan.skip = plan.skip;
    const auto undone = [&](const std::string& text) { if (!local) close_roots(g, kit.key, std::max(ins, outs)); return fail(text); };
    if (!local && !open_roots(g, top, kit.key, std::max(ins, outs), how, why)) return undone(why);
    held_kits.kits.push_back(kit);
    if (!write_kits(top, planter, held_kits)) return undone("the planter would not take the kit");
    if (out_key) *out_key = kit.key;
    std::fprintf(stderr, "[kit] %s planted for %s: %d tables, %zu in and %zu out\n", nodus::work::kit_name(kit.key).c_str(), local ? "this instance" : link.c_str(), count, ins, outs);
    return planter;
}

extern "C" int32_t nodus_headless_cross_records(NodusHeadlessGraph* g, const char* link_id, int32_t module, int32_t contact,
                                                int32_t outward, int32_t bytes, int32_t slots) {
    if (!g || !g->ctx || g->parent || !link_id || !link_name_ok(link_id, 60) || bytes < 1 || bytes > (1 << 20) || slots < 1 || slots > 65536) return 0;
    const WorkersStand still(g);
    const int32_t end = byte_end(g, link_id, outward != 0, uint32_t(bytes), uint32_t(slots));
    if (end < 0 || end == module) return 0;
    GP_CanvasEdgeDesc cable{};
    cable.a_module = outward ? module : end; cable.a_contact_idx = outward ? contact : kRowPorts + 1;
    cable.b_module = outward ? end : module; cable.b_contact_idx = outward ? kRowPorts : contact;
    for (int32_t k = 0, n = nodus_headless_get_edge_count(g); k < n; ++k) {
        GP_CanvasEdgeDesc d{};
        int32_t type_id = 0;
        if (nodus_headless_get_edge(g, k, &d, &type_id) && d.a_module == cable.a_module && d.a_contact_idx == cable.a_contact_idx &&
            d.b_module == cable.b_module && d.b_contact_idx == cable.b_contact_idx) return 1;   // a load brought it back
    }
    NodusHeadlessFifoConfig fifo{};
    fifo.token_bytes = bytes; fifo.slots = slots; fifo.type_id = -1; fifo.layout = 2;
    const int32_t edge = nodus_headless_add_edge(g, &cable, 0);
    if (edge >= 0 && nodus_headless_configure_edge_fifo(g, edge, &fifo)) return 1;
    if (edge >= 0) nodus_headless_remove_edge(g, edge);
    return 0;
}

extern "C" int32_t nodus_headless_kit_count(NodusHeadlessGraph* g, const char* link_id) {
    nodus::work::KitPlantSettings s;
    const int32_t planter = g && link_id ? planter_of(top_of(g), link_id) : -1;
    return planter >= 0 && read_kits(top_of(g), planter, s) ? int32_t(s.kits.size()) : 0;
}

extern "C" int32_t nodus_headless_kit_state(NodusHeadlessGraph* g, const char* link_id, int32_t index, uint64_t* out_key, int32_t* out6,
                                            char* said, int32_t said_capacity) {
    nodus::work::KitPlantSettings s;
    NodusHeadlessGraph* top = top_of(g);
    const int32_t planter = top && link_id ? planter_of(top, link_id) : -1;
    if (planter < 0 || !read_kits(top, planter, s) || index < 0 || size_t(index) >= s.kits.size()) return 0;
    const auto& k = s.kits[size_t(index)];
    std::set<std::string> roots;
    if (!k.local) for (const auto& p : k.plan.ports) roots.insert(p.link);      // a kit of this instance has no roots
    int32_t up = 0;
    for (const auto& r : roots) up += linked(r);
    // A request that waits for the cables to empty, or was refused, is the kit's too (hand_kit).
    int32_t hands = k.handed;
    std::string told = k.said;
    {
        std::lock_guard<std::mutex> lock(top->kit_mu);
        for (const auto& w : top->kit_waits) {
            if (w.key != k.key || w.link != link_id) continue;
            if (w.state == "waiting") hands = w.hand == 1 ? 2 : 3;
            told = w.why;
        }
        if (told.empty()) if (const auto note = top->kit_notes.find(k.key); note != top->kit_notes.end()) told = note->second;
    }
    if (out_key) *out_key = k.key;
    if (out6) { const int32_t v[6] = {int32_t(k.stage), int32_t(roots.size()), up, hands, k.lifted, int32_t(k.tables.size())}; std::copy(v, v + 6, out6); }
    if (said && said_capacity > 0) std::snprintf(said, size_t(said_capacity), "%s", told.c_str());
    return 1;
}

namespace {

// A kit that waits to change hands is refused after this many ticks (hand_kit).
constexpr uint64_t kKitWaitTicks = 600;

// The cables that move when a kit changes hands: the group's own onto the roots (handing over), or the roots' back onto the
// group. `moving` is the tables those cables are at; `fed` the tables that supply them (the group's, or the roots' sending
// tables), whose supply is pinched while the change waits.
struct KitCables { std::set<int32_t> moving; std::vector<RowPlace> fed; };
KitCables kit_cables(NodusHeadlessGraph* canvas, const nodus::work::Kit& k, bool hand) {
    KitCables c;
    if (hand) {
        for (const int32_t t : k.tables) { c.moving.insert(t); c.fed.push_back({canvas, t, 0, std::string()}); }
        return c;
    }
    if (k.local) {   // a kit of this instance: its own table holds the cables, and is what they supply
        const int32_t here = module_by_label(canvas, "kit " + nodus::work::kit_name(k.key));
        if (here >= 0) { c.moving.insert(here); c.fed.push_back({canvas, here, 0, std::string()}); }
        return c;
    }
    for (const auto& p : k.plan.ports)
        for (const bool sending : {true, false}) {
            const int32_t t = module_by_label(canvas, "link " + p.link + (sending ? " bulk send" : " bulk receive"));
            if (t < 0) continue;
            c.moving.insert(t);
            if (sending) c.fed.push_back({canvas, t, 0, std::string()});
        }
    return c;
}

// The packets waiting on the cables at those tables, in every cable of the canvas; -1 when the canvas is not in the
// topology. A moved cable starts empty, so these would be lost. (What is still inside the other instance, or on its way
// to or from it, cannot be seen from here: for a kit taken back, the home ends of its roots are all that is looked at.)
int64_t kit_waiting(NodusHeadlessGraph* top, const PolicyTopology& topology, NodusHeadlessGraph* canvas, const std::set<int32_t>& moving) {
    const auto at = std::find(topology.canvases.begin(), topology.canvases.end(), canvas);
    if (at == topology.canvases.end()) return -1;
    int64_t waiting = 0;
    for (int32_t e = 0, n = nodus_headless_get_edge_count(canvas); e < n; ++e) {
        GP_CanvasEdgeDesc d{};
        int32_t type_id = 0;
        PolicyPath path;
        if (!nodus_headless_get_edge(canvas, e, &d, &type_id) || (!moving.count(d.a_module) && !moving.count(d.b_module))) continue;
        if (policy_path(top, topology, int32_t(at - topology.canvases.begin()), e, path) && path.fifo && path.slot >= 0) waiting += std::max(0, gp_table_edge_waiting(path.fifo, path.slot));
    }
    return waiting;
}

// The change of hands itself, with the canvas held and the cables that move empty (`how` as hand_kit's `hand`): the cables
// are plugged into the roots, or back, the group's tables stopped, or started, and the planter told.
// `loaded`: taken back straight after a load, where it was saved handed over. Its cables were saved on the roots and are
// moved back; its wires were laid again by the load at their own ends, so there is nothing of theirs to give back.
bool change_hands(NodusHeadlessGraph* top, NodusHeadlessGraph* canvas, nodus::work::KitPlantSettings& s, const KitAt& at, int32_t how, std::string& why, bool loaded = false) {
    auto& k = s.kits[at.index];
    const bool hand = how == 1, lift = how == 2;
    // A kit of this instance: its table is in the group's canvas, and its ports take the cables the roots would.
    const int32_t here = k.local ? module_by_label(canvas, "kit " + nodus::work::kit_name(k.key)) : -1;
    if (k.local && here < 0) { why = "its table is not laid beside the group"; return false; }
    if (hand != k.handed) {
        if (k.local) {
            std::vector<FusePlan::Outer> ends;
            for (const auto& e : k.ends) ends.push_back({e.module, e.contact, e.output});
            if (!move_ports(canvas, ends, here, hand) || !move_wires(canvas, ends, here, hand)) { why = "its cables could not all be moved"; return false; }
        }
        else for (size_t p = 0; p < k.ends.size(); ++p) {
            const auto& e = k.ends[p];
            // An input's cable goes to the root's sending table, an output's comes from its receiving one; contact 0 either way.
            const int32_t root = module_by_label(canvas, "link " + k.plan.ports[p].link + (e.output ? " bulk receive" : " bulk send"));
            if (root < 0) { why = "root " + k.plan.ports[p].link + " is not in the group's canvas"; return false; }
            if (!e.inner.empty()) {      // a wire: its own FIFO is the root's, and neither table at its ends is touched
                if (loaded) continue;
                const auto& port = k.plan.ports[p];
                const int32_t bytes_at = port.bytes ? module_by_label(canvas, "link " + port.link + (e.output ? " bytes receive" : " bytes send")) : root;
                if (bytes_at < 0) { why = "root " + port.link + " has no table for its bytes"; return false; }
                if (!wire_to_root(top, canvas, bytes_at, !port.bytes ? 0 : e.output ? kRowPorts + 1 : kRowPorts, e, hand, port.slots)) { why = "the wire from " + (e.output ? e.inner : e.outer) + " could not be given to its root"; return false; }
                continue;
            }
            const bool moved = hand ? move_cables(canvas, e.module, e.contact, root, 0, e.output) : move_cables(canvas, root, 0, e.module, e.contact, e.output);
            if (!moved) { why = "its cables could not all be moved"; return false; }
            if (hand) gp_canvas_set_module_batch(canvas->ctx, root, int32_t(k.plan.ports[p].slots));
        }
        for (const int32_t t : k.tables) nodus_headless_set_module_paused(canvas, t, hand);
        k.handed = hand;
    }
    if (k.local && (lift || hand)) nodus_headless_set_module_paused(canvas, here, lift ? 1 : 0);   // lifted, its table stands still
    if (lift) k.lifted = true;
    else if (hand) k.lifted = false;
    if (lift && !k.local) close_roots(canvas, k.key, root_count(k));      // a lifted kit holds no links; handed over again, they are opened again
    if (!write_kits(top, at.table, s)) { why = "the planter would not take the change"; return false; }
    std::erase_if(top->kits_away, [&](const auto& a) { return a.key == k.key; });
    if (k.handed && !k.local) {
        NodusHeadlessGraph::KitAway away{at.link, k.key, {}, k.stays};
        for (const auto& p : k.plan.ports) if (std::find(away.roots.begin(), away.roots.end(), p.link) == away.roots.end()) away.roots.push_back(p.link);
        top->kits_away.push_back(std::move(away));
        top->kit_notes.erase(k.key);
    }
    std::fprintf(stderr, "[kit] %s %s\n", nodus::work::kit_name(k.key).c_str(), hand ? "handed over: its cables are on the roots" : lift ? "taken back and lifted" : "taken back");
    return true;
}

// The tables under `holder` (of `kc`) at those places, as a kit's plan names them, set stopped or running. How many were found.
size_t pause_under(NodusHeadlessGraph* top, NodusHeadlessGraph* kc, int32_t holder, const std::vector<std::string>& places, bool paused) {
    const std::string under = place_text(kc, holder);
    size_t found = 0;
    for (const auto& rel : places) {
        NodusHeadlessGraph* c = nullptr;
        const int32_t m = nodus_headless_find_place(top, (under + "|" + rel).c_str(), &c);
        if (m >= 0 && c && nodus_headless_set_module_paused(c, m, paused ? 1 : 0)) ++found;
    }
    return found;
}
// A kit's duty comes home (its link is lost, or the canvas was loaded): the tables stopped here run again, and the duty
// is none, which the other side is told when it can be.
void duty_home(NodusHeadlessGraph* top, const std::string& link, uint64_t key) {
    nodus::work::KitPlantSettings s;
    KitAt at;
    if (!find_kit(top, link, key, s, at)) return;
    auto& k = s.kits[at.index];
    NodusHeadlessGraph* kc = nullptr;
    if (k.away.empty() || k.tables.empty() || nodus_headless_find_place(top, k.place.c_str(), &kc) < 0 || !kc) return;
    PolicySuspension held;
    held.hold(top);
    const size_t back = pause_under(top, kc, k.tables[0], k.away, false);
    k.away.clear(); k.duty.run.clear(); ++k.duty_asked;
    write_kits(top, at.table, s);
    std::fprintf(stderr, "[kit] %s: link %s is not up, so the %zu tables the other side ran run here again\n", nodus::work::kit_name(key).c_str(), link.c_str(), back);
}

// Each boundary while kits wait to change hands: when the cables that move are empty, the change; when the time is up, the
// refusal. Either way the supply is let through again. Asked every 4 ticks, as the replacement of rows is.
// A kit handed over is run by the other instance only while every root is linked. One lost, the kit comes home at the
// next boundary: its cables go back to the group and its tables run again, with no wait, since nothing can be used up
// over a lost link. What was on its way there or back is lost. A kit handed over to stay (hand_kit, 3) is left as it is.
// After a load the links are not up yet, so a kit saved while handed over comes home too.
void bring_lost_kits_home(NodusHeadlessGraph* top) {
    if (!top->kits_away_known) {
        top->kits_away_known = true;
        for (int32_t m = 0, n = nodus_headless_get_module_count(top); m < n; ++m) {
            const std::string label = label_of(top, m);
            nodus::work::KitPlantSettings s;
            if (label.rfind("kits to ", 0) != 0 || row_of(top, m, "nodus.kit.plant") != 0 || !read_kits(top, m, s)) continue;
            for (const auto& k : s.kits) {
                if (!k.away.empty()) top->duty_away.push_back({label.substr(8), k.key});
                if (!k.handed || k.local) continue;
                NodusHeadlessGraph::KitAway away{label.substr(8), k.key, {}, k.stays};
                for (const auto& p : k.plan.ports) if (std::find(away.roots.begin(), away.roots.end(), p.link) == away.roots.end()) away.roots.push_back(p.link);
                top->kits_away.push_back(std::move(away));
            }
        }
    }
    // Duty comes home the same way: what stood stopped here because the other side ran it runs here again.
    for (size_t i = 0; i < top->duty_away.size();) {
        if (top->kits_away_seen && linked(top->duty_away[i].link)) { ++i; continue; }
        duty_home(top, top->duty_away[i].link, top->duty_away[i].key);
        top->duty_away.erase(top->duty_away.begin() + ptrdiff_t(i));
    }
    std::vector<std::pair<NodusHeadlessGraph::KitAway, std::string>> lost;
    const bool loaded = !top->kits_away_seen;      // until the first look is done: any kit away now was saved so
    for (const auto& a : top->kits_away) {
        if (a.stays && !loaded) continue;      // even one handed over to stay comes home after a load: no link is up
        const auto gone = std::find_if(a.roots.begin(), a.roots.end(), [](const std::string& r) { return !linked(r); });
        if (gone != a.roots.end()) lost.emplace_back(a, *gone);
    }
    if (lost.empty()) { top->kits_away_seen = true; return; }
    PolicySuspension held;
    const PolicyTopology topology(top, held);
    if (!held.ok) return;      // tried again at the next boundary
    for (const auto& [a, root] : lost) {
        const auto same = [&](const auto& w) { return w.key == a.key && w.link == a.link; };
        nodus::work::KitPlantSettings s;
        KitAt at;
        NodusHeadlessGraph* canvas = nullptr;
        std::string why;
        if (!find_kit(top, a.link, a.key, s, at) || nodus_headless_find_place(top, s.kits[at.index].place.c_str(), &canvas) < 0 || !canvas) why = "the kit or its canvas is gone";
        else {
            auto& k = s.kits[at.index];
            held.hold(canvas);
            if (!held.ok) return;
            for (const auto& w : top->kit_waits)      // a change it waited for is withdrawn, and its supply let through
                if (same(w) && w.state == "waiting") { pinch_supply(top, topology, kit_cables(canvas, k, w.hand == 1).fed, false); wires_waiting(top, k, true, false); }
            std::erase_if(top->kit_waits, same);
            change_hands(top, canvas, s, at, 0, why, loaded);
        }
        std::erase_if(top->kits_away, [&](const auto& x) { return x.key == a.key; });      // home, or not to be tried every boundary
        top->kit_notes[a.key] = !why.empty() ? "root " + root + " lost its link and the kit could not come home: " + why
                              : loaded ? "came home by itself when its canvas was loaded: it was saved while handed over"
                              : "came home by itself at tick " + std::to_string(top->tick_id) + ": root " + root + " lost its link; what was on its way there or back is lost";
        std::fprintf(stderr, "[kit] %s %s\n", nodus::work::kit_name(a.key).c_str(), top->kit_notes[a.key].c_str());
    }
    top->kits_away_seen = true;
}

void serve_kits(NodusHeadlessGraph* top) {
    if (top->parent) return;
    std::lock_guard<std::mutex> lock(top->kit_mu);
    bring_lost_kits_home(top);
    bool due = false;
    for (const auto& w : top->kit_waits) due = due || (w.state == "waiting" && (top->tick_id >= w.deadline || (top->tick_id - w.begun) % 4 == 0));
    if (!due) return;
    PolicySuspension held;
    const PolicyTopology topology(top, held);
    if (!held.ok) return;   // asked again at the next boundary: the supply stays pinched until then
    for (auto& w : top->kit_waits) {
        if (w.state != "waiting" || (top->tick_id < w.deadline && (top->tick_id - w.begun) % 4)) continue;
        nodus::work::KitPlantSettings s;
        KitAt at;
        NodusHeadlessGraph* canvas = nullptr;
        if (!find_kit(top, w.link, w.key, s, at)) { w.state = "refused"; w.why = "the kit is gone"; continue; }
        auto& k = s.kits[at.index];
        if (nodus_headless_find_place(top, k.place.c_str(), &canvas) < 0 || !canvas) { w.state = "refused"; w.why = "the group's canvas is gone"; continue; }
        held.hold(canvas);
        if (!held.ok) return;
        const bool over = w.hand == 1;
        const auto cables = kit_cables(canvas, k, over);
        w.left = pinch_supply(top, topology, cables.fed, true);
        const int64_t on_cables = kit_waiting(top, topology, canvas, cables.moving);
        const int64_t waiting = on_cables < 0 ? on_cables : on_cables + wires_waiting(top, k, true, true);
        if (waiting > 0 && top->tick_id < w.deadline) {
            w.why = "waiting: " + std::to_string(waiting) + " tensors on its cables are to be used up first; refused at tick " + std::to_string(w.deadline);
            continue;
        }
        // The supply is let through before any cable moves: a moved cable is a new one, which the pinch never reached.
        pinch_supply(top, topology, cables.fed, false);
        wires_waiting(top, k, true, false);
        std::string why;
        if (waiting != 0) why = std::to_string(waiting) + " tensors were still on its cables when " + std::to_string(w.deadline - w.begun) + " ticks were up";
        else if (over && !k.local && k.stage != nodus::work::kKitLaid) why = "its table is not laid there";
        else if (over && !k.local && std::any_of(k.plan.ports.begin(), k.plan.ports.end(), [](const auto& p) { return !linked(p.link); })) why = "a root is not linked";
        else change_hands(top, canvas, s, at, w.hand, why);
        w.state = why.empty() ? "done" : "refused";
        w.why = why;
    }
    std::erase_if(top->kit_waits, [](const auto& w) { return w.state == "done"; });
}

} // namespace

extern "C" int32_t nodus_headless_hand_kit(NodusHeadlessGraph* g, const char* link_id, uint64_t key, int32_t hand, char* error, int32_t error_capacity) {
    const auto say = [&](const std::string& text) {
        if (error && error_capacity > 0) std::snprintf(error, size_t(error_capacity), "%s", text.c_str());
    };
    const auto fail = [&](const std::string& why) { say(why); return 0; };
    NodusHeadlessGraph* top = top_of(g);
    nodus::work::KitPlantSettings s;
    KitAt at;
    if (!top || !link_id || !find_kit(top, link_id, key, s, at)) return fail("no such kit");
    std::lock_guard<std::mutex> lock(top->kit_mu);
    auto& k = s.kits[at.index];
    NodusHeadlessGraph* canvas = nullptr;
    if (hand == 5) {      // cleared: the planter asks the other instance to take its table out of that canvas
        if (k.local) return fail("a kit of this instance has no other side to clear");
        if (k.handed || !k.lifted) return fail("only a lifted kit is cleared from the other side: lift it first");
        k.wipe = true;
        if (!write_kits(top, at.table, s)) return fail("the planter would not take the change");
        std::fprintf(stderr, "[kit] %s to be cleared from %s\n", nodus::work::kit_name(key).c_str(), link_id);
        return 1;
    }
    if (hand == 4) {      // forgotten: its record, with its sources and its state, leaves the planter
        if (k.handed || !k.lifted) return fail("only a lifted kit is forgotten: lift it first");
        const auto same_kit = [&](const NodusHeadlessGraph::KitWait& w) { return w.key == key && w.link == link_id; };
        std::erase_if(top->kit_waits, same_kit);
        top->kit_notes.erase(key);
        s.kits.erase(s.kits.begin() + std::ptrdiff_t(at.index));
        if (!write_kits(top, at.table, s)) return fail("the planter would not take the change");
        std::fprintf(stderr, "[kit] %s forgotten\n", nodus::work::kit_name(key).c_str());
        return 1;
    }
    if (nodus_headless_find_place(top, k.place.c_str(), &canvas) < 0 || !canvas) return fail("the group's canvas is gone");
    const int32_t how = hand == 1 || hand == 3 ? 1 : hand == 2 ? 2 : 0;
    const bool over = how == 1;
    if (over && k.stays != (hand == 3)) {
        k.stays = hand == 3;
        if (!write_kits(top, at.table, s)) return fail("the planter would not take the change");
        for (auto& a : top->kits_away) if (a.key == key) a.stays = k.stays;
    }
    const auto same = [&](const NodusHeadlessGraph::KitWait& w) { return w.key == key && w.link == link_id; };
    // Asked the same again while it waits: the wait goes on.
    for (const auto& w : top->kit_waits)
        if (same(w) && w.state == "waiting" && w.hand == how) { say(w.why); return 2; }
    PolicySuspension held;
    const PolicyTopology topology(top, held);
    held.hold(canvas);
    if (!held.ok) return fail("the canvas's workers did not stop");
    // Asked the other way while it waits: that wait is withdrawn, and its supply let through.
    for (const auto& w : top->kit_waits)
        if (same(w) && w.state == "waiting") { pinch_supply(top, topology, kit_cables(canvas, k, w.hand == 1).fed, false); wires_waiting(top, k, true, false); }
    std::erase_if(top->kit_waits, same);
    if (over != k.handed) {
        if (over && !k.local && k.lifted) {
            // Its roots were closed when it was lifted, and its table stopped there. The roots are opened again and the
            // planter told it is wanted, which has it laid there again; handed over when asked again after that.
            KitLink how;
            std::string why;
            if (!kit_link(top, link_id, how, why) || !open_roots(canvas, top, k.key, root_count(k), how, why)) return fail(why);
            k.lifted = false;
            if (!write_kits(top, at.table, s)) return fail("the planter would not take the change");
            return fail("it was lifted: its roots are opened again and it is being laid there again; ask again when it is");
        }
        if (over && !k.local) {
            KitLink how;
            std::string why;
            if (!kit_link(top, link_id, how, why) || !open_roots(canvas, top, k.key, root_count(k), how, why)) return fail(why);
            if (k.stage != nodus::work::kKitLaid) return fail("its table is not laid there yet");
            for (const auto& p : k.plan.ports) if (!linked(p.link)) return fail("root " + p.link + " is not linked yet");
        }
        // A moved cable starts empty, so what waits on one would be lost: the group's own cables when it is handed over,
        // its roots' when it is taken back. They are let empty first: the supply to them is pinched, and the change is made
        // at the first boundary after they are (serve_kits), or refused after kKitWaitTicks.
        const auto cables = kit_cables(canvas, k, over);
        const int64_t on_cables = kit_waiting(top, topology, canvas, cables.moving);
        if (on_cables < 0) return fail("the group's canvas is not in the graph");
        const int64_t waiting = on_cables + wires_waiting(top, k, false, false);
        if (waiting) {
            NodusHeadlessGraph::KitWait w;
            w.link = link_id; w.key = key; w.hand = how; w.begun = top->tick_id; w.deadline = top->tick_id + kKitWaitTicks;
            w.left = pinch_supply(top, topology, cables.fed, true);
            wires_waiting(top, k, true, true);
            w.why = "waiting: " + std::to_string(waiting) + " tensors on its cables are to be used up first; refused at tick " + std::to_string(w.deadline);
            say(w.why);
            top->kit_waits.push_back(std::move(w));
            return 2;
        }
    }
    std::string why;
    if (!change_hands(top, canvas, s, at, how, why)) return fail(why);
    return 1;
}

extern "C" int32_t nodus_headless_kit_duty(NodusHeadlessGraph* g, const char* link_id, uint64_t key, NodusHeadlessGraph* const* canvases, const int32_t* modules,
                                           int32_t count, char* error, int32_t error_capacity) {
    const auto fail = [&](const std::string& why) {
        if (error && error_capacity > 0) std::snprintf(error, size_t(error_capacity), "%s", why.c_str());
        return -1;
    };
    NodusHeadlessGraph* top = top_of(g);
    if (!top || !link_id || !*link_id || count < 0 || (count && (!canvases || !modules))) return fail("a link, a kit, and the tables the other instance is to run");
    nodus::work::KitPlantSettings s;
    KitAt at;
    if (!find_kit(top, link_id, key, s, at)) return fail("no such kit");
    auto& k = s.kits[at.index];
    if (!k.carried || k.local || k.lifted || k.handed || k.tables.size() != 1) return fail("duty is for a kit carried whole that is laid on the other instance and not handed over");
    if (k.stage != nodus::work::kKitLaid) return fail("it is not laid there yet");
    NodusHeadlessGraph* kc = nullptr;
    if (nodus_headless_find_place(top, k.place.c_str(), &kc) < 0 || !kc) return fail("the kit's canvas is gone");
    const int32_t holder = k.tables[0];
    std::set<std::string> run;
    std::string why;
    // A table that holds a canvas stands for every table under it.
    const std::function<bool(NodusHeadlessGraph*, int32_t)> take = [&](NodusHeadlessGraph* c, int32_t m) {
        if (!c || m < 0 || m >= nodus_headless_get_module_count(c)) { why = "a table named is not there"; return false; }
        if (c == kc && m == holder) { why = "that is the whole kit: hand it over instead"; return false; }
        bool holds = false;
        for (int32_t r = 0, rows = nodus_headless_get_module_row_count(c, m); r < rows; ++r)
            if (NodusHeadlessGraph* in = nodus_headless_row_canvas(c, m, r)) {
                holds = true;
                for (int32_t i = 0, n = nodus_headless_get_module_count(in); i < n; ++i) if (!take(in, i)) return false;
            }
        // One that holds a canvas is named too: stopped here with all under it, its canvas is not ticked here either.
        const std::string rel = place_under(c, m, kc, holder);
        if (rel.empty()) { why = "table " + label_of(c, m) + " is not under the kit's"; return false; }
        run.insert(rel);
        return true;
    };
    for (int32_t i = 0; i < count; ++i) if (!take(canvases[i], modules[i])) return fail(why);
    PolicySuspension held;
    held.hold(top);
    if (!held.ok) return fail("the canvas's workers did not stop");
    k.duty.run.assign(run.begin(), run.end());
    k.dutied = true;
    ++k.duty_asked;
    if (!write_kits(top, at.table, s)) return fail("the planter would not take the duty");
    std::fprintf(stderr, "[kit] %s duty asked (%u): %zu tables are to run over %s\n", nodus::work::kit_name(key).c_str(), k.duty_asked, run.size(), link_id);
    return int32_t(k.duty_asked);
}

extern "C" int32_t nodus_headless_settle_kit_duty(NodusHeadlessGraph* g, const char* link_id, uint64_t key, char* error, int32_t error_capacity) {
    const auto say = [&](const std::string& why, int32_t value) {
        if (error && error_capacity > 0) std::snprintf(error, size_t(error_capacity), "%s", why.c_str());
        return value;
    };
    NodusHeadlessGraph* top = top_of(g);
    nodus::work::KitPlantSettings s;
    KitAt at;
    if (!top || !link_id || !find_kit(top, link_id, key, s, at)) return say("no such kit", -1);
    auto& k = s.kits[at.index];
    if (!k.dutied) return say("no duty was asked of it", -1);
    if (k.handed || k.lifted) return say("it is handed over or lifted: its duty is not in force", -1);
    if (k.duty_held != k.duty_asked) return say(k.duty_said.empty() ? std::string("the other instance has not answered") : "the other instance has not taken it: " + k.duty_said, 0);
    NodusHeadlessGraph* kc = nullptr;
    if (k.tables.empty() || nodus_headless_find_place(top, k.place.c_str(), &kc) < 0 || !kc) return say("the kit's canvas is gone", -1);
    PolicySuspension held;
    held.hold(top);
    if (!held.ok) return say("the canvas's workers did not stop", -1);
    const std::set<std::string> now(k.duty.run.begin(), k.duty.run.end()), was(k.away.begin(), k.away.end());
    std::vector<std::string> start, stop;
    for (const auto& p : was) if (!now.count(p)) start.push_back(p);
    for (const auto& p : now) if (!was.count(p)) stop.push_back(p);
    const size_t started = pause_under(top, kc, k.tables[0], start, false), stopped = pause_under(top, kc, k.tables[0], stop, true);
    k.away = k.duty.run;
    if (!write_kits(top, at.table, s)) return say("the planter would not take the change", -1);
    std::erase_if(top->duty_away, [&](const auto& a) { return a.key == key; });
    if (!k.away.empty()) top->duty_away.push_back({link_id, key});
    std::fprintf(stderr, "[kit] %s duty settled: %zu tables stopped here, %zu started; %zu stand stopped here for the other side\n", nodus::work::kit_name(key).c_str(), stopped, started, k.away.size());
    return say(std::to_string(k.away.size()) + " tables stand stopped here and run there (" + k.duty_said + ")", 1);
}

namespace {
// Hook LayKit and LiftKit (a row worker's) and Kit (the top canvas's own): the answer's value, and what there is to say.
int32_t run_kit_request(NodusHeadlessGraph* g, const char* port, const nodus::canvas_hook::RequestHead& h, const std::string& text,
                        const uint8_t* data, std::string& said) {
    using nodus::canvas_hook::Op;
    if (static_cast<Op>(h.op) == Op::LayKit) return lay_kit(g, port, text, data, h.data_bytes, h.a == 1, said);
    if (static_cast<Op>(h.op) == Op::LiftKit) return h.a == 1 ? clear_kit(g, text, said) : lift_kit(g, text);
    if (static_cast<Op>(h.op) == Op::StandKit) return stand_kit(g, text, data, h.data_bytes, said);
    if (g->parent) { said = "kits are the top canvas's to make"; return -1; }
    std::vector<std::string> lines;
    std::istringstream in(text);
    for (std::string l; std::getline(in, l);) lines.push_back(l);
    if (lines.empty()) lines.push_back(std::string());      // no link: a kit of this instance
    char why[1024] = {};
    if (h.b == 5) {   // the links a kit can be planted for: each one offered over a hub, and that hub
        for (const auto& o : g->link_offers) said += o.id + " " + o.hub + "\n";
        return int32_t(g->link_offers.size());
    }
    if (h.b == 0 || h.b == 1 || h.b == 6) {
        PolicySuspension held;
        const PolicyTopology tree(g, held);
        NodusHeadlessGraph* canvas = held.ok && h.a >= 0 && size_t(h.a) < tree.canvases.size() ? tree.canvases[size_t(h.a)] : nullptr;
        if (!canvas || h.data_bytes < 4 || h.data_bytes % 4 || lines.size() < (h.b ? 2u : 1u)) { said = "a canvas (its place in a TimingSnapshot, 0 the top one), its tables, and the lines of text"; return -1; }
        std::vector<int32_t> modules(h.data_bytes / 4);
        std::memcpy(modules.data(), data, h.data_bytes);
        if (h.b == 6) {     // a table carried whole with its canvas: lines are the checkout and the link
            uint64_t key = 0;
            const int32_t planter = modules.size() == 1 ? nodus_headless_plant_canvas_kit(canvas, modules[0], lines[0].c_str(), lines[1].c_str(), &key, why, sizeof(why)) : -1;
            said = planter >= 0 ? nodus::work::kit_name(key) : modules.size() == 1 ? why : "one table, which holds a canvas";
            return planter;
        }
        if (h.b == 0) {
            char source[4096] = {};
            const int32_t ok = nodus_headless_fuse_source(canvas, modules.data(), int32_t(modules.size()), lines[0].c_str(), source, sizeof(source), why, sizeof(why));
            said = ok ? source : why;
            return ok ? 1 : -1;
        }
        uint64_t key = 0;
        const int32_t planter = nodus_headless_plant_kit(canvas, modules.data(), int32_t(modules.size()), lines[0].c_str(), lines[1].c_str(), lines.size() > 2 ? lines[2].c_str() : "", &key, why, sizeof(why));
        said = planter >= 0 ? nodus::work::kit_name(key) : why;
        return planter;
    }
    uint64_t key = 0;
    if (h.b == 10 || h.b == 11) {      // duty (docs/TWIN_DUTY.md)
        if (h.data_bytes < 8 || (h.data_bytes - 8) % 8 || (h.b == 11 && h.data_bytes != 8)) { said = "a link, a kit's key, and for its duty the tables as (canvas, table) pairs"; return -1; }
        std::memcpy(&key, data, 8);
        if (h.b == 11) { const int32_t ok = nodus_headless_settle_kit_duty(g, lines[0].c_str(), key, why, sizeof(why)); said = why; return ok; }
        PolicySuspension held;
        const PolicyTopology tree(g, held);
        std::vector<NodusHeadlessGraph*> canvases;
        std::vector<int32_t> modules;
        for (size_t i = 8; i + 8 <= h.data_bytes; i += 8) {
            int32_t pair[2] = {};
            std::memcpy(pair, data + i, 8);
            if (!held.ok || pair[0] < 0 || size_t(pair[0]) >= tree.canvases.size()) { said = "a canvas named is not in the tree"; return -1; }
            canvases.push_back(tree.canvases[size_t(pair[0])]); modules.push_back(pair[1]);
        }
        const int32_t asked = nodus_headless_kit_duty(g, lines[0].c_str(), key, canvases.data(), modules.data(), int32_t(modules.size()), why, sizeof(why));
        said = asked < 0 ? std::string(why) : std::to_string(modules.size()) + " tables named";
        return asked;
    }
    if (((h.b < 2 || h.b > 4) && (h.b < 7 || h.b > 9)) || lines.empty() || h.data_bytes != 8) { said = "a link and a kit's key"; return -1; }
    std::memcpy(&key, data, 8);
    const int32_t ok = nodus_headless_hand_kit(g, lines[0].c_str(), key, h.b == 2 ? 1 : h.b == 3 ? 0 : h.b == 7 ? 3 : h.b == 8 ? 4 : h.b == 9 ? 5 : 2, why, sizeof(why));
    said = why;
    return ok == 2 ? 2 : ok ? 1 : -1;      // 2: it waits for its cables to empty
}
} // namespace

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

bool read_kits(NodusHeadlessGraph* top, int32_t table, nodus::work::KitPlantSettings& s) {
    size_t n = 0;
    nodus_headless_get_row_state(top, table, 0, nullptr, 0, &n);
    std::vector<uint8_t> b(n);
    if (!n || !nodus_headless_get_row_state(top, table, 0, b.data(), n, &n)) return n == 0;   // a new planter holds none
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
int32_t lay_kit(NodusHeadlessGraph* g, const std::string& port_name, const std::string& library, const uint8_t* data, size_t bytes, std::string& why) {
    nodus::work::KitPlan plan;
    const size_t tail = port_name.rfind(".kits");
    if (g->parent || tail == std::string::npos || tail + 5 != port_name.size()) { why = "only a row worker's own canvas lays a kit"; return -1; }
    if (!data || !plan.decode({data, data + bytes})) { why = "that is no kit's plan"; return -1; }
    const std::string link = port_name.substr(0, tail), label = "kit " + nodus::work::kit_name(plan.key);
    if (const int32_t there = module_by_label(g, label); there >= 0) { nodus_headless_set_module_paused(g, there, 0); return there; }
    // Its roots come over the hub the worker's own link came over; a link that came by itself is its own hub.
    std::string hub = link;
    for (const auto& c : g->link_cables) if (c.id == link) hub = c.hub;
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
        if (module_by_label(g, "link " + mine + " bulk send") < 0 && !nodus_headless_hub_cable(g, hub.c_str(), mine.c_str(), p.link.c_str())) { why = "no cable " + p.link + " over " + hub; return -1; }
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
    return table >= 0 && nodus_headless_set_module_paused(g, table, 1) ? table : -1;
}

} // namespace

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
    // The worker's link says how a root is made: offered over the same hub, held the same way.
    const NodusHeadlessGraph::LinkOfferRecord* offer = nullptr;
    const NodusHeadlessGraph::LinkDialRecord* dial = nullptr;
    const NodusHeadlessGraph::LinkHostRecord* host = nullptr;
    if (!local) {
        for (const auto& o : top->link_offers) if (o.id == link) offer = &o;
        if (!offer) return fail("link " + link + " is not one this instance offers over a hub");
        for (const auto& r : top->link_dials) if (r.id == link) dial = &r;
        for (const auto& r : top->link_hosts) if (r.id == link) host = &r;
        if (!host && !(dial && dial->transport == "udp-host")) return fail("link " + link + " is not held in a way a root can copy");
    }

    FusePlan plan;
    std::string id, why;
    if (fuse_text(g, modules, count, repo, Look::settings, plan, id, why).empty()) return fail(why);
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
    if (!local) for (const auto& o : plan.outer)      // only what crosses a link must be tensors
        if (!end_carries_tensors(g, o.module, o.contact, o.output)) return fail("the cable at table " + std::to_string(o.module) + " carries no tensors, so it cannot cross");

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
        if (module_by_label(g, label) < 0 && lay_group_table(g, plan, id, label, why) < 0) return fail(why);
    }
    if (planter < 0) {
        nodus::link::register_shared_rows(tool_registry_global());      // the planter's row, where no link has brought it yet
        GP_CanvasModuleDesc d{};
        d.x = 40; d.y = 220 + 180 * (nodus_headless_get_module_count(top) / 6); d.w = 220; d.h = 120;
        std::snprintf(d.label, sizeof(d.label), "%s", local ? "kits here" : ("kits to " + link).c_str());
        planter = nodus_headless_add_module(top, &d);
        const GP_CanvasModuleRowDesc row{1, 0, 0, 1, "nodus.kit.plant"};
        if (planter < 0 || !nodus_headless_set_module_rows(top, planter, &row, 1) ||
            (!local && (!nodus_headless_cross_cable(top, link_id, planter, kRowPorts, 1, 64) || !nodus_headless_cross_cable(top, link_id, planter, kRowPorts + 1, 0, 64))))
            return fail(local ? std::string("no planter could be laid for the kits of this instance") : "no planter could be laid beside link " + link);
    }
    char place[2048] = {};
    if (nodus_headless_place_of(g, modules[0], place, sizeof(place)) < 0) return fail("the group has no place");
    kit.place = place;
    kit.local = local;
    kit.tables.assign(modules, modules + count);
    std::sort(kit.tables.begin(), kit.tables.end());
    size_t ins = 0, outs = 0;
    for (const auto& o : plan.outer) {
        kit.ends.push_back({o.module, o.contact, o.output});
        kit.plan.ports.push_back({o.output, root_link(kit.key, o.output ? outs++ : ins++), 64});
    }
    kit.plan.state = plan.state; kit.plan.mode = plan.mode; kit.plan.clock = plan.clock; kit.plan.skip = plan.skip;
    for (size_t i = 0; !local && i < std::max(ins, outs); ++i) {
        const std::string root = root_link(kit.key, i);
        if (module_by_label(g, "link " + root + " bulk send") >= 0) continue;
        if (dial) {
            const std::string name = dial->name + "." + root;
            if (!link_name_ok(name, 60) || !nodus_headless_open_link_dial(g, root.c_str(), "udp-host", dial->host.c_str(), dial->port, name.c_str(), dial->key_file.c_str()) ||
                !nodus_headless_hub_offer(top, offer->hub.c_str(), root.c_str(), "udp", offer->host.c_str(), offer->port)) return fail("root " + root + " could not be opened");
        } else {
            const int32_t port = nodus_headless_open_link_host(g, root.c_str(), root.c_str(), 0, 0, host->key_file.c_str());
            if (port <= 0 || !nodus_headless_hub_offer(top, offer->hub.c_str(), root.c_str(), offer->transport.c_str(), offer->host.c_str(), uint16_t(port))) return fail("root " + root + " could not be opened");
        }
    }
    held_kits.kits.push_back(kit);
    if (!write_kits(top, planter, held_kits)) return fail("the planter would not take the kit");
    if (out_key) *out_key = kit.key;
    std::fprintf(stderr, "[kit] %s planted for %s: %d tables, %zu in and %zu out\n", nodus::work::kit_name(kit.key).c_str(), local ? "this instance" : link.c_str(), count, ins, outs);
    return planter;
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
bool change_hands(NodusHeadlessGraph* top, NodusHeadlessGraph* canvas, nodus::work::KitPlantSettings& s, const KitAt& at, int32_t how, std::string& why) {
    auto& k = s.kits[at.index];
    const bool hand = how == 1, lift = how == 2;
    // A kit of this instance: its table is in the group's canvas, and its ports take the cables the roots would.
    const int32_t here = k.local ? module_by_label(canvas, "kit " + nodus::work::kit_name(k.key)) : -1;
    if (k.local && here < 0) { why = "its table is not laid beside the group"; return false; }
    if (hand != k.handed) {
        if (k.local) {
            std::vector<FusePlan::Outer> ends;
            for (const auto& e : k.ends) ends.push_back({e.module, e.contact, e.output});
            if (!move_ports(canvas, ends, here, hand)) { why = "its cables could not all be moved"; return false; }
        }
        else for (size_t p = 0; p < k.ends.size(); ++p) {
            const auto& e = k.ends[p];
            // An input's cable goes to the root's sending table, an output's comes from its receiving one; contact 0 either way.
            const int32_t root = module_by_label(canvas, "link " + k.plan.ports[p].link + (e.output ? " bulk receive" : " bulk send"));
            if (root < 0) { why = "root " + k.plan.ports[p].link + " is not in the group's canvas"; return false; }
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
    if (!write_kits(top, at.table, s)) { why = "the planter would not take the change"; return false; }
    std::fprintf(stderr, "[kit] %s %s\n", nodus::work::kit_name(k.key).c_str(), hand ? "handed over: its cables are on the roots" : lift ? "taken back and lifted" : "taken back");
    return true;
}

// Each boundary while kits wait to change hands: when the cables that move are empty, the change; when the time is up, the
// refusal. Either way the supply is let through again. Asked every 4 ticks, as the replacement of rows is.
void serve_kits(NodusHeadlessGraph* top) {
    if (top->parent) return;
    std::lock_guard<std::mutex> lock(top->kit_mu);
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
        const int64_t waiting = kit_waiting(top, topology, canvas, cables.moving);
        if (waiting > 0 && top->tick_id < w.deadline) {
            w.why = "waiting: " + std::to_string(waiting) + " tensors on its cables are to be used up first; refused at tick " + std::to_string(w.deadline);
            continue;
        }
        // The supply is let through before any cable moves: a moved cable is a new one, which the pinch never reached.
        pinch_supply(top, topology, cables.fed, false);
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
    if (nodus_headless_find_place(top, k.place.c_str(), &canvas) < 0 || !canvas) return fail("the group's canvas is gone");
    const int32_t how = hand == 1 ? 1 : hand == 2 ? 2 : 0;
    const bool over = how == 1;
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
        if (same(w) && w.state == "waiting") pinch_supply(top, topology, kit_cables(canvas, k, w.hand == 1).fed, false);
    std::erase_if(top->kit_waits, same);
    if (over != k.handed) {
        if (over && !k.local) {
            if (k.stage != nodus::work::kKitLaid) return fail("its table is not laid there yet");
            for (const auto& p : k.plan.ports) if (!linked(p.link)) return fail("root " + p.link + " is not linked yet");
        }
        // A moved cable starts empty, so what waits on one would be lost: the group's own cables when it is handed over,
        // its roots' when it is taken back. They are let empty first: the supply to them is pinched, and the change is made
        // at the first boundary after they are (serve_kits), or refused after kKitWaitTicks.
        const auto cables = kit_cables(canvas, k, over);
        const int64_t waiting = kit_waiting(top, topology, canvas, cables.moving);
        if (waiting < 0) return fail("the group's canvas is not in the graph");
        if (waiting) {
            NodusHeadlessGraph::KitWait w;
            w.link = link_id; w.key = key; w.hand = how; w.begun = top->tick_id; w.deadline = top->tick_id + kKitWaitTicks;
            w.left = pinch_supply(top, topology, cables.fed, true);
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

namespace {
// Hook LayKit and LiftKit (a row worker's) and Kit (the top canvas's own): the answer's value, and what there is to say.
int32_t run_kit_request(NodusHeadlessGraph* g, const char* port, const nodus::canvas_hook::RequestHead& h, const std::string& text,
                        const uint8_t* data, std::string& said) {
    using nodus::canvas_hook::Op;
    if (static_cast<Op>(h.op) == Op::LayKit) return lay_kit(g, port, text, data, h.data_bytes, said);
    if (static_cast<Op>(h.op) == Op::LiftKit) return lift_kit(g, text);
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
    if (h.b == 0 || h.b == 1) {
        PolicySuspension held;
        const PolicyTopology tree(g, held);
        NodusHeadlessGraph* canvas = held.ok && h.a >= 0 && size_t(h.a) < tree.canvases.size() ? tree.canvases[size_t(h.a)] : nullptr;
        if (!canvas || h.data_bytes < 4 || h.data_bytes % 4 || lines.size() < (h.b ? 2u : 1u)) { said = "a canvas (its place in a TimingSnapshot, 0 the top one), its tables, and the lines of text"; return -1; }
        std::vector<int32_t> modules(h.data_bytes / 4);
        std::memcpy(modules.data(), data, h.data_bytes);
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
    if (h.b < 2 || h.b > 4 || lines.empty() || h.data_bytes != 8) { said = "a link and a kit's key"; return -1; }
    std::memcpy(&key, data, 8);
    const int32_t ok = nodus_headless_hand_kit(g, lines[0].c_str(), key, h.b == 2 ? 1 : h.b == 3 ? 0 : 2, why, sizeof(why));
    said = why;
    return ok == 2 ? 2 : ok ? 1 : -1;      // 2: it waits for its cables to empty
}
} // namespace

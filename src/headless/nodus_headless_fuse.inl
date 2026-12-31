// Several tables as one row (fused_rows.h, fuse_source.h): the plan of a group, its table laid and cabled in, and back.
// Part of nodus_headless_abi.cpp.
//
// A group is tables of one canvas, or of that canvas and the canvases its rows hold. What a table or a cable does beyond
// carrying goes into the plan and is done inside the one row as it was done outside; what cannot be is refused by name, or,
// asked to, left out: a table left out runs on as it is, and its cables to the group become ports of the one row.
static void canvases_of(NodusHeadlessGraph* g, std::vector<NodusHeadlessGraph*>& out);
static NodusHeadlessGraph* tree_top(NodusHeadlessGraph* g);
static int32_t joined_edge(const NodusHeadlessGraph::TreeWireEnds& w, bool from);
static GP_TableContext* wire_fifo(NodusHeadlessGraph* top, const NodusHeadlessGraph::TreeWireEnds& ends, int32_t* edge);
static bool wire_end_to(NodusHeadlessGraph* top, NodusHeadlessGraph* canvas, int32_t table, int32_t contact, int32_t wire, bool output, bool hand, uint32_t slots);
static void let_go(NodusHeadlessGraph* g);

namespace {
std::string label_of(NodusHeadlessGraph* g, int32_t m) {
    GP_CanvasModuleDesc d{};
    return nodus_headless_get_module_desc(g, m, &d) ? std::string(d.label, strnlen(d.label, sizeof(d.label))) : std::string();
}
constexpr int32_t kRowPorts = GP_CANVAS_ROW_PORT_CONTACT_BASE, kRowStride = GP_CANVAS_ROW_PORT_STRIDE;
constexpr int32_t kFuseForce = 1, kFuseFit = 2, kFusePastShift = 8;      // nodus_headless_fuse_group's flags
struct FusePlace { NodusHeadlessGraph* canvas; int32_t module; bool operator==(const FusePlace&) const = default; };
struct FusePlan {
    nodus::fused::Group group;
    std::vector<uint8_t> state;                                         // what the rows are set to, as FusedRow reads it
    // The cable end each port takes over. canvas null: the canvas the one table is laid in.
    struct Outer { int32_t module, contact; bool output; NodusHeadlessGraph* canvas = nullptr; int32_t place = -1, port = -1; };   // place, port: read_fused
    std::vector<Outer> outer;
    struct Inside { GP_TableContext* table; int32_t edge; uint64_t reader, writer; int32_t cable; };
    std::vector<Inside> inside;                                         // the cables that become queues, where they are now
    std::vector<FusePlace> places;                                      // the tables, in the order the plan numbers them
    std::vector<std::pair<FusePlace, std::string>> left;                // left out, and why
    int32_t mode = -1, clock = 0, skip = 0;
    std::set<std::string> libraries;                                    // the rows' present ones
    int32_t called = 0;                                                 // rows with no source here, called as built
};
// How closely a group is looked at: whether its shape allows it; or also what its rows are set to, and that their source is
// the one they were built from, which asks Git the first time and takes a while.
enum class Look { shape, whole };

// Why a row of that library cannot be inside another one, or "".
const std::string& row_cannot(const std::string& library) {
    static std::mutex mutex;
    static std::map<std::string, std::string> known;
    std::lock_guard lock(mutex);
    const auto at = known.find(library);
    if (at != known.end()) return at->second;
    std::string cannot = " cannot be loaded";
    if (void* handle = platform_library_open(library.c_str())) {
        const auto make = reinterpret_cast<ITool* (*)()>(platform_library_symbol(handle, "create_tool"));
        const auto end = reinterpret_cast<void (*)(ITool*)>(platform_library_symbol(handle, "destroy_tool"));
        cannot = " makes no row";
        if (ITool* row = make && end ? make() : nullptr) {
            // Flow rows and a Returns row are no obstacle: the fused row does for them what the scheduler does.
            cannot = row->nested_canvas() ? " holds a canvas" : "";
            end(row);
        }
        platform_library_close(handle);
    }
    return known.emplace(library, cannot).first->second;
}

// Where a row's own source is, by the checkout's name for it; "" when it has none here.
std::filesystem::path own_source(const ToolRegistry::Entry& entry, const std::filesystem::path& repo) {
    if (entry.library_path.empty() || entry.source_path.empty() || repo.empty()) return {};
    std::filesystem::path source = entry.source_path;
    if (source.is_relative()) source = repo / source;
    source = source.lexically_normal();
    std::error_code e;                                                   // the same file by another name of the checkout's folder
    if (const auto in = source.lexically_relative(repo); in.empty() || *in.begin() == "..")
        if (const auto real = std::filesystem::relative(source, repo, e); !e && !real.empty() && *real.begin() != "..") source = (repo / real).lexically_normal();
    return std::filesystem::is_regular_file(source, e) ? source : std::filesystem::path();
}

// What one table brings to a group, or why it cannot be in one. Reads the table alone, not its cables.
struct FuseTable {
    struct Row { std::string id, library; std::filesystem::path source; int32_t at = 0; std::vector<uint8_t> set; bool python = false, gpu = false; };
    struct End { int32_t contact; bool output; int32_t empty = nodus::kPortEmptyZero; };
    std::vector<Row> rows;
    struct Step { bool row; int32_t at; };                               // a row of `rows`, or an end of `ends`
    std::vector<Step> steps;
    std::vector<End> ends;
    std::vector<std::pair<int32_t, int32_t>> gates;                      // a row port's contact, wait or any
    nodus::fused::ObjectText object;
    std::vector<uint8_t> holds;                                          // its object, as it is now
    int32_t mode = 0, clock = 0, skip = 0, keeps = 0;
};
// What a table ran by where it was: its own settings, or, when it has none, those of the nearest table that holds its canvas
// and has some, below the canvas the one row goes into. A canvas held by a Free table runs at that table's pace, several
// times a tick; one row that ran once a tick instead would answer a player a tick later (timed: 30 ms, 48, and 32 when Free).
void pace_of(const FusePlace& p, const NodusHeadlessGraph* home, FuseTable& t) {
    for (auto* c = p.canvas; t.mode < 0 && t.skip == 0 && c && c != home && c->parent; c = c->parent) {
        nodus_headless_get_module_exec_mode(c->parent, c->parent_module, &t.mode);
        nodus_headless_get_module_free_clock(c->parent, c->parent_module, &t.clock);
        nodus_headless_get_module_exec_skip_count(c->parent, c->parent_module, &t.skip);
    }
}
std::string read_fuse_table(const FusePlace& p, const std::filesystem::path& repo, Look look, bool force, const std::set<std::string>& as_built, std::map<std::string, std::string>& checked, FuseTable& t) {
    auto* g = p.canvas;
    const int32_t m = p.module;
    int32_t paused = 0, addressed = 0, contract = 1, guard = 0, needed = 0;
    nodus_headless_get_module_exec_mode(g, m, &t.mode); nodus_headless_get_module_free_clock(g, m, &t.clock); nodus_headless_get_module_exec_skip_count(g, m, &t.skip);
    nodus_headless_get_module_paused(g, m, &paused); nodus_headless_get_module_stack_loopback(g, m, &t.keeps);
    nodus_headless_get_module_stack_addressed(g, m, &addressed); nodus_headless_get_module_stack_contract(g, m, &contract);
    if (paused) return " is paused";
    if (addressed) return " sends its stack to rows by address";
    if (gp_canvas_get_module_guard(g->ctx, m, &guard, nullptr) && guard && !force) return " has guarded rows";
    if (t.keeps) {
        NodusHeadlessLoopbackPolicy policy{};
        nodus_headless_get_module_loopback_policy(g, m, &policy);
        if (!force && (policy.order || policy.wait || policy.expire_ticks || policy.expire_seconds > 0)) return " keeps its stack by rules of its own";
        int held = 0;
        gp_canvas_get_module_stack_tail(g->ctx, m, nullptr, 0, &held);
        if (look != Look::shape && held > 0) return " still holds something on its stack";
    }
    // A table's object goes with it: the same class laid out the same way inside the one row, holding what it holds now.
    nodus_headless_get_module_class(g, m, nullptr, 0, &needed);          // refuses, having said how large it is
    if (needed > 1) {
        std::string text(size_t(needed), '\0'), said;
        nodus::TableClass cls;
        if (!nodus_headless_get_module_class(g, m, text.data(), needed, &needed) || !nodus::parse_table_class(text.c_str(), &cls, &said)) return ": its class cannot be read" + (said.empty() ? "" : " (" + said + ")");
        t.object.identity = cls.identity; t.object.bytes = cls.bytes;
        t.holds.assign(size_t(cls.bytes), 0);
        for (const auto& f : cls.fields) {
            t.object.fields.push_back({f.name, f.storage, f.count, f.itemsize, f.offset});
            unsigned long long count = 0;
            const char* storage = nullptr;
            const void* at = gp_canvas_module_object_field(g->ctx, m, f.name.c_str(), &count, &storage);
            if (!at || count != f.count || f.offset + f.count * f.itemsize > cls.bytes) return ": field " + f.name + " of its object cannot be read";
            if (look != Look::shape) std::memcpy(t.holds.data() + f.offset, at, size_t(f.count * f.itemsize));
        }
    }
    const int32_t n = nodus_headless_get_module_row_count(g, m);
    if (n <= 0) return " has no rows";
    int32_t waits = 0;
    nodus_headless_get_module_empty_input(g, m, &waits);
    for (int32_t r = 0; r < n; ++r) {
        GP_CanvasModuleRowInfo info{};
        char id[512] = {};
        if (gp_canvas_get_declared_module_row(g->ctx, m, r, &info, id, sizeof(id)) < 0) return ": row " + std::to_string(r) + " cannot be read";
        if (info.kind == 0 || info.kind == 2) {
            if (contract == 0) return " works on plain numbers, not tensors";
            for (int32_t k = 0; k < std::max(1, info.attachment_count); ++k) {
                FuseTable::End end{info.contact_idx + k, info.kind == 2};
                int32_t own = nodus::kPortEmptyTable;
                if (!end.output) nodus_headless_get_port_empty(g, m, end.contact, &own, nullptr);
                end.empty = own != nodus::kPortEmptyTable ? own : waits == 1 ? nodus::kPortEmptyWait : nodus::kPortEmptyZero;
                t.steps.push_back({false, int32_t(t.ends.size())});
                t.ends.push_back(end);
            }
            continue;
        }
        if (info.kind != 1 || !id[0]) return " has a row that is no plugin";
        if (row_base(id) == nodus::canvas_row::kCanvasRowToolId) return " holds a canvas: the tables in it can be in the group, the row that holds it cannot";
        if (nodus::instance_policy::CapsulePolicy p; gp_canvas_get_module_capsule(g->ctx, m, &p)) return " is encapsidated";
        if (gp_canvas_module_row_apart(g->ctx, m, r)) return ": " + std::string(id) + " runs in a process of its own";
        const auto* entry = tool_registry_global().find(tool_registry_global().resolve(id));
        if (!entry) return ": " + std::string(id) + " is not registered here";
        if (!gp_canvas_module_row_tool(g->ctx, m, r)) return ": " + std::string(id) + " was not here when the table was laid, so the table does nothing";
        const auto* live = static_cast<const ITool*>(gp_canvas_module_row_tool(g->ctx, m, r));
        const ToolCaps caps = entry->caps | live->caps();
        const bool uses_python = entry->interprets_python() || (caps & ToolCaps::PythonInterpreter) != ToolCaps::None ||
                                 (caps & ToolCaps::PythonCallout) != ToolCaps::None;
        FuseTable::Row row{id, entry->library_path, {}, r, {}, uses_python, (caps & ToolCaps::GpuWork) != ToolCaps::None};
        if (!entry->library_path.empty())
            if (const auto& cannot = row_cannot(entry->library_path); !cannot.empty()) return ": " + std::string(id) + cannot;
        // Its source, if it is here and is what the running row was built from. Else the row is called as built.
        const auto source = own_source(*entry, repo);
        const bool cpp = source.extension() == ".cpp" || source.extension() == ".cc" || source.extension() == ".cxx";   // a Python row's source is no C++
        if (cpp && !as_built.count(source.lexically_relative(repo).generic_string())) row.source = source;
        if (!row.source.empty() && look != Look::shape) {
            auto known = checked.find(entry->library_path);
            if (known == checked.end()) known = checked.emplace(entry->library_path, nodus::fused::source_differs(repo, entry->library_path, source)).first;
            // A row that has moved on is refused: the source here is another row's. One whose source was never recorded is not.
            if (known->second.rfind("it runs an older", 0) == 0 && !force) return ": " + std::string(id) + ": " + known->second;
            if (!known->second.empty()) row.source.clear();
        }
        if (look != Look::shape) {
            size_t bytes = 0;
            nodus_headless_get_row_state(g, m, r, nullptr, 0, &bytes);
            row.set.resize(bytes);
            if (bytes && !nodus_headless_get_row_state(g, m, r, row.set.data(), bytes, &bytes)) return ": " + std::string(id) + " does not give its settings";
        }
        t.steps.push_back({true, int32_t(t.rows.size())});
        t.rows.push_back(std::move(row));
    }
    // A table whose flow rows do not pair does nothing (thread_manager.cpp), and one row with it in would do nothing either.
    TableFlow flow;
    std::vector<ToolFlow> roles;
    std::vector<double> cases;
    std::vector<ToolFlowLoop> loops;
    for (const auto& row : t.rows) {
        const auto* live = static_cast<const ITool*>(gp_canvas_module_row_tool(g->ctx, m, row.at));
        roles.push_back(live->flow_role()); cases.push_back(live->flow_case()); loops.push_back(live->flow_loop());
    }
    if (std::string unpaired; !flow.pair(std::move(roles), std::move(cases), std::move(loops), &unpaired)) return ": its flow rows do not pair (" + unpaired + ")";
    const int count = gp_canvas_list_module_port_empty(g->ctx, m, nullptr, nullptr, 0);
    if (count > 0) {
        std::vector<int> contacts(static_cast<size_t>(count)), settings(static_cast<size_t>(count));
        gp_canvas_list_module_port_empty(g->ctx, m, contacts.data(), settings.data(), count);
        for (int k = 0; k < count; ++k)
            if (contacts[size_t(k)] >= kRowPorts && (settings[size_t(k)] == nodus::kPortEmptyWait || settings[size_t(k)] == nodus::kPortEmptyAny)) t.gates.push_back({contacts[size_t(k)], settings[size_t(k)]});
        std::sort(t.gates.begin(), t.gates.end());
    }
    return {};
}

// The wire that reaches a table's contact straight from another canvas (into it, or `output`: out of it), from the `from`th
// on, or -1.
int32_t wire_at(NodusHeadlessGraph* g, int32_t module, int32_t contact, bool output, int32_t from = 0) {
    NodusHeadlessGraph* top = g;
    while (top->parent) top = top->parent;
    for (size_t i = size_t(from); i < top->tree_wire_ends.size(); ++i) {
        const auto& w = top->tree_wire_ends[i];
        if (!w.from || !w.plugged) continue;
        if (output ? w.from == g && w.from_module == module && w.from_contact == contact : w.to == g && w.to_module == module && w.to_contact == contact) return int32_t(i);
    }
    return -1;
}

// Whether that contact of a canvas is a port rows ask it things through.
bool asks_canvas(NodusHeadlessGraph* c, int32_t contact) {
    for (int32_t i = 0, n = gp_canvas_port_count(c->ctx); i < n; ++i) {
        char name[128] = {};
        int direction = 0, at = 0, up = 0;
        if (gp_canvas_port_at(c->ctx, i, name, sizeof(name), &direction, &at, &up) && direction == GP_CANVAS_PORT_HOOK && at == contact) return true;
    }
    return false;
}

// The group's tables, in order, and what they bring. `fit`: those that cannot be in it are left out, with why.
bool plan_fuse(NodusHeadlessGraph* home, const std::vector<FusePlace>& asked, const std::filesystem::path& repo, Look look, int32_t flags, FusePlan& plan, std::string& why) {
    namespace fused = nodus::fused;
    const auto no = [&](const std::string& w) { why = w; return false; };
    const bool force = (flags & kFuseForce) != 0, fit = (flags & kFuseFit) != 0;
    if (!home || !home->ctx || asked.empty() || asked.size() > 4096) return no("one to 4096 tables");
    // Canvases by their place below `home`, not by where they lie in memory: the same group gives the same plan.
    std::vector<NodusHeadlessGraph*> canvases;
    canvases_of(home, canvases);
    std::map<NodusHeadlessGraph*, int32_t> number;
    for (size_t i = 0; i < canvases.size(); ++i) number.emplace(canvases[i], int32_t(i));
    std::vector<FusePlace> places = asked;
    for (const auto& p : places) if (!number.count(p.canvas) || p.module < 0 || p.module >= nodus_headless_get_module_count(p.canvas)) return no("no such table");
    std::sort(places.begin(), places.end(), [&](const auto& a, const auto& b) { return std::pair(number[a.canvas], a.module) < std::pair(number[b.canvas], b.module); });
    if (std::adjacent_find(places.begin(), places.end()) != places.end()) return no("a table is named twice");
    const auto name_of = [&](const FusePlace& p) { const auto l = label_of(p.canvas, p.module); return l.empty() ? "table " + std::to_string(p.module) : l; };

    const auto as_built = repo.empty() ? std::set<std::string>() : nodus::fused::kept_as_built(repo);
    std::vector<FuseTable> tables;
    std::map<std::string, std::string> checked;                          // libraries whose source was compared
    {
        std::vector<FusePlace> in;
        for (const auto& p : places) {
            FuseTable t;
            const std::string cannot = read_fuse_table(p, repo, look, force, as_built, checked, t);
            if (cannot.empty()) { pace_of(p, home, t); in.push_back(p); tables.push_back(std::move(t)); }
            else if (fit) plan.left.push_back({p, name_of(p) + cannot});
            else return no(name_of(p) + cannot);
        }
        // One row runs by one setting: the one most of its tables have.
        std::map<std::tuple<int32_t, int32_t, int32_t>, int32_t> votes;
        for (const auto& t : tables) ++votes[{t.mode, t.clock, t.skip}];
        if (votes.empty()) return no(fit ? "no more groups" : "none of the tables can be in one row");
        // `flags` may ask for the next setting after it, and so on: a graph that gained nothing from its largest group has others.
        const int32_t past = (flags >> kFusePastShift) & 0xff;
        if (past >= int32_t(votes.size())) return no("no more groups");
        std::vector<std::pair<std::tuple<int32_t, int32_t, int32_t>, int32_t>> ranked(votes.begin(), votes.end());
        std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        const auto most = ranked[size_t(past)].first;
        std::tie(plan.mode, plan.clock, plan.skip) = most;
        places.clear();
        std::vector<FuseTable> kept;
        for (size_t i = 0; i < in.size(); ++i) {
            if (!force && std::tuple(tables[i].mode, tables[i].clock, tables[i].skip) != most) {
                if (!fit) return no(name_of(in[i]) + " runs by other settings than the rest");
                plan.left.push_back({in[i], name_of(in[i]) + " runs by other settings than the rest"});
                continue;
            }
            places.push_back(in[i]); kept.push_back(std::move(tables[i]));
        }
        tables = std::move(kept);
    }
    // A cable that cannot be inside, or an end the one row has no words for: the table there is left out, if that was asked,
    // and the rest is planned again without it. `cannot` false: the plan ends here, with why.
    std::map<int32_t, std::string> out;                                  // a place, and why it cannot be in after all
    const auto cannot = [&](int32_t place, const std::string& w) {
        if (!fit) { why = w; return false; }
        out.emplace(place, w);
        return true;
    };
    const auto leave = [&] {
        std::vector<FusePlace> in;
        std::vector<FuseTable> kept;
        for (size_t i = 0; i < places.size(); ++i)
            if (const auto at = out.find(int32_t(i)); at != out.end()) plan.left.push_back({places[i], at->second});
            else { in.push_back(places[i]); kept.push_back(std::move(tables[i])); }
        places = std::move(in); tables = std::move(kept);
        out.clear();
        plan.group = {}; plan.outer.clear(); plan.inside.clear();
    };
    for (;;) {
    if (places.empty()) return no(fit ? "no more groups" : "none of the tables can be in one row");
    plan.places = places;
    std::map<std::pair<NodusHeadlessGraph*, int32_t>, int32_t> of;       // a table -> its place in the group
    for (size_t i = 0; i < places.size(); ++i) of.emplace(std::pair(places[i].canvas, places[i].module), int32_t(i));

    // The cables. An end is a table's contact: an Input or Output by its own number, a row port by its row's.
    using End = std::pair<int32_t, int32_t>;                             // (place, contact)
    const int32_t tensor = nodus_headless_abstract_tensor_type_id(), pointer = ValueTypeRegistry::global().builtin(VT_VOID_PTR);
    std::map<End, std::vector<int32_t>> in_at;                           // every cable an input reads, in order
    std::map<End, int32_t> out_at;                                       // the one an output sends down: its first
    std::map<std::pair<End, bool>, int32_t> port_at;                     // an outside end -> its cable
    std::set<End> sends;                                                 // outputs whose first cable has been seen
    std::vector<std::vector<int32_t>> after(places.size());
    NodusHeadlessGraph* top = home;
    while (top->parent) top = top->parent;
    struct Cable { NodusHeadlessGraph *from, *to; int32_t from_module, from_contact, to_module, to_contact, edge, wire; };
    std::vector<Cable> cables;
    std::set<NodusHeadlessGraph*> used;
    for (const auto& p : places) used.insert(p.canvas);
    for (auto* c : canvases) if (used.count(c))
        for (int32_t e = 0, n = nodus_headless_get_edge_count(c); e < n; ++e) {
            GP_CanvasEdgeDesc d{};
            int32_t type = 0;
            if (nodus_headless_get_edge(c, e, &d, &type)) cables.push_back({c, c, d.a_module, d.a_contact_idx, d.b_module, d.b_contact_idx, e, -1});
        }
    for (size_t i = 0; i < top->tree_wire_ends.size(); ++i)
        if (const auto& w = top->tree_wire_ends[i]; w.from && w.plugged) cables.push_back({w.from, w.to, w.from_module, w.from_contact, w.to_module, w.to_contact, -1, int32_t(i)});
    int32_t ports = 0;
    for (int pass = 0; pass < 3; ++pass)                                 // inside, then in, then out: ports in a steady order
        for (const auto& x : cables) {
            const auto from = of.find({x.from, x.from_module}), to = of.find({x.to, x.to_module});
            const bool leaves = from != of.end(), arrives = to != of.end(), inside = leaves && arrives;
            const End a{leaves ? from->second : -1, x.from_contact}, b{arrives ? to->second : -1, x.to_contact};
            if (!pass && leaves && !inside) sends.insert(a);             // in a cable's own order, whichever pass takes it
            if (pass != (inside ? 0 : arrives ? 1 : leaves ? 2 : -1)) continue;
            NodusCableContract c{};
            if (!(x.wire < 0 ? nodus_headless_get_edge_contract(x.from, x.edge, &c) : nodus_headless_get_wire_contract(top, x.wire, &c))) return no("a cable's contract cannot be read");
            const int32_t carries = c.fifo.type_id == tensor ? 1 : c.fifo.type_id == pointer ? 2 : 0;
            if (c.fifo.token_bytes <= 0 || c.fifo.slots <= 0) return no("a cable has no size");
            const int32_t cable = int32_t(plan.group.cables.size());
            // What a row asks of its canvas is about its own table (canvas_hook.h), which inside would be the whole group.
            if (leaves && !arrives && x.to_module == nodus_headless_canvas_root_module(x.to) && asks_canvas(x.to, x.to_contact)) {
                if (!cannot(a.first, name_of(places[size_t(a.first)]) + " asks its canvas about itself")) return false;
                continue;
            }
            if (inside) {
                if (!force && (c.sparse || c.medium[0] || c.order || (c.on_change && carries))) {
                    if (!cannot(b.first, name_of(places[size_t(b.first)]) + " is fed by " + name_of(places[size_t(a.first)]) + " over a cable that thins out what it carries")) return false;
                    continue;
                }
                fused::Cable q{-1, uint32_t(c.fifo.token_bytes), uint32_t(c.fifo.slots), carries};
                q.keep = uint32_t(std::max(0, c.fifo.top_k));
                q.does = (c.on_change && !carries ? fused::kChanged : 0) | (c.plugged ? 0 : fused::kUnplugged);
                plan.group.cables.push_back(q);
                in_at[b].push_back(cable);
                if (sends.insert(a).second) out_at.emplace(a, cable);    // a further cable on one output is never sent down
                int32_t slot = -1;
                GP_TableContext* table = x.from->table;
                if (x.wire < 0) slot = x.edge < int32_t(x.from->edges.size()) ? x.from->edges[size_t(x.edge)].table_edge_idx : -1;
                else {
                    const auto& w = top->tree_wire_ends[size_t(x.wire)];
                    if (w.joined) { table = w.to->table; slot = joined_edge(w, false); } else table = wire_fifo(top, w, &slot);
                }
                plan.inside.push_back({table, slot, scalar_reader_key(x.to_module, x.to_contact), scalar_reader_key(x.from_module, x.from_contact), cable});
                // A delayed cable is no precedence: its reader takes what was written a run ago.
                if (a.first != b.first && !c.delay) after[size_t(a.first)].push_back(b.first);
                continue;
            }
            const End end = leaves ? a : b;
            const auto made = port_at.emplace(std::pair(end, leaves), cable);
            if (!made.second) {                                          // several cables on one contact: one port has them all
                if (plan.group.cables[size_t(made.first->second)].bytes != uint32_t(c.fifo.token_bytes)) { if (!cannot(end.first, name_of(places[size_t(end.first)]) + " has cables of different sizes on one contact")) return false; }
                continue;
            }
            plan.group.cables.push_back({ports, uint32_t(c.fifo.token_bytes), uint32_t(c.fifo.slots), carries});
            if (leaves) out_at.emplace(a, cable); else in_at[b].push_back(cable);
            const FusePlace& p = places[size_t(end.first)];
            plan.outer.push_back({p.module, end.second, leaves, p.canvas == home ? nullptr : p.canvas});
            plan.group.ports.push_back({leaves, std::to_string(end.first) + ":" + std::to_string(end.second) + " " + name_of(p), uint32_t(c.fifo.token_bytes)});
            ++ports;
        }

    // What an Input or Output is cabled to: a tensor cable, or nothing at all.
    const auto cable_of = [&](int32_t place, const FuseTable::End& end) {
        const End key{place, end.contact};
        if (end.output) { const auto at = out_at.find(key); return at == out_at.end() ? -1 : at->second; }
        const auto at = in_at.find(key);
        return at == in_at.end() ? -1 : at->second.front();              // as an Input row: its first
    };
    for (size_t p = 0; p < places.size(); ++p)
        for (const auto& end : tables[p].ends) {
            const int32_t cable = cable_of(int32_t(p), end);
            int32_t own = -1;
            std::string w;
            if (cable >= 0) { if (plan.group.cables[size_t(cable)].carries != 1) w = " has an Input or Output that is no tensor"; }
            else if (gp_table_edge_index_for_key(places[p].canvas->table, resolve_row_key(places[p].canvas, places[p].module, end.contact), &own) && own >= 0)
                w = end.output ? " has an Output the program itself reads" : " has an Input the program itself writes";
            if (!w.empty() && !cannot(int32_t(p), name_of(places[p]) + w)) return false;
        }
    if (!out.empty()) { leave(); continue; }

    // The rows, what each table does with them, and the ports each row has.
    std::map<std::string, int32_t> source_index;
    std::vector<std::vector<fused::Step>> steps(places.size());
    std::vector<std::vector<uint8_t>> states, objects;                   // what each row, and each table's object, holds
    for (size_t p = 0; p < places.size(); ++p) {
        auto& t = tables[p];
        std::map<int32_t, int32_t> row_at;                               // a table's row -> its number in the group
        const auto self = [&](int32_t cable) {                           // a cable from the table to itself holds nothing back
            for (const auto& [end, c] : out_at) if (c == cable) return end.first == int32_t(p);
            return false;
        };
        for (const auto& s : t.steps) {
            if (s.row) {
                auto& r = t.rows[size_t(s.at)];
                const int32_t which = int32_t(plan.group.rows.size());
                row_at[r.at] = which;
                steps[p].push_back({int32_t(p), fused::Do::Run, which});
                if (!r.library.empty()) plan.libraries.insert(r.library);
                if (r.source.empty()) { plan.group.rows.push_back(-1); plan.group.built.push_back(row_base(r.id)); ++plan.called; }
                else {
                    const auto found = source_index.emplace(r.source.generic_string(), int32_t(plan.group.sources.size()));
                    if (found.second) plan.group.sources.push_back(r.source);
                    plan.group.rows.push_back(found.first->second); plan.group.built.push_back({});
                }
                plan.group.python_callout |= r.python;
                plan.group.gpu_work |= r.gpu;
                states.push_back(std::move(r.set));
                continue;
            }
            const auto& end = t.ends[size_t(s.at)];
            const int32_t cable = cable_of(int32_t(p), end);
            int32_t empty = end.empty;
            if (!end.output && cable >= 0 && self(cable)) empty = nodus::kPortEmptySkip;
            steps[p].push_back({int32_t(p), end.output ? fused::Do::Out : fused::Do::In, cable, empty});
        }
        const int32_t rows_here = nodus_headless_get_module_row_count(places[p].canvas, places[p].module);
        const auto split = [&](int32_t contact) { int r = -1, port = -1; gp_canvas_row_port_of(contact, rows_here, &r, &port); return std::pair(r, port); };
        const auto place_row = [&](int32_t contact) { const auto r = row_at.find(split(contact).first); return r == row_at.end() ? -1 : r->second; };
        for (auto at = in_at.lower_bound({int32_t(p), kRowPorts}); at != in_at.end() && at->first.first == int32_t(p); ++at)
            if (const int32_t r = place_row(at->first.second); r >= 0) for (const int32_t c : at->second) plan.group.pins.push_back({r, split(at->first.second).second, c, false});
        for (auto at = out_at.lower_bound({int32_t(p), kRowPorts}); at != out_at.end() && at->first.first == int32_t(p); ++at)
            if (const int32_t r = place_row(at->first.second); r >= 0) plan.group.pins.push_back({r, split(at->first.second).second, at->second, true});
        for (const auto& [contact, setting] : t.gates) {
            const auto at = in_at.find({int32_t(p), contact});
            const int32_t r = place_row(contact);
            if (at == in_at.end() || r < 0 || std::any_of(at->second.begin(), at->second.end(), self)) continue;
            plan.group.gates.push_back({int32_t(p), r, split(contact).second, setting});
        }
        plan.group.objects.push_back(std::move(t.object));
        plan.group.keeps.push_back(t.keeps != 0);
        objects.push_back(std::move(t.holds));
    }
    // The order data flows in; a ring is entered where the table list begins.
    std::vector<int> waits(places.size(), 0);
    for (const auto& a : after) for (const int32_t b : a) ++waits[size_t(b)];
    std::vector<bool> done(places.size(), false);
    for (size_t n = 0; n < places.size(); ++n) {
        size_t next = places.size();
        for (size_t i = 0; i < places.size(); ++i) if (!done[i] && (next == places.size() || (waits[i] <= 0 && waits[next] > 0))) next = i;
        done[next] = true;
        for (const int32_t b : after[next]) --waits[size_t(b)];
        plan.group.steps.insert(plan.group.steps.end(), steps[next].begin(), steps[next].end());
    }
    plan.group.tables = int32_t(places.size());
    for (size_t i = 0; i < places.size() && plan.group.label.size() < 90; ++i) plan.group.label += (i ? " + " : "") + name_of(places[i]);
    // The steps name tables by their place in the sorted list, and so do the objects.
    MemoryOutputArchive state;
    if (!nodus::fused::write_states(states, objects, state)) return no("the settings could not be written");
    plan.state = std::move(state.bytes);
    return true;
    }
}
// The rows below `top` whose source has not been compared with the library they run yet: (library, source), each once.
std::vector<std::pair<std::string, std::string>> unchecked_sources(NodusHeadlessGraph* top, const std::filesystem::path& repo) {
    std::vector<NodusHeadlessGraph*> all;
    canvases_of(top, all);
    std::set<std::string> ids, seen;
    for (auto* c : all) for (int32_t m = 0, n = nodus_headless_get_module_count(c); m < n; ++m)
        for (int32_t r = 0, rows = nodus_headless_get_module_row_count(c, m); r < rows; ++r) {
            GP_CanvasModuleRowInfo info{};
            char id[512] = {};
            if (gp_canvas_get_declared_module_row(c->ctx, m, r, &info, id, sizeof(id)) >= 0 && info.kind == 1 && id[0]) ids.insert(id);
        }
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& id : ids) {
        const auto* entry = tool_registry_global().find(tool_registry_global().resolve(id));
        const auto source = entry ? own_source(*entry, repo) : std::filesystem::path();
        if (!source.empty() && seen.insert(entry->library_path).second && !nodus::fused::source_checked(entry->library_path, source)) out.emplace_back(entry->library_path, source.string());
    }
    return out;
}
std::string fuse_text(NodusHeadlessGraph* g, const std::vector<FusePlace>& places, const char* repo, Look look, int32_t flags, FusePlan& plan, std::string& id, std::string& why) {
    if (places.empty() || !repo || !*repo) { why = "which tables, and which checkout"; return {}; }
    const auto root = std::filesystem::absolute(repo).lexically_normal();
    return plan_fuse(g, places, root, look, flags, plan, why) ? nodus::fused::source_of(plan.group, root, id, why) : std::string();
}
std::string fuse_text(NodusHeadlessGraph* g, const int32_t* modules, int32_t count, const char* repo, Look look, FusePlan& plan, std::string& id, std::string& why) {
    std::vector<FusePlace> places;
    for (int32_t i = 0; modules && i < count; ++i) places.push_back({g, modules[i]});
    return fuse_text(g, places, repo, look, 0, plan, id, why);
}
// The memory a table's object is in, and how much; null: it has none.
void* object_memory(NodusHeadlessGraph* c, int32_t m, uint64_t& bytes) {
    int32_t needed = 0;
    bytes = 0;
    nodus_headless_get_module_class(c, m, nullptr, 0, &needed);
    if (needed <= 1) return nullptr;
    std::string text(size_t(needed), '\0');
    nodus::TableClass cls;
    if (!nodus_headless_get_module_class(c, m, text.data(), needed, &needed) || !nodus::parse_table_class(text.c_str(), &cls, nullptr) || cls.fields.empty()) return nullptr;
    auto* first = static_cast<uint8_t*>(gp_canvas_module_object_field(c->ctx, m, cls.fields.front().name.c_str(), nullptr, nullptr));
    bytes = cls.bytes;
    return first ? first - cls.fields.front().offset : nullptr;
}
// The rows of `places`, in the order the one row has them, go into the row of `table` (`in`), or back; and the memory of
// their tables' objects is lent to it, or no longer. Nothing is made again, so nothing a row holds or has open is lost.
bool change_hands(NodusHeadlessGraph* g, int32_t table, const std::string& id, const std::vector<FusePlace>& places, bool in,
                  int32_t& moved, std::string* why = nullptr) {
    const auto* entry = tool_registry_global().find(tool_registry_global().resolve(id));
    void* library = entry ? platform_library_open(entry->library_path.c_str()) : nullptr;
    auto* one = static_cast<ITool*>(gp_canvas_module_row_tool(g->ctx, table, 0));
    const auto exchange = library ? reinterpret_cast<void (*)(ITool*, int32_t, void*)>(platform_library_symbol(library, "nodus_fused_exchange")) : nullptr;
    const auto lend = library ? reinterpret_cast<void (*)(ITool*, int32_t, void*)>(platform_library_symbol(library, "nodus_fused_lend_object")) : nullptr;
    bool good = one && exchange && lend;
    int32_t row = 0;
    for (size_t p = 0; p < places.size() && good && (in || row < moved); ++p) {
        auto* c = places[p].canvas;
        const int32_t m = places[p].module;
        for (int32_t r = 0, n = nodus_headless_get_module_row_count(c, m); r < n && (in || row < moved); ++r) {
            GP_CanvasModuleRowInfo each{};
            char name[512] = {};
            if (gp_canvas_get_declared_module_row(c->ctx, m, r, &each, name, sizeof(name)) < 0 || each.kind != 1) continue;
            std::unique_ptr<ITool, std::function<void(ITool*)>> live;
            if (in && !gp_canvas_take_module_row(c->ctx, m, r, &live)) {
                if (why) *why = std::string("the row ") + name + " of " + label_of(c, m) + " could not go over";
                good = false;
                break;
            }
            exchange(one, row++, &live);
            if (!in && live) good = gp_canvas_give_module_row(c->ctx, m, r, &live) != 0 && good;
        }
        uint64_t bytes = 0;
        if (good) lend(one, int32_t(p), in ? object_memory(c, m, bytes) : nullptr);
    }
    if (in) moved = row;
    if (library) platform_library_close(library);
    return good;
}
// A table of the group's one row (`id`, built and registered), laid in `g` beside the group: set as the plan says, run as the
// group's tables ran. The group's own cables stay where they are; move_ports moves them. The table, or -1 with why. The
// table of a group that was taken apart again is still there, stopped, and is used again. `live`: the group's rows themselves
// go into it, and its objects stay in the tables' own memory; else it makes rows of its own, set as the plan says.
int32_t lay_group_table(NodusHeadlessGraph* g, const FusePlan& plan, const std::string& id, const std::string& label, bool live, std::string& why) {
    const std::string laid = tool_registry_global().resolve(id);
    int32_t table = module_by_label(g, label);
    if (table >= 0) {
        GP_CanvasModuleRowInfo info{};
        char was[512] = {};
        int32_t paused = 0;
        nodus_headless_get_module_paused(g, table, &paused);
        if (!paused || gp_canvas_get_declared_module_row(g->ctx, table, 0, &info, was, sizeof(was)) < 0 || row_base(was) != id) { why = "another table is called " + label; return -1; }
        nodus_headless_set_module_paused(g, table, 0);
    } else {
        GP_CanvasModuleDesc d{};
        d.x = 40; d.y = 220 + 180 * (nodus_headless_get_module_count(g) / 6); d.w = 260; d.h = 60 + 20 * float(std::min<size_t>(plan.outer.size(), 40));
        std::snprintf(d.label, sizeof(d.label), "%s", label.c_str());
        table = nodus_headless_add_module(g, &d);
        const GP_CanvasModuleRowDesc row{1, 0, 0, 1, laid.c_str()};
        if (table < 0 || !nodus_headless_set_module_rows(g, table, &row, 1)) { why = "the new table could not be laid"; return -1; }
    }
    int32_t moved = 0;
    if (live && !change_hands(g, table, id, plan.places, true, moved, &why)) {
        change_hands(g, table, id, plan.places, false, moved);
        nodus_headless_set_module_paused(g, table, 1);
        if (why.empty()) why = "the rows could not all go over";
        return -1;
    }
    if (!nodus_headless_set_row_state(g, table, 0, plan.state.data(), plan.state.size())) {
        if (live) change_hands(g, table, id, plan.places, false, moved);
        nodus_headless_set_module_paused(g, table, 1);
        why = "the new table did not take its settings"; return -1;
    }
    // Its inside decides what an empty port means; the row itself always runs.
    for (size_t p = 0; p < plan.outer.size(); ++p)
        if (!plan.outer[p].output) nodus_headless_set_port_empty(g, table, kRowPorts + int32_t(p), nodus::kPortEmptySkip);
    nodus_headless_set_module_exec_mode(g, table, plan.mode); nodus_headless_set_module_free_clock(g, table, plan.clock); nodus_headless_set_module_exec_skip_count(g, table, plan.skip);
    return table;
}
// The group's outside cables, one for each port of its table: plugged into the table's ports (onto), or back on the ends the
// ports stand for. An end that is a wire is not a cable of this canvas: move_wires. Nor is an end in a canvas below: hold_ends.
bool move_ports(NodusHeadlessGraph* g, const std::vector<FusePlan::Outer>& ends, int32_t table, bool onto) {
    bool good = true;
    const auto connected = [&](int32_t module, int32_t contact, bool output) {
        return std::any_of(g->edges.begin(), g->edges.end(), [&](const auto& e) {
            return output ? e.desc.a_module == module && e.desc.a_contact_idx == contact
                          : e.desc.b_module == module && e.desc.b_contact_idx == contact;
        });
    };
    for (size_t p = 0; p < ends.size(); ++p) {
        const auto& end = ends[p];
        if (end.canvas) continue;
        const int32_t port = kRowPorts + (end.port < 0 ? int32_t(p) : end.port);
        if (!connected(onto ? end.module : table, onto ? end.contact : port, end.output) &&
            (connected(onto ? table : end.module, onto ? port : end.contact, end.output) ||
             wire_at(g, end.module, end.contact, end.output) >= 0)) continue;
        good = (onto ? move_cables(g, end.module, end.contact, table, port, end.output)
                     : move_cables(g, table, port, end.module, end.contact, end.output, true)) && good;
    }
    return good;
}
// A fused group's wires: each one's end at a table of the group goes to the port of the one table that stands for it, or back.
bool move_wires(NodusHeadlessGraph* g, const std::vector<FusePlan::Outer>& ends, int32_t table, bool onto) {
    NodusHeadlessGraph* top = tree_top(g);
    bool good = true;
    for (size_t p = 0; p < ends.size(); ++p) {
        NodusHeadlessGraph* at = ends[p].canvas ? ends[p].canvas : g;
        const int32_t port = kRowPorts + (ends[p].port < 0 ? int32_t(p) : ends[p].port);
        for (int32_t wire = -1; (wire = wire_at(at, ends[p].module, ends[p].contact, ends[p].output, wire + 1)) >= 0;)
            if (onto || gp_canvas_tree_wire_at(g->ctx, table, port, ends[p].output, 0, nullptr, nullptr))
                good = wire_end_to(top, g, table, port, wire, ends[p].output, onto, 0) && good;
    }
    return good;
}
// The cables of the group's tables in canvases below: they stay in their canvas, and the one table holds their queues'
// ends by the tree's wire table, whose places never move. Its reader goes on where the table's own reader was.
bool hold_ends(NodusHeadlessGraph* g, const std::vector<FusePlan::Outer>& ends, int32_t table, bool onto) {
    NodusHeadlessGraph* top = tree_top(g);
    bool good = true;
    if (!onto) {
        for (size_t i = top->held_ends.size(); i-- > 0;) {
            const auto h = top->held_ends[i];
            if (h.home != g || h.table != table) continue;
            int32_t own = -1;
            const uint64_t taker = scalar_reader_key(table, h.contact);
            for (const auto& e : h.canvas->edges) if (e.desc.a_module == h.desc.a_module && e.desc.a_contact_idx == h.desc.a_contact_idx && e.desc.b_module == h.desc.b_module && e.desc.b_contact_idx == h.desc.b_contact_idx) own = e.table_edge_idx;
            if (own < 0) good = false;
            else if (h.output) gp_table_edge_release_writer(h.canvas->table, own);
            else good = (gp_table_edge_pass_reader(top->tree_wires, h.slot, taker, h.canvas->table, own, scalar_reader_key(h.desc.b_module, h.desc.b_contact_idx)) != 0) && good;
            gp_canvas_remove_tree_wire_end(g->ctx, table, h.contact, h.output ? 1 : 0, top->tree_wires, h.slot);
            return_spare_slot(top, h.slot);
            top->held_ends.erase(top->held_ends.begin() + std::ptrdiff_t(i));
        }
        return good;
    }
    for (size_t p = 0; p < ends.size(); ++p) {
        auto* canvas = ends[p].canvas;
        if (!canvas) continue;
        for (const auto& e : canvas->edges) {
            if (ends[p].output ? e.desc.a_module != ends[p].module || e.desc.a_contact_idx != ends[p].contact : e.desc.b_module != ends[p].module || e.desc.b_contact_idx != ends[p].contact) continue;
            const int32_t slot = spare_slot(top);
            if (slot < 0) return false;
            const int32_t contact = kRowPorts + (ends[p].port < 0 ? int32_t(p) : ends[p].port);
            const uint64_t taker = scalar_reader_key(table, contact);
            if (!gp_table_edge_share(top->tree_wires, slot, canvas->table, e.table_edge_idx) || !gp_canvas_add_tree_wire(g->ctx, table, contact, ends[p].output ? 1 : 0, top->tree_wires, slot)) return false;
            if (ends[p].output) good = gp_table_edge_release_writer(canvas->table, e.table_edge_idx) && good;
            else good = (gp_table_edge_pass_reader(canvas->table, e.table_edge_idx, scalar_reader_key(ends[p].module, ends[p].contact), top->tree_wires, slot, taker) || gp_table_edge_subscribe_ex(top->tree_wires, slot, taker, 1)) && good;
            top->held_ends.push_back({canvas, e.desc, ends[p].output, g, table, contact, slot});
        }
    }
    return good;
}

// The libraries the rows of these tables run, by their files' names (a row's file is named by what it was built from): two
// numbers that differ when one of them runs another version.
std::array<int32_t, 2> libraries_key(const std::vector<FusePlace>& places) {
    std::set<std::string> names;
    for (const auto& p : places) for (int32_t r = 0, rows = nodus_headless_get_module_row_count(p.canvas, p.module); r < rows; ++r) {
        GP_CanvasModuleRowInfo info{};
        char id[512] = {};
        if (gp_canvas_get_declared_module_row(p.canvas->ctx, p.module, r, &info, id, sizeof(id)) < 0 || info.kind != 1 || !id[0]) continue;
        if (const auto* entry = tool_registry_global().find(tool_registry_global().resolve(id))) names.insert(row_base(id) + " " + std::filesystem::path(entry->library_path).filename().string());
    }
    std::string all;
    for (const auto& n : names) all += n + "\n";
    const uint64_t h = std::strtoull(nodus::fused::text_hash(all).c_str(), nullptr, 16);
    return {int32_t(uint32_t(h)), int32_t(uint32_t(h >> 32))};
}

// Which tables a fused table stands for, kept in its row's settings: u32 how many; each one i32 depth, the tables of the
// canvas rows on the way down from the fused table's canvas (and which of that table's canvases it is, times kHeldStep: a table
// may hold several), its own number, and whether it is a holder stopped with them; then libraries_key of them.
constexpr int32_t kHeldStep = 1 << 20;
// The `which`th canvas the rows of a table hold.
static NodusHeadlessGraph* held_canvas_of(NodusHeadlessGraph* g, int32_t module, int32_t which) {
    for (int32_t r = 0, rows = nodus_headless_get_module_row_count(g, module); r < rows; ++r)
        if (auto* held = nodus_headless_row_canvas(g, module, r); held && held != g && which-- == 0) return held;
    return nullptr;
}
std::vector<uint8_t> write_members(NodusHeadlessGraph* home, const std::vector<FusePlace>& places, const std::vector<FusePlace>& holders) {
    std::vector<uint8_t> out;
    const auto put = [&](int32_t v) { out.insert(out.end(), reinterpret_cast<uint8_t*>(&v), reinterpret_cast<uint8_t*>(&v) + 4); };
    put(int32_t(places.size() + holders.size()));
    for (const auto* list : {&places, &holders})
        for (const auto& p : *list) {
            std::vector<int32_t> down;
            for (auto* c = p.canvas; c != home && c; c = c->parent) {
                int32_t which = 0;
                for (int32_t r = 0; r < c->parent_row; ++r) if (auto* held = nodus_headless_row_canvas(c->parent, c->parent_module, r); held && held != c->parent) ++which;
                down.push_back(c->parent_module + which * kHeldStep);
            }
            put(int32_t(down.size()));
            for (auto it = down.rbegin(); it != down.rend(); ++it) put(*it);
            put(p.module); put(list == &holders);
        }
    for (const int32_t v : libraries_key(places)) put(v);
    return out;
}
bool read_members(NodusHeadlessGraph* home, const std::vector<uint8_t>& bytes, std::vector<FusePlace>& places, std::vector<FusePlace>& holders, std::array<int32_t, 2>* key = nullptr) {
    size_t at = 0;
    const auto get = [&](int32_t& v) { if (bytes.size() - at < 4) return false; std::memcpy(&v, bytes.data() + at, 4); at += 4; return true; };
    int32_t n = 0;
    if (!get(n) || n < 0) return false;
    for (int32_t i = 0; i < n; ++i) {
        int32_t depth = 0, module = 0, holder = 0;
        if (!get(depth) || depth < 0 || depth > 64) return false;
        auto* c = home;
        for (int32_t d = 0; d < depth; ++d) { if (!get(module) || module < 0 || !(c = held_canvas_of(c, module % kHeldStep, module / kHeldStep))) return false; }
        if (!get(module) || !get(holder)) return false;
        (holder ? holders : places).push_back({c, module});
    }
    if (key) for (int32_t& v : *key) if (!get(v)) v = 0;
    return !places.empty();
}
struct FusedTable { std::vector<FusePlace> places, holders; std::vector<FusePlan::Outer> ends; std::vector<std::vector<uint8_t>> rows, objects; std::vector<uint8_t> state; std::string id; std::array<int32_t, 2> key{}; };
// What a fused table of `g` stands for and holds. `take`: what waits inside is taken out of it.
bool read_fused(NodusHeadlessGraph* g, int32_t table, bool take, FusedTable& out) {
    GP_CanvasModuleRowInfo info{};
    char id[512] = {};
    if (!g || !g->ctx || gp_canvas_get_declared_module_row(g->ctx, table, 0, &info, id, sizeof(id)) < 0 || std::string(id).rfind("nodus.fused.", 0) != 0) return false;
    size_t bytes = 0;
    nodus_headless_get_row_state(g, table, 0, nullptr, 0, &bytes);
    std::vector<uint8_t> state(bytes + (take ? size_t(1) << 22 : 0));      // the tensors waiting inside come on top
    const uint64_t over[2] = {nodus::fused::kHandOverMagic, 0};
    if (take && !nodus_headless_set_row_state(g, table, 0, reinterpret_cast<const uint8_t*>(over), sizeof(over))) return false;
    std::vector<uint8_t> members;
    if (state.empty() || !nodus_headless_get_row_state(g, table, 0, state.data(), state.size(), &bytes) ||
        !nodus::fused::read_states(state.data(), std::min(bytes, state.size()), out.rows, out.objects, &members) || !read_members(g, members, out.places, out.holders, &out.key)) return false;
    state.resize(std::min(bytes, state.size()));
    out.state = std::move(state);
    out.id = row_base(id);
    const auto* entry = tool_registry_global().find(tool_registry_global().resolve(id));
    void* handle = entry ? platform_library_open(entry->library_path.c_str()) : nullptr;
    if (!handle) return false;
    // Each port is named after the end it took over: "<place in the list>:<contact> <table>".
    const auto make = reinterpret_cast<ITool* (*)()>(platform_library_symbol(handle, "create_tool"));
    const auto end = reinterpret_cast<void (*)(ITool*)>(platform_library_symbol(handle, "destroy_tool"));
    if (ITool* row = make && end ? make() : nullptr) {
        for (int32_t p = 0; p < row->row_port_count(); ++p) {
            int place = -1, contact = -1;
            const auto port = row->row_port(p);
            if (std::sscanf(port.name, "%d:%d", &place, &contact) != 2 || place < 0 || size_t(place) >= out.places.size()) continue;
            const auto& at = out.places[size_t(place)];
            out.ends.push_back({at.module, contact, port.kind == ToolPortKind::Return, at.canvas == g ? nullptr : at.canvas, place, p});
        }
        end(row);
    }
    platform_library_close(handle);
    return true;
}
// The fused tables of this instance as a reading gives them, by the reading's own numbering. What each stands for is read
// from its row once, and again only after a change.
// `still`: every canvas was read between two of its ticks. Where one was not, a changed graph's workers wait here, once for
// each change: what is compiled into a row is asked of the row itself.
void see_units(NodusHeadlessGraph* top, const std::map<NodusHeadlessGraph*, int32_t>& ordinals, nodus::canvas_hook::TimingSnapshot& s, bool still) {
    if (top->parent) return;
    const std::array<uint64_t, 3> now{top->units_laid, top->fuse_epoch, s.tables.size()};
    bool changed = now != top->units_seen;
    for (const auto& t : s.tables) if (t.head.flags & nodus::canvas_hook::timing_table_nested_unavailable) changed = false;   // with the next reading
    std::shared_ptr<void> held;
    std::vector<NodusHeadlessGraph*> standing;
    if (changed && !still) { held = hold_tree(top, standing); changed = bool(held); }
    if (changed) {
        top->units_seen = now;
        top->units.clear();
        for (const auto& [g, canvas] : ordinals) for (int32_t m = 0, n = held && std::find(standing.begin(), standing.end(), g) == standing.end() ? 0 : nodus_headless_get_module_count(g); m < n; ++m) {
            GP_CanvasModuleRowInfo info{};
            char id[512] = {};
            int32_t paused = 0;
            nodus_headless_get_module_paused(g, m, &paused);
            FusedTable is;
            if (paused || gp_canvas_get_declared_module_row(g->ctx, m, 0, &info, id, sizeof(id)) < 0 || std::string(id).rfind("nodus.fused.", 0) != 0 || !read_fused(g, m, false, is)) continue;
            nodus::canvas_hook::TimingUnit u;
            u.table = {canvas, m};
            const auto put = [&](const std::vector<FusePlace>& from, auto& to) { for (const auto& p : from) { const auto at = ordinals.find(p.canvas); if (at == ordinals.end()) return false; to.push_back({at->second, p.module}); } return true; };
            if (!put(is.places, u.members) || !put(is.holders, u.holders)) continue;
            for (const auto& e : is.ends) u.ports.push_back({kRowPorts + e.port, e.place, e.output});
            top->units.push_back(std::move(u));
        }
    }
    s.units = top->units;
    s.fusing = {};
    if (top->fusing.now.empty()) return;
    s.fusing.stage = top->fusing.stage; s.fusing.now = top->fusing.now;
    s.fusing.seconds = uint32_t(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - top->fusing.since).count());
    for (const auto& [canvas, module] : top->fusing.places)              // a canvas that is gone since is not asked
        if (const auto at = ordinals.find(canvas); at != ordinals.end() && module < nodus_headless_get_module_count(canvas)) s.fusing.members.push_back({at->second, module});
}
// What the keeper is at, for whoever looks at the graph.
void say_fusing(NodusHeadlessGraph* top, uint32_t stage, const std::string& now, const std::vector<FusePlace>* places = nullptr) {
    auto& f = top->fusing;
    if (f.now != now) f.since = std::chrono::steady_clock::now();
    f.stage = stage; f.now = now;
    if (places) { f.places.clear(); for (const auto& p : *places) f.places.emplace_back(p.canvas, p.module); }
    else if (stage == nodus::canvas_hook::TimingFusing::none) f.places.clear();
}

// The canvas rows of `home`'s tree whose every table is stopped once `places` are: nothing is left in them to run. One with
// a cable at its canvas's own edge goes on: it carries what passes there.
std::vector<FusePlace> idle_holders(NodusHeadlessGraph* home, const std::vector<FusePlace>& places) {
    std::vector<NodusHeadlessGraph*> canvases;
    canvases_of(home, canvases);
    std::set<std::pair<NodusHeadlessGraph*, int32_t>> stopped;
    for (const auto& p : places) stopped.insert({p.canvas, p.module});
    std::vector<FusePlace> out;
    for (size_t i = canvases.size(); i-- > 1;) {                         // from the deepest up
        auto* c = canvases[i];
        const int32_t root = nodus_headless_canvas_root_module(c);
        bool idle = c->parent != nullptr;
        for (int32_t m = 0, n = nodus_headless_get_module_count(c); idle && m < n; ++m) {
            int32_t paused = 0;
            nodus_headless_get_module_paused(c, m, &paused);
            idle = paused || stopped.count({c, m}) || nodus_headless_get_module_row_count(c, m) <= 0;
        }
        for (const auto& e : c->edges) if (root >= 0 && (e.desc.a_module == root || e.desc.b_module == root)) idle = false;
        if (!idle || nodus_headless_get_module_row_count(c->parent, c->parent_module) != 1 || !stopped.insert({c->parent, c->parent_module}).second) continue;
        out.push_back({c->parent, c->parent_module});
    }
    return out;
}
std::vector<FusePlace> places_of(NodusHeadlessGraph* home, NodusHeadlessGraph* const* canvases, const int32_t* modules, int32_t count) {
    std::vector<FusePlace> places;
    if (count > 0) for (int32_t i = 0; modules && i < count; ++i) places.push_back({canvases ? canvases[i] : home, modules[i]});
    else if (home && home->ctx) {                                        // none named: every table there is, from here down
        std::vector<NodusHeadlessGraph*> all;
        canvases_of(home, all);
        for (auto* c : all) for (int32_t m = 0, n = nodus_headless_get_module_count(c); m < n; ++m) {
            GP_CanvasModuleRowInfo info{};
            char id[512] = {};
            if (gp_canvas_get_declared_module_row(c->ctx, m, 0, &info, id, sizeof(id)) >= 0 && (std::string(id).rfind("nodus.fused.", 0) == 0 || std::string(id).rfind("nodus.fuse.", 0) == 0)) continue;
            places.push_back({c, m});
        }
    }
    return places;
}
int32_t say(char* out, int32_t capacity, const std::string& text, int32_t value) {
    if (out && capacity > 0) std::snprintf(out, size_t(capacity), "%s", text.c_str());
    return value;
}
}  // namespace

static int32_t write_group_source(NodusHeadlessGraph* g, NodusHeadlessGraph* const* canvases, const int32_t* modules, int32_t count, const char* repo, int32_t flags,
                                  char* out_source, int32_t capacity, char* said, int32_t said_capacity, std::vector<FusePlace>* members) {
    FusePlan plan;
    std::string id, why;
    const std::string text = fuse_text(g, places_of(g, canvases, modules, count), repo, Look::whole, flags, plan, id, why);
    if (text.empty()) return say(said, said_capacity, why, 0);
    const auto folder = std::filesystem::absolute(repo).lexically_normal() / "module_library" / "source" / "fused";
    std::error_code e;
    std::filesystem::create_directories(folder, e);
    const auto file = folder / (id.substr(id.rfind('.') + 1).insert(0, "fused_") + ".cpp");
    if (nodus::plugin_versions::text_of(file) != text) std::ofstream(file, std::ios::binary) << text;
    if (nodus::plugin_versions::text_of(file) != text || !out_source || size_t(capacity) <= file.generic_string().size()) return say(said, said_capacity, "the source could not be written to " + file.generic_string(), 0);
    std::snprintf(out_source, size_t(capacity), "%s", file.generic_string().c_str());
    // What it is: one line, then a line for each table left out.
    why = std::to_string(plan.places.size()) + " tables, " + std::to_string(plan.group.rows.size()) + " rows of " + std::to_string(plan.group.sources.size()) + " sources, " + std::to_string(plan.called) + " called as built, " +
          std::to_string(plan.inside.size()) + " cables inside, " + std::to_string(plan.outer.size()) + " ports, " + std::to_string(plan.left.size()) + " left out";
    for (const auto& l : plan.left) why += "\n" + l.second;
    if (members) *members = plan.places;
    return say(said, said_capacity, why, int32_t(plan.places.size()));
}
extern "C" int32_t nodus_headless_fuse_group_source(NodusHeadlessGraph* g, NodusHeadlessGraph* const* canvases, const int32_t* modules, int32_t count,
                                                    const char* repo, int32_t flags, char* out_source, int32_t capacity, char* said, int32_t said_capacity) {
    return write_group_source(g, canvases, modules, count, repo, flags, out_source, capacity, said, said_capacity, nullptr);
}
extern "C" int32_t nodus_headless_fuse_source(NodusHeadlessGraph* g, const int32_t* modules, int32_t count, const char* repo,
                                              char* out_source, int32_t capacity, char* error, int32_t error_capacity) {
    if (count <= 0) return say(error, error_capacity, "which tables", 0);
    return nodus_headless_fuse_group_source(g, nullptr, modules, count, repo, 0, out_source, capacity, error, error_capacity) > 0;
}

extern "C" int32_t nodus_headless_fuse_group(NodusHeadlessGraph* g, NodusHeadlessGraph* const* canvases, const int32_t* modules, int32_t count,
                                             const char* repo, const char* library, int32_t flags, char* error, int32_t error_capacity) {
    const auto fail = [&](const std::string& why) { return say(error, error_capacity, why, -1); };
    if (!g || !g->ctx) return fail("no canvas");
    const auto* top = tree_top(g);
    if (top->policy_trial || top->replacement.waiting || !top->held_for_tuning.empty() ||
        std::chrono::steady_clock::now() < top->tuning_original_until)
        return fail("a tuning trial, hold, or row replacement is in progress");
    const auto places = places_of(g, canvases, modules, count);
    FusePlan plan;
    std::string id, why;
    const bool given = library && *library;
    // Everything stands still from the first look to the last cable: what is read is what is handed over.
    std::vector<std::unique_ptr<WorkersStand>> still;
    std::vector<NodusHeadlessGraph*> all;
    canvases_of(g, all);
    const auto stand = [&] { if (still.empty()) for (auto* c : all) still.push_back(std::make_unique<WorkersStand>(c)); };
    if (given) {
        const auto root = std::filesystem::absolute(repo).lexically_normal();
        if (FusePlan before; unchecked_sources(g, root).size() && fuse_text(g, places, repo, Look::whole, flags, before, id, why).empty()) return fail(why);   // asked of Git before anything stands still
        stand();
    }
    if (fuse_text(g, places, repo, Look::whole, flags, plan, id, why).empty()) return fail(why);
    if (!tool_registry_global().find(tool_registry_global().resolve(id))) {
        char made[1024] = {}, source[4096] = {};
        if (given) { if (!gp_plugin_load_from_path(library, made, sizeof(made))) return fail(std::string("cannot load ") + library); }
        else if (nodus_headless_fuse_group_source(g, canvases, modules, count, repo, flags, source, sizeof(source), error, error_capacity) <= 0) return -1;
        else if (!nodus_headless_build_plugin_source(source, repo, (std::filesystem::path(repo) / "module_library").string().c_str(), made, sizeof(made)))
            return fail(std::string("the rows do not compile as one: ") + source);
        if (row_base(made) != id) return fail("that library is another group's: " + row_base(made));
    }
    stand();
    if (!given) {
        FusePlan current;
        std::string current_id;
        if (fuse_text(g, places, repo, Look::whole, flags, current, current_id, why).empty()) return fail(why);
        if (id != current_id || plan.places != current.places) return fail("the group changed while it compiled");
        plan = std::move(current);
    }
    // A few tables of one canvas are named in the label; more are counted.
    std::string label = "fused";
    for (size_t i = 0; i < plan.places.size(); ++i) label += (i ? "," : " ") + std::to_string(plan.places[i].module);
    if (label.size() >= sizeof(GP_CanvasModuleDesc::label) || std::any_of(plan.places.begin(), plan.places.end(), [&](const auto& p) { return p.canvas != g; }))
        label = "one row of " + std::to_string(plan.places.size()) + " tables " + id.substr(id.rfind('.') + 1);
    if (const int32_t was = module_by_label(g, label); was >= 0) {
        int32_t paused = 0;
        nodus_headless_get_module_paused(g, was, &paused);
        if (!paused) return fail("those tables are fused already");
    }
    const auto holders = idle_holders(g, plan.places);
    // What waits in the cables inside goes into the one row's queues.
    std::vector<std::vector<uint8_t>> waiting(plan.group.cables.size());
    for (const auto& x : plan.inside) {
        const auto& c = plan.group.cables[size_t(x.cable)];
        std::vector<uint8_t> packet(c.bytes);
        for (int32_t got = 0; x.edge >= 0 && waiting[size_t(x.cable)].size() < size_t(c.slots) * c.bytes &&
                              gp_table_edge_consume(x.table, x.edge, x.reader, packet.data(), int32_t(packet.size()), &got) && got == int32_t(packet.size());)
            waiting[size_t(x.cable)].insert(waiting[size_t(x.cable)].end(), packet.begin(), packet.end());
    }
    MemoryOutputArchive more;
    if (!nodus::fused::write_members(write_members(g, plan.places, holders), waiting, plan.group.cables, more)) return fail("the settings could not be written");
    plan.state.insert(plan.state.end(), more.bytes.begin(), more.bytes.end());
    const int32_t table = lay_group_table(g, plan, id, label, true, why);
    if (table < 0) {
        for (const auto& x : plan.inside) {
            const size_t bytes = plan.group.cables[size_t(x.cable)].bytes;
            const auto& packets = waiting[size_t(x.cable)];
            for (size_t at = 0; at + bytes <= packets.size(); at += bytes) {
                int32_t dropped = 0;
                gp_table_edge_publish(x.table, x.edge, x.writer, packets.data() + at, int32_t(bytes), &dropped);
            }
        }
        return fail(why);
    }
    const char* broken = !move_ports(g, plan.outer, table, true) ? "its cables could not all be moved" :
                         !move_wires(g, plan.outer, table, true) ? "its wires could not all be handed over" :
                         !hold_ends(g, plan.outer, table, true) ? "its cables in canvases below could not all be handed over" : nullptr;
    if (broken) {
        const bool restored = nodus_headless_unfuse_tables(g, table) != 0;
        return fail(std::string(broken) + (restored ? "; original tables restored" : "; could not restore all original connections"));
    }
    for (const auto& p : plan.places) nodus_headless_set_module_paused(p.canvas, p.module, 1);
    for (const auto& p : holders) nodus_headless_set_module_paused(p.canvas, p.module, 1);
    for (auto* top = g; top; top = top->parent) if (!top->parent) ++top->units_laid;
    say(error, error_capacity, std::to_string(plan.places.size()) + " tables, " + std::to_string(holders.size()) + " canvas rows stopped with them", 0);
    return table;
}
extern "C" int32_t nodus_headless_fuse_tables(NodusHeadlessGraph* g, const int32_t* modules, int32_t count, const char* repo,
                                              const char* library, char* error, int32_t error_capacity) {
    if (!modules || count <= 0) return say(error, error_capacity, "which tables", -1);
    return nodus_headless_fuse_group(g, nullptr, modules, count, repo, library, 0, error, error_capacity);
}

namespace {
// A table encapsidated, set again or undone (canvas_abi.h gp_canvas_set_module_capsule), and off the tick for as long.
bool set_capsule(NodusHeadlessGraph* g, int32_t m, const nodus::instance_policy::CapsulePolicy* policy, char* why, int32_t room) {
    const auto before = [&] { return nodus::row_capsule_before(static_cast<ITool*>(gp_canvas_module_row_tool(g->ctx, m, 0))); };
    nodus::CapsuleBefore was;
    const auto* is = before();
    if (is) was = *is;
    else if (!nodus_headless_get_module_exec_mode(g, m, &was.mode) || !nodus_headless_get_module_free_clock(g, m, &was.clock)) return false;
    const WorkersStand still(g);
    if (!gp_canvas_set_module_capsule(g->ctx, m, policy, why, room)) return false;
    if (policy) *before() = was;
    return nodus_headless_set_module_free_clock(g, m, policy ? 0 : was.clock) && nodus_headless_set_module_exec_mode(g, m, policy ? 3 : was.mode);
}
}  // namespace
extern "C" int32_t nodus_headless_unfuse_tables(NodusHeadlessGraph* g, int32_t fused) {
    int32_t paused = 0;
    if (!g || !g->ctx || !nodus_headless_get_module_paused(g, fused, &paused) || paused) return 0;
    std::vector<std::unique_ptr<WorkersStand>> still;
    std::vector<NodusHeadlessGraph*> all;
    canvases_of(g, all);
    for (auto* c : all) still.push_back(std::make_unique<WorkersStand>(c));
    // What waits inside it changes hands only from a row that runs here.
    if (nodus::instance_policy::CapsulePolicy p; gp_canvas_get_module_capsule(g->ctx, fused, &p))
        if (char said[256] = {}; !set_capsule(g, fused, nullptr, said, int(sizeof(said)))) {
            std::fprintf(stderr, "[fuse] %s is not taken apart: %s\n", label_of(g, fused).c_str(), said);
            return 0;
        }
    FusedTable was;
    if (!read_fused(g, fused, false, was)) return 0;
    const bool ports = move_ports(g, was.ends, fused, false);
    const bool wires = move_wires(g, was.ends, fused, false);
    const bool held = hold_ends(g, was.ends, fused, false);
    const char* stuck = !ports ? "its cables could not all be moved back" : !wires ? "its wires could not all be handed back" :
                        !held ? "its cables in canvases below could not all be handed back" : nullptr;
    if (stuck) { std::fprintf(stderr, "[fuse] %s is not taken apart: %s\n", label_of(g, fused).c_str(), stuck); return 0; }
    FusedTable live;
    if (!read_fused(g, fused, true, live)) return 0;
    was = std::move(live);
    if (const char* trace = std::getenv("NODUS_AVATAR_IO_TRACE"); trace && *trace) {
        const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        std::fprintf(stderr, "[avatar io] ns=%lld tick=%llu unfuse=%s\n", static_cast<long long>(now),
                     static_cast<unsigned long long>(g->tick_id), label_of(g, fused).c_str());
    }
    // The tables go on from where the one row is now: each table's object as it holds it, and the rows themselves.
    for (size_t place = 0; place < was.places.size(); ++place) {
        auto* c = was.places[place].canvas;
        const int32_t m = was.places[place].module;
        int32_t needed = 0;
        if (place >= was.objects.size() || was.objects[place].empty()) continue;
        nodus_headless_get_module_class(c, m, nullptr, 0, &needed);
        if (needed <= 1) continue;
        std::string text(size_t(needed), '\0');
        nodus::TableClass cls;
        if (!nodus_headless_get_module_class(c, m, text.data(), needed, &needed) || !nodus::parse_table_class(text.c_str(), &cls, nullptr) || cls.bytes != was.objects[place].size()) continue;
        for (const auto& f : cls.fields) {
            unsigned long long count = 0;
            void* at = gp_canvas_module_object_field(c->ctx, m, f.name.c_str(), &count, nullptr);
            if (at && count == f.count && f.offset + f.count * f.itemsize <= cls.bytes) std::memcpy(at, was.objects[place].data() + f.offset, size_t(f.count * f.itemsize));
        }
    }
    int32_t moved = INT32_MAX;
    const bool returned = change_hands(g, fused, was.id, was.places, false, moved);
    if (!returned) std::fprintf(stderr, "[fuse] %s: not every row could be handed back\n", label_of(g, fused).c_str());
    for (const auto& p : was.places) nodus_headless_set_module_paused(p.canvas, p.module, 0);
    for (const auto& p : was.holders) nodus_headless_set_module_paused(p.canvas, p.module, 0);
    nodus_headless_set_module_paused(g, fused, 1);
    for (auto* top = g; top; top = top->parent) if (!top->parent) ++top->units_laid;
    // What waited inside goes back into the cables it came through, each found by planning the same group again.
    FusePlan plan;
    std::string why;
    std::vector<std::vector<uint8_t>> waiting;
    if (plan_fuse(g, was.places, {}, Look::shape, kFuseForce, plan, why) && nodus::fused::read_waiting(was.state.data(), was.state.size(), plan.group.cables, waiting))
        for (const auto& x : plan.inside) {
            const size_t bytes = plan.group.cables[size_t(x.cable)].bytes;
            if (x.edge < 0) continue;
            const auto& w = waiting[size_t(x.cable)];
            for (size_t at = 0; at + bytes <= w.size(); at += bytes) { int32_t dropped = 0; gp_table_edge_publish(x.table, x.edge, x.writer, w.data() + at, int32_t(bytes), &dropped); }
        }
    return returned;
}

// After a load: a canvas saved with a group fused has its own cables on the one table's ports; its wires, and the cables of
// the canvases below, were laid at their own ends again and are handed over once more.
static int32_t resume_fused(NodusHeadlessGraph* top) {
    std::vector<NodusHeadlessGraph*> all;
    canvases_of(top, all);
    const auto running = [](NodusHeadlessGraph* g, int32_t m) {
        int32_t paused = 1;
        return nodus_headless_get_module_paused(g, m, &paused) && !paused;
    };
    const auto overlap = [&](NodusHeadlessGraph* home, int32_t table, const FusedTable& was) {
        for (auto* g : all) for (int32_t m = 0, n = nodus_headless_get_module_count(g); m < n; ++m) {
            if ((g == home && m == table) || !running(g, m)) continue;
            FusedTable other;
            if (!read_fused(g, m, false, other)) continue;
            for (const auto& p : was.places)
                if (std::find(other.places.begin(), other.places.end(), p) != other.places.end()) return true;
        }
        return false;
    };
    int32_t resumed = 0;
    for (auto* g : all)
        for (int32_t m = 0, n = nodus_headless_get_module_count(g); m < n; ++m) {
            GP_CanvasModuleRowInfo info{};
            char id[512] = {};
            int32_t paused = 0;
            nodus_headless_get_module_paused(g, m, &paused);
            if (paused || gp_canvas_get_declared_module_row(g->ctx, m, 0, &info, id, sizeof(id)) < 0 || std::string(id).rfind("nodus.fused.", 0) != 0) continue;
            FusedTable was;
            if (!read_fused(g, m, false, was)) continue;                 // a kit's table: the kit's planter sees to it
            if (std::any_of(was.places.begin(), was.places.end(), [&](const auto& p) { return running(p.canvas, p.module); })) {
                const bool restored = !overlap(g, m, was) && nodus_headless_unfuse_tables(g, m);
                std::fprintf(stderr, "[fuse] %s was saved with original tables still running: %s\n", label_of(g, m).c_str(),
                             restored ? "original tables restored" : "could not restore the original tables safely");
                continue;
            }
            for (const auto& p : was.places) gp_canvas_rest_module_rows(p.canvas->ctx, p.module);
            if (move_wires(g, was.ends, m, true) && hold_ends(g, was.ends, m, true)) {
                ++resumed;
                if (was.key != std::array<int32_t, 2>{} && was.key != libraries_key(was.places)) {     // the tables were built again since
                    const bool apart = nodus_headless_unfuse_tables(g, m) == 1;
                    std::fprintf(stderr, "[fuse] %s was made of other versions of its rows: %s\n", label_of(g, m).c_str(), apart ? "taken apart" : "it could not be taken apart");
                }
            } else std::fprintf(stderr, "[fuse] %s: its cables could not all be handed over again\n", label_of(g, m).c_str());
        }
    return resumed;
}

namespace {
// A change to a table that stands stopped for a fused one would change nothing that runs. So the one row it is in is taken
// apart first, and the change is made to the table itself; whoever fuses can fuse again. How many were taken apart.
int32_t open_units(NodusHeadlessGraph* top, const std::vector<FusePlace>& changed) {
    std::vector<FusePlace> stopped;
    for (const auto& p : changed) {
        int32_t paused = 0;
        if (p.canvas && nodus_headless_get_module_paused(p.canvas, p.module, &paused) && paused) stopped.push_back(p);
    }
    if (stopped.empty()) return 0;
    std::vector<NodusHeadlessGraph*> all;
    canvases_of(top, all);
    int32_t opened = 0;
    for (auto* g : all) for (int32_t m = 0, n = nodus_headless_get_module_count(g); m < n; ++m) {
        GP_CanvasModuleRowInfo info{};
        char id[512] = {};
        int32_t paused = 0;
        nodus_headless_get_module_paused(g, m, &paused);
        if (paused || gp_canvas_get_declared_module_row(g->ctx, m, 0, &info, id, sizeof(id)) < 0 || std::string(id).rfind("nodus.fused.", 0) != 0) continue;
        FusedTable was;
        if (!read_fused(g, m, false, was)) continue;
        const auto in = [&](const std::vector<FusePlace>& list) { return std::any_of(stopped.begin(), stopped.end(), [&](const auto& p) { return std::find(list.begin(), list.end(), p) != list.end(); }); };
        if (!in(was.places) && !in(was.holders)) continue;
        std::fprintf(stderr, "[fuse] %s is taken apart: a table in it is being changed\n", label_of(g, m).c_str());
        opened += nodus_headless_unfuse_tables(g, m) == 1;
    }
    if (opened) ++top->fuse_epoch;
    return opened;
}

// The table that compiles this graph by itself (fuse_keeper.cpp), and its row's settings as text; -1 when there is none.
constexpr const char* kKeeperTable = "fuses itself";
std::string keeper_says(NodusHeadlessGraph* top, int32_t table) {
    size_t bytes = 0;
    nodus_headless_get_row_state(top, table, 0, nullptr, 0, &bytes);
    std::vector<uint8_t> state(bytes);
    if (bytes < 8 || !nodus_headless_get_row_state(top, table, 0, state.data(), state.size(), &bytes)) return {};
    return std::string(state.begin() + 8, state.begin() + std::min(bytes, state.size()));
}
int32_t lay_keeper(NodusHeadlessGraph* top, const std::string& settings, std::string& why) {
    std::vector<uint8_t> state(8 + settings.size());
    const uint64_t n = settings.size();
    std::memcpy(state.data(), &n, 8);
    std::memcpy(state.data() + 8, settings.data(), settings.size());
    int32_t table = module_by_label(top, kKeeperTable);
    WorkersStand still(top);
    if (table < 0) {
        nodus::link::register_shared_rows(tool_registry_global());
        GP_CanvasModuleDesc d{};
        d.x = 40; d.y = 220 + 180 * (nodus_headless_get_module_count(top) / 6); d.w = 220; d.h = 80;
        std::snprintf(d.label, sizeof(d.label), "%s", kKeeperTable);
        const int32_t port = nodus_headless_declare_canvas_port(top, "fuse_keeper", GP_CANVAS_PORT_HOOK, 0), root = nodus_headless_canvas_root_module(top);
        table = nodus_headless_add_module(top, &d);
        const GP_CanvasModuleRowDesc row{1, 0, 0, 1, "nodus.fuse.keeper"};
        if (table < 0 || port < 0 || !nodus_headless_set_module_rows(top, table, &row, 1)) { why = "its table could not be laid"; return -1; }
        NodusHeadlessFifoConfig fifo{};
        fifo.token_bytes = 8; fifo.slots = 4; fifo.type_id = nodus_headless_abstract_tensor_type_id(); fifo.layout = 2; fifo.dtype = 16;
        for (const GP_CanvasEdgeDesc cable : {GP_CanvasEdgeDesc{table, kRowPorts + 1, root, port}, GP_CanvasEdgeDesc{root, port, table, kRowPorts}}) {
            const int32_t edge = nodus_headless_add_edge(top, &cable, 0);
            if (edge < 0 || !nodus_headless_configure_edge_fifo(top, edge, &fifo)) { why = "it could not be cabled to its canvas"; return -1; }
        }
        nodus_headless_set_port_empty(top, table, kRowPorts, nodus::kPortEmptySkip);
        nodus_headless_set_module_free_clock(top, table, 500000);        // it looks twice a second
    }
    if (!nodus_headless_set_row_state(top, table, 0, state.data(), state.size())) { why = "it did not take its settings"; return -1; }
    nodus_headless_set_module_paused(top, table, 0);
    nodus_headless_set_module_exec_mode(top, table, 3);                  // Free last: its worker runs from the moment it is
    return table;
}

// Hook FuseGroup, over the canvases as a TimingSnapshot numbers them: the answer's value, and what there is to say.
int32_t run_fuse_request(NodusHeadlessGraph* g, const std::vector<NodusHeadlessGraph*>& tree, const nodus::canvas_hook::RequestHead& h,
                         const std::string& text, const uint8_t* data, std::string& said) {
    if (g->parent) { said = "ask the top canvas"; return -1; }
    using Fusing = nodus::canvas_hook::TimingFusing;
    const auto now = std::chrono::steady_clock::now();
    const bool tuning = now < g->tuning_original_until;
    if (h.b == nodus::graph_tuning::kOriginalTables) {
        if (text.empty() || h.data_bytes || module_by_label(g, "link " + text + " tuning") < 0) {
            said = "nobody here offers that";
            return -1;
        }
        if (h.a < 0) {
            if (!nodus_headless_fused_units(g)) return 0;
            said = "the graph has fused tables and has not offered to switch them back";
            return -1;
        }
        if (tuning && text != g->tuning_original_link) {
            said = "another tuner is using the original tables";
            return -1;
        }
        if (!h.a) {
            g->tuning_original_until = {};
            g->tuning_original_link.clear();
            return 0;
        }
        // Renewing a live lease leaves the tables alone, even during a policy trial.
        if ((!tuning && g->policy_trial) || g->replacement.waiting) {
            said = "a change is on trial, or rows are being replaced";
            return -1;
        }
        const int32_t seconds = std::min(h.a, nodus::graph_tuning::kLongestLease);
        if (!tuning) {
            let_go(g);
            for (auto* canvas : tree) {
                for (int32_t m = 0, n = nodus_headless_get_module_count(canvas); m < n; ++m) {
                    GP_CanvasModuleRowInfo info{};
                    char id[512]{};
                    int32_t paused = 0;
                    nodus_headless_get_module_paused(canvas, m, &paused);
                    if (paused || gp_canvas_get_declared_module_row(canvas->ctx, m, 0, &info, id, sizeof(id)) < 0 ||
                        std::string_view(id).rfind("nodus.fused.", 0) != 0) continue;
                    nodus_headless_unfuse_tables(canvas, m);
                }
            }
            if (nodus_headless_fused_units(g)) {
                said = "some fused tables could not be restored";
                return -1;
            }
        }
        g->tuning_original_until = now + std::chrono::seconds(seconds);
        g->tuning_original_link = text;
        return seconds;
    }
    if (tuning && (h.b == 0 || h.b == 1 || h.b == 6 || (h.b == 7 && h.a > 0))) {
        said = "the tuner is using the original tables";
        return -1;
    }
    if (h.b == 4) {
        if (!text.empty() || !g->fusing.now.empty()) say_fusing(g, h.a > 0 ? Fusing::built : Fusing::none, text);   // a rest says nothing, or what went wrong
        said = std::to_string(g->tick_id) + " " + std::to_string(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()) + " " +
               std::to_string(nodus::process_cpu_ns()) + " " + std::to_string((g->fuse_epoch << 32) + g->policy_generation);
        return 1;
    }
    // The tables whose names begin as one of these lines stand still (h.a = 1), or those that did go on. One that was
    // stopped already is not touched, then or after.
    if (h.b == 7) {
        let_go(g);
        if (h.a <= 0) return 0;
        std::istringstream in(text);
        for (std::string name; std::getline(in, name);) for (auto* c : tree)
            for (int32_t m = 0, count = name.empty() ? 0 : nodus_headless_get_module_count(c); m < count; ++m) {
                int32_t paused = 1;
                if (label_of(c, m).rfind(name, 0) == 0 && nodus_headless_get_module_paused(c, m, &paused) && !paused && nodus_headless_set_module_paused(c, m, 1))
                    g->held_still.push_back({c, m, label_of(c, m)});
            }
        return int32_t(g->held_still.size());
    }
    if (h.b == 5) {
        const int32_t table = module_by_label(g, kKeeperTable);
        int32_t paused = 1;
        if (h.a > 0) { if (lay_keeper(g, text, said) < 0) return -1; paused = 0; }
        else if (table >= 0) { if (h.a == 0) nodus_headless_set_module_paused(g, table, 1); nodus_headless_get_module_paused(g, table, &paused); }
        if (const int32_t now = module_by_label(g, kKeeperTable); now >= 0) said = keeper_says(g, now);
        return paused ? 0 : 1;
    }
    if (h.b == 6) {
        if (text.empty()) { said = "which checkout"; return -1; }
        say_fusing(g, Fusing::planned, "looks which tables can be one row");
        const auto rows = unchecked_sources(g, std::filesystem::absolute(text).lexically_normal());
        for (const auto& [library, source] : rows) said += library + "|" + source + "\n";
        return int32_t(rows.size());
    }
    if (h.b == 3) {
        int32_t n = 0;
        for (size_t c = 0; c < tree.size(); ++c)
            for (int32_t m = 0, count = nodus_headless_get_module_count(tree[c]); m < count; ++m) {
                FusedTable was;
                int32_t paused = 0;
                nodus_headless_get_module_paused(tree[c], m, &paused);
                if (paused || !read_fused(tree[c], m, false, was)) continue;
                said += std::to_string(c) + " " + std::to_string(m) + " " + std::to_string(was.places.size()) + " " + label_of(tree[c], m) + "\n";
                ++n;
            }
        return n;
    }
    std::vector<int32_t> pairs(h.data_bytes / 4);
    if (h.data_bytes % 8 || h.data_bytes > (1u << 20)) { said = "tables, as pairs of canvas and table"; return -1; }
    if (!pairs.empty()) std::memcpy(pairs.data(), data, h.data_bytes);
    NodusHeadlessGraph* home = nullptr;
    std::vector<NodusHeadlessGraph*> canvases;
    std::vector<int32_t> modules;
    for (size_t i = 0; i < pairs.size(); i += 2) {
        if (pairs[i] < 0 || size_t(pairs[i]) >= tree.size()) { said = "no such canvas"; return -1; }
        auto* c = tree[size_t(pairs[i])];
        if (pairs[i + 1] < 0) for (const auto& p : places_of(c, nullptr, nullptr, 0)) { canvases.push_back(p.canvas); modules.push_back(p.module); }
        else { canvases.push_back(c); modules.push_back(pairs[i + 1]); }
        if (!home) home = c;
        for (bool holds = false; !holds;) {                              // up until it holds this one too
            for (auto* at = c; at && !holds; at = at->parent) holds = at == home;
            if (!holds) home = home->parent;
        }
    }
    if (!home) home = g;
    if (h.b == 2) {
        if (pairs.size() != 2 || pairs[1] < 0) { said = "the one table to take apart"; return -1; }
        if (nodus_headless_unfuse_tables(home, pairs[1])) return 1;
        said = "it is no table made of others, or it could not be taken apart";
        return -1;
    }
    // One table off the tick: on its own thread, once for each tick of its canvas. With `text`, back to the mode and clock it
    // names. Answers with what it had.
    if (h.b == 8) {
        int32_t mode = -1, clock = 0;
        if (pairs.size() != 2 || !nodus_headless_get_module_exec_mode(home, pairs[1], &mode) || !nodus_headless_get_module_free_clock(home, pairs[1], &clock)) { said = "no such table"; return -1; }
        said = std::to_string(mode) + " " + std::to_string(clock);
        mode = 3; clock = 1;
        if (!text.empty() && !(std::istringstream(text) >> mode >> clock)) { said = "a mode and a clock"; return -1; }
        return nodus_headless_set_module_free_clock(home, pairs[1], clock) && nodus_headless_set_module_exec_mode(home, pairs[1], mode) ? 1 : -1;
    }
    std::vector<std::string> line;
    std::istringstream in(text);
    for (std::string l; std::getline(in, l);) line.push_back(l);
    std::vector<char> why(1 << 18);
    if (h.b == 0 && !line.empty()) {
        char source[4096] = {};
        std::vector<FusePlace> members;
        const int32_t n = write_group_source(home, canvases.data(), modules.data(), int32_t(modules.size()), line[0].c_str(), h.a, source, sizeof(source), why.data(), int32_t(why.size()), &members);
        if (n > 0) say_fusing(g, Fusing::compiling, "compiles " + std::to_string(n) + " tables into one row", &members);
        said = n > 0 ? std::string(source) + "\n" + why.data() : why.data();
        return n > 0 ? n : -1;
    }
    if ((h.b == 0 || h.b == 1) && (g->policy_trial || g->replacement.waiting || !g->held_for_tuning.empty())) {
        said = "a tuning trial, hold, or row replacement is in progress";
        return -1;
    }
    if (h.b == 1 && line.size() > 1) {
        const int32_t table = nodus_headless_fuse_group(home, canvases.data(), modules.data(), int32_t(modules.size()), line[0].c_str(), line[1].c_str(), h.a, why.data(), int32_t(why.size()));
        said = why.data();
        if (table >= 0) g->fusing.places.clear();                      // they are a unit now
        if (table >= 0) said = std::to_string(std::find(tree.begin(), tree.end(), home) - tree.begin()) + "\n" + said;
        return table;
    }
    said = "the checkout, and to lay it the built library too";
    return -1;
}
}  // namespace

// The table that serves the graph's page (graph_page.cpp), on `port` of this machine. A graph without a report has one from
// here on, in memory only.
extern "C" int32_t nodus_headless_serve_graph(NodusHeadlessGraph* g, int32_t port, char* error, int32_t error_capacity) {
    constexpr const char* name = "graph page";
    if (!g || !g->ctx || g->parent) return say(error, error_capacity, "a top canvas serves its graph", -1);
    if (port < 1 || port > 65535) return say(error, error_capacity, "which port", -1);
    if (!g->graph_report) {
        if (g->clock_running.load(std::memory_order_acquire)) return say(error, error_capacity, "its report starts before its clock", -1);
        const auto now = std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
        g->graph_report = std::make_unique<nodus::diagnostics::GraphRunReport>("", "served-" + now, "Served by this instance");
    }
    const std::string settings = "nodus graph page 1\nport " + std::to_string(port) + "\n";
    std::vector<uint8_t> state(8 + settings.size());
    const uint64_t n = settings.size();
    std::memcpy(state.data(), &n, 8);
    std::memcpy(state.data() + 8, settings.data(), settings.size());
    int32_t table = module_by_label(g, name);
    WorkersStand still(g);
    if (table < 0) {
        nodus::link::register_shared_rows(tool_registry_global());
        GP_CanvasModuleDesc d{};
        d.x = 40; d.y = 220 + 180 * (nodus_headless_get_module_count(g) / 6); d.w = 220; d.h = 80;
        std::snprintf(d.label, sizeof(d.label), "%s", name);
        const int32_t hook = nodus_headless_declare_canvas_port(g, "graph_page", GP_CANVAS_PORT_HOOK, 0), root = nodus_headless_canvas_root_module(g);
        table = nodus_headless_add_module(g, &d);
        const GP_CanvasModuleRowDesc row{1, 0, 0, 1, "nodus.graph.page"};
        if (table < 0 || hook < 0 || !nodus_headless_set_module_rows(g, table, &row, 1)) return say(error, error_capacity, "its table could not be laid", -1);
        NodusHeadlessFifoConfig fifo{};
        fifo.token_bytes = 8; fifo.slots = 4; fifo.type_id = nodus_headless_abstract_tensor_type_id(); fifo.layout = 2; fifo.dtype = 16;
        for (const GP_CanvasEdgeDesc cable : {GP_CanvasEdgeDesc{table, kRowPorts + 1, root, hook}, GP_CanvasEdgeDesc{root, hook, table, kRowPorts}}) {
            const int32_t edge = nodus_headless_add_edge(g, &cable, 0);
            if (edge < 0 || !nodus_headless_configure_edge_fifo(g, edge, &fifo)) return say(error, error_capacity, "it could not be cabled to its canvas", -1);
        }
        nodus_headless_set_port_empty(g, table, kRowPorts, nodus::kPortEmptySkip);
        nodus_headless_set_module_free_clock(g, table, 10000);           // a hundred looks a second for a visitor, and none on the tick
    }
    if (!nodus_headless_set_row_state(g, table, 0, state.data(), state.size())) return say(error, error_capacity, "it did not take its port", -1);
    nodus_headless_set_module_exec_mode(g, table, 3);
    return table;
}

// A table that has others of the top canvas rest while nobody looks at this graph (graph_rest.cpp). `tables` rest; packets from those
// in `by` count as somebody looking (a line each; `by` may be empty).
extern "C" int32_t nodus_headless_rest_unwatched(NodusHeadlessGraph* g, const char* tables, const char* by, char* error, int32_t error_capacity) {
    constexpr const char* name = "rests until watched";
    if (!g || !g->ctx || g->parent) return say(error, error_capacity, "a top canvas rests its tables", -1);
    std::string settings = "nodus graph rest 1\n";
    int32_t count = 0;
    for (const auto& [word, list] : {std::pair{"rest ", tables}, std::pair{"by ", by}}) {
        std::istringstream in(list ? list : "");
        for (std::string l; std::getline(in, l);) {
            if (l.empty()) continue;
            if (module_by_label(g, l) < 0) return say(error, error_capacity, "no table is called \"" + l + "\"", -1);
            settings += word + l + "\n";
            count += word[0] == 'r';
        }
    }
    if (!count) return say(error, error_capacity, "which tables", -1);
    int32_t table = module_by_label(g, name);
    WorkersStand still(g);
    if (table < 0) {
        nodus::link::register_shared_rows(tool_registry_global());
        GP_CanvasModuleDesc d{};
        d.x = 40; d.y = 220 + 180 * (nodus_headless_get_module_count(g) / 6); d.w = 220; d.h = 80;
        std::snprintf(d.label, sizeof(d.label), "%s", name);
        const int32_t hook = nodus_headless_declare_canvas_port(g, "graph_rest", GP_CANVAS_PORT_HOOK, 0), root = nodus_headless_canvas_root_module(g);
        table = nodus_headless_add_module(g, &d);
        const GP_CanvasModuleRowDesc row{1, 0, 0, 1, "nodus.graph.rest"};
        if (table < 0 || hook < 0 || !nodus_headless_set_module_rows(g, table, &row, 1)) return say(error, error_capacity, "its table could not be laid", -1);
        NodusHeadlessFifoConfig fifo{};
        fifo.token_bytes = 8; fifo.slots = 4; fifo.type_id = nodus_headless_abstract_tensor_type_id(); fifo.layout = 2; fifo.dtype = 16;
        for (const GP_CanvasEdgeDesc cable : {GP_CanvasEdgeDesc{table, kRowPorts + 1, root, hook}, GP_CanvasEdgeDesc{root, hook, table, kRowPorts}}) {
            const int32_t edge = nodus_headless_add_edge(g, &cable, 0);
            if (edge < 0 || !nodus_headless_configure_edge_fifo(g, edge, &fifo)) return say(error, error_capacity, "it could not be cabled to its canvas", -1);
        }
        nodus_headless_set_port_empty(g, table, kRowPorts, nodus::kPortEmptySkip);
        nodus_headless_set_module_free_clock(g, table, 100000);          // ten times a second, and never on the tick
    }
    const uint64_t n = settings.size();
    std::vector<uint8_t> state(8 + settings.size());
    std::memcpy(state.data(), &n, 8);
    std::memcpy(state.data() + 8, settings.data(), settings.size());
    if (!nodus_headless_set_row_state(g, table, 0, state.data(), state.size())) return say(error, error_capacity, "it did not take its settings", -1);
    nodus_headless_set_module_exec_mode(g, table, 3);
    return table;
}

extern "C" int32_t nodus_headless_resting(NodusHeadlessGraph* g) { return g && g->resting.load(std::memory_order_relaxed) ? 1 : 0; }

extern "C" int32_t nodus_headless_tell_viewer(NodusHeadlessGraph* g, const char* place, const void* come, const void* gone, int32_t bytes,
                                              char* error, int32_t error_capacity) {
    const int32_t table = g && !g->parent ? module_by_label(g, "rests until watched") : -1;
    if (table < 0 || !place || !come || !gone || bytes < 1 || bytes > 4096) return say(error, error_capacity, "a table that rests until watched tells of a viewer", 0);
    WorkersStand still(g);
    size_t n = 0;
    nodus_headless_get_row_state(g, table, 0, nullptr, 0, &n);
    std::vector<uint8_t> state(n);
    if (n < 8 || !nodus_headless_get_row_state(g, table, 0, state.data(), n, &n)) return say(error, error_capacity, "its settings cannot be read", 0);
    std::string all(reinterpret_cast<const char*>(state.data()) + 8, state.size() - 8);
    const bool laid = all.find("\ncome ") != std::string::npos;                // saved with its cable
    const auto line = [&](const char* word, const void* from) {
        all += word;
        for (int32_t i = 0; i < bytes; ++i) { char hex[4]; std::snprintf(hex, sizeof(hex), "%02x", unsigned(static_cast<const uint8_t*>(from)[i])); all += hex; }
        all += '\n';
    };
    if (laid) return 1;
    line("come ", come); line("gone ", gone);
    const uint64_t length = all.size();
    state.resize(8 + all.size());
    std::memcpy(state.data(), &length, 8);
    std::memcpy(state.data() + 8, all.data(), all.size());
    if (!nodus_headless_set_row_state(g, table, 0, state.data(), state.size())) return say(error, error_capacity, "it did not take its settings", 0);
    int32_t kind = 0;
    const std::string pair = "rests until watched.*:viewer > " + std::string(place), fifo = "bytes " + std::to_string(bytes) + " slots 2 empty any";   // it wakes its table, and is never waited for
    return nodus_headless_lay_cable(g, pair.c_str(), fifo.c_str(), &kind, error, error_capacity) >= 0 ? 1 : 0;
}

extern "C" int32_t nodus_headless_fused_units(NodusHeadlessGraph* g) {
    if (!g || !g->ctx) return 0;
    while (g->parent) g = g->parent;
    std::vector<NodusHeadlessGraph*> all;
    canvases_of(g, all);
    int32_t units = 0;
    for (auto* c : all) for (int32_t m = 0, n = nodus_headless_get_module_count(c); m < n; ++m) {
        GP_CanvasModuleRowInfo info{};
        char id[512] = {};
        int32_t paused = 0;
        nodus_headless_get_module_paused(c, m, &paused);
        units += !paused && gp_canvas_get_declared_module_row(c->ctx, m, 0, &info, id, sizeof(id)) >= 0 && std::string(id).rfind("nodus.fused.", 0) == 0;
    }
    return units;
}
extern "C" int32_t nodus_headless_fuse_itself(NodusHeadlessGraph* g, const char* repo, const char* builder, const char* hold, char* error, int32_t error_capacity) {
    if (!g || !g->ctx || g->parent) return say(error, error_capacity, "a top canvas fuses itself", -1);
    if (!repo || !*repo || !builder || !*builder) return say(error, error_capacity, "which checkout, and which row builder", -1);
    std::string why, holds;
    std::istringstream names(hold ? hold : "");
    for (std::string name; std::getline(names, name);) if (!name.empty()) holds += "hold " + name + "\n";
    const std::string settings = std::string("nodus fuse keeper 1\nrepo ") + repo + "\nbuilder " + builder + "\n";
    // Keep the saved policy and pause state. The current host supplies the checkout, builder and held tables.
    if (const int32_t table = module_by_label(g, kKeeperTable); table >= 0) {
        std::istringstream was(keeper_says(g, table));
        std::string policy, held, saved_repo, saved_builder;
        for (std::string line; std::getline(was, line);) {
            if (line.rfind("repo ", 0) == 0) saved_repo = line.substr(5);
            else if (line.rfind("builder ", 0) == 0) saved_builder = line.substr(8);
            else if (line.rfind("hold ", 0) == 0) held += line + "\n";
            else if (line != "nodus fuse keeper 1" && line.rfind("now ", 0) != 0) policy += line + "\n";
        }
        if (saved_repo == repo && saved_builder == builder && held == holds) return table;
        int32_t paused = 0;
        nodus_headless_get_module_paused(g, table, &paused);
        if (lay_keeper(g, settings + policy + holds, why) < 0) return say(error, error_capacity, why, -1);
        if (paused) nodus_headless_set_module_paused(g, table, 1);
        return table;
    }
    const int32_t table = lay_keeper(g, settings + holds, why);
    return table >= 0 ? table : say(error, error_capacity, why, -1);
}

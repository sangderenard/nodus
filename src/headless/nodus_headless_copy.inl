// A whole instance copied. Included by nodus_headless_abi.cpp, after its kits.
//
// The copy is a process of its own, never a canvas inside this one. Its rows are built again from their recorded source
// (a row with no version record is carried as the library it is here, and counted as that), its canvas is this one's as
// it stands when the rows are ready, and it meets this instance over a link of its own on loopback. As a child it is
// started here and ends with this process; otherwise what starts it is written beside it (start.args, one argument a
// line), and whoever runs the host program with those has an independent process that dials in here.
//
// This instance's links, hub offers and contract ports are its own and are not in the copy's canvas
// (nodus_headless_save_file leaves them out while a copy is written). The fixed ports its rows listen on are moved for it
// (--port-shift, contract_listener.h), so it runs beside this one. A row that holds an absolute path in its own state
// takes that with it: such rows are the copy's to be given other settings.
//
// A copy may be of the state alone: the canvas and start.args are written and that is all. No link is hosted for it, no
// key is made and nothing is started; asked for again under the same name, it is written anew (the graph solver, which runs
// it a few ticks at a time).
//
// Request now, read later: the call records the copy and returns. The rows are built on a thread of their own, the
// canvas is written at the first boundary after they are, and nodus_headless_copy_state says how far it has really got.

struct InstanceCopy {
    std::string name, folder, host, repo, builder, link, key_file, extra;
    bool child = false;
    bool state_only = false;
    int32_t port = 0;
    int32_t shift = 0;                                      // what its fixed ports are moved by
    std::vector<std::string> libraries;                     // each library this instance's rows come from
    std::atomic<int32_t> stage{nodus::work::kCopyBuilding}, rows{0}, done{0}, built{0}, pid{0};
    std::atomic<bool> rows_ready{false}, seen{false};
    std::mutex mu;                                          // made, why, heard
    std::vector<std::string> made;                          // the libraries built for it from source
    std::string why, heard;
    std::future<void> building;
    nodus::exec::Child process;
};

namespace {

std::shared_ptr<InstanceCopy> copy_named(NodusHeadlessGraph* top, const std::string& name) {
    for (const auto& c : top->copies) if (c->name == name) return c;
    return nullptr;
}

void refuse_copy(InstanceCopy& c, const std::string& why) {
    { std::lock_guard<std::mutex> lock(c.mu); c.why = why; }
    c.stage = nodus::work::kCopyRefused;
    std::fprintf(stderr, "[copy] %s refused: %s\n", c.name.c_str(), why.c_str());
}

// Each library's source out of its version record, built again under the copy's folder. On its own thread: it reads
// files and Git and runs the row builder, and touches nothing of the graph.
void build_copy_rows(std::shared_ptr<InstanceCopy> c) {
    for (const auto& library : c->libraries) {
        std::string why, said;
        const auto parcel = nodus::work::parcel_of_version(c->repo, nodus::plugin_versions::version_of(library), why);
        const std::string made = parcel.ok() ? nodus::work::build_parcel(parcel, std::filesystem::path(c->folder) / "rows", c->builder, said) : std::string();
        if (!made.empty()) {
            std::lock_guard<std::mutex> lock(c->mu);
            c->made.push_back(made);
            ++c->built;
        }
        else std::fprintf(stderr, "[copy] %s: %s is carried as built here (%s)\n", c->name.c_str(), library.c_str(),
                          parcel.ok() ? "its source did not build" : why.c_str());
        ++c->done;
    }
    c->rows_ready = true;
}

// The host's arguments for the copy: its canvas, the rows built for it (named before the canvas loads, so the canvas's
// own record of where a row came from is not followed for those), and the way back here.
std::vector<std::string> copy_arguments(const InstanceCopy& c) {
    std::vector<std::string> a{"--canvas", (std::filesystem::path(c.folder) / "copy.canvas").generic_string(), "--offscreen"};
    for (const auto& library : c.made) { a.push_back("--row-library"); a.push_back(library); }
    a.push_back("--port-shift");
    a.push_back(std::to_string(c.shift));
    if (!c.state_only) {
        a.push_back("--keep-link");
        a.push_back("home:ws:127.0.0.1:" + std::to_string(c.port) + ":" + c.link + ":" + c.key_file);
        a.push_back("--share-graph");
        a.push_back("home");
    }
    std::istringstream extra(c.extra);
    for (std::string line; std::getline(extra, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) a.push_back(line);
    }
    return a;
}

// With its rows ready: the canvas as it stands now, what starts it, and, for a child, its start.
void write_copy(NodusHeadlessGraph* top, InstanceCopy& c) {
    namespace fs = std::filesystem;
    {
        PolicySuspension held;
        const PolicyTopology tree(top, held);
        for (NodusHeadlessGraph* canvas : tree.canvases) held.hold(canvas);
        if (!held.ok) return;                                // asked again at the next boundary
        top->saving_copy = true;
        const bool saved = nodus_headless_save_file(top, (fs::path(c.folder) / "copy.canvas").generic_string().c_str()) != 0;
        top->saving_copy = false;
        if (!saved) return refuse_copy(c, "its canvas could not be written");
    }
    std::vector<std::string> arguments;
    { std::lock_guard<std::mutex> lock(c.mu); arguments = copy_arguments(c); }
    {
        std::ofstream start(fs::path(c.folder) / "start.args", std::ios::binary);
        for (const auto& a : arguments) start << a << "\n";
        if (!start) return refuse_copy(c, "what starts it could not be written");
    }
    if (!c.child) {
        c.stage = nodus::work::kCopyWritten;
        if (c.state_only) std::fprintf(stderr, "[copy] %s: the state is written\n", c.name.c_str());
        else std::fprintf(stderr, "[copy] %s written: %d of %d libraries built from source; it dials 127.0.0.1:%d when it is started\n",
                     c.name.c_str(), c.built.load(), c.rows.load(), c.port);
        return;
    }
    nodus::exec::Program program;
    program.path = c.host;
    program.arguments = arguments;
    program.working_dir = c.folder;
    std::string why;
    if (!c.process.start(program, why)) return refuse_copy(c, "its process did not start: " + why);
    c.stage = nodus::work::kCopyStarted;
    std::fprintf(stderr, "[copy] %s started as a child: %d of %d libraries built from source\n", c.name.c_str(), c.built.load(), c.rows.load());
}

// Each boundary while there are copies: the one step each is waiting for.
void serve_copies(NodusHeadlessGraph* top) {
    if (top->parent || top->copies.empty()) return;
    for (const auto& held : top->copies) {
        InstanceCopy& c = *held;
        int32_t stage = c.stage;
        if (stage == nodus::work::kCopyRefused || stage == nodus::work::kCopyEnded) continue;
        if (stage == nodus::work::kCopyBuilding) {
            if (c.rows_ready) write_copy(top, c);
            continue;
        }
        if (c.child) {
            // The host says its process id on its ready line; nothing else of what it writes is kept.
            std::string said;
            if (c.process.take(said)) {
                std::lock_guard<std::mutex> lock(c.mu);
                c.heard = (c.heard + said).substr(0, 1 << 16);
                const size_t at = c.heard.find("\"pid\":");
                if (at != std::string::npos && !c.pid) c.pid = int32_t(std::strtol(c.heard.c_str() + at + 6, nullptr, 10));
            }
            if (!c.process.running()) {
                { std::lock_guard<std::mutex> lock(c.mu); c.why = "its process ended"; }
                c.stage = nodus::work::kCopyEnded;
                std::fprintf(stderr, "[copy] %s: its process ended\n", c.name.c_str());
                continue;
            }
        }
        if (stage < nodus::work::kCopyLinked && linked(c.link)) c.stage = stage = nodus::work::kCopyLinked;
        if (stage == nodus::work::kCopyLinked && c.seen) {
            c.stage = nodus::work::kCopySeen;
            std::fprintf(stderr, "[copy] %s is running and its graph is seen here\n", c.name.c_str());
        }
        else if (stage == nodus::work::kCopySeen && !linked(c.link)) { c.seen = false; c.stage = nodus::work::kCopyWritten + (c.child ? 1 : 0); }
    }
}

// The copies, for the timing snapshot: how far each has really got.
void see_copies(NodusHeadlessGraph* top, nodus::canvas_hook::TimingSnapshot& s) {
    if (top->parent) return;
    for (const auto& held : top->copies) {
        InstanceCopy& c = *held;
        nodus::canvas_hook::TimingCopy t;
        t.stage = uint32_t(c.stage.load()); t.libraries = uint32_t(c.rows.load()); t.done = uint32_t(c.done.load()); t.built = uint32_t(c.built.load());
        t.child = c.child ? 1 : 0; t.pid = c.pid; t.name = c.name;
        { std::lock_guard<std::mutex> lock(c.mu); t.said = c.why.substr(0, 400); }
        s.copies.push_back(std::move(t));
    }
}

}  // namespace

// A linked instance's graph came in under this name (take_peer_graph): a copy's, when one is so named.
static void copy_seen(NodusHeadlessGraph* top, const std::string& name) {
    for (const auto& c : top->copies) if (c->name == name) c->seen = true;
}

extern "C" int32_t nodus_headless_copy_instance(NodusHeadlessGraph* g, const char* name, const char* folder, const char* host_program,
                                                const char* repo, const char* row_builder, int32_t child, const char* host_arguments,
                                                char* error, int32_t error_capacity) {
    namespace fs = std::filesystem;
    const auto fail = [&](const std::string& why) {
        if (error && error_capacity > 0) std::snprintf(error, size_t(error_capacity), "%s", why.c_str());
        return 0;
    };
    if (!g || !g->ctx || !name || !folder || !*folder || !repo || !row_builder) return fail("an instance, a name, a folder, the checkout its rows' versions are in, and the row builder");
    if (g->parent) return fail("a copy is of the whole instance: ask its top canvas");
    if (!link_name_ok(name, 40)) return fail("the copy has no usable name");
    if ((child & 1) && (!host_program || !*host_program)) return fail("a child needs the host program to start");
    const bool state_only = (child & 4) != 0;
    if (state_only && (child & 1)) return fail("a copy of the state alone starts nothing");
    if (const auto old = copy_named(g, name)) {
        if (!state_only || !old->state_only || old->stage == nodus::work::kCopyBuilding) return fail("there is a copy of that name already");
        std::erase(g->copies, old);
    }
    auto c = std::make_shared<InstanceCopy>();
    c->name = name;
    c->folder = fs::absolute(fs::path(folder)).generic_string();
    // The copy starts in its own folder, so nothing it is given may be relative to this process's.
    const auto whole = [](const char* path) { return path && *path ? fs::absolute(fs::path(path)).generic_string() : std::string(); };
    c->host = whole(host_program);
    c->repo = whole(repo);
    c->builder = whole(row_builder);
    c->child = (child & 1) != 0;
    c->state_only = state_only;
    c->shift = 1000 * int32_t(g->copies.size() + 1);
    c->extra = host_arguments ? host_arguments : "";
    c->link = std::string("copy.") + name;
    std::error_code e;
    fs::create_directories(fs::path(c->folder) / "rows", e);
    if (!fs::is_directory(fs::path(c->folder) / "rows", e)) return fail("its folder could not be made");
    // The way back here: a link of the copy's own, hosted on loopback, its key in a file only the two of them are told of.
    if (!state_only) {
        c->key_file = (fs::path(c->folder) / "link.key").generic_string();
        uint8_t key[32];
        nodus::link::random_bytes(key, sizeof(key));
        std::ofstream out(c->key_file, std::ios::binary);
        out.write(reinterpret_cast<const char*>(key), sizeof(key));
        if (!out) return fail("its link's key could not be written");
        out.close();
        c->port = nodus_headless_open_link_host(g, c->link.c_str(), c->link.c_str(), 0, 0, c->key_file.c_str());
        if (c->port <= 0) return fail("no link could be hosted for it");
        nodus_headless_view_graph(g, c->link.c_str(), name, 500);      // its graph, when it has joined
    }
    {   // every library a row of any canvas of the tree comes from
        PolicySuspension held;
        const PolicyTopology tree(g, held);
        std::set<std::string> libraries;
        for (NodusHeadlessGraph* canvas : tree.canvases)
            for (int32_t m = 0, tables = nodus_headless_get_module_count(canvas); m < tables; ++m)
                for (int32_t r = 0, rows = nodus_headless_get_module_row_count(canvas, m); r < rows; ++r) {
                    GP_CanvasModuleRowInfo info{};
                    char id[512] = {};
                    if (!nodus_headless_get_module_row(canvas, m, r, &info, id, sizeof(id))) continue;
                    const auto* entry = tool_registry_global().find(tool_registry_global().resolve(id));
                    if (entry && !entry->library_path.empty()) libraries.insert(entry->library_path);
                }
        c->libraries.assign(libraries.begin(), libraries.end());
        c->rows = int32_t(c->libraries.size());
    }
    g->copies.push_back(c);
    if (child & 2) {       // the same computer and the same libraries: nothing to build again
        c->done = c->rows.load();
        c->rows_ready = true;
    }
    else c->building = std::async(std::launch::async, build_copy_rows, c);
    std::fprintf(stderr, "[copy] %s: %d libraries %s, in %s; its link is %s on 127.0.0.1:%d\n", name, c->rows.load(),
                 child & 2 ? "as they are built here" : "to build from source", c->folder.c_str(), c->link.c_str(), c->port);
    return 1;
}

extern "C" int32_t nodus_headless_copy_count(NodusHeadlessGraph* g) { return g ? int32_t(g->copies.size()) : 0; }

extern "C" int32_t nodus_headless_copy_state(NodusHeadlessGraph* g, int32_t index, char* name, int32_t name_capacity, int32_t* out8,
                                             char* said, int32_t said_capacity) {
    if (!g || index < 0 || size_t(index) >= g->copies.size()) return 0;
    InstanceCopy& c = *g->copies[size_t(index)];
    if (name && name_capacity > 0) std::snprintf(name, size_t(name_capacity), "%s", c.name.c_str());
    if (out8) {
        const int32_t state[8] = {c.stage, c.rows, c.done, c.built, c.child ? 1 : 0, c.pid, c.port, c.seen ? 1 : 0};
        std::copy(state, state + 8, out8);
    }
    if (said && said_capacity > 0) {
        std::lock_guard<std::mutex> lock(c.mu);
        std::snprintf(said, size_t(said_capacity), "%s", c.why.c_str());
    }
    return 1;
}

namespace {
// Hook CopyInstance: the answer's value, and what there is to say.
int32_t run_copy_request(NodusHeadlessGraph* g, const nodus::canvas_hook::RequestHead& h, const std::string& text, std::string& said) {
    if (g->parent) { said = "a copy is of the whole instance: ask its top canvas"; return -1; }
    if (h.a == -1) {
        for (int32_t i = 0; i < nodus_headless_copy_count(g); ++i) {
            char name[64] = {}, why[512] = {};
            int32_t s[8] = {};
            nodus_headless_copy_state(g, i, name, sizeof(name), s, why, sizeof(why));
            said += name;
            for (const int32_t v : s) said += " " + std::to_string(v);
            said += std::string(" ") + why + "\n";
        }
        return nodus_headless_copy_count(g);
    }
    std::vector<std::string> line;
    std::string rest;
    std::istringstream in(text);
    for (std::string l; std::getline(in, l);) if (line.size() < 5) line.push_back(l); else rest += l + "\n";
    if (line.size() < 5 || h.data_bytes) { said = "a name, a folder, the checkout, the row builder and the host program, a line each"; return -1; }
    char why[1024] = {};
    if (nodus_headless_copy_instance(g, line[0].c_str(), line[1].c_str(), line[4].c_str(), line[2].c_str(), line[3].c_str(),
                                     (h.a == 1 ? 1 : 0) | (h.b == 1 || h.b == 2 ? 2 : 0) | (h.b == 2 ? 4 : 0), rest.c_str(), why, sizeof(why))) return 1;
    said = why;
    return -1;
}
}  // namespace

extern "C" int32_t nodus_headless_load_row_library(const char* path, char* out_id, int32_t out_id_capacity) {
    char made[1024] = {};
    if (!path || !gp_plugin_load_from_path(path, made, sizeof(made))) return 0;
    if (out_id && out_id_capacity > 0) std::snprintf(out_id, size_t(out_id_capacity), "%s", made);
    return 1;
}

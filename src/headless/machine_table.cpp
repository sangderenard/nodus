// machine_table.cpp -- a machine as one stateful table (include/machine_table.h).
#include "machine_table.h"

#include "cpu_fabric_dispatch_tool.h"
#include "law_feed_tools.h"
#include "tool_registry.h"
#include "turing_product_adopter.h"
#include "value_types.h"

#include <cstring>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>

namespace nodus::machine {
namespace {

using nodus::gpu::kLawFeedWriteMagic;
using nodus::gpu::kLawFeedReadMagic;
using nodus::gpu::kLawFeedPreviousMagic;   // law_feed_tools.h

bool refuse(std::string* error, const std::string& why) {
    if (error) *error = why;
    return false;
}

// The tool id each adopted row tool's receipt was loaded as, once per process.
std::mutex adopted_mutex;
std::string adoption_root;   // set_adoption_library; empty: the product's own folder
std::map<std::string, std::string> adopted;

}  // namespace

std::string adopted_tool(const std::string& receipt) {
    std::lock_guard<std::mutex> lock(adopted_mutex);
    auto it = adopted.find(receipt);
    return it == adopted.end() ? std::string() : it->second;
}

// Adopt a row tool product: its wrapper generated and built into the product's own module_library, then loaded.
bool adopt_row_tool(const std::string& receipt, std::string* error) {
    if (!adopted_tool(receipt).empty()) return true;
#ifdef NODUS_REPO_ROOT
    const std::string nodus_root = NODUS_REPO_ROOT;
#else
    const std::string nodus_root;
#endif
    if (nodus_root.empty()) return refuse(error, receipt + ": this program was built without NODUS_REPO_ROOT, so it adopts no row tool");
    std::string library = (std::filesystem::path(receipt).parent_path() / "module_library").string();
    {
        std::lock_guard<std::mutex> lock(adopted_mutex);
        if (!adoption_root.empty()) {
            std::ifstream in(receipt, std::ios::binary);
            const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            uint64_t h = 1469598103934665603ull;
            for (unsigned char ch : bytes) { h ^= ch; h *= 1099511628211ull; }
            char name[17];
            std::snprintf(name, sizeof(name), "%016llx", static_cast<unsigned long long>(h));
            library = (std::filesystem::path(adoption_root) / name / "module_library").string();
        }
    }
    GP_TuringProductAdoptionReport report{};
    char id[1024] = {}, staged[4096] = {};
    if (!gp_turing_product_adopt_and_load(receipt.c_str(), nodus_root.c_str(), library.c_str(), &report, id,
                                          sizeof(id), staged, sizeof(staged)))
        return refuse(error, receipt + ": adoption failed (receipt " + std::to_string(report.receipt_validated) +
                                 ", wrapper " + std::to_string(report.wrapper_imported) + ", built and loaded " +
                                 std::to_string(report.plugin_loaded) + ")");
    std::lock_guard<std::mutex> lock(adopted_mutex);
    adopted[receipt] = id;
    return true;
}

// A row tool's saved state: the (column, field) pairs its `bind` lines give (the wrapper's object mode, 'NBOF').
std::vector<std::uint8_t> tool_fields(const std::map<std::string, std::string>& bind) {
    MemoryOutputArchive out;
    auto u32 = [&](std::uint32_t v) { out.write(&v, sizeof(v)); };
    auto str = [&](const std::string& v) { u32(static_cast<std::uint32_t>(v.size())); out.write(v.data(), v.size()); };
    u32(0x464F424Eu);
    u32(static_cast<std::uint32_t>(bind.size()));
    for (const auto& [column, field] : bind) { str(column); str(field); }
    return out.bytes;
}

namespace {
std::vector<std::string> lines_of(const std::string& path) {
    std::ifstream in(path);
    std::vector<std::string> lines;
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line);
    }
    return lines;
}

bool read_stage(LawStage& st, std::string* error) {
    const auto lines = lines_of(st.manifest);
    if (lines.empty() || lines[0].rfind("nodus.cpu-law-row.v1", 0) != 0)
        return refuse(error, "not a CPU law row manifest: " + st.manifest);
    for (const auto& line : lines) {
        std::istringstream s(line);
        std::string key;
        if (!(s >> key)) continue;
        if (key == "law") s >> st.name;
        else if (key == "dll") {
            std::getline(s >> std::ws, st.dll);
            if (st.dll.starts_with("./"))
                st.dll = (std::filesystem::path(st.manifest).parent_path() / st.dll).lexically_normal().string();
        }
        else if (key == "entry") s >> st.entry;
        else if (key == "input" || key == "output") {
            std::uint32_t feed = 0;
            LawColumn c;
            if (!(s >> c.buffer >> feed >> c.name >> c.role)) return refuse(error, st.manifest + ": " + line);
            (key == "input" ? st.inputs : st.outputs).push_back(c);
        } else if (key == "state") {
            std::uint32_t from = 0, to = 0;
            if (!(s >> from >> to)) return refuse(error, st.manifest + ": " + line);
            st.state.push_back({from, to});
        }
    }
    if (st.dll.empty() || st.entry.empty() || st.outputs.empty()) return refuse(error, st.manifest + ": incomplete");
    return true;
}

struct Rows {
    nodus::gpu::LawFeedSettings write, read, previous;
    std::vector<nodus::gpu::CpuLawSettings> laws;
};

Rows rows_of(const MachineTable& table) {
    Rows r;
    const std::string prefix = "nodus.machine." + table.machine;
    const auto S = static_cast<std::uint32_t>(table.frame);
    r.write = {prefix + ".feed.write", 0, 0, 1, S, {}, {}};
    for (const auto& [socket, field] : table.inputs) r.write.columns.push_back(field);
    r.read = {prefix + ".feed.read", 0, 0, 1, S, {}, {}};
    for (const auto& [name, field] : table.outputs) r.read.columns.push_back(field);
    r.previous = {prefix + ".feed.previous", 0, 0, 1, S, {}, {}};
    for (const auto& [field, of] : table.previous) {
        r.previous.columns.push_back(field);
        r.previous.columns.push_back(of);
    }
    for (const auto& st : table.stages) {
        if (!st.receipt.empty() || st.socketed) continue;   // a row tool or a chip socket: not a law row
        nodus::gpu::CpuLawSettings law;
        law.id = prefix + "." + st.name;
        law.dll = st.dll;
        law.entry = st.entry;
        law.batch = st.batch;
        law.steps = st.steps;
        law.layout = {};
        law.layout.kind = nodus::gpu::CpuLawLayout::Kind::Law;
        auto field = [&](const std::string& column) {
            auto it = st.bind.find(column);
            return it == st.bind.end() ? column : it->second;
        };
        for (const auto& c : st.inputs) {
            law.layout.inputs.push_back(c.buffer);
            law.columns.push_back(field(c.name));
            if (c.role == "sample") law.layout.per_sample.push_back(c.buffer);
        }
        for (const auto& c : st.outputs) {
            law.layout.outputs.push_back(c.buffer);
            law.columns.push_back(c.name);
            law.layout.per_sample.push_back(c.buffer);
        }
        law.layout.state = st.state;
        law.lookups = st.lookups;
        r.laws.push_back(std::move(law));
    }
    return r;
}

std::vector<std::uint8_t> saved(const ITool& tool) {
    MemoryOutputArchive out;
    tool.serialize(out);
    return out.bytes;
}

}  // namespace

bool read_machine_table(const std::string& path, MachineTable& t, std::string* error) {
    const auto lines = lines_of(path);
    if (lines.empty() || lines[0] != "nodus.machine-table.v1") return refuse(error, "not a machine table: " + path);
    // An explicit ./ keeps a packaged table and its products together when the host moves the package.
    // Existing bare relative paths retain their working-directory interpretation.
    const auto directory = std::filesystem::absolute(path).parent_path();
    const auto resolve = [&](std::string& name) {
        if (name.starts_with("./"))
            name = (directory / std::filesystem::path(name)).lexically_normal().string();
    };
    for (const auto& line : lines) {
        std::istringstream s(line);
        std::string key;
        if (!(s >> key)) continue;
        if (key == "machine") s >> t.machine;
        else if (key == "frame") s >> t.frame;
        else if (key == "class") {
            std::getline(s >> std::ws, t.class_path);
            resolve(t.class_path);
        }
        else if (key == "schedule") {
            std::string period, deadline;   // strtod, so a deadline of none reads as Python writes it ("inf")
            if (!(s >> t.schedule_class >> period >> deadline)) return refuse(error, path + ": " + line);
            t.period_s = std::strtod(period.c_str(), nullptr);
            t.deadline_s = std::strtod(deadline.c_str(), nullptr);
            if (t.period_s < 0 || t.deadline_s < 0 ||
                (t.schedule_class != "realtime" && t.schedule_class != "normal" && t.schedule_class != "background"))
                return refuse(error, path + ": " + line);
        }
        else if (key == "stage") {
            LawStage st;
            if (!(s >> st.run >> st.steps >> st.batch) || !std::getline(s >> std::ws, st.manifest))
                return refuse(error, path + ": " + line);
            resolve(st.manifest);
            if (!read_stage(st, error)) return false;
            t.stages.push_back(std::move(st));
        } else if (key == "socket") {
            LawStage st;
            if (!(s >> st.name)) return refuse(error,path + ": " + line);
            st.socketed = true;
            t.stages.push_back(std::move(st));
        } else if (key == "tool") {
            // tool <name> <receipt>: a compiled row tool, adopted when the rows are registered
            LawStage st;
            if (!(s >> st.name) || !std::getline(s >> std::ws, st.receipt) || st.receipt.empty())
                return refuse(error, path + ": " + line);
            resolve(st.receipt);
            if (!std::filesystem::is_regular_file(st.receipt)) return refuse(error, path + ": no receipt " + st.receipt);
            t.stages.push_back(std::move(st));
        } else if (key == "bind") {
            std::string stage, column, field;
            if (!(s >> stage >> column >> field)) return refuse(error, path + ": " + line);
            auto it = std::find_if(t.stages.begin(), t.stages.end(), [&](const LawStage& st) { return st.name == stage; });
            if (it == t.stages.end()) return refuse(error, path + ": bind of an unknown stage: " + line);
            it->bind[column] = field;
        } else if (key == "lookup") {
            std::string stage, kind;
            nodus::gpu::CpuLawLookup l;
            if (!(s >> stage >> kind >> l.target >> l.medium)) return refuse(error, path + ": " + line);
            if (kind == "image") {
                l.kind = nodus::gpu::CpuLawLookup::Kind::Image;
                l.at.resize(2);
                l.grid.resize(2);
                if (!(s >> l.channel >> l.at[0] >> l.at[1] >> l.grid[0] >> l.grid[1]))
                    return refuse(error, path + ": " + line);
            } else if (kind == "audio") {
                l.kind = nodus::gpu::CpuLawLookup::Kind::Audio;
                l.at.resize(1);
                if (!(s >> l.channel >> l.at[0] >> l.rate)) return refuse(error, path + ": " + line);
            } else return refuse(error, path + ": a lookup of a " + kind + " medium");
            auto it = std::find_if(t.stages.begin(), t.stages.end(), [&](const LawStage& st) { return st.name == stage; });
            if (it == t.stages.end()) return refuse(error, path + ": lookup on an unknown stage: " + line);
            it->lookups.push_back(std::move(l));
        } else if (key == "input" || key == "output" || key == "previous") {
            std::string a, b;
            if (!(s >> a >> b)) return refuse(error, path + ": " + line);
            (key == "input" ? t.inputs : key == "output" ? t.outputs : t.previous).push_back({a, b});
        } else if (key == "delayed") {
            std::string socket;
            int frames = 0;
            if (!(s >> socket >> frames) || frames < 1) return refuse(error, path + ": " + line);
            t.delayed[socket] = frames;
        } else if (key == "value") {
            std::string name, text;
            if (!(s >> name >> text)) return refuse(error, path + ": " + line);
            t.values[name] = std::strtod(text.c_str(), nullptr);
        } else if (key == "values") {
            std::string name, text;
            if (!(s >> name)) return refuse(error, path + ": " + line);
            auto& list = t.vectors[name];
            while (s >> text) list.push_back(std::strtod(text.c_str(), nullptr));
            if (list.empty()) return refuse(error, path + ": no values: " + line);
        }
    }
    if (!t.frame || t.class_path.empty() || t.stages.empty() || t.outputs.empty())
        return refuse(error, path + ": incomplete machine table");
    for (const auto& line : lines_of(t.class_path)) t.class_text += line + "\n";
    if (t.class_text.empty()) return refuse(error, "no class at " + t.class_path);
    return true;
}

bool register_machine_rows(const MachineTable& table, std::string* error) {
    if (std::any_of(table.stages.begin(),table.stages.end(),[](const auto& stage) { return stage.socketed; }))
        return refuse(error,table.machine + ": use its chip socket to bind the installed row");
    auto& registry = tool_registry_global();
    const Rows r = rows_of(table);
    if (!nodus::gpu::register_law_feed_write(registry, r.write) || !nodus::gpu::register_law_feed_read(registry, r.read) ||
        (!r.previous.columns.empty() && !nodus::gpu::register_law_feed_previous(registry, r.previous)))
        return refuse(error, table.machine + ": the feed rows");
    for (const auto& law : r.laws)
        if (!nodus::gpu::register_cpu_law_row(registry, law)) return refuse(error, table.machine + ": law row " + law.id);
    for (const auto& st : table.stages)
        if (!st.receipt.empty() && !adopt_row_tool(st.receipt, error)) return false;
    return true;
}

// A table's `values` lines into their fields, value by value (at most the field's count).
static void write_vectors(NodusHeadlessGraph* graph, int32_t t, const MachineTable& table) {
    for (const auto& [name, list] : table.vectors) {
        std::uint64_t count = 0;
        auto* f = static_cast<double*>(nodus_headless_module_object_field(graph, t, name.c_str(), &count, nullptr));
        if (f) std::copy(list.begin(), list.begin() + static_cast<std::ptrdiff_t>(std::min<std::uint64_t>(count, list.size())), f);
    }
}

static void write_values(NodusHeadlessGraph* graph, int32_t t, const MachineTable& table,
                         const std::map<std::string, double>& overrides) {
    auto values = table.values;
    for (const auto& [name,value] : overrides) values[name] = value;
    for (const auto& [name,value] : values) {
        std::uint64_t count = 0;
        auto* field = static_cast<double*>(nodus_headless_module_object_field(graph,t,name.c_str(),&count,nullptr));
        if (field) std::fill(field,field+count,value);
    }
    write_vectors(graph,t,table);
}

// A socketed table's rows: an Input row per input socket, feed write, the fitted chip (no row while the socket is
// empty), feed read, an Output row per output. The contacts are the same with and without a chip, so the cables on
// them stay: an empty socket passes each packet through its fields untouched by any law.
static bool set_socket_rows(NodusHeadlessGraph* graph, int32_t module, const MachineTable& table,
                            const std::string& chip, std::string* error) {
    const Rows r = rows_of(table);
    auto& registry = tool_registry_global();
    if ((!registry.find(r.write.id) && !nodus::gpu::register_law_feed_write(registry, r.write)) ||
        (!registry.find(r.read.id) && !nodus::gpu::register_law_feed_read(registry, r.read)))
        return refuse(error, table.machine + ": the socket's feed rows");
    std::vector<GP_CanvasModuleRowDesc> rows;
    for (std::size_t k = 0; k < table.inputs.size(); ++k) rows.push_back({0, 0, 1, 0, nullptr});
    const int write_row = static_cast<int>(rows.size());
    rows.push_back({1, 0, 0, 1, r.write.id.c_str()});
    const int chip_row = chip.empty() ? -1 : static_cast<int>(rows.size());
    if (chip_row >= 0) rows.push_back({1, 0, 0, 1, chip.c_str()});
    const int read_row = static_cast<int>(rows.size());
    rows.push_back({1, 0, 0, 1, r.read.id.c_str()});
    for (std::size_t k = 0; k < table.outputs.size(); ++k) rows.push_back({2, 0, 1, 0, nullptr});
    if (!nodus_headless_set_module_rows(graph, module, rows.data(), static_cast<int>(rows.size())))
        return refuse(error, table.machine + ": the socket's rows");
    MemoryOutputArchive w, rd;
    if (!nodus::gpu::law_feed_serialize(w, kLawFeedWriteMagic, r.write) ||
        !nodus::gpu::law_feed_serialize(rd, kLawFeedReadMagic, r.read) ||
        !nodus_headless_set_row_state(graph, module, write_row, w.bytes.data(), w.bytes.size()) ||
        !nodus_headless_set_row_state(graph, module, read_row, rd.bytes.data(), rd.bytes.size()))
        return refuse(error, table.machine + ": the socket's feed row settings");
    const auto& bind = table.stages.front().bind;
    if (chip_row >= 0 && !bind.empty()) {
        const auto bytes = tool_fields(bind);
        if (!nodus_headless_set_row_state(graph, module, chip_row, bytes.data(), bytes.size()))
            return refuse(error, table.machine + ": chip pin binding failed");
    }
    return true;
}

static int32_t add_socket(NodusHeadlessGraph* graph, const MachineTable& table, const std::string& label,
                          bool cabled, std::string* error) {
    if (table.stages.size() != 1 || !table.stages.front().socketed)
        return refuse(error,label + ": expected one chip socket"), -1;
    GP_CanvasModuleDesc desc{};
    desc.w = 520;
    desc.h = 720;
    std::snprintf(desc.label,sizeof(desc.label),"%s",label.c_str());
    const auto t = nodus_headless_add_module(graph,&desc);
    if (t < 0 || !nodus_headless_set_module_class(graph,t,table.class_text.c_str()) ||
        !(cabled ? set_socket_rows(graph,t,table,{},error) : nodus_headless_set_module_rows(graph,t,nullptr,0) != 0) ||
        !nodus_headless_set_module_stack_contract(graph,t,1) ||
        (cabled && !nodus_headless_set_module_empty_input(graph,t,1)))
        return refuse(error,label + ": cannot instantiate the socketed table"), -1;
    write_values(graph,t,table,{});
    return t;
}

int32_t add_socketed_machine_table(NodusHeadlessGraph* graph, const MachineTable& table,
                                   const std::string& label, std::string* error) {
    return add_socket(graph,table,label,false,error);
}

// A cable's FIFO: the host's, with what the cable's contract names in place of it.
static NodusHeadlessFifoConfig cable_fifo_of(const MachineBench::Cable& c, NodusHeadlessFifoConfig fifo) {
    const auto& k = c.contract;
    if (k.given & NODUS_CABLE_BYTES) fifo.token_bytes = k.fifo.token_bytes;
    if (k.given & NODUS_CABLE_SLOTS) fifo.slots = k.fifo.slots;
    fifo.top_k = (k.given & NODUS_CABLE_KEEP) ? k.fifo.top_k : 0;
    if (k.given & NODUS_CABLE_TYPE) fifo.type_id = k.fifo.type_id;
    if (k.given & NODUS_CABLE_LAYOUT) fifo.layout = k.fifo.layout;
    if (k.given & NODUS_CABLE_DTYPE) fifo.dtype = k.fifo.dtype;
    if (k.given & NODUS_CABLE_BACKEND) fifo.backend_type = k.fifo.backend_type;
    return fifo;
}

int32_t add_cabled_machine_socket(NodusHeadlessGraph* graph, const MachineTable& table,
                                  const std::string& label, std::string* error) {
    return add_socket(graph,table,label,true,error);
}

// A cabled socket has its feed write row whether or not a chip is fitted; a bare one never has it.
static bool cabled_socket(NodusHeadlessGraph* graph, int32_t module, const MachineTable& table) {
    const std::string write = rows_of(table).write.id;
    const int32_t count = nodus_headless_get_module_row_count(graph,module);
    for (int32_t row = 0; row < count; ++row) {
        GP_CanvasModuleRowInfo info{};
        char id[1024]{};
        if (nodus_headless_get_module_row(graph,module,row,&info,id,sizeof(id)) && write == id) return true;
    }
    return false;
}

static bool set_bare_socket_rows(NodusHeadlessGraph* graph, int32_t module, const MachineTable& table,
                                 const std::string& tool, const std::vector<std::string>& gates, std::string* error) {
    std::vector<GP_CanvasModuleRowDesc> rows;
    for (const auto& gate : gates) rows.push_back({1,0,0,1,gate.c_str()});
    const int chip_row = tool.empty() ? -1 : static_cast<int>(rows.size());
    if (chip_row >= 0) rows.push_back({1,0,0,1,tool.c_str()});
    if (!nodus_headless_set_module_rows(graph,module,rows.empty() ? nullptr : rows.data(),static_cast<int32_t>(rows.size())))
        return refuse(error,table.machine + ": cannot bind the adopted chip");
    const auto& bind = table.stages.front().bind;
    if (chip_row >= 0 && !bind.empty()) {
        const auto bytes = tool_fields(bind);
        if (!nodus_headless_set_row_state(graph,module,chip_row,bytes.data(),bytes.size())) {
            rows.pop_back();
            nodus_headless_set_module_rows(graph,module,rows.empty() ? nullptr : rows.data(),static_cast<int32_t>(rows.size()));
            return refuse(error,table.machine + ": chip pin binding failed");
        }
    }
    return true;
}

bool bind_machine_socket_tool(NodusHeadlessGraph* graph, int32_t module, const MachineTable& table,
                              const std::string& tool, std::string* error) {
    if (table.stages.size() != 1 || !table.stages.front().socketed)
        return refuse(error,table.machine + ": expected one chip socket");
    // A cabled socket has its feed rows and contacts whether or not a chip is fitted; a bare one only its chip.
    if (cabled_socket(graph,module,table)) {
        if (set_socket_rows(graph,module,table,tool,error)) return true;
        set_socket_rows(graph,module,table,{},nullptr);
        return false;
    }
    return set_bare_socket_rows(graph,module,table,tool,{},error);
}

bool bind_machine_socket_gated(NodusHeadlessGraph* graph, int32_t module, const MachineTable& table,
                               const std::string& tool, const std::vector<std::string>& gates, std::string* error) {
    if (table.stages.size() != 1 || !table.stages.front().socketed)
        return refuse(error,table.machine + ": expected one chip socket");
    if (cabled_socket(graph,module,table)) return refuse(error,table.machine + ": gates go on a bare socket");
    return set_bare_socket_rows(graph,module,table,tool,gates,error);
}

bool bind_machine_socket(NodusHeadlessGraph* graph, int32_t module, const MachineTable& table,
                         const std::string& receipt, std::string* error) {
    if (receipt.empty()) return bind_machine_socket_tool(graph,module,table,{},error);
    char id[1024]{};
    if (!gp_turing_product_loaded_tool(receipt.c_str(),id,sizeof(id)))
        return refuse(error,receipt + ": no adopted chip in this process");
    return bind_machine_socket_tool(graph,module,table,id,error);
}

void set_adoption_library(const std::string& root) {
    std::lock_guard<std::mutex> lock(adopted_mutex);
    adoption_root = root;
}

int32_t add_machine_table(NodusHeadlessGraph* graph, const MachineTable& table, const std::string& label,
                          const std::map<std::string, double>& values, std::string* error) {
    if (std::any_of(table.stages.begin(),table.stages.end(),[](const auto& stage) { return stage.socketed; }))
        return refuse(error,label + ": use the socketed table entry"), -1;
    const Rows r = rows_of(table);
    GP_CanvasModuleDesc desc{};
    desc.w = 520;
    desc.h = 720;
    std::snprintf(desc.label, sizeof(desc.label), "%s", label.c_str());
    const int32_t t = nodus_headless_add_module(graph, &desc);
    if (t < 0) return refuse(error, label + ": add the table"), -1;
    std::vector<GP_CanvasModuleRowDesc> rows;
    for (std::size_t k = 0; k < table.inputs.size(); ++k) rows.push_back({0, 0, 1, 0, nullptr});
    const int write_row = static_cast<int>(rows.size());
    rows.push_back({1, 0, 0, 1, r.write.id.c_str()});
    const int previous_row = r.previous.columns.empty() ? -1 : static_cast<int>(rows.size());
    if (previous_row >= 0) rows.push_back({1, 0, 0, 1, r.previous.id.c_str()});
    // The stages in the table's order: each law row, or each row tool by the id its adoption loaded it as.
    std::vector<std::string> tool_ids;
    tool_ids.reserve(table.stages.size());
    std::vector<int> law_row, tool_row;
    for (const auto& st : table.stages) {
        if (st.receipt.empty()) {
            law_row.push_back(static_cast<int>(rows.size()));
            rows.push_back({1, 0, 0, 1, r.laws[law_row.size() - 1].id.c_str()});
            continue;
        }
        tool_ids.push_back(adopted_tool(st.receipt));
        if (tool_ids.back().empty()) return refuse(error, label + ": row tool " + st.name + " is not adopted"), -1;
        tool_row.push_back(static_cast<int>(rows.size()));
        rows.push_back({1, 0, 0, 1, tool_ids.back().c_str()});
    }
    const int read_row = static_cast<int>(rows.size());
    rows.push_back({1, 0, 0, 1, r.read.id.c_str()});
    for (std::size_t k = 0; k < table.outputs.size(); ++k) rows.push_back({2, 0, 1, 0, nullptr});
    if (!nodus_headless_set_module_rows(graph, t, rows.data(), static_cast<int>(rows.size())) ||
        !nodus_headless_set_module_stack_contract(graph, t, 1))
        return refuse(error, label + ": the table's rows"), -1;
    if (!nodus_headless_set_module_class(graph, t, table.class_text.c_str()))
        return refuse(error, label + ": the table's class"), -1;
    // Each row's settings from its saved state, as a canvas file carries it (ROW_STATE).
    auto set_state = [&](int row, const std::vector<std::uint8_t>& bytes) {
        return nodus_headless_set_row_state(graph, t, row, bytes.data(), bytes.size()) != 0;
    };
    MemoryOutputArchive w, rd, p;
    if (!nodus::gpu::law_feed_serialize(w, kLawFeedWriteMagic, r.write) ||
        !nodus::gpu::law_feed_serialize(rd, kLawFeedReadMagic, r.read) ||
        !nodus::gpu::law_feed_serialize(p, kLawFeedPreviousMagic, r.previous) || !set_state(write_row, w.bytes) ||
        !set_state(read_row, rd.bytes) || (previous_row >= 0 && !set_state(previous_row, p.bytes)))
        return refuse(error, label + ": feed row settings"), -1;
    for (std::size_t k = 0; k < r.laws.size(); ++k) {
        nodus::gpu::CpuFabricDispatchTool row;
        if (!row.configure(r.laws[k]) || !set_state(law_row[k], saved(row)))
            return refuse(error, label + ": law row settings " + r.laws[k].id), -1;
    }
    std::size_t tool = 0;
    for (const auto& st : table.stages) {
        if (st.receipt.empty()) continue;
        if (!st.bind.empty() && !set_state(tool_row[tool], tool_fields(st.bind)))
            return refuse(error, label + ": row tool fields " + st.name), -1;
        ++tool;
    }
    // The values: the table's own, then the instance's over them, each into every value of its field. A value no
    // stage of this table reads has no field and is skipped.
    write_values(graph,t,table,values);
    return t;
}

int32_t machine_contact(const MachineTable& table, const std::string& socket) {
    for (std::size_t k = 0; k < table.inputs.size(); ++k)
        if (table.inputs[k].first == socket) return static_cast<int32_t>(k);
    for (std::size_t k = 0; k < table.outputs.size(); ++k)
        if (table.outputs[k].first == socket) return static_cast<int32_t>(table.inputs.size() + k);
    return -1;
}

bool read_machine_bench(const std::string& path, MachineBench& b, std::string* error) {
    const auto lines = lines_of(path);
    if (lines.empty() || lines[0] != "nodus.machine-bench.v1") return refuse(error, "not a machine bench: " + path);
    for (const auto& line : lines) {
        std::istringstream s(line);
        std::string key;
        if (!(s >> key)) continue;
        if (key == "bench") s >> b.identity;
        else if (key == "frame") s >> b.frame;
        else if (key == "rate") s >> b.rate;
        else if (key == "machine") {
            MachineBench::Machine m;
            if (!(s >> m.placement >> m.kind) || !std::getline(s >> std::ws, m.table_path))
                return refuse(error, path + ": " + line);
            b.machines.push_back(std::move(m));
        } else if (key == "value") {
            std::string placement, field, text;
            if (!(s >> placement >> field >> text)) return refuse(error, path + ": " + line);
            auto it = std::find_if(b.machines.begin(), b.machines.end(),
                                   [&](const MachineBench::Machine& m) { return m.placement == placement; });
            if (it == b.machines.end()) return refuse(error, path + ": a value of an unknown machine: " + line);
            it->values[field] = std::strtod(text.c_str(), nullptr);
        } else if (key == "medium") {
            MachineBench::Medium m;
            if (!(s >> m.placement >> m.field >> m.kind) || !std::getline(s >> std::ws, m.path))
                return refuse(error, path + ": " + line);
            b.media.push_back(std::move(m));
        } else if (key == "cable") {
            MachineBench::Cable c;
            if (!(s >> c.from >> c.from_socket >> c.to >> c.to_socket)) return refuse(error, path + ": " + line);
            // The rest of the line is the cable's contract.
            std::string rest;
            std::getline(s, rest);
            c.contract.plugged = 1;
            char why[160] = {};
            if (!nodus_cable_contract_parse(rest.c_str(), &c.contract, why, sizeof(why)))
                return refuse(error, path + ": " + why + ": " + line);
            b.cables.push_back(std::move(c));
        } else if (key == "place" || key == "rack") {
            MachineBench::Place p;
            if (!(s >> p.id)) return refuse(error, path + ": " + line);
            s >> p.parent;
            p.rack = key == "rack";
            b.places.push_back(std::move(p));
        } else if (key == "at") {
            std::string placement, place;
            if (!(s >> placement >> place)) return refuse(error, path + ": " + line);
            b.at[placement] = place;
        } else if (key == "chip") {
            std::string placement, chip;
            if (!(s >> placement) || !std::getline(s >> std::ws, chip) || chip.empty())
                return refuse(error, path + ": " + line);
            if (chip.starts_with("./"))
                chip = (std::filesystem::absolute(path).parent_path() / chip).lexically_normal().string();
            b.chips[placement] = chip;
        } else if (key == "port") {
            MachineBench::Port p;
            std::string direction;
            if (!(s >> direction >> p.name >> p.placement >> p.socket) || (direction != "in" && direction != "out"))
                return refuse(error, path + ": " + line);
            p.input = direction == "in";
            b.ports.push_back(std::move(p));
        }
    }
    if (!b.frame || b.machines.empty()) return refuse(error, path + ": incomplete machine bench");
    // Every place's parent is a place named before it, so the places nest in the order they are written.
    for (std::size_t k = 0; k < b.places.size(); ++k) {
        const auto& p = b.places[k];
        const auto named = [&](const std::string& id) {
            return std::find_if(b.places.begin(), b.places.begin() + static_cast<std::ptrdiff_t>(k),
                                [&](const MachineBench::Place& q) { return q.id == id; }) !=
                   b.places.begin() + static_cast<std::ptrdiff_t>(k);
        };
        if (named(p.id)) return refuse(error, path + ": the place " + p.id + " is named twice");
        if (!p.parent.empty() && !named(p.parent))
            return refuse(error, path + ": the place " + p.id + " is in " + p.parent + ", which is not a place before it");
        const auto parent = std::find_if(b.places.begin(), b.places.end(),
                                         [&](const MachineBench::Place& q) { return q.id == p.parent; });
        if (p.rack && parent != b.places.end() && parent->rack)
            return refuse(error, path + ": the rack " + p.id + " is in the rack " + p.parent + ": a rack holds machines");
    }
    for (const auto& [placement, place] : b.at) {
        const auto it = std::find_if(b.places.begin(), b.places.end(),
                                     [&](const MachineBench::Place& p) { return p.id == place; });
        if (it == b.places.end())
            return refuse(error, path + ": " + placement + " stands in " + place + ", which is not a place");
        if (it->rack)
            return refuse(error, path + ": " + placement + " stands in the rack " + place +
                                     ": a machine is a place in a rack, and stands in that place");
    }
    for (const auto& m : b.machines) {
        if (b.kinds.count(m.kind)) continue;
        MachineTable t;
        if (!read_machine_table(m.table_path, t, error)) return false;
        if (t.frame != b.frame) return refuse(error, m.kind + ": its frame is not the bench's");
        b.kinds.emplace(m.kind, std::move(t));
    }
    return true;
}

static bool add_placed_bench(NodusHeadlessGraph* graph, const MachineBench& bench, int32_t exec_mode, int32_t slots,
                             BenchGraph& out, std::string* error);

static bool socket_kind(const MachineTable& table) {
    return table.stages.size() == 1 && table.stages.front().socketed;
}

bool add_machine_bench(NodusHeadlessGraph* graph, const MachineBench& bench, int32_t exec_mode, int32_t slots,
                       BenchGraph& out, std::string* error) {
    if (!bench.places.empty()) return add_placed_bench(graph, bench, exec_mode, slots, out, error);
    // A seeded bench runs in Free only: a scheduled mode subscribes Input at the newest packet, so the silence a cable
    // into a delayed input starts with would be skipped and the loop it closes would starve. Refused before the graph
    // changes (docs/INDEPENDENT_TABLE_MODE.md; turing docs/MACHINE_PRODUCT_CONTRACT.md).
    if (exec_mode != 3) {
        for (const auto& c : bench.cables) {
            for (const auto& m : bench.machines) {
                if (m.placement != c.to) continue;
                const auto kind = bench.kinds.find(m.kind);
                if (kind != bench.kinds.end() && kind->second.delayed.count(c.to_socket))
                    return refuse(error, "a seeded bench runs in Free only (exec mode 3, not " + std::to_string(exec_mode) +
                                             "): the delayed cable " + c.from + "/" + c.from_socket + " > " + c.to + "/" +
                                             c.to_socket);
            }
        }
    }
    for (const auto& [kind, table] : bench.kinds)
        if (!register_machine_rows(table, error)) return false;
    for (const auto& m : bench.machines) {
        const MachineTable& table = bench.kinds.at(m.kind);
        const int32_t t = add_machine_table(graph, table, m.placement, m.values, error);
        if (t < 0) return false;
        if (exec_mode >= 0 && !nodus_headless_set_module_exec_mode(graph, t, exec_mode))
            return refuse(error, m.placement + ": exec mode");
        out.module[m.placement] = t;
    }
    NodusHeadlessFifoConfig fifo{8, slots, 0, nodus_headless_abstract_tensor_type_id(), 2, 16, 0};
    auto kind_of = [&](const std::string& placement) -> const MachineTable* {
        for (const auto& m : bench.machines)
            if (m.placement == placement) return &bench.kinds.at(m.kind);
        return nullptr;
    };
    std::map<std::pair<std::string, std::string>, bool> fed;      // (placement, input socket) a cable reaches
    std::map<std::pair<std::string, std::string>, bool> leaves;   // (placement, output socket) a cable leaves
    for (const auto& c : bench.cables) {
        const MachineTable* a = kind_of(c.from);
        const MachineTable* b = kind_of(c.to);
        if (!a || !b) return refuse(error, "a cable of an unknown machine: " + c.from + " > " + c.to);
        const int32_t ac = machine_contact(*a, c.from_socket), bc = machine_contact(*b, c.to_socket);
        if (ac < static_cast<int32_t>(a->inputs.size()) || bc < 0 || bc >= static_cast<int32_t>(b->inputs.size()))
            return refuse(error, "a cable not from an output to an input: " + c.from + "/" + c.from_socket + " > " + c.to +
                                     "/" + c.to_socket);
        GP_CanvasEdgeDesc d{out.module.at(c.from), ac, out.module.at(c.to), bc};
        const int32_t e = nodus_headless_add_edge(graph, &d, 0);
        const NodusHeadlessFifoConfig cable_fifo = cable_fifo_of(c, fifo);
        if (cable_fifo.top_k > cable_fifo.slots)
            return refuse(error, "the cable " + c.from + "/" + c.from_socket + " > " + c.to + ": keep above its slots");
        if (e < 0 || !nodus_headless_configure_edge_fifo(graph, e, &cable_fifo))
            return refuse(error, "the cable " + c.from + "/" + c.from_socket + " > " + c.to + "/" + c.to_socket);
        if (c.contract.given & NODUS_CABLE_PLUGGED && !c.contract.plugged)
            return refuse(error, "the cable " + c.from + " > " + c.to + ": a cable in one place is always seated");
        {
            NodusCableContract put{};
            put.fifo = cable_fifo;
            put.plugged = 1;
            put.on_change = c.contract.on_change;
            put.sparse = c.contract.sparse;
            put.sparse_accumulate = c.contract.sparse_accumulate;
            put.sparse_threshold = c.contract.sparse_threshold;
            put.order = c.contract.order;
            std::memcpy(put.medium, c.contract.medium, sizeof(put.medium));
            if (!nodus_headless_set_edge_contract(graph, e, &put))
                return refuse(error, "the cable " + c.from + "/" + c.from_socket + " > " + c.to + ": its contract");
        }
        fed[{c.to, c.to_socket}] = true;
        leaves[{c.from, c.from_socket}] = true;
        auto late = b->delayed.find(c.to_socket);
        if (c.contract.given & NODUS_CABLE_DELAY)
            return refuse(error, "the cable " + c.from + " > " + c.to + ": its delay is its input's (the kind's `delayed`)");
        // The cable is declared delayed: a scheduled tick orders the tables without it, so its loop breaks here.
        if (late != b->delayed.end() && late->second > 0 && !nodus_headless_set_edge_delay(graph, e, late->second))
            return refuse(error, "the delayed cable " + c.from + "/" + c.from_socket + " > " + c.to + ": its delay");
        for (int k = 0; late != b->delayed.end() && k < late->second; ++k) {
            const std::uint64_t shape[1] = {b->frame};
            const std::uint64_t h = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
            nodus_tensor_zero(h, 0, 0);
            NodusHeadlessPublishResult res{};
            if (!h || !nodus_headless_publish_edge_token(graph, e, &h, sizeof(h), &res) || !res.accepted) {
                if (h) nodus_tensor_destroy(h);
                return refuse(error, "the delayed cable " + c.from + "/" + c.from_socket + " > " + c.to + "/" +
                                         c.to_socket + " could not start with its silence");
            }
            out.primed.push_back(h);
        }
    }
    for (const auto& m : bench.machines) {
        const MachineTable& table = bench.kinds.at(m.kind);
        const int32_t t = out.module.at(m.placement);
        for (std::size_t k = 0; k < table.inputs.size(); ++k) {
            if (fed.count({m.placement, table.inputs[k].first})) continue;
            const std::string name = m.placement + "/" + table.inputs[k].first;
            if (!nodus_headless_declare_input_port_ex(graph, name.c_str(), t, static_cast<int32_t>(k), &fifo))
                return refuse(error, "the input port " + name);
            out.inputs.push_back(name);
        }
        // Every output no cable leaves is an output port: an output row with nothing to deliver to would leave its
        // packet on the table's stack for the next output row to take, so each must have somewhere to go. The host
        // reads the ones it uses (the screen's landings, the speakers) and drains the rest.
        for (std::size_t k = 0; k < table.outputs.size(); ++k) {
            const std::string& o = table.outputs[k].first;
            if (leaves.count({m.placement, o})) continue;
            const std::string name = m.placement + "/" + o;
            if (!nodus_headless_declare_output_port_ex(graph, name.c_str(), t,
                                                       static_cast<int32_t>(table.inputs.size() + k), &fifo, 1))
                return refuse(error, "the output port " + name);
            out.outputs.push_back(name);
        }
    }
    return true;
}

// A bench with places. Each place is a canvas held by a canvas row of its parent's canvas; each machine is a table in
// its place's canvas; a cable is an edge in every canvas it passes through, joined at canvas ports.
static bool add_placed_bench(NodusHeadlessGraph* graph, const MachineBench& bench, int32_t exec_mode, int32_t slots,
                             BenchGraph& out, std::string* error) {
    struct Canvas {
        NodusHeadlessGraph* graph = nullptr;
        std::string parent;       // the place holding it; "" the bench's own graph
        int32_t holder = -1;      // its canvas row's table in the parent's canvas
        int depth = 0;
        int32_t row = 0;          // its canvas row in that table (a rack's machine: its row in the rack)
    };
    std::map<std::string, Canvas> canvases;   // "" is the bench's own graph
    canvases[""] = {graph, "", -1, 0, 0};
    struct Rack { std::string parent; int32_t table = -1, next = 2; };   // machines from row 2: RING IN, unpack first
    std::map<std::string, Rack> racks;
    for (const auto& p : bench.places) {
        if (p.rack) {
            Canvas& up = canvases.at(p.parent);
            const auto machines = std::count_if(bench.places.begin(), bench.places.end(),
                                                [&](const MachineBench::Place& q) { return q.parent == p.id; });
            const int32_t table = nodus_headless_add_rack(up.graph, p.id.c_str(), static_cast<int32_t>(machines),
                                                          "stack_unpack", "nodus.canvas_row", "stack_pack");
            if (table < 0)
                return refuse(error, "the rack " + p.id + ": its table (are stack_unpack, nodus.canvas_row and stack_pack "
                                     "registered?)");
            racks[p.id] = {p.parent, table, 2};
            continue;
        }
        static constexpr char empty[] = "CANVAS V4\n1280 720 48\nOFFSET 0 0\n";
        MemoryOutputArchive state;
        const std::uint32_t head[2] = {0x3152434E, 1};
        const std::uint64_t bytes = sizeof(empty) - 1;
        if (const auto rack = racks.find(p.parent); rack != racks.end()) {
            // A machine in a rack: one of the rack table's canvas rows, in the order the rack's places are written.
            Canvas& up = canvases.at(rack->second.parent);
            const int32_t row = rack->second.next++;
            if (!state.write(head, sizeof(head)) || !state.write(&bytes, sizeof(bytes)) || !state.write(empty, bytes) ||
                !nodus_headless_set_row_state(up.graph, rack->second.table, row, state.bytes.data(), state.bytes.size()))
                return refuse(error, "the machine " + p.id + " in the rack " + p.parent + ": its canvas row");
            auto* child = nodus_headless_row_canvas(up.graph, rack->second.table, row);
            if (!child) return refuse(error, "the machine " + p.id + ": no canvas");
            canvases[p.id] = {child, rack->second.parent, rack->second.table, up.depth + 1, row};
            out.place[p.id] = child;
            continue;
        }
        Canvas& up = canvases.at(p.parent);
        GP_CanvasModuleDesc desc{};
        desc.w = 420;
        desc.h = 320;
        std::snprintf(desc.label, sizeof(desc.label), "%s", p.id.c_str());
        const int32_t holder = nodus_headless_add_module(up.graph, &desc);
        const int32_t row = holder < 0 ? -1 : nodus_headless_bind_plugin_tool(up.graph, holder, "nodus.canvas_row");
        // The canvas row's saved state: NCR1 v1, then an empty canvas file.
        if (row != 0 || !state.write(head, sizeof(head)) || !state.write(&bytes, sizeof(bytes)) ||
            !state.write(empty, bytes) ||
            !nodus_headless_set_row_state(up.graph, holder, row, state.bytes.data(), state.bytes.size()))
            return refuse(error, "the place " + p.id + ": its canvas row (is nodus.canvas_row registered?)");
        auto* child = nodus_headless_row_canvas(up.graph, holder, row);
        if (!child) return refuse(error, "the place " + p.id + ": no canvas");
        canvases[p.id] = {child, p.parent, holder, up.depth + 1, row};
        out.place[p.id] = child;
    }
    const auto place_of = [&](const std::string& placement) {
        const auto it = bench.at.find(placement);
        return it == bench.at.end() ? std::string() : it->second;
    };
    const auto kind_of = [&](const std::string& placement) -> const MachineTable* {
        for (const auto& m : bench.machines)
            if (m.placement == placement) return &bench.kinds.at(m.kind);
        return nullptr;
    };
    for (const auto& [kind, table] : bench.kinds)
        if (!socket_kind(table) && !register_machine_rows(table, error)) return false;
    for (const auto& m : bench.machines) {
        const MachineTable& table = bench.kinds.at(m.kind);
        Canvas& c = canvases.at(place_of(m.placement));
        int32_t t = -1;
        if (socket_kind(table)) {
            t = add_cabled_machine_socket(c.graph, table, m.placement, error);
            if (t < 0) return false;
            write_values(c.graph, t, table, m.values);
            const auto chip = bench.chips.find(m.placement);
            if (chip != bench.chips.end()) {
                const bool receipt = chip->second.find('/') != std::string::npos ||
                                     chip->second.find('\\') != std::string::npos;
                if (!(receipt ? bind_machine_socket(c.graph, t, table, chip->second, error)
                              : bind_machine_socket_tool(c.graph, t, table, chip->second, error)))
                    return false;
            }
        } else {
            t = add_machine_table(c.graph, table, m.placement, m.values, error);
            if (t < 0) return false;
        }
        if (exec_mode >= 0 && !nodus_headless_set_module_exec_mode(c.graph, t, exec_mode))
            return refuse(error, m.placement + ": exec mode");
        out.module[m.placement] = t;
        if (c.graph != graph) out.standing[m.placement] = c.graph;
    }
    for (const auto& [placement, chip] : bench.chips) {
        const MachineTable* k = kind_of(placement);
        if (!k || !socket_kind(*k)) return refuse(error, "a chip for " + placement + ", which has no chip socket");
    }

    // The edges, gathered per canvas, then made deepest canvas first: a canvas row takes up the ports of its canvas
    // once the edges inside it are there, and only then are its row ports drawn in its parent.
    struct Edge {
        GP_CanvasEdgeDesc desc{};
        NodusHeadlessFifoConfig fifo{};
        int delay = 0;
        std::uint64_t frame = 0;
        std::string what;
    };
    std::map<std::string, std::vector<Edge>> edges;   // by place
    const NodusHeadlessFifoConfig tensor{8, slots, 0, nodus_headless_abstract_tensor_type_id(), 2, 16, 0};
    struct End { std::string place; int32_t module = -1, contact = -1; };
    // One cable: an edge when both ends stand in one canvas, else one FIFO the two canvases share
    // (nodus_headless_join_wire), whatever places lie between them, with no port on any. Its whole contract goes on it.
    // Those are laid once every canvas's edges are drawn.
    struct Join {
        End from, to;
        NodusHeadlessFifoConfig fifo{};
        int delay = 0;
        std::uint64_t frame = 0;
        std::string name, what;
        const MachineBench::Cable* cable = nullptr;
    };
    std::vector<Join> joins;
    const MachineBench::Cable* routing = nullptr;   // the cable being routed, for its contract
    const auto route = [&](End from, const End& to, const NodusHeadlessFifoConfig& fifo, int delay,
                           std::uint64_t frame, const std::string& name, const std::string& what) {
        if (from.place == to.place)
            edges[to.place].push_back({{from.module, from.contact, to.module, to.contact}, fifo, delay, frame, what});
        else
            joins.push_back({from, to, fifo, delay, frame, name, what, routing});
        return true;
    };

    std::map<std::pair<std::string, std::string>, bool> leaves;
    int wire = 0;
    for (const auto& c : bench.cables) {
        const MachineTable* a = kind_of(c.from);
        const MachineTable* b = kind_of(c.to);
        if (!a || !b) return refuse(error, "a cable of an unknown machine: " + c.from + " > " + c.to);
        const int32_t ac = machine_contact(*a, c.from_socket), bc = machine_contact(*b, c.to_socket);
        if (ac < static_cast<int32_t>(a->inputs.size()) || bc < 0 || bc >= static_cast<int32_t>(b->inputs.size()))
            return refuse(error, "a cable not from an output to an input: " + c.from + "/" + c.from_socket + " > " + c.to +
                                     "/" + c.to_socket);
        const NodusHeadlessFifoConfig fifo = cable_fifo_of(c, tensor);
        if (fifo.top_k > fifo.slots) return refuse(error, "the cable " + c.from + " > " + c.to + ": keep above its slots");
        if (c.contract.given & NODUS_CABLE_DELAY)
            return refuse(error, "the cable " + c.from + " > " + c.to + ": its delay is its input's (the kind's `delayed`)");
        routing = &c;
        const auto late = b->delayed.find(c.to_socket);
        const std::string what = c.from + "/" + c.from_socket + " > " + c.to + "/" + c.to_socket +
                                 (c.contract.medium[0] ? " (" + std::string(c.contract.medium) + ")" : "");
        if (!route({place_of(c.from), out.module.at(c.from), ac}, {place_of(c.to), out.module.at(c.to), bc}, fifo,
                   late == b->delayed.end() ? 0 : late->second, b->frame, "w" + std::to_string(wire++), what))
            return false;
        leaves[{c.from, c.from_socket}] = true;
    }
    // The bench's own ports: host ports on the canvas their machine stands in (nodus_headless_push_token_ex /
    // pull_token on out.port_graph[name]); they pass through no place.
    for (const auto& p : bench.ports) {
        const MachineTable* k = kind_of(p.placement);
        if (!k) return refuse(error, "the port " + p.name + " of an unknown machine " + p.placement);
        const int32_t contact = machine_contact(*k, p.socket);
        if (contact < 0 || p.input != (contact < static_cast<int32_t>(k->inputs.size())))
            return refuse(error, "the port " + p.name + ": " + p.placement + " has no such " +
                                     (p.input ? "input " : "output ") + p.socket);
        out.ports_wanted.push_back({p.name, p.placement, contact, p.input});
        if (!p.input) leaves[{p.placement, p.socket}] = true;
    }

    // Deepest canvas first.
    std::vector<std::string> order;
    for (const auto& [id, _] : canvases) order.push_back(id);
    std::stable_sort(order.begin(), order.end(),
                     [&](const std::string& x, const std::string& y) { return canvases.at(x).depth > canvases.at(y).depth; });
    for (const auto& id : order) {
        Canvas& c = canvases.at(id);
        // The child places' canvas rows take up the ports declared in them, now that their inside edges are drawn.
        for (const auto& [child, k] : canvases)
            if (!child.empty() && k.parent == id && !nodus_headless_row_canvas(c.graph, k.holder, k.row))
                return refuse(error, "the place " + child + ": its canvas row");
        for (const auto& e : edges[id]) {
            const int32_t index = nodus_headless_add_edge(c.graph, &e.desc, 0);
            if (index < 0 || !nodus_headless_configure_edge_fifo(c.graph, index, &e.fifo))
                return refuse(error, "the cable " + e.what + (id.empty() ? "" : " in " + id));
            if (e.delay > 0 && !nodus_headless_set_edge_delay(c.graph, index, e.delay))
                return refuse(error, "the delayed cable " + e.what + ": its delay");
            for (int k = 0; k < e.delay; ++k) {
                const std::uint64_t shape[1] = {e.frame};
                const std::uint64_t h = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
                nodus_tensor_zero(h, 0, 0);
                NodusHeadlessPublishResult res{};
                if (!h || !nodus_headless_publish_edge_token(c.graph, index, &h, sizeof(h), &res) || !res.accepted) {
                    if (h) nodus_tensor_destroy(h);
                    return refuse(error, "the delayed cable " + e.what + " could not start with its silence");
                }
                out.primed.push_back(h);
            }
        }
    }
    for (const auto& w : out.ports_wanted) {
        NodusHeadlessGraph* g = canvases.at(place_of(w.placement)).graph;
        if (!(w.input ? nodus_headless_declare_input_port_ex(g, w.name.c_str(), out.module.at(w.placement), w.contact, &tensor)
                      : nodus_headless_declare_output_port_ex(g, w.name.c_str(), out.module.at(w.placement), w.contact,
                                                              &tensor, 1)))
            return refuse(error, "the port " + w.name);
        out.port_graph[w.name] = g;
        (w.input ? out.inputs : out.outputs).push_back(w.name);
    }
    for (const auto& j : joins) {
        if (j.delay > 0) return refuse(error, "the delayed cable " + j.what + " crosses two places: not yet supported");
        NodusHeadlessGraph* from = canvases.at(j.from.place).graph;
        const int32_t wire = nodus_headless_join_wire(from, j.from.module, j.from.contact, canvases.at(j.to.place).graph,
                                                      j.to.module, j.to.contact, &j.fifo);
        if (wire < 0)
            return refuse(error, "the cable " + j.what + ": crossing " + (j.from.place.empty() ? "the bench" : j.from.place) +
                                     " to " + (j.to.place.empty() ? "the bench" : j.to.place));
        if (j.cable) {
            NodusCableContract put{};
            if (!nodus_headless_get_wire_contract(from, wire, &put)) return refuse(error, "the cable " + j.what + ": its contract");
            const auto& k = j.cable->contract;
            put.on_change = k.on_change;
            put.sparse = k.sparse;
            put.sparse_accumulate = k.sparse_accumulate;
            put.sparse_threshold = k.sparse_threshold;
            put.order = k.order;
            put.plugged = (k.given & NODUS_CABLE_PLUGGED) ? k.plugged : 1;
            std::memcpy(put.medium, k.medium, sizeof(put.medium));
            if (!nodus_headless_set_wire_contract(from, wire, &put))
                return refuse(error, "the cable " + j.what + ": its contract");
        }
        out.wires[j.name] = wire;
    }
    // An output that goes nowhere still needs somewhere to put its packet: a one-packet port of its own canvas that
    // keeps only the newest, so the table never waits on it.
    NodusHeadlessFifoConfig drain = tensor;
    drain.slots = 1;
    drain.top_k = 1;
    for (const auto& m : bench.machines) {
        const MachineTable& table = bench.kinds.at(m.kind);
        NodusHeadlessGraph* g = canvases.at(place_of(m.placement)).graph;
        for (std::size_t k = 0; k < table.outputs.size(); ++k) {
            if (leaves.count({m.placement, table.outputs[k].first})) continue;
            const std::string name = m.placement + "/" + table.outputs[k].first;
            if (!nodus_headless_declare_output_port_ex(g, name.c_str(), out.module.at(m.placement),
                                                       static_cast<int32_t>(table.inputs.size() + k), &drain, 1))
                return refuse(error, "the unplugged output " + name);
        }
    }
    return true;
}

bool start_machine_bench(NodusHeadlessGraph* graph, const MachineBench& bench, BenchGraph& out, std::string* error) {
    if (!bench.places.empty()) return refuse(error, "a bench with places is built with add_machine_bench, not united");
    for (const auto& m : bench.machines) {
        const MachineTable& table = bench.kinds.at(m.kind);
        const auto at = out.module.find(m.placement);
        if (at == out.module.end()) return refuse(error, m.placement + ": no table");
        std::map<std::string, double> all = table.values;
        for (const auto& [name, value] : m.values) all[name] = value;
        for (const auto& [name, value] : all) {
            std::uint64_t count = 0;
            auto* f = static_cast<double*>(nodus_headless_module_object_field(graph, at->second, name.c_str(), &count,
                                                                               nullptr));
            if (f) std::fill(f, f + count, value);
        }
        write_vectors(graph, at->second, table);
    }
    auto kind_of = [&](const std::string& placement) -> const MachineTable* {
        for (const auto& m : bench.machines)
            if (m.placement == placement) return &bench.kinds.at(m.kind);
        return nullptr;
    };
    const int32_t edges = nodus_headless_get_edge_count(graph);
    for (const auto& c : bench.cables) {
        const MachineTable* a = kind_of(c.from);
        const MachineTable* b = kind_of(c.to);
        if (!a || !b) return refuse(error, "a cable of an unknown machine: " + c.from + " > " + c.to);
        const auto late = b->delayed.find(c.to_socket);
        if (late == b->delayed.end() || late->second <= 0) continue;
        const GP_CanvasEdgeDesc want{out.module.at(c.from), machine_contact(*a, c.from_socket), out.module.at(c.to),
                                     machine_contact(*b, c.to_socket)};
        int32_t e = -1;
        for (int32_t k = 0; k < edges && e < 0; ++k) {
            GP_CanvasEdgeDesc d{};
            int32_t type = 0;
            if (nodus_headless_get_edge(graph, k, &d, &type) && d.a_module == want.a_module &&
                d.a_contact_idx == want.a_contact_idx && d.b_module == want.b_module &&
                d.b_contact_idx == want.b_contact_idx)
                e = k;
        }
        if (e < 0) return refuse(error, "no edge for the delayed cable " + c.from + "/" + c.from_socket + " > " + c.to);
        if (!nodus_headless_set_edge_delay(graph, e, late->second))
            return refuse(error, "the delayed cable " + c.from + "/" + c.from_socket + " > " + c.to + ": its delay");
        for (int k = 0; k < late->second; ++k) {
            const std::uint64_t shape[1] = {b->frame};
            const std::uint64_t h = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
            nodus_tensor_zero(h, 0, 0);
            NodusHeadlessPublishResult res{};
            if (!h || !nodus_headless_publish_edge_token(graph, e, &h, sizeof(h), &res) || !res.accepted) {
                if (h) nodus_tensor_destroy(h);
                return refuse(error, "the delayed cable " + c.from + "/" + c.from_socket + " > " + c.to +
                                         " could not start with its silence");
            }
            out.primed.push_back(h);
        }
    }
    return true;
}

}  // namespace nodus::machine

// Load a saved house canvas in a fresh process, as the shell does, and walk it: every canvas a canvas row holds, its
// tables, rows and plugin rows. Rows whose tool the load could not make are reported by the load itself (stderr
// "no registered tool"). Usage: nodus_house_load <house.canvas> [--save=<house.canvas>] [--run=<seconds>]
// --save writes a separate copy. With --run, save the powered house after stopping its scheduler.
// --retain-from and repeated --retain=<table identity>:<field> transfer explicitly named table fields from a
// prior canvas into a newly laid canvas. No graph steps occur, and all class layouts must match before saving.
// --run runs the house on its own clock (60 Hz) for that long, as the shell does: it puts a 1280x720 focused window,
// the clock, the adapter and the input on the shell ports, and takes the frames off shell.display, then reports how
// many frames came, their size, and when the first came. In the second half it holds W with the pointer captured,
// so the walker walks (its physics law runs). Saving a run requires --save and a distinct path.
#include <filesystem>
#include "house/video_profile.h"
#include "house/walk_signals.h"
#include "house/phong_board.h"
#include <cmath>
#include "nodus_headless_abi.h"
#include "table_object.h"
#include "graph_dump.h"
#include "nodus_shell_contract.h"
#include "port_empty.h"
#include "tcp_byte_stream_tool.h"
#include "house/hdr_board.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "../house_build/policy_port.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <cstdio>
#include <map>
#include <memory>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <thread>
#ifdef _WIN32
#include <process.h>
#else
#include <spawn.h>
#include <sys/wait.h>
extern char** environ;
#endif

namespace {
// A build-time state transfer retains only explicitly selected native fields.
// Read and release the old graph before loading the newly laid one.
using Graph = std::unique_ptr<NodusHeadlessGraph,decltype(&nodus_headless_destroy)>;
struct RetainedField { nodus::TableClassField declaration; std::vector<std::uint8_t> bytes; };
struct RetainedTable { nodus::TableClass layout; std::vector<RetainedField> fields; };
using Retention = std::map<std::string,std::set<std::string>>;

Graph load_graph(const std::string& path) {
    Graph graph(nodus_headless_create(),nodus_headless_destroy);
    if(!graph||!nodus_headless_load_file(graph.get(),path.c_str()))throw std::runtime_error("Cannot load "+path);
    return graph;
}

int restore_crossing_inputs(NodusHeadlessGraph* top, const std::string& map) {
    NodusHeadlessGraph* parent = nullptr;
    const int holder = nodus_headless_find_place(top, ("@" + map).c_str(), &parent);
    auto* graph = holder < 0 ? nullptr : nodus_headless_row_canvas(parent, holder, 0);
    if (!graph) throw std::runtime_error("Cannot find the traversal canvas " + map);
    const std::string prefix = map + "/place/";
    std::set<int> places;
    for (int module = 0; module < nodus_headless_get_module_count(graph); ++module) {
        char name[1024]{};
        if (nodus_headless_module_identity(graph, module, name, sizeof(name)) > 0 && std::string_view(name).starts_with(prefix))
            places.insert(module);
    }
    int restored = 0;
    for (int i = 0; i < nodus_headless_get_edge_count(graph); ++i) {
        GP_CanvasEdgeDesc edge{};
        int type = 0;
        if (!nodus_headless_get_edge(graph, i, &edge, &type)) throw std::runtime_error("Cannot read a crossing of " + map);
        if (!places.contains(edge.a_module) || !places.contains(edge.b_module)) continue;
        int empty = 0;
        if (!nodus_headless_get_port_empty(graph, edge.b_module, edge.b_contact_idx, &empty, nullptr))
            throw std::runtime_error("Cannot read a crossing input of " + map);
        if (empty != nodus::kPortEmptyTable) continue;
        // The house lay uses this same policy: entering a room carries a visit, not its clock.
        if (!nodus_headless_set_port_empty(graph, edge.b_module, edge.b_contact_idx, nodus::kPortEmptySkip))
            throw std::runtime_error("Cannot restore a crossing input of " + map);
        ++restored;
    }
    return restored;
}

int retarget_device_peer(NodusHeadlessGraph* graph, const int shift) {
    int retargeted = 0;
    for (int module = 0; module < nodus_headless_get_module_count(graph); ++module) {
        for (int row = 0; row < nodus_headless_get_module_row_count(graph, module); ++row) {
            GP_CanvasModuleRowInfo info{};
            char id[512]{};
            if (!nodus_headless_get_module_row(graph, module, row, &info, id, sizeof(id))) continue;
            const std::string_view tool(id);
            if (tool != "tcp_byte_stream" && !tool.starts_with("tcp_byte_stream_ver_")) continue;
            size_t size = 0;
            nodus_headless_get_row_state(graph, module, row, nullptr, 0, &size);
            if (!size) throw std::runtime_error("Cannot read a device stream's settings");
            std::vector<std::uint8_t> data(size);
            if (!nodus_headless_get_row_state(graph, module, row, data.data(), data.size(), &size))
                throw std::runtime_error("Cannot read a device stream's settings");
            nodus::net::TcpByteStreamTool saved;
            MemoryInputArchive input(data);
            if (!saved.deserialize(input)) throw std::runtime_error("Invalid device stream settings");
            auto config = saved.config();
            if (!config.dial) continue;
            const int port = config.port + shift;
            if (port < 1 || port > 65535) throw std::runtime_error("Device peer port is out of range");
            config.port = static_cast<std::uint16_t>(port);
            MemoryOutputArchive output;
            if (!config.serialize(output) || !nodus_headless_set_row_state(graph, module, row, output.bytes.data(), output.bytes.size()))
                throw std::runtime_error("Cannot retarget a device stream");
            ++retargeted;
        }
    }
    if (!retargeted) throw std::runtime_error("No native device dialers were found");
    return retargeted;
}

std::pair<NodusHeadlessGraph*,int> exact_table(NodusHeadlessGraph* graph,const std::string& identity) {
    NodusHeadlessGraph* canvas=nullptr;
    const int module=nodus_headless_find_place(graph,("@"+identity).c_str(),&canvas);
    if(module<0||!canvas)throw std::runtime_error("No unique table with identity "+identity);
    std::string actual(identity.size()+1,'\0');
    if(nodus_headless_module_identity(canvas,module,actual.data(),int(actual.size()))!=int(identity.size())||
       actual.c_str()!=identity)throw std::runtime_error("Table identity mismatch for "+identity);
    return {canvas,module};
}

nodus::TableClass table_layout(NodusHeadlessGraph* canvas,int module,const std::string& identity) {
    int32_t size{};
    nodus_headless_get_module_class(canvas,module,nullptr,0,&size);
    if(size<=1)throw std::runtime_error("No table class for "+identity);
    std::string text(std::size_t(size),'\0');
    if(!nodus_headless_get_module_class(canvas,module,text.data(),size,&size))throw std::runtime_error("Cannot read class for "+identity);
    nodus::TableClass layout;std::string error;
    if(!nodus::parse_table_class(text.c_str(),&layout,&error))throw std::runtime_error(identity+": "+error);
    return layout;
}

void* field_data(NodusHeadlessGraph* canvas,int module,const std::string& identity,const nodus::TableClassField& declaration) {
    std::uint64_t count{};const char* storage=nullptr;
    auto* data=nodus_headless_module_object_field(canvas,module,declaration.name.c_str(),&count,&storage);
    if(!data||!storage||declaration.storage!=storage||declaration.count!=count||
       declaration.itemsize!=nodus::table_storage_itemsize(storage)||!declaration.itemsize||
       count>std::numeric_limits<std::size_t>::max()/declaration.itemsize)
        throw std::runtime_error("Field storage/count mismatch for "+identity+":"+declaration.name);
    return data;
}

bool same_file(const std::filesystem::path& a,const std::filesystem::path& b) {
    return std::filesystem::weakly_canonical(a)==std::filesystem::weakly_canonical(b)||
        (std::filesystem::exists(a)&&std::filesystem::exists(b)&&std::filesystem::equivalent(a,b));
}

void export_fields(const std::string& old_path,const std::string& transfer,const Retention& requests) {
    if(old_path.empty()||transfer.empty()||requests.empty()||same_file(old_path,transfer)||std::filesystem::exists(transfer))
        throw std::runtime_error("State export requires explicit fields and a new transfer file");
    std::map<std::string,RetainedTable> saved;
    {
        auto source=load_graph(old_path);
        for(const auto& [identity,fields]:requests) {
            const auto [canvas,module]=exact_table(source.get(),identity);
            auto& table=saved[identity];table.layout=table_layout(canvas,module,identity);
            for(const auto& name:fields) {
                const auto declaration=std::ranges::find(table.layout.fields,name,&nodus::TableClassField::name);
                if(declaration==table.layout.fields.end())throw std::runtime_error("Missing source field "+identity+":"+name);
                auto* data=field_data(canvas,module,identity,*declaration);
                RetainedField field{*declaration,{}};
                field.bytes.resize(std::size_t(declaration->count*declaration->itemsize));
                std::memcpy(field.bytes.data(),data,field.bytes.size());
                table.fields.push_back(std::move(field));
            }
        }
    }
    FileOutputArchive archive(transfer.c_str());house::Writer writer{archive};
    house::open_settings(writer,house::magic("NRFT"),1);
    writer(std::uint64_t(saved.size()));
    for(const auto& [identity,table]:saved) {
        writer(identity)(nodus::serialize_table_class(table.layout))(std::uint64_t(table.fields.size()));
        for(const auto& field:table.fields) {
            writer(field.declaration.name);
            writer.ok=writer.ok&&archive.write(field.bytes.data(),field.bytes.size());
        }
    }
    if(!writer.ok)throw std::runtime_error("Cannot write retained fields");
}

std::map<std::string,RetainedTable> import_fields(const std::string& transfer,const Retention& requests) {
    FileInputArchive archive(transfer.c_str());house::Reader reader{archive};
    std::map<std::string,RetainedTable> saved;
    std::uint64_t tables{};
    if(!house::open_settings(reader,house::magic("NRFT"),1)||!reader(tables).ok||tables!=requests.size())
        throw std::runtime_error("Invalid retained field transfer");
    for(std::uint64_t i=0;i<tables;++i) {
        std::string identity,text,error;std::uint64_t fields{};
        if(!reader(identity)(text)(fields).ok||!requests.contains(identity)||saved.contains(identity)||fields!=requests.at(identity).size())
            throw std::runtime_error("Invalid retained table identity");
        auto& table=saved[identity];
        if(!nodus::parse_table_class(text,&table.layout,&error))throw std::runtime_error(identity+": "+error);
        std::set<std::string> seen;
        for(std::uint64_t field=0;field<fields;++field) {
            std::string name;
            if(!reader(name).ok||!requests.at(identity).contains(name)||!seen.insert(name).second)
                throw std::runtime_error("Invalid retained field name");
            const auto declaration=std::ranges::find(table.layout.fields,name,&nodus::TableClassField::name);
            if(declaration==table.layout.fields.end()||!declaration->itemsize||declaration->count>std::numeric_limits<std::size_t>::max()/declaration->itemsize)
                throw std::runtime_error("Invalid retained field declaration");
            RetainedField value{*declaration,{}};
            value.bytes.resize(std::size_t(declaration->count*declaration->itemsize));
            if(!archive.read(value.bytes.data(),value.bytes.size()))throw std::runtime_error("Incomplete retained field transfer");
            table.fields.push_back(std::move(value));
        }
    }
    return saved;
}

struct TransferFile {
    std::filesystem::path directory, file;
    TransferFile() {
        const auto stamp=std::chrono::steady_clock::now().time_since_epoch().count();
        const auto parent=std::filesystem::temp_directory_path();
        for(unsigned attempt=0;attempt<100;++attempt) {
            directory=parent/("nodus-retained-fields-"+std::to_string(stamp)+"-"+std::to_string(attempt));
            if(std::filesystem::create_directory(directory)){file=directory/"fields.bin";return;}
        }
        throw std::runtime_error("Cannot reserve retained field transfer directory");
    }
    ~TransferFile() {
        std::error_code error;
        std::filesystem::remove(file,error);
        std::filesystem::remove(directory,error);
    }
};

void export_in_fresh_process(const std::string& executable,const std::string& old_path,const std::string& transfer,const Retention& requests) {
    std::vector<std::string> arguments{executable,old_path,"--retain-export="+transfer};
    for(const auto& [identity,fields]:requests)for(const auto& field:fields)arguments.push_back("--retain="+identity+":"+field);
#ifdef _WIN32
    // _spawnvp accepts an argv vector but passes each element to the Windows
    // command line. Quote arguments with spaces, without invoking a shell.
    for(auto& argument:arguments) {
        std::string quoted="\"";std::size_t slashes{};
        for(char ch:argument) {
            if(ch=='\\'){++slashes;continue;}
            quoted.append(ch=='\"'?2*slashes+1:slashes,'\\');slashes=0;quoted.push_back(ch);
        }
        quoted.append(2*slashes,'\\');quoted.push_back('\"');argument=std::move(quoted);
    }
    std::vector<const char*> argv;for(const auto& argument:arguments)argv.push_back(argument.c_str());argv.push_back(nullptr);
    if(_spawnvp(_P_WAIT,executable.c_str(),argv.data())!=0)throw std::runtime_error("Source retained field export failed");
#else
    std::vector<char*> argv;for(auto& argument:arguments)argv.push_back(argument.data());argv.push_back(nullptr);
    pid_t child{};int status{};
    if(posix_spawnp(&child,executable.c_str(),nullptr,nullptr,argv.data(),environ)!=0||waitpid(child,&status,0)!=child||!WIFEXITED(status)||WEXITSTATUS(status)!=0)
        throw std::runtime_error("Source retained field export failed");
#endif
}

void retain_fields(const std::string& executable,const std::string& old_path,const std::string& new_path,const std::string& output,const Retention& requests) {
    if(old_path.empty()||new_path.empty()||output.empty()||requests.empty()||
       same_file(old_path,output)||same_file(new_path,output)||same_file(old_path,new_path))
        throw std::runtime_error("State transfer requires distinct old, new and output canvases and explicit fields");
    // The old canvas is loaded in a separate process: plugin aliases and
    // registered row products must never influence the target canvas loader.
    TransferFile transfer;
    export_in_fresh_process(executable,old_path,transfer.file.string(),requests);
    auto saved=import_fields(transfer.file.string(),requests);
    auto target=load_graph(new_path);
    // Validate every destination before writing anything. The saved copy is
    // written only after all classes and fields have passed the native checks.
    std::vector<std::pair<void*,const RetainedField*>> writes;
    std::size_t byte_count{};
    for(const auto& [identity,table]:saved) {
        const auto [canvas,module]=exact_table(target.get(),identity);
        const auto layout=table_layout(canvas,module,identity);
        if(!layout.same_layout(table.layout))throw std::runtime_error("Table class layout changed for "+identity);
        for(const auto& field:table.fields) {
            writes.emplace_back(field_data(canvas,module,identity,field.declaration),&field);
            byte_count+=field.bytes.size();
        }
    }
    for(const auto& [data,field]:writes)std::memcpy(data,field->bytes.data(),field->bytes.size());
    if(!nodus_headless_save_file(target.get(),output.c_str()))throw std::runtime_error("Cannot save retained canvas "+output);
    for(const auto& [identity,table]:saved)std::printf("house load: retained %zu fields in %s\n",table.fields.size(),identity.c_str());
    std::printf("house load: retained %zu fields (%zu bytes) in %zu tables; saved %s\n",writes.size(),byte_count,saved.size(),output.c_str());
}
struct Count { int canvases = 0, tables = 0, rows = 0, plugin_rows = 0; std::map<std::string, int> plugins; };
void walk(NodusHeadlessGraph* g, Count& c) {
    ++c.canvases;
    const int modules = nodus_headless_get_module_count(g);
    for (int m = 0; m < modules; ++m) {
        ++c.tables;
        const int rows = nodus_headless_get_module_row_count(g, m);
        for (int r = 0; r < rows; ++r) {
            ++c.rows;
            GP_CanvasModuleRowInfo info{};
            char id[512] = {};
            if (nodus_headless_get_module_row(g, m, r, &info, id, sizeof(id)) && id[0]) { ++c.plugin_rows; ++c.plugins[id]; }
            if (auto* held = nodus_headless_row_canvas(g, m, r); held && held != g) walk(held, c);
        }
    }
}
// A transient experiment on the loaded copy. A switch may wake on any feed
// or control, the transmitter on its one video wire. Leave powered boards,
// feed buffers and the stored contracts unchanged.
bool video_free(NodusHeadlessGraph* top, NodusHeadlessGraph* g, const std::string& which, int& changed) {
    for (int m=0; m<nodus_headless_get_module_count(g); ++m)
        for (int r=0; r<nodus_headless_get_module_row_count(g,m); ++r) {
            if (auto* sub=nodus_headless_row_canvas(g,m,r); sub && sub!=g && !video_free(top,sub,which,changed)) return false;
            GP_CanvasModuleRowInfo info{};
            char id[512]{};
            if (!nodus_headless_get_module_row(g,m,r,&info,id,sizeof(id))) continue;
            std::string tool(id);
            if (const auto v=tool.find("_ver_"); v!=std::string::npos) tool.resize(v);
            const bool mixer=tool=="video_switch";
            const bool phong=(which=="phong" || which=="phong-mixer") && tool=="phong_resolve";
            if (!phong && !(mixer && (which=="mixer" || which=="both" || which=="phong-mixer")) &&
                !(tool=="sdl_transmitter" && (which=="transmitter" || which=="both"))) continue;
            int inputs=0;
            auto set_input=[&](int contact) {
                const int first=GP_CANVAS_ROW_PORT_CONTACT_BASE+r*GP_CANVAS_ROW_PORT_STRIDE;
                if (phong) {
                    // Resolve takes a frame only when the previous one is settled. The pending
                    // frame must not spin the worker while it waits. Camera views, the shell
                    // adapter, the room clock and library replies are all consumed on arrival.
                    if (contact<GP_CANVAS_ROW_PORT_CONTACT_BASE) return true;
                    const bool wake=contact==first+3 || contact==first+8 || contact==first+9 ||
                        contact==first+19 || contact==first+20 ||
                        contact==first-2*GP_CANVAS_ROW_PORT_STRIDE || contact==first-2*GP_CANVAS_ROW_PORT_STRIDE+5 ||
                        contact==first+GP_CANVAS_ROW_PORT_STRIDE+4;
                    if (wake) ++inputs;
                    return nodus_headless_set_port_empty(g,m,contact,wake?nodus::kPortEmptyAny:nodus::kPortEmptySkip)!=0;
                }
                if (contact<first || contact>=first+GP_CANVAS_ROW_PORT_STRIDE) return true;
                ++inputs;
                return nodus_headless_set_port_empty(g,m,contact,mixer ? nodus::kPortEmptyAny : nodus::kPortEmptyWait)!=0;
            };
            for (int e=0;e<nodus_headless_get_edge_count(g);++e) {
                GP_CanvasEdgeDesc edge{};
                int type=0;
                if (nodus_headless_get_edge(g,e,&edge,&type) && edge.b_module==m && !set_input(edge.b_contact_idx)) return false;
            }
            for (int w=0;w<nodus_headless_wire_count(top);++w) {
                NodusHeadlessGraph *from=nullptr,*to=nullptr;
                int fm=-1,fc=-1,tm=-1,tc=-1;
                if (nodus_headless_wire_ends(top,w,&from,&fm,&fc,&to,&tm,&tc) && to==g && tm==m && !set_input(tc)) return false;
            }
            if (!inputs || !nodus_headless_set_module_exec_mode(g,m,3)) return false;
            std::printf("house run: Free %s with %d input connections\n",tool.c_str(),inputs);
            ++changed;
        }
    return true;
}
// Every canvas port of the tree whose name has "fault" in it: where the boards say why they stopped.
void fault_ports(NodusHeadlessGraph* g, std::vector<std::pair<NodusHeadlessGraph*, std::string>>& out) {
    char name[128];
    const int32_t ports = nodus_headless_canvas_port_count(g);
    for (int32_t i = 0; i < ports; ++i)
        if (nodus_headless_canvas_port_at(g, i, name, sizeof(name), nullptr, nullptr, nullptr) &&
            std::string(name).find("fault") != std::string::npos)
            out.emplace_back(g, name);
    const int32_t modules = nodus_headless_get_module_count(g);
    for (int32_t m = 0; m < modules; ++m)
        for (int32_t r = 0, rows = nodus_headless_get_module_row_count(g, m); r < rows; ++r)
            if (auto* nested = nodus_headless_row_canvas(g, m, r); nested && nested != g) fault_ports(nested, out);
}
// A fault port's packets: text (a U8 tensor's bytes), or the raw token when it is not a tensor.
void read_faults(const std::vector<std::pair<NodusHeadlessGraph*, std::string>>& ports, std::map<std::string, std::string>& said) {
    for (const auto& [g, name] : ports) {
        std::uint64_t token = 0;
        std::size_t written = 0;
        while (nodus_headless_canvas_port_consume(g, name.c_str(), &token, sizeof(token), &written)) {
            std::string text;
            NodusTensorDesc desc{};
            if (written == sizeof(token) && token && nodus_tensor_describe(token, &desc) == NODUS_OK &&
                desc.dtype == NODUS_DTYPE_U8 && desc.total_bytes < 4096) {
                text.resize(std::size_t(desc.total_bytes));
                nodus_tensor_read(token, 0, text.data(), text.size());
                nodus_tensor_destroy(token);
            } else text = "token " + std::to_string(token);
            auto& line = said[name];
            if (line != text) {
                line = text;
                std::printf("house run: fault %s: %s\n", name.c_str(), text.c_str());
                std::fflush(stdout);
            }
        }
    }
}
// The watched names (HOUSE_RUN_WATCH, comma-separated): a table whose name holds one is reported.
bool watched(const std::string& name) {
    const char* watch = std::getenv("HOUSE_RUN_WATCH");
    if (!watch || !*watch) return false;
    std::string list = watch;
    for (std::size_t at = 0; at <= list.size();) {
        const auto comma = std::min(list.find(',', at), list.size());
        const auto word = list.substr(at, comma - at);
        if (!word.empty() && name.find(word) != std::string::npos) return true;
        at = comma + 1;
    }
    return false;
}
std::string table_name(NodusHeadlessGraph* g, int m) {
    char id[256] = {};
    if (m >= 0 && nodus_headless_module_identity(g, m, id, sizeof(id)) && id[0]) return std::string(id);
    return "#" + std::to_string(m);
}
// Wall-time counters on every canvas of the tree, so a run counts each table's runs.
void time_tables(NodusHeadlessGraph* g) {
    nodus_headless_set_module_timing_enabled(g, 1);
    for (int32_t m = 0, modules = nodus_headless_get_module_count(g); m < modules; ++m)
        for (int32_t r = 0, rows = nodus_headless_get_module_row_count(g, m); r < rows; ++r)
            if (auto* nested = nodus_headless_row_canvas(g, m, r); nested && nested != g) time_tables(nested);
}
// HOUSE_RUN_MODES: every table of the tree with its execution mode (-1 inherits: Pooled), runs and time, the Free
// tables and the busiest first.
struct TableMode { std::string name; int32_t mode; std::uint64_t runs; double seconds; };
void table_modes(NodusHeadlessGraph* g, const std::string& path, std::vector<TableMode>& out) {
    for (int32_t m = 0, modules = nodus_headless_get_module_count(g); m < modules; ++m) {
        TableMode t{path + table_name(g, m), -1, 0, 0.0};
        nodus_headless_get_module_exec_mode(g, m, &t.mode);
        nodus_headless_get_module_timing(g, m, &t.runs, &t.seconds);
        out.push_back(t);
        for (int32_t r = 0, rows = nodus_headless_get_module_row_count(g, m); r < rows; ++r)
            if (auto* nested = nodus_headless_row_canvas(g, m, r); nested && nested != g)
                table_modes(nested, t.name + " > ", out);
    }
}
void report_modes(NodusHeadlessGraph* top) {
    if (!std::getenv("HOUSE_RUN_MODES")) return;
    std::vector<TableMode> all;
    table_modes(top, "", all);
    std::sort(all.begin(), all.end(), [](const TableMode& a, const TableMode& b) {
        return (a.mode == 3) != (b.mode == 3) ? a.mode == 3 : a.runs > b.runs;
    });
    std::size_t free = 0;
    for (const auto& t : all) free += t.mode == 3;
    std::printf("house run: %zu tables, %zu Free\n", all.size(), free);
    for (std::size_t i = 0; i < all.size() && (all[i].mode == 3 || i < free + 40); ++i)
        std::printf("house run: mode %2d  runs %10llu  %8.3f s  %s\n", all[i].mode, (unsigned long long)all[i].runs,
                    all[i].seconds, all[i].name.c_str());
}
// The watched tables' runs and time.
void table_runs(NodusHeadlessGraph* g) {
    for (int32_t m = 0, modules = nodus_headless_get_module_count(g); m < modules; ++m) {
        const auto name = table_name(g, m);
        std::uint64_t runs = 0;
        double seconds = 0.0;
        if (watched(name) && nodus_headless_get_module_timing(g, m, &runs, &seconds)) {
            std::printf("house run: runs %8llu  %8.3f s  %s", (unsigned long long)runs, seconds, name.c_str());
            // HOUSE_RUN_FIELDS (comma-separated): each named float64 field of the table's object, its first value.
            if (const char* fields = std::getenv("HOUSE_RUN_FIELDS"); fields && *fields) {
                const std::string list = fields;
                for (std::size_t at = 0; at <= list.size();) {
                    const auto comma = std::min(list.find(',', at), list.size());
                    const auto field = list.substr(at, comma - at);
                    std::uint64_t count = 0;
                    const char* storage = nullptr;
                    if (auto* data = nodus_headless_module_object_field(g, m, field.c_str(), &count, &storage);
                        data && count && storage) {
                        if (std::string(storage) == "float64") std::printf("  %s=%g", field.c_str(), *static_cast<const double*>(data));
                        else if (std::string(storage) == "int64")
                            std::printf("  %s=%lld", field.c_str(), (long long)*static_cast<const std::int64_t*>(data));
                    }
                    at = comma + 1;
                }
            }
            int32_t mode = -1, skip = -1, paused = -1, empty = -1;
            nodus_headless_get_module_exec_mode(g, m, &mode);
            nodus_headless_get_module_exec_skip_count(g, m, &skip);
            nodus_headless_get_module_paused(g, m, &paused);
            nodus_headless_get_module_empty_input(g, m, &empty);
            int32_t loopback = -1, addressed = -1, contract = -1;
            nodus_headless_get_module_stack_loopback(g, m, &loopback);
            nodus_headless_get_module_stack_addressed(g, m, &addressed);
            nodus_headless_get_module_stack_contract(g, m, &contract);
            std::printf("  [mode %d skip %d paused %d empty %d loopback %d addressed %d contract %d] rows:", mode, skip,
                        paused, empty, loopback, addressed, contract);
            for (int32_t r = 0, rows = nodus_headless_get_module_row_count(g, m); r < rows; ++r) {
                GP_CanvasModuleRowInfo info{};
                char tool[256] = {};
                nodus_headless_get_module_row(g, m, r, &info, tool, sizeof(tool));
                std::string t = tool;
                if (auto v = t.find("_ver_"); v != std::string::npos) t.resize(v);
                std::printf(" %s", t.empty() ? (info.kind == 0 ? "IN" : info.kind == 2 ? "OUT" : "?") : t.c_str());
            }
            std::printf("\n");
        }
        for (int32_t r = 0, rows = nodus_headless_get_module_row_count(g, m); r < rows; ++r)
            if (auto* nested = nodus_headless_row_canvas(g, m, r); nested && nested != g) table_runs(nested);
    }
}
// The tree's wires with a watched end.
void wires(NodusHeadlessGraph* top) {
    for (int32_t w = 0, count = nodus_headless_wire_count(top); w < count; ++w) {
        NodusHeadlessGraph *from = nullptr, *to = nullptr;
        int32_t fm = -1, fc = -1, tm = -1, tc = -1;
        if (!nodus_headless_wire_ends(top, w, &from, &fm, &fc, &to, &tm, &tc)) continue;
        const auto a = table_name(from, fm), b = table_name(to, tm);
        if (watched(a) || watched(b)) std::printf("house run: wire %4d  %s.%d > %s.%d\n", w, a.c_str(), fc, b.c_str(), tc);
    }
}
// Every edge of the tree still holding unread packets: where data stopped moving. Its two ends by table identity
// and contact (a row's own port is a contact of GP_CANVAS_ROW_PORT_CONTACT_BASE and up).
void backlog(NodusHeadlessGraph* g) {
    const auto name = [&](int m) {
        char id[256] = {};
        if (m >= 0 && nodus_headless_module_identity(g, m, id, sizeof(id)) && id[0]) return std::string(id);
        // No identity: the table by its rows (the first plugin rows' tools) and how it runs.
        std::string text = "#" + std::to_string(m) + "[";
        for (int32_t r = 0, rows = m < 0 ? 0 : nodus_headless_get_module_row_count(g, m), shown = 0; r < rows && shown < 4; ++r) {
            GP_CanvasModuleRowInfo info{};
            char tool[256] = {};
            if (nodus_headless_get_module_row(g, m, r, &info, tool, sizeof(tool)) && tool[0]) {
                text += (shown++ ? " " : "") + std::string(tool);
            } else text += (shown++ ? " " : "") + std::string(info.kind == 0 ? "IN" : info.kind == 2 ? "OUT" : "row");
        }
        int32_t mode = -1;
        nodus_headless_get_module_exec_mode(g, m, &mode);
        return text + "] mode " + std::to_string(mode);
    };
    for (int32_t e = 0, edges = nodus_headless_get_edge_count(g); e < edges; ++e) {
        GP_CanvasEdgeDesc d{};
        int32_t type = 0, unread = 0;
        if (!nodus_headless_get_edge(g, e, &d, &type)) continue;
        nodus_headless_get_edge_unread(g, e, &unread);
        if (watched(name(d.a_module)) || watched(name(d.b_module)))
            std::printf("house run: edge    %3d  %s.%d > %s.%d\n", unread, name(d.a_module).c_str(), d.a_contact_idx,
                        name(d.b_module).c_str(), d.b_contact_idx);
        if (unread < 1) continue;
        std::printf("house run: backlog %3d  %s.%d > %s.%d\n", unread, name(d.a_module).c_str(), d.a_contact_idx,
                    name(d.b_module).c_str(), d.b_contact_idx);
    }
    for (int32_t m = 0, modules = nodus_headless_get_module_count(g); m < modules; ++m)
        for (int32_t r = 0, rows = nodus_headless_get_module_row_count(g, m); r < rows; ++r)
            if (auto* nested = nodus_headless_row_canvas(g, m, r); nested && nested != g) backlog(nested);
}
}  // namespace

int main(int argc, char** argv) {
    std::string save_to,retain_from,retain_export;
    Retention retention;
    bool retain_source_seen=false;
    std::vector<std::string> plugin_sources;
    std::string nodus_root,module_library_root;
    bool policy_port=false,graph_view=false,shell_link=false;std::vector<std::pair<std::string,std::string>> cables;int policy_first=0;
    double run_seconds = 0.0;
    std::string crossing_map;
    int device_shift = 0;
    for (int k = 2; k < argc; ++k) {
        const std::string a = argv[k];
        if (a.rfind("--save=", 0) == 0) save_to = a.substr(7);
        else if (a.rfind("--run=", 0) == 0) run_seconds = std::atof(a.c_str() + 6);
        else if(a.rfind("--retain-from=",0)==0) {
            if(retain_source_seen||a.size()==14)argc=0;else retain_from=a.substr(14);
            retain_source_seen=true;
        }
        else if(a.rfind("--retain-export=",0)==0) {
            if(!retain_export.empty()||a.size()==16)argc=0;else retain_export=a.substr(16);
        }
        else if(a.rfind("--retain=",0)==0) {
            const auto spec=a.substr(9);const auto separator=spec.find(':');
            if(separator==std::string::npos||separator==0||separator+1==spec.size())argc=0;
            else if(!retention[spec.substr(0,separator)].insert(spec.substr(separator+1)).second)argc=0;
        }
        else if(a.rfind("--restore-crossings=",0)==0 && crossing_map.empty() && a.size()>20) crossing_map=a.substr(20);
        else if(a.rfind("--device-port-shift=",0)==0 && device_shift==0) {
            char* end = nullptr;
            const long value = std::strtol(a.c_str()+20, &end, 10);
            if (*end || !value || value < -65534 || value > 65534) argc=0;
            else device_shift=static_cast<int>(value);
        }
        else if(a.rfind("--plugin-source=",0)==0)plugin_sources.push_back(a.substr(16));
        else if(a=="--policy-port")policy_port=true;
        else if(a.rfind("--policy-port=",0)==0) {
            policy_port=true;policy_first=std::atoi(a.c_str()+14);
            if(policy_first<1024||policy_first>65533)argc=0;
        }
        else if(a=="--graph-view")graph_view=true;
        else if(a=="--shell-link")shell_link=true;
        else if(a.rfind("--cable=",0)==0) {
            const auto bar=a.rfind('|');
            if(bar==std::string::npos)return 2;
            cables.emplace_back(a.substr(8,bar-8),a.substr(bar+1));
        }
        else if(a.rfind("--nodus-root=",0)==0)nodus_root=a.substr(13);
        else if(a.rfind("--module-library-root=",0)==0)module_library_root=a.substr(22);
        else argc = 0;
    }
    if (argc < 2) {
        std::fprintf(stderr, "usage: nodus_house_load <house.canvas> [--save=<house.canvas>] [--run=<seconds>]\n"
                             "       --plugin-source=<row.cpp> --nodus-root=<checkout> --module-library-root=<library> --save=<new.canvas>\n"
                             "       --policy-port[=first] (with the two roots and --save): add the graph policy ports the root canvas lacks,\n"
                             "                     for the graph page, the solver and the head; =first on three ports from there\n"
                             "       --graph-view (likewise, for a device peer canvas): put the graph view between it and its shell\n"
                             "       --shell-link (likewise): tell the shell whether the house is connected\n"
                             "       --cable=<@place.row:port > @place.row:port|contract> (likewise, repeatable): lay one cable\n"
                             "       --retain-from=<previous.canvas> --retain=<table-identity>:<field> [--retain=...] --save=<copy.canvas>\n"
                             "       --restore-crossings=<map identity> --save=<copy.canvas>\n"
                             "       --device-port-shift=<copy port shift> --save=<device peer.canvas>\n");
        return 2;
    }
    if (!crossing_map.empty() || device_shift) {
        if (save_to.empty() || run_seconds != 0. || !retain_from.empty() || !retain_export.empty() || !retention.empty() ||
            !plugin_sources.empty() || policy_port || graph_view || shell_link || !cables.empty() || !nodus_root.empty() ||
            !module_library_root.empty() || (!crossing_map.empty() && device_shift) ||
            std::filesystem::weakly_canonical(argv[1]) == std::filesystem::weakly_canonical(save_to)) return 2;
        try {
            const auto graph = load_graph(argv[1]);
            const int count = device_shift ? retarget_device_peer(graph.get(), device_shift) : restore_crossing_inputs(graph.get(), crossing_map);
            if (!nodus_headless_save_file(graph.get(), save_to.c_str())) throw std::runtime_error("Cannot save " + save_to);
            std::printf("house load: %s %d in %s\n", device_shift ? "retargeted device dialers" : "restored crossing inputs", count, save_to.c_str());
            return 0;
        } catch (const std::exception& error) {
            std::fprintf(stderr, "house load: %s\n", error.what());
            return 1;
        }
    }
    if(!retain_export.empty()) {
        if(!retain_from.empty()||!save_to.empty()||!plugin_sources.empty()||policy_port||graph_view||shell_link||!cables.empty()||!nodus_root.empty()||!module_library_root.empty()||run_seconds!=0.)return 2;
        try {export_fields(argv[1],retain_export,retention);return 0;}
        catch(const std::exception& error){std::fprintf(stderr,"house load: %s\n",error.what());return 1;}
    }
    if(!retain_from.empty()||!retention.empty()) {
        if(!plugin_sources.empty()||policy_port||graph_view||shell_link||!cables.empty()||!nodus_root.empty()||!module_library_root.empty()||run_seconds!=0.)return 2;
        try {retain_fields(argv[0],retain_from,argv[1],save_to,retention);return 0;}
        catch(const std::exception& error){std::fprintf(stderr,"house load: %s\n",error.what());return 1;}
    }
    // Native tool adoption by base id, then an ordinary load/save of the existing graph.
    // This path never runs the house or rewrites the input canvas.
    if(!plugin_sources.empty()||policy_port||graph_view||shell_link||!cables.empty()) {
        if(nodus_root.empty()||module_library_root.empty()||save_to.empty()||run_seconds!=0.||
           std::filesystem::weakly_canonical(argv[1])==std::filesystem::weakly_canonical(save_to))return 2;
        std::vector<std::string> refreshed;
        const auto build=[&](const std::string& source) {
            char id[1024]{};
            if(source.empty()||!nodus_headless_build_plugin_source(source.c_str(),nodus_root.c_str(),module_library_root.c_str(),id,sizeof(id)))
                return std::string();
            return std::string(id);
        };
        for(const auto& source:plugin_sources) {
            const auto id=build(source);
            if(id.empty()) {
                std::fprintf(stderr,"house load: cannot refresh plugin %s\n",source.c_str());return 1;
            }
            refreshed.emplace_back(id);
        }
        const auto stream=policy_port||graph_view?build(module_library_root+"/source/tools/tcp_byte_stream.cpp"):std::string();
        const auto view=graph_view?build(module_library_root+"/source/tools/graph_view.cpp"):std::string();
        if((policy_port||graph_view)&&(stream.empty()||(graph_view&&view.empty()))) {
            std::fprintf(stderr,"house load: cannot build the graph policy rows\n");return 1;
        }
        auto* graph=nodus_headless_create();
        bool saved=graph&&nodus_headless_load_file(graph,argv[1]);
        const auto lacks=[&](const char* name) {
            NodusHeadlessGraph* held=nullptr;
            return nodus_headless_find_place(graph,(std::string("@")+name).c_str(),&held)<0;
        };
        try {
            if(saved&&policy_port)for(const auto& usual:{house_build::page_policy,house_build::head_policy,house_build::solver_policy})if(lacks(usual.table)) {
                const auto link=house_build::from_port(usual,policy_first);
                const auto [table,row]=house_build::lay_policy_stream(graph,link,stream.c_str(),false);
                house_build::connect_policy_port(graph,table,row,link);
            }
            if(saved&&shell_link) {
                bool has=false;
                for(int i=0;i<nodus_headless_canvas_port_count(graph);i++) {
                    char name[128]{};
                    has=has||(nodus_headless_canvas_port_at(graph,i,name,sizeof(name),nullptr,nullptr,nullptr)&&std::string(name)==nodus_shell_link);
                }
                if(!has)house_build::lay_shell_link(graph);
            }
            if(saved)for(const auto& [pair,contract]:cables) {
                int kind=0;char error[512]{};
                if(nodus_headless_lay_cable(graph,pair.c_str(),contract.c_str(),&kind,error,sizeof(error))<0)
                    throw std::runtime_error("cannot lay "+pair+": "+error);
            }
            if(saved&&graph_view&&lacks(house_build::graph_view_table_name))house_build::lay_graph_view(graph,view.c_str(),stream.c_str());
        } catch(const std::exception& error) {
            std::fprintf(stderr,"house load: %s\n",error.what());saved=false;
        }
        saved=saved&&nodus_headless_save_file(graph,save_to.c_str());
        if(graph)nodus_headless_destroy(graph);
        if(!saved){std::fprintf(stderr,"house load: cannot save refreshed canvas %s\n",save_to.c_str());return 1;}
        for(const auto& id:refreshed)std::printf("house load: refreshed %s in %s\n",id.c_str(),save_to.c_str());
        return 0;
    }
    const auto start = std::chrono::steady_clock::now();
    auto* top = nodus_headless_create();
    const char* report_id=std::getenv("HOUSE_RUN_ID");
    const char* report_path=std::getenv("HOUSE_RUN_GRAPH");
    const bool checkpoints=top && run_seconds>0. && report_path && *report_path && report_id && *report_id &&
        nodus_headless_graph_report_begin(top,report_path,report_id,std::getenv("HOUSE_RUN_LABEL"));
    if (!top || !nodus_headless_load_file(top, argv[1])) { std::fprintf(stderr, "house load: cannot load %s\n", argv[1]); return 1; }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    Count c;
    walk(top, c);
    if (const char* mode=std::getenv("HOUSE_RUN_FREE_VIDEO"); mode && *mode) {
        const std::string which(mode);
        int changed=0;
        if (!(run_seconds>0.) || !save_to.empty() || (which!="mixer" && which!="transmitter" && which!="both" && which!="phong" && which!="phong-mixer") ||
            !video_free(top,top,which,changed) || changed<(which=="phong-mixer" ? 2 : 1)) {
            std::fprintf(stderr,"HOUSE_RUN_FREE_VIDEO needs a run without --save and a connected mixer, transmitter, both, phong or phong-mixer\n");
            return 1;
        }
    }
    std::printf("house load: %.1f s; %d canvases, %d tables, %d rows, %d plugin rows of %zu tools, %d wires\n", seconds,
                c.canvases, c.tables, c.rows, c.plugin_rows, c.plugins.size(), nodus_headless_wire_count(top));
    // HOUSE_RUN_PORTS=<place>: the canvas a canvas row there holds, its ports in the row's order (its row port numbers:
    // hooks and the ring ports have none), and the wires that end on that row.
    if (const char* place = std::getenv("HOUSE_RUN_PORTS"); place && *place) {
        NodusHeadlessGraph* canvas = nullptr;
        const int32_t table = nodus_headless_find_place(top, place, &canvas);
        NodusHeadlessGraph* inner = table >= 0 ? nodus_headless_row_canvas(canvas, table, 0) : nullptr;
        if (!inner) std::printf("house run: ports of %s: no canvas row there\n", place);
        for (int32_t i = 0, row_port = 0; inner && i < nodus_headless_canvas_port_count(inner); ++i) {
            char name[128] = {};
            int32_t direction = 0, contact = 0, up = 0;
            if (!nodus_headless_canvas_port_at(inner, i, name, sizeof(name), &direction, &contact, &up)) continue;
            const bool none = direction == 2 || std::string(name) == "ring_in" || std::string(name) == "ring_out";
            std::printf("house run: port %2d %-24s direction %d  row port %s\n", i, name, direction,
                        none ? "-" : std::to_string(row_port++).c_str());
        }
        for (int32_t w = 0; table >= 0 && w < nodus_headless_wire_count(top); ++w) {
            NodusHeadlessGraph *from = nullptr, *to = nullptr;
            int32_t fm = -1, fc = -1, tm = -1, tc = -1;
            if (!nodus_headless_wire_ends(top, w, &from, &fm, &fc, &to, &tm, &tc)) continue;
            if ((from == canvas && fm == table) || (to == canvas && tm == table))
                std::printf("house run: wire %d  %s contact %d  plugged %d\n", w, from == canvas && fm == table ? "out of" : "into",
                            from == canvas && fm == table ? fc : tc, nodus_headless_wire_plugged(top, w));
        }
    }
    // HOUSE_RUN_UNPLUG=<place>:<contact>: unplug every wire that ends at that contact before the run (a cable pulled, to
    // test whether what it carries is what stops a machine).
    if (const char* pull = std::getenv("HOUSE_RUN_UNPLUG"); pull && *pull) {
        const std::string text = pull;
        const auto colon = text.rfind(':');
        NodusHeadlessGraph* canvas = nullptr;
        const int32_t table = colon == std::string::npos ? -1 : nodus_headless_find_place(top, text.substr(0, colon).c_str(), &canvas);
        const int32_t contact = colon == std::string::npos ? -1 : std::atoi(text.c_str() + colon + 1);
        for (int32_t w = 0; table >= 0 && w < nodus_headless_wire_count(top); ++w) {
            NodusHeadlessGraph *from = nullptr, *to = nullptr;
            int32_t fm = -1, fc = -1, tm = -1, tc = -1;
            if (!nodus_headless_wire_ends(top, w, &from, &fm, &fc, &to, &tm, &tc)) continue;
            if (to == canvas && tm == table && tc == contact)
                std::printf("house run: unplugged wire %d into %s: %d\n", w, pull, nodus_headless_set_wire_plugged(top, w, 0));
        }
    }
    // The shell contract's ports, wherever the tree declares them (the shell finds them the same way).
    // shell.input and shell.display are what makes it a game the shell can play; the others are optional.
    int missing = 0;
    for (const char* port : {nodus_shell_input, nodus_shell_display_info, nodus_shell_display, nodus_shell_clock,
                             nodus_shell_gpu, nodus_shell_timing, nodus_shell_audio}) {
        const bool declared = nodus::shell::find_port(top, port) != nullptr;
        std::printf("house load: %-18s %s\n", port, declared ? "declared" : "not declared");
        if (!declared && (port == nodus_shell_input || port == nodus_shell_display)) ++missing;
    }
    if (run_seconds > 0.0 && !missing) {
        auto* input = nodus::shell::find_port(top, nodus_shell_input);
        auto* info = nodus::shell::find_port(top, nodus_shell_display_info);
        auto* display = nodus::shell::find_port(top, nodus_shell_display);
        auto* clock = nodus::shell::find_port(top, nodus_shell_clock);
        auto* gpu = nodus::shell::find_port(top, nodus_shell_gpu);
        // Optional client of the installed HDR capture ports. The house owns
        // the order, rendering, save, and receipt, all on its own clock.
        const char* hdr_env=std::getenv("HOUSE_RUN_HDR_STILLS");
        const int captures=hdr_env ? std::clamp(std::atoi(hdr_env),0,2) : 0;
        auto* capture=captures ? nodus::shell::find_port(top,"hdr_capture") : nullptr;
        auto* events=captures ? nodus::shell::find_port(top,"hdr_still_events") : nullptr;
        if (captures && (!capture || !events)) { std::fprintf(stderr,"house run: HDR ports absent\n"); return 1; }
        int ordered=0,completed=0;
        bool capture_failed=false;
        // The Phong board's work report (issued, generation, finished, failures, last status), as raw words.
        auto* phong_state = nodus::shell::find_port(top, "phong_work_state");
        std::uint64_t phong_words[5]{};
        std::vector<std::pair<NodusHeadlessGraph*, std::string>> faults;
        fault_ports(top, faults);
        std::map<std::string, std::string> said;
        std::printf("house run: %zu fault ports\n", faults.size());
        // For the printed reports of this run only. Whoever looks at a running house has its tables timed while they look.
        if (std::getenv("HOUSE_RUN_MODES") || std::getenv("HOUSE_RUN_WATCH")) time_tables(top);
        if (!nodus_headless_run_start(top, 60.0)) { std::fprintf(stderr, "house run: the graph would not start its clock\n"); return 1; }
        const auto began = std::chrono::steady_clock::now();
        const auto since = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count(); };
        bool gpu_sent = !gpu;
        std::uint64_t frames = 0, odd = 0;
        double first = -1.0, last = -1.0;
        std::uint64_t width = 0, height = 0;
        double next_report = 1.0;
        std::uint64_t frames_at_report = 0;
        const char* use_env=std::getenv("HOUSE_RUN_USE");
        const bool use_key=use_env && use_env[0]=='1';
        const char* signs_env=std::getenv("HOUSE_RUN_SIGNS");
        const bool signs_key=signs_env && signs_env[0]=='1';
        const bool lift_check=std::getenv("HOUSE_RUN_LIFT") && std::string(std::getenv("HOUSE_RUN_LIFT"))=="1";
        const bool ladder_check=std::getenv("HOUSE_RUN_LADDER") && std::string(std::getenv("HOUSE_RUN_LADDER"))=="1";
        bool full_shadows=std::getenv("HOUSE_RUN_POINT_SHADOWS") && std::string(std::getenv("HOUSE_RUN_POINT_SHADOWS"))=="1";
        auto* panel=full_shadows?nodus::shell::find_port(top,"phong_controls"):nullptr;
        if (full_shadows && !panel) { std::fprintf(stderr,"house run: no phong_controls port\n"); return 1; }
        auto* edits=(ladder_check || lift_check)?nodus::shell::find_port(top,"walk_edit"):nullptr;
        if ((lift_check || ladder_check) && !edits) { std::fprintf(stderr,"house run: no walk_edit port\n"); return 1; }
        // A delayed shell turn must not skip a press, release or turn. Time
        // each interval from the preceding input's successful publication.
        enum class Stop { start, use, release, reposition, ride, release_ride, descend, release_descent, done };
        Stop action=Stop::start;
        double due=0.;
        bool pressed=false, released=false, holding=false;
        const char* delay=std::getenv("HOUSE_RUN_HOLD_DISPLAY");
        const double hold=delay?std::atof(delay):0.;
        while (since() < run_seconds) {
            // HOUSE_RUN_WALK=0: stand still the whole run.
            const char* walk_env = std::getenv("HOUSE_RUN_WALK");
            const double elapsed=first<0.?-1.:since()-first;
            // Use the normal walker edit wire for test viewpoints, and the
            // player's actual E key for pickup and dispatch. No lift state edits.
            if (full_shadows) {
                const studio::machines::PhongControl order{studio::machines::phong_coverage,1};
                if (nodus_headless_canvas_port_publish(panel,"phong_controls",&order,sizeof(order))) full_shadows=false;
            }
            const bool scripted=lift_check || ladder_check;
            auto schedule=[&](Stop next,double delay) { action=next; due=elapsed+delay; };
            if (scripted && elapsed>=due) {
                auto place=[&](double x,double y,double z,double tx,double ty,double tz) {
                    studio::machines::WalkEdit edit{};
                    edit.kind=studio::machines::WalkEdit::actor;
                    edit.values={x,y,z,std::atan2(tz-z,tx-x),std::atan2(ty-y,std::hypot(tx-x,tz-z)),1.65};
                    if (nodus_headless_canvas_port_publish(edits,"walk_edit",&edit,sizeof(edit)))
                        schedule(action==Stop::start?Stop::use:Stop::ride,2.);
                };
                if (action==Stop::start) {
                    if (ladder_check) place(20.105,4.65,-6.65,20.105,4.3,-5.95);
                    else place(29.10,-2.75,-3.85,28.04,-3.02,-3.85);
                } else if (lift_check && action==Stop::reposition) place(29.1,-2.75,-7.05,28.17,-3.1,-6.78);
            }
            const bool walking = !lift_check && !ladder_check && !(walk_env && walk_env[0] == '0') && since() > run_seconds / 2;
            if (input) {
                NodusShellInput record{};
                if (walking) record.keys[26 >> 6] |= std::uint64_t(1) << (26 & 63);   // W (USB HID 26)
                // A captured E press and release through the same input record as the player.
                // No access to the target, the door state or the graph's scheduling.
                const bool use_down=use_key && first>=0. && since()>=first+2. && (!pressed || since()<first+2.3);
                if (use_down) record.keys[0] |= std::uint64_t(1)<<8; // USB HID E
                if (signs_key && first>=0. && since()>=first+2. && since()<first+2.5)
                    record.keys[0] |= std::uint64_t(1)<<17; // hold N, one rising edge
                const bool press=action==Stop::use || action==Stop::ride || action==Stop::descend;
                const bool release=action==Stop::release || action==Stop::release_ride || action==Stop::release_descent;
                if ((press && elapsed>=due) || (release && elapsed<due)) record.keys[0] |= std::uint64_t(1)<<8;
                if (ladder_check && action==Stop::reposition && elapsed>=due) {
                    // Turn back toward the top rung without changing the player's position.
                    record.mouse_dx=std::acos(-1.)/.0025;
                    record.mouse_dy=(std::atan2(.78,.47)-std::atan2(.35,.70))/.0025;
                }
                record.mouse_captured = (walking || use_key || signs_key || lift_check || ladder_check) ? 1.0 : 0.0;
                if (nodus_headless_canvas_port_publish(input, nodus_shell_input, &record, sizeof(record))) {
                    if (scripted && elapsed>=due) switch (action) {
                        case Stop::use: schedule(Stop::release,.4); break;
                        case Stop::release: schedule(Stop::reposition,1.6); break;
                        case Stop::reposition: if (ladder_check) schedule(Stop::ride,2.); break;
                        case Stop::ride: schedule(Stop::release_ride,.4); break;
                        case Stop::release_ride: schedule(lift_check?Stop::descend:Stop::done,57.6); break;
                        case Stop::descend: schedule(Stop::release_descent,.4); break;
                        case Stop::release_descent: schedule(Stop::done,0.); break;
                        default: break;
                    }
                    if (use_down && !pressed) { pressed=true; std::printf("house run: E down at %.2f s\n",since()); }
                    if (pressed && !use_down && !released) { released=true; std::printf("house run: E up at %.2f s\n",since()); }
                }
            }
            if (info) {
                const NodusShellDisplayInfo window{1280, 720, 1, 1, 60.0};
                nodus_headless_canvas_port_publish(info, nodus_shell_display_info, &window, sizeof(window));
            }
            if (clock) {
                NodusShellClock now{};
                now.unix_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count();
                now.monotonic_ns = std::uint64_t(since() * 1e9);
                nodus_headless_canvas_port_publish(clock, nodus_shell_clock, &now, sizeof(now));
            }
            if (!gpu_sent) {
                NodusShellGpu adapter{};
                std::snprintf(adapter.adapter, sizeof(adapter.adapter), "house run");
                gpu_sent = nodus_headless_canvas_port_publish(gpu, nodus_shell_gpu, &adapter, sizeof(adapter)) != 0;
            }
            if (events) {
                using studio::machines::HdrStillEvent;
                HdrStillEvent event{};
                std::size_t got{};
                while (nodus_headless_canvas_port_consume(events,"hdr_still_events",&event,sizeof(event),&got)) {
                    if (got!=sizeof(event)) { capture_failed=true; break; }
                    std::printf("house run: HDR %d %s ok=%d at %.2f s\n",ordered,
                                event.kind==HdrStillEvent::done?"done":"normalized",event.ok,since());
                    if (!event.ok) capture_failed=true;
                    if (event.kind==HdrStillEvent::done) ++completed;
                }
                if (!capture_failed && ordered<captures && ordered==completed && first>=0. && since()>=first+2.) {
                    constexpr char request[]="width 640\nheight 360\nexposure 0\n";
                    const std::uint64_t n=sizeof(request)-1;
                    const auto handle=nodus_tensor_create(NODUS_DTYPE_U8,1,&n);
                    if (!handle || nodus_tensor_write(handle,0,request,n)!=std::int64_t(n) ||
                        !nodus_headless_canvas_port_publish(capture,"hdr_capture",&handle,sizeof(handle))) {
                        if (handle) nodus_tensor_destroy(handle);
                        capture_failed=true;
                    } else std::printf("house run: HDR %d requested at %.2f s\n",++ordered,since());
                }
            }
            read_faults(faults, said);
            if (phong_state) {
                std::uint8_t record[512];
                std::size_t got = 0;
                while (nodus_headless_canvas_port_consume(phong_state, "phong_work_state", record, sizeof(record), &got))
                    if (got >= sizeof(phong_words)) std::memcpy(phong_words, record, sizeof(phong_words));
            }
            std::uint64_t handle = 0;
            std::size_t written = 0;
            const bool paused=hold>0 && first>=0 && since()>=first+1 && since()<first+1+hold;
            if (paused!=holding) {
                holding=paused;
                nodus::video_profile::mark(paused?"display_pause":"display_resume",frames);
                std::printf("house run: display %s at %.3f s after %llu frames\n",paused?"paused":"resumed",since(),(unsigned long long)frames);
            }
            while (!paused && nodus_headless_canvas_port_consume(display, nodus_shell_display, &handle, sizeof(handle), &written)) {
                if (written != sizeof(handle) || !handle) { ++odd; continue; }
                nodus::video_profile::mark("display",handle);
                NodusTensorDesc desc{};
                if (nodus_tensor_describe(handle, &desc) == NODUS_OK && desc.rank == 3) {
                    height = desc.shape[0]; width = desc.shape[1];
                    // HOUSE_RUN_SAVE=<file.ppm>: the newest frame, written as a PPM (rows top first, RGB).
                    if (const char* save = std::getenv("HOUSE_RUN_SAVE"); save && *save && desc.dtype == NODUS_DTYPE_U8) {
                        const std::size_t channels = desc.shape[2];
                        std::vector<std::uint8_t> px(desc.total_bytes);
                        if (channels >= 3 && nodus_tensor_read(handle, 0, px.data(), px.size()) == std::int64_t(px.size())) {
                            // Pack RGB in place. A call to fwrite per pixel swamps a video check.
                            if (channels!=3) for (std::size_t i=0;i<std::size_t(width*height);++i)
                                for (std::size_t c=0;c<3;++c) px[3*i+c]=px[channels*i+c];
                            // The newest frame at the path, and the first one beside it (<path>.first.ppm).
                            const std::string first_path = std::string(save) + ".first.ppm";
                            for (const char* path : {save, frames == 0 ? first_path.c_str() : nullptr})
                                if (path)
                                    if (FILE* out = std::fopen(path, "wb")) {
                                        std::fprintf(out, "P6\n%llu %llu\n255\n", (unsigned long long)width, (unsigned long long)height);
                                        std::fwrite(px.data(),3,std::size_t(width*height),out);
                                        std::fclose(out);
                                    }
                        }
                    }
                }
                else ++odd;
                nodus_tensor_destroy(handle);
                ++frames;
                last = since();
                if (first < 0) first = last;
            }
            if (since() >= next_report) {
                std::printf("house run: %4.1f s  %llu frames (+%llu)%s  phong issued %llu finished %llu failures %llu status %llu\n",
                            since(), (unsigned long long)frames, (unsigned long long)(frames - frames_at_report),
                            walking ? "  holding W" : "", (unsigned long long)phong_words[0],
                            (unsigned long long)phong_words[2], (unsigned long long)phong_words[3],
                            (unsigned long long)phong_words[4]);
                std::fflush(stdout);
                frames_at_report = frames;
                next_report += 1.0;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
        nodus_headless_run_stop(top);
        backlog(top);
        table_runs(top);
        report_modes(top);
        if (checkpoints) {
            const bool finished=nodus_headless_graph_report_finish(top,1)!=0;
            std::printf("house run: graph %s %s\n",report_path,finished ? "checkpointed" : "NOT finished");
        } else if (const char* graph = std::getenv("HOUSE_RUN_GRAPH"); graph && *graph) {
            house_load::GraphDump dump;
            std::printf("house run: graph %s %s\n", graph, dump.write(top, since(), graph) ? "written" : "NOT written");
        }
        wires(top);
        NodusHeadlessStepCensus census{};
        nodus_headless_step_census(&census);
        std::printf("house run: %.1f s, %llu frames on shell.display (%llux%llu), first at %.2f s, last at %.2f s, %llu not "
                    "a frame; steps by content %llu\n", run_seconds, (unsigned long long)frames, (unsigned long long)width,
                    (unsigned long long)height, first, last, (unsigned long long)odd, (unsigned long long)census.in_rows);
        if (!frames) std::fprintf(stderr, "house run: no frame reached shell.display\n");
        if (capture_failed || completed!=captures) {
            std::fprintf(stderr,"house run: HDR check failed (%d of %d receipts)\n",completed,captures);
            return 1;
        }
        if (!frames) return 1;
        if (!save_to.empty() && std::filesystem::exists(save_to) &&
            std::filesystem::equivalent(argv[1], save_to)) {
            std::fprintf(stderr, "house run: use a separate file for --save\n");
            return 1;
        }
    }
    if (!save_to.empty()) {
        const auto saving = std::chrono::steady_clock::now();
        if (!nodus_headless_save_file(top, save_to.c_str())) { std::fprintf(stderr, "house load: cannot save %s\n", save_to.c_str()); return 1; }
        std::printf("house load: saved %s in %.1f s\n", save_to.c_str(),
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - saving).count());
    }
    if (missing) std::fprintf(stderr, "house load: the house declares no %s\n", "shell.input or shell.display");
    return missing ? 1 : 0;
}

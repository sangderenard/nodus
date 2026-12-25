// A Python row compiled ahead of the lay (python_row_results.h), in the owner's order: compiled whole; if that does not work,
// compiled with call-outs to Python; if that does not work either, it stays the Python row it is. Whatever is built is run
// beside the Python row first, in a process of its own, on the same inputs, and is kept only if it answers the same bits and
// is no slower.
#include "python_row.h"

#include "python_row_results.h"
#include "python_row_workflow.h"
#include "plugin_versions.h"
#include "tool_registry.h"
#include "turing_product_adopter.h"
#include "common/tensors/abstraction/abstract_tensor_handle.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <map>
#include <random>
#include <sstream>
#include <thread>

namespace {
namespace fs = std::filesystem;
namespace rows = nodus::python_row;
using rows::PrimitiveType;
using Clock = std::chrono::steady_clock;

double since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

struct Kind { uint32_t dtype; size_t bytes; };
Kind kind_of(PrimitiveType t) {
    switch (t) {
        case PrimitiveType::Float32: return {NODUS_DTYPE_F32, 4};
        case PrimitiveType::Float64: return {NODUS_DTYPE_F64, 8};
        case PrimitiveType::Int8: return {NODUS_DTYPE_I8, 1};
        case PrimitiveType::Int16: return {NODUS_DTYPE_I16, 2};
        case PrimitiveType::Int32: return {NODUS_DTYPE_I32, 4};
        case PrimitiveType::Int64: return {NODUS_DTYPE_I64, 8};
        case PrimitiveType::UInt8: return {NODUS_DTYPE_U8, 1};
        case PrimitiveType::UInt16: return {NODUS_DTYPE_U16, 2};
        case PrimitiveType::UInt32: return {NODUS_DTYPE_U32, 4};
        case PrimitiveType::UInt64: return {NODUS_DTYPE_U64, 8};
        default: return {0, 0};
    }
}
bool is_real(PrimitiveType t) { return t == PrimitiveType::Float32 || t == PrimitiveType::Float64; }

using Values = std::vector<uint64_t>;      // each port's bits, in its own width
template <class T> uint64_t bits(T v) { uint64_t b = 0; std::memcpy(&b, &v, sizeof(v)); return b; }

// A number a port may well be given: nothing, a whole one, a share, a size; or, when asked, one no arithmetic likes.
uint64_t draw(PrimitiveType t, std::mt19937_64& r, bool odd) {
    const auto part = [&] { return std::uniform_real_distribution<double>(0., 1.)(r); };
    const int form = static_cast<int>(r() % 8);
    if (is_real(t)) {
        static const double strange[] = {INFINITY, -INFINITY, NAN, -0., 1e300, 5e-324};
        const double v = odd && form < 3 ? strange[r() % 6]
                       : form == 0 ? 0. : form == 1 ? 1. : form == 2 ? static_cast<double>(r() % 10) : form < 5 ? part() : form == 5 ? -100. * part()
                       : form == 6 ? 100. * part() : 1e5 * part();
        return t == PrimitiveType::Float32 ? bits(static_cast<float>(v)) : bits(v);
    }
    const size_t width = kind_of(t).bytes;
    const uint64_t v = form < 4 ? r() % 2 : form < 6 ? r() % 100 : r();
    return width == 8 ? v : v & ((1ull << (8 * width)) - 1);
}

// One turn of a row on its stack, as a table gives it one. False: the row refused.
bool turn(ITool& tool, const rows::Descriptor& d, const Values& in, Values& out, double& seconds) {
    RawStackFrame raw{};
    std::vector<uint64_t> made;
    bool good = raw_stack_init_frame(raw, 1 << 16);
    for (size_t i = 0; good && i < in.size(); ++i) {
        const Kind k = kind_of(d.inputs[i].type);
        made.push_back(nodus_tensor_create(static_cast<decltype(NODUS_DTYPE_F64)>(k.dtype), 0, nullptr));
        good = made.back() && nodus_tensor_write(made.back(), 0, &in[i], k.bytes) == static_cast<int64_t>(k.bytes) &&
               raw_stack_push_abstract_tensor(raw, nodus::tensors::AbstractTensorHandle{made.back()});
    }
    if (!good) throw std::runtime_error("cannot give the row its inputs");
    ToolStackContext context{};
    context.stack.raw = &raw;
    const auto began = Clock::now();
    tool.execute_stack(context);
    seconds += since(began);
    out.assign(d.outputs.size(), 0);
    if (context.succeeded)
        for (size_t i = d.outputs.size(); i-- > 0;) {
            const Kind k = kind_of(d.outputs[i].type);
            nodus::tensors::AbstractTensorHandle h{};
            NodusTensorDesc desc{};
            if (!raw_stack_pop_abstract_tensor(raw, h) || nodus_tensor_describe(h.id, &desc) != NODUS_OK || static_cast<uint32_t>(desc.dtype) != k.dtype ||
                desc.rank != 0 || nodus_tensor_read(h.id, 0, &out[i], k.bytes) != static_cast<int64_t>(k.bytes))
                throw std::runtime_error("output " + d.outputs[i].name + " is not the row's port");
            nodus_tensor_destroy(h.id);
        }
    for (const uint64_t h : made) nodus_tensor_destroy(h);
    raw_stack_free_mask(raw);
    if (raw.backend) gp_mem_backend_release(raw.backend);
    return context.succeeded;
}

// The same turn on a table's object (table_object.h): a field for each port name, one for a name that is input and output.
struct Fields {
    struct Field { alignas(8) uint8_t bytes[8]; const char* storage; };
    std::map<std::string, Field> of;
    static void* field(void* host, const char* name, uint64_t* count, const char** storage) {
        auto& fields = static_cast<Fields*>(host)->of;
        const auto it = fields.find(name);
        if (it == fields.end()) return nullptr;
        *count = 1;
        *storage = it->second.storage;
        return it->second.bytes;
    }
};
bool turn_on_table(ITool& tool, const rows::Descriptor& d, const Values& in, Values& out, double& seconds) {
    Fields fields;
    for (const auto* ports : {&d.outputs, &d.inputs})
        for (const auto& p : *ports) fields.of[p.name] = {{}, rows::primitive_type_name(p.type)};
    for (size_t i = 0; i < in.size(); ++i) std::memcpy(fields.of[d.inputs[i].name].bytes, &in[i], 8);
    ToolTableObject object{};
    object.host = &fields;
    object.field = &Fields::field;
    ToolStackContext context{};
    context.object = &object;
    const auto began = Clock::now();
    tool.execute_stack(context);
    seconds += since(began);
    out.assign(d.outputs.size(), 0);
    for (size_t i = 0; i < out.size(); ++i) std::memcpy(&out[i], fields.of[d.outputs[i].name].bytes, 8);
    return context.succeeded;
}

bool nan_of(PrimitiveType t, uint64_t b) {
    if (t == PrimitiveType::Float32) { float v; std::memcpy(&v, &b, 4); return std::isnan(v); }
    if (t == PrimitiveType::Float64) { double v; std::memcpy(&v, &b, 8); return std::isnan(v); }
    return false;
}
std::string spelled(PrimitiveType t, uint64_t b) {
    std::ostringstream s;
    s << std::setprecision(17);
    if (t == PrimitiveType::Float32) { float v; std::memcpy(&v, &b, 4); s << v; }
    else if (t == PrimitiveType::Float64) { double v; std::memcpy(&v, &b, 8); s << v; }
    else if (t == PrimitiveType::Int64) s << static_cast<int64_t>(b);
    else s << b;
    return s.str();
}

struct Tally {
    size_t turns = 0, values = 0, refused = 0, apart = 0, nans = 0;
    std::string first;
    double python = 0., built = 0.;
};

// `ticks`: on a table's object, each output an input is named after given back to it on the next turn, as a table's state is;
// otherwise each turn on its own, on the stack.
void compare(ITool& python, ITool& built, const rows::Descriptor& d, uint64_t seed, size_t count, bool odd, bool ticks, Tally& t) {
    std::mt19937_64 r(seed);
    const auto began = Clock::now();
    Values in(d.inputs.size()), a, b;
    const auto fresh = [&] { for (size_t i = 0; i < in.size(); ++i) in[i] = draw(d.inputs[i].type, r, odd); };
    fresh();
    for (size_t n = 0; n < count && since(began) < 15.; ++n) {
        const auto give = ticks ? turn_on_table : turn;
        const bool said = give(python, d, in, a, t.python), answered = give(built, d, in, b, t.built);
        ++t.turns;
        t.refused += !said && !answered;
        std::string apart = said == answered ? "" : said ? "only the built row refused" : "only the Python row refused";
        if (said && answered)
            for (size_t i = 0; i < a.size(); ++i) {
                const auto type = d.outputs[i].type;
                ++t.values;
                if (a[i] == b[i]) continue;
                if (nan_of(type, a[i]) && nan_of(type, b[i])) { ++t.nans; continue; }
                if (apart.empty()) apart = d.outputs[i].name + " is " + spelled(type, a[i]) + " in Python and " + spelled(type, b[i]) + " built";
            }
        if (!apart.empty()) {
            ++t.apart;
            if (t.first.empty()) {
                t.first = apart + " for";
                for (size_t i = 0; i < in.size(); ++i) t.first += " " + d.inputs[i].name + "=" + spelled(d.inputs[i].type, in[i]);
            }
        }
        fresh();
        if (ticks && said)
            for (size_t i = 0; i < in.size(); ++i)
                for (size_t o = 0; o < d.outputs.size(); ++o)
                    if (d.outputs[o].name == d.inputs[i].name && d.outputs[o].type == d.inputs[i].type) in[i] = a[o];
    }
}

std::string counted(const char* what, const Tally& t) {
    std::ostringstream s;
    s << what << ": " << t.turns << " turns, " << t.values << " values, " << t.apart << " turns apart, " << t.refused << " refused by both";
    if (t.nans) s << ", " << t.nans << " values not a number in both with other bits";
    if (!t.first.empty()) s << "; first: " << t.first;
    return s.str();
}

std::string quoted(const std::string& s) { std::ostringstream o; o << std::quoted(s); return o.str(); }

void write_request(const rows::Descriptor& d, const std::string& call_outs, const fs::path& product, const fs::path& contract, const fs::path& file) {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << "{\n \"source_path\": " << quoted(d.source_path) << ",\n \"row_entry\": " << quoted(d.callable_name) << ",\n \"product_name\": " << quoted(rows::row_name(d))
        << ",\n \"tool_id\": " << quoted(d.tool_id) << ",\n \"tool_name\": " << quoted(d.tool_name) << ",\n \"backend\": \"" << (call_outs == "none" ? "llvm" : "fortran")
        << "\",\n \"output_dir\": " << quoted(product.generic_string()) << ",\n \"extraction_contract\": " << quoted(contract.generic_string())
        << ",\n \"allow_uncompiled\": false,\n \"python_row\": {\"module\": " << quoted(d.module_name) << ", \"call_outs\": \"" << call_outs << "\"},\n \"columns\": [";
    const char* comma = "";
    for (const auto* ports : {&d.inputs, &d.outputs})
        for (const auto& p : *ports) {
            out << comma << "\n  {\"name\": " << quoted(p.name) << ", \"role\": \"" << (ports == &d.inputs ? "input" : "output") << "\", \"dtype\": \"" << rows::primitive_type_name(p.type) << "\", \"shape\": []}";
            comma = ",";
        }
    out << "\n ]\n}\n";
}

std::string text_of(const fs::path& p) { std::ifstream in(p, std::ios::binary); return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()}; }
}  // namespace

// The compiled product beside the Python row: "WRAPPER", "SAME" and the notes, in <product>/compared.txt. Exit 0: compared,
// whatever came of it. A process of its own, so that a library that ends its process ends only this one.
int compare_python_row(const fs::path& descriptor, const fs::path& receipt, const fs::path& repo) {
    rows::Descriptor d;
    std::string why;
    if (!rows::read_descriptor(descriptor.string(), &d, &why)) { std::fprintf(stderr, "%s\n", why.c_str()); return 2; }
    const std::string root = repo.string(), library = rows::results_library(repo).string();
    char python_id[1024]{}, built_id[1024]{}, wrapper[4096]{};
    GP_PythonRowDeploymentReport report{};
    GP_TuringProductAdoptionReport adoption{};
    if (!gp_turing_product_adopt_and_load(receipt.string().c_str(), root.c_str(), library.c_str(), &adoption, built_id, sizeof(built_id), wrapper, sizeof(wrapper))) return 3;
    if (!gp_python_row_deploy_and_load(descriptor.string().c_str(), "cpython", nullptr, nullptr, nullptr, nullptr, root.c_str(), library.c_str(), &report, python_id, sizeof(python_id),
                                       nullptr, 0, nullptr, 0)) return 4;
    auto python = tool_registry_global().create(python_id), built = tool_registry_global().create(built_id);
    if (!python || !built) return 5;
    python->initialize(ToolInitContext{});
    built->initialize(ToolInitContext{});
    Tally single, ticks, odd;
    try {
        compare(*python, *built, d, 1, 4000, false, false, single);
        compare(*python, *built, d, 2, 4000, false, true, ticks);
        compare(*python, *built, d, 3, 1000, true, false, odd);
    } catch (const std::exception& e) { std::fprintf(stderr, "%s\n", e.what()); return 6; }
    const size_t turns = single.turns + ticks.turns, answered = turns - single.refused - ticks.refused;
    const double python_us = 1e6 * (single.python + ticks.python) / static_cast<double>(turns), built_us = 1e6 * (single.built + ticks.built) / static_cast<double>(turns);
    const bool same = single.apart + ticks.apart == 0 && answered * 2 >= turns, quicker = built_us <= python_us;
    std::ofstream out(receipt.parent_path() / "compared.txt", std::ios::binary | std::ios::trunc);
    out << "WRAPPER " << wrapper << "\nKEEP " << (same && quicker) << "\n"
        << "COMPARED " << turns << " turns, " << single.values + ticks.values << " values, " << single.apart + ticks.apart << " turns apart\n"
        << "NOTE " << counted("turns on the stack", single) << "\nNOTE " << counted("turns on a table's fields, their state handed on", ticks) << "\n"
        << "NOTE " << counted("turns with infinities, not-a-numbers and numbers at the ends of the range (stated, not a condition)", odd) << "\n";
    const auto each = [](double seconds, const Tally& t) { return 1e6 * seconds / static_cast<double>(t.turns); };
    char times[200];
    std::snprintf(times, sizeof(times), "a turn takes %.2f us built and %.2f us in Python on the stack, %.2f and %.2f us on a table", each(single.built, single), each(single.python, single),
                  each(ticks.built, ticks), each(ticks.python, ticks));
    out << "NOTE " << times << "\n";
    if (answered * 2 < turns) out << "NOTE the Python row refused more than half of the inputs: too little was compared\n";
    python->shutdown();
    built->shutdown();
    return 0;
}

int build_python_row(const PythonRowBuild& b) {
    rows::Descriptor d;
    std::string why;
    if (!rows::read_descriptor(b.descriptor.string(), &d, &why)) { std::fprintf(stderr, "%s\n", why.c_str()); return 1; }
    const auto say = [&](const rows::Result& r) {
        for (const auto& n : r.notes) std::printf("%s\n", n.c_str());
        std::printf("row %s\nresult %s\n", d.tool_id.c_str(), r.verdict == "python" ? "stays Python" : r.verdict.c_str());
        std::fflush(stdout);
    };
    if (const auto kept = b.again ? std::nullopt : rows::current_result(d, b.repo)) { say(*kept); return 0; }
    rows::Result result;
    result.verdict = "python";
    result.row = rows::row_hash(d);
    result.turing = fs::absolute(b.turing).lexically_normal().generic_string();
    if (!fs::is_directory(b.turing / "src" / "compiler")) { std::fprintf(stderr, "No Turing checkout at %s\n", result.turing.c_str()); return 1; }
    result.sources = {{rows::file_hash(d.source_path), fs::absolute(d.source_path).generic_string()}};
    const auto when = std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
    const fs::path home = rows::results_library(b.repo) / "products" / rows::row_name(d), contract = b.turing / "extraction_contracts" / "program_extraction.yaml";
    fs::path keep = home / (when + "-python");
    const auto bytes = [](const rows::Port& p) { return p.type == PrimitiveType::Bytes; };
    const bool tried = std::none_of(d.inputs.begin(), d.inputs.end(), bytes) && std::none_of(d.outputs.begin(), d.outputs.end(), bytes);
    if (!tried)
        result.notes.push_back("not tried: a row with a bytes port has no compiled form a table can run");
    else
        for (const auto& [name, call_outs] : {std::pair<std::string, std::string>{"native", "none"}, {"call-outs", "leaving"}, {"call-outs", "direct"}}) {
            const fs::path product = home / (when + "-" + (call_outs == "none" ? name : call_outs)), request = product / "request.json", receipt = product / "nodus-row-tool-product.receipt";
            std::error_code e;
            fs::create_directories(product, e);
            write_request(d, call_outs, product, contract, request);
            const std::string label = call_outs == "none" ? "compiled whole" : call_outs == "leaving" ? "with every call out of its module left to Python" : "with every call it makes left to Python";
            std::printf("%s: %s, at most %d s\n", d.tool_id.c_str(), label.c_str(), b.limit);
            std::fflush(stdout);
            GP_TuringCompileCancel cancel;
            char error[1024]{};
            std::atomic<int> done{-1};
            const auto began = Clock::now();
            std::thread compiler([&] { done = gp_turing_row_tool_compile_only(b.python.string().c_str(), b.repo.string().c_str(), request.string().c_str(), b.turing.string().c_str(), product.string().c_str(), &cancel, error, sizeof(error)); });
            for (double said = 0.; done < 0; std::this_thread::sleep_for(std::chrono::milliseconds(100))) {
                if (since(began) > b.limit) cancel.requested = true;
                if (since(began) - said >= 15.) { said = since(began); std::printf("  compiling, %.0f s\n", said); std::fflush(stdout); }
            }
            compiler.join();
            std::ostringstream took;
            took << label << " (" << std::fixed << std::setprecision(0) << since(began) << " s): ";
            {
                std::istringstream sources(text_of(product / "python-row-sources.txt"));
                std::vector<std::pair<std::string, std::string>> read;
                for (std::string path; std::getline(sources, path);) read.emplace_back(rows::file_hash(path), path);
                if (!read.empty()) result.sources = std::move(read);
                // Of every try: another compiler may bring a row whole that needed call-outs with this one.
                for (auto& m : rows::read_compiler(product / "python-row-compiler.txt"))
                    if (std::none_of(result.compiler.begin(), result.compiler.end(), [&](const auto& had) { return had.path == m.path && had.sha256 == m.sha256; })) result.compiler.push_back(std::move(m));
            }
            if (done != 1) {
                std::string failure = text_of(product / "failure.txt");
                std::replace(failure.begin(), failure.end(), '\n', ' ');
                result.notes.push_back(took.str() + (done == 2 ? "not finished in the time it was given" : failure.empty() ? error : failure.substr(0, 600)));
                fs::remove_all(product, e);                     // this process's own unfinished work
                continue;
            }
            std::printf("  built; running it beside the Python row\n");
            std::fflush(stdout);
            std::string said;
            const bool ran = nodus::plugin_versions::run("\"" + b.program.string() + "\" \"" + b.descriptor.string() + "\" \"--repo=" + b.repo.string() + "\" \"--compare=" + receipt.string() + "\" 2>&1", &said);
            std::istringstream compared(text_of(product / "compared.txt"));
            bool same = false;
            std::vector<std::string> notes;
            for (std::string line; std::getline(compared, line);) {
                if (line.rfind("WRAPPER ", 0) == 0) result.wrapper = line.substr(8);
                else if (line.rfind("COMPARED ", 0) == 0) result.compared = line.substr(9);
                else if (line == "KEEP 1") same = true;
                else if (line.rfind("NOTE ", 0) == 0) notes.push_back(line.substr(5));
            }
            result.notes.push_back(took.str() + (!ran ? "built, but the comparison did not finish: " + (said.size() > 400 ? said.substr(said.size() - 400) : said) : same ? "built, and kept" : "built, and not kept"));
            result.notes.insert(result.notes.end(), notes.begin(), notes.end());
            if (ran && same) {
                result.verdict = name;
                keep = product;
                std::istringstream lines(text_of(receipt));
                for (std::string line; std::getline(lines, line);)
                    if (std::string file; line.rfind("BINARY ", 0) == 0 && std::istringstream(line.substr(7)) >> std::quoted(file)) result.library = (product / file).generic_string();
                break;
            }
            result.wrapper.clear();
            result.compared.clear();
        }
    if (tried && result.compiler.empty()) {                 // nothing is known of the row: a record would hold for good
        for (const auto& n : result.notes) std::fprintf(stderr, "%s\n", n.c_str());
        std::fprintf(stderr, "The compiler did not start; nothing is kept\n");
        return 1;
    }
    if (!rows::write_result(keep, result)) { std::fprintf(stderr, "Cannot keep the result in %s\n", keep.string().c_str()); return 1; }
    say(result);
    return 0;
}

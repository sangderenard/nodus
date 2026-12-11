// exec_row_test <exec_row_tool.dll> <compressor> <scratch-dir> [core-root]
// Drives the exec tool row the way the thread manager drives any plugin row: a module stack that is reset every
// tick, a number left by an input row that had nothing unread, a tensor handle when a span arrived, one
// execute_stack per tick, and whatever the row left on top of the stack afterwards.
// The compressor must compress standard input to standard output with "-c" and decompress with "-d -c".
#include <chrono>
#include <thread>
#include "exec_row.h"
// ---- platform region: the test's library loading and environment ----
#if defined(_WIN32)
static void* test_library_open(const char* path) { return reinterpret_cast<void*>(LoadLibraryA(path)); }
static void* test_library_symbol(void* lib, const char* name) { return reinterpret_cast<void*>(GetProcAddress(reinterpret_cast<HMODULE>(lib), name)); }
static unsigned long test_last_error() { return GetLastError(); }
static void test_set_env(const char* name, const char* value) { SetEnvironmentVariableA(name, value); }
static unsigned long test_process_id() { return GetCurrentProcessId(); }
#else
#include <dlfcn.h>
#include <unistd.h>
#include <cerrno>
#include <cstdlib>
static void* test_library_open(const char* path) { return dlopen(path, RTLD_NOW | RTLD_LOCAL); }
static void* test_library_symbol(void* lib, const char* name) { return dlsym(lib, name); }
static unsigned long test_last_error() { return static_cast<unsigned long>(errno); }
static void test_set_env(const char* name, const char* value) { if (value) setenv(name, value, 1); else unsetenv(name); }
static unsigned long test_process_id() { return static_cast<unsigned long>(getpid()); }
#endif
// ---- end platform region ----


#include "common/tensors/abstraction/abstract_tensor_handle.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include "tool_api.h"
#include "value_types.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using Handle = nodus::tensors::AbstractTensorHandle;
using Clock = std::chrono::steady_clock;

static int failures = 0;

static void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

struct RecordingHost : HostAPI {
    std::vector<std::string> lines;
    void log(const char* message) override { lines.emplace_back(message ? message : ""); }
    void draw_text(const TextRenderArgs&) override {}
    bool said(const char* part) const {
        for (const std::string& line : lines)
            if (line.find(part) != std::string::npos) return true;
        return false;
    }
};

static CreateToolFn create_tool = nullptr;
static void (*destroy_tool)(ITool*) = nullptr;

static uint64_t tensor_of(const std::string& bytes) {
    const uint64_t shape[1] = {bytes.size()};
    const uint64_t handle = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
    if (handle && !bytes.empty()) nodus_tensor_write(handle, 0, bytes.data(), bytes.size());
    return handle;
}

static std::string bytes_of(uint64_t handle) {
    NodusTensorDesc desc{};
    if (nodus_tensor_describe(handle, &desc) != NODUS_OK) return {};
    std::string out(static_cast<size_t>(desc.total_bytes), '\0');
    if (!out.empty()) nodus_tensor_read(handle, 0, out.data(), out.size());
    return out;
}

// One row in one module: its settings file, its stack, and the tick.
struct Row {
    ITool* tool = nullptr;
    RawStackFrame frame{};
    double longest_ms = 0.0;

    Row(const nodus::exec::RowSettings& settings, const std::string& file) {
        { FileOutputArchive out(file.c_str()); nodus::exec::write_settings(out, settings); }
        tool = create_tool();
        ToolInitContext init{};
        init.serialized_path = file.c_str();
        tool->initialize(init);
        raw_stack_init_frame(frame, 4096);
    }
    ~Row() {
        tool->shutdown();
        destroy_tool(tool);
        raw_stack_free_mask(frame);
    }

    // One tick. `spans` are what the input rows delivered (none: an input row leaves a number instead).
    // Returns the handle the row left on top of the stack, 0 when it left none.
    uint64_t tick(const std::vector<uint64_t>& spans, bool* succeeded = nullptr) {
        raw_stack_reset(frame);
        if (spans.empty()) {
            const double nothing = 0.0;
            raw_stack_push_typed(frame, &nothing, ValueTypeRegistry::global().builtin(VT_FLOAT64));
        }
        for (uint64_t span : spans) raw_stack_push_abstract_tensor(frame, Handle{span});
        ToolStackContext context{};
        context.stack.raw = &frame;
        context.stack.default_type = ValueTypeRegistry::global().builtin(VT_FLOAT64);
        const auto before = Clock::now();
        tool->execute_stack(context);
        const double took = std::chrono::duration<double, std::milli>(Clock::now() - before).count();
        if (took > longest_ms) longest_ms = took;
        if (succeeded) *succeeded = context.succeeded;
        Handle top{};
        return raw_stack_pop_abstract_tensor(frame, top) ? top.id : 0;
    }

    // Tick with nothing arriving until the row leaves a span, or the limit passes.
    uint64_t wait_for_span(int limit_ms) {
        const auto deadline = Clock::now() + std::chrono::milliseconds(limit_ms);
        while (Clock::now() < deadline) {
            if (const uint64_t out = tick({})) return out;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return 0;
    }
};

int main(int argc, char** argv) {
    if (argc < 4) { std::fprintf(stderr, "usage: exec_row_test <exec_row_tool.dll> <compressor> <scratch-dir> [core-root]\n"); return 2; }
    const std::string dll = argv[1], compressor = argv[2], scratch = argv[3], core = argc > 4 ? argv[4] : "C:/dev/Powershell";
    const std::string ffmpeg = argc > 5 ? argv[5] : "";
    void* module = test_library_open(dll.c_str());
    if (!module) { std::fprintf(stderr, "the row DLL did not load (error %lu)\n", test_last_error()); return 2; }
    create_tool = reinterpret_cast<CreateToolFn>(test_library_symbol(module, "create_tool"));
    destroy_tool = reinterpret_cast<void (*)(ITool*)>(test_library_symbol(module, "destroy_tool"));
    auto plugin_init = reinterpret_cast<int (*)(HostAPI*)>(test_library_symbol(module, "plugin_init"));
    if (!create_tool || !destroy_tool || !plugin_init) { std::fprintf(stderr, "the row DLL lacks the plugin exports\n"); return 2; }
    RecordingHost host;
    plugin_init(&host);
    const std::string file = scratch + "/exec_row_settings.bin";
    const nodus::exec::RowSettings pack{compressor, {"-c"}, scratch, 2}, unpack{compressor, {"-d", "-c"}, scratch, 2};

    // A host that declared no core gets a row that starts nothing.
    test_set_env("NODUS_EXEC_CORE_ROOTS", nullptr);
    {
        Row row(pack, file);
        const uint64_t span = tensor_of("abc");
        bool succeeded = true;
        const uint64_t top = row.tick({span}, &succeeded);
        check(!succeeded && top == span, "with no declared core the span is refused and left on the stack");
        check(host.said("declared no core"), "and the host log says why");
        nodus_tensor_destroy(span);
    }
    test_set_env("NODUS_EXEC_CORE_ROOTS", ("C:/nowhere-at-all;" + core).c_str());

    // Declared port layout.
    {
        Row row(pack, file);
        check(row.tool->port_count() == 2 && row.tool->port_spec(0).kind == ToolPortKind::Argument &&
              row.tool->port_spec(0).count == 1 && row.tool->port_spec(1).kind == ToolPortKind::Return &&
              row.tool->port_spec(1).count == 1, "the row declares one argument and one return");

        // In waiting: no span, nothing done, the stack as the input row left it.
        bool succeeded = false, quiet = true;
        for (int i = 0; i < 50; ++i) {
            const size_t before = 8;
            quiet = quiet && row.tick({}, &succeeded) == 0 && succeeded && row.frame.byte_count == before;
        }
        check(quiet, "with no span the row does nothing and leaves the stack alone");
        check(row.longest_ms < 5.0, "an idle tick costs next to nothing");
    }

    // A span through the compressor and back through a second row.
    std::string text;
    for (int i = 0; i < 200000; ++i) text += "triangle_map[" + std::to_string(i % 4096) + "] ";
    {
        Row packer(pack, file), unpacker(unpack, file);
        const uint64_t span = tensor_of(text);
        const auto started = Clock::now();
        bool succeeded = false;
        uint64_t packed = packer.tick({span}, &succeeded);
        check(succeeded, "a span is taken");
        nodus_tensor_destroy(span);                       // its producer owns it; the row already has the bytes
        if (!packed) packed = packer.wait_for_span(60000);
        const std::string squeezed = bytes_of(packed);
        check(packed != 0 && !squeezed.empty() && squeezed.size() < text.size() / 4, "the compressed span comes back, much smaller");
        NodusTensorDesc desc{};
        nodus_tensor_describe(packed, &desc);
        check(desc.dtype == NODUS_DTYPE_U8 && desc.rank == 1, "as a rank-1 U8 tensor");
        uint64_t back = unpacker.tick({packed});
        if (!back) back = unpacker.wait_for_span(60000);
        const double took = std::chrono::duration<double, std::milli>(Clock::now() - started).count();
        check(back != 0 && bytes_of(back) == text, "a second row returns the same bytes");
        std::printf("     %zu bytes -> %zu -> back in %.0f ms; longest tick %.2f ms (pack) %.2f ms (unpack)\n",
                    text.size(), squeezed.size(), took, packer.longest_ms, unpacker.longest_ms);
        check(packer.longest_ms < 50.0 && unpacker.longest_ms < 50.0, "no tick waited for the program");
        nodus_tensor_destroy(packed);
        nodus_tensor_destroy(back);
    }

    // Order: a large span, then small ones on the following ticks, two of them in one tick; more than most_at_once.
    {
        Row packer(pack, file), unpacker(unpack, file);
        std::vector<std::string> sent = {text, "one", std::string(300000, 'z'), "", "five", text.substr(0, 100000)};
        std::vector<uint64_t> inputs;
        for (const std::string& bytes : sent) inputs.push_back(tensor_of(bytes));
        std::vector<uint64_t> packed;
        auto note = [&](uint64_t out) { if (out) packed.push_back(out); };
        note(packer.tick({inputs[0]}));
        note(packer.tick({inputs[1]}));
        note(packer.tick({inputs[2], inputs[3]}));        // two input rows delivered in the same tick
        note(packer.tick({inputs[4]}));
        note(packer.tick({inputs[5]}));
        for (uint64_t input : inputs) nodus_tensor_destroy(input);
        const auto deadline = Clock::now() + std::chrono::seconds(60);
        while (packed.size() < sent.size() && Clock::now() < deadline) { note(packer.tick({})); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
        check(packed.size() == sent.size(), "six spans in, six out");
        bool in_order = packed.size() == sent.size();
        for (size_t i = 0; in_order && i < packed.size(); ++i) {
            uint64_t back = unpacker.tick({packed[i]});
            if (!back) back = unpacker.wait_for_span(60000);
            in_order = back != 0 && bytes_of(back) == sent[i];
            if (back) nodus_tensor_destroy(back);
        }
        check(in_order, "and they come back in the order they went in, an empty span among them");
        for (uint64_t out : packed) nodus_tensor_destroy(out);
        check(packer.tick({}) == 0, "after which the row is in waiting again");
    }

    // The rules a row's program is held to.
    {
        const uint64_t span = tensor_of("abc");
        bool succeeded = true;
        host.lines.clear();
        { Row row({"C:/Program Files/Git/cmd/git.exe", {"--version"}, scratch, 1}, file);
          check(row.tick({span}, &succeeded) == span && !succeeded && host.said("never runs Git"), "a row told to run Git refuses the span"); }
        host.lines.clear();
        { Row row({compressor, {"-c"}, core + "/turing", 1}, file);
          check(row.tick({span}, &succeeded) == span && !succeeded && host.said("inside the core"), "so does a working directory inside the core"); }
        host.lines.clear();
        { Row row({scratch + "/no-such-program.exe", {}, scratch, 1}, file);
          check(row.tick({span}, &succeeded) == span && !succeeded && host.said("could not be started"), "and a program that is not there"); }
        host.lines.clear();
        { Row row(pack, file);
          const uint64_t other = tensor_of("def");
          nodus_tensor_destroy(other);
          check(row.tick({span, other}, &succeeded) == other && !succeeded, "a handle that is no tensor refuses the tick, the stack as it was");
          Handle beneath{};
          check(raw_stack_pop_abstract_tensor(row.frame, beneath) && beneath.id == span, "with the span beneath it still there"); }
        nodus_tensor_destroy(span);
    }

    // A program that fails answers its span with an empty one, says so, and the row goes on working.
    {
        Row unpacker(unpack, file);
        host.lines.clear();
        const uint64_t junk = tensor_of("this is not a compressed span at all, not even a little");
        unpacker.tick({junk});
        nodus_tensor_destroy(junk);
        bool refused_once = false, succeeded = true, early_span = false;
        const auto deadline = Clock::now() + std::chrono::seconds(30);
        while (!refused_once && Clock::now() < deadline) {
            early_span = early_span || unpacker.tick({}, &succeeded) != 0;
            refused_once = !succeeded;
            if (!refused_once) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        check(!early_span, "no span comes back before the failed program has ended");
        check(refused_once && host.said("exit code"), "the tick that finds the failure is refused and the host log has the exit code");
        const uint64_t answer = unpacker.wait_for_span(2000);
        NodusTensorDesc desc{};
        check(answer != 0 && nodus_tensor_describe(answer, &desc) == NODUS_OK && desc.total_bytes == 0 &&
                  desc.rank == 1 && desc.dtype == NODUS_DTYPE_U8,
              "the failed span is answered with one empty U8 span");
        if (answer) nodus_tensor_destroy(answer);
        check(unpacker.wait_for_span(200) == 0, "and with only one");

        // In order: a failure between two good spans is answered between their answers.
        Row packer2(pack, file);
        uint64_t packed_a = 0, packed_b = 0;
        { const uint64_t a = tensor_of("first"); packed_a = packer2.tick({a}); nodus_tensor_destroy(a);
          if (!packed_a) packed_a = packer2.wait_for_span(30000); }
        { const uint64_t b = tensor_of("third"); packed_b = packer2.tick({b}); nodus_tensor_destroy(b);
          if (!packed_b) packed_b = packer2.wait_for_span(30000); }
        const uint64_t bad = tensor_of("not compressed either, and never will be");
        std::vector<std::string> answers;
        uint64_t first = unpacker.tick({packed_a, bad, packed_b});
        nodus_tensor_destroy(bad);
        if (first) answers.push_back(bytes_of(first) + "|" + std::to_string(nodus_tensor_describe(first, &desc) == NODUS_OK ? desc.total_bytes : 99));
        const auto order_deadline = Clock::now() + std::chrono::seconds(30);
        while (answers.size() < 3 && Clock::now() < order_deadline) {
            if (const uint64_t got = unpacker.tick({})) {
                answers.push_back(bytes_of(got) + "|" + std::to_string(nodus_tensor_describe(got, &desc) == NODUS_OK ? desc.total_bytes : 99));
                nodus_tensor_destroy(got);
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        if (first) nodus_tensor_destroy(first);
        if (packed_a) nodus_tensor_destroy(packed_a);
        if (packed_b) nodus_tensor_destroy(packed_b);
        check(answers.size() == 3 && answers[0] == "first|5" && answers[1] == "|0" && answers[2] == "third|5",
              "a failed span between two good ones is answered empty, between their answers");
        Row packer(pack, file);
        const uint64_t fresh = tensor_of("still working");
        uint64_t packed = packer.tick({fresh});
        nodus_tensor_destroy(fresh);
        if (!packed) packed = packer.wait_for_span(30000);
        uint64_t back = unpacker.tick({packed});
        if (!back) back = unpacker.wait_for_span(30000);
        check(back != 0 && bytes_of(back) == "still working", "the row that saw the failure handles the next span");
    }

    // When even the empty answer cannot be made, the failed span keeps its place: the good span behind it does not
    // overtake it, the empty answer comes once it can be made, nothing more comes after, and the host log says
    // "could not be made" once for that span however often the row is ticked.
    {
        auto fail_empty = reinterpret_cast<void (*)(int)>(test_library_symbol(module, "exec_row_fail_empty_answers"));
        check(fail_empty != nullptr, "the row built here has the empty-answer fault switch");
        Row packer4(pack, file), unpacker(unpack, file);
        uint64_t packed_a = 0, packed_b = 0;
        { const uint64_t a = tensor_of("first"); packed_a = packer4.tick({a}); nodus_tensor_destroy(a);
          if (!packed_a) packed_a = packer4.wait_for_span(30000); }
        { const uint64_t b = tensor_of("third"); packed_b = packer4.tick({b}); nodus_tensor_destroy(b);
          if (!packed_b) packed_b = packer4.wait_for_span(30000); }
        const uint64_t bad = tensor_of("not compressed either, and never will be");
        host.lines.clear();
        if (fail_empty) fail_empty(1 << 30);
        NodusTensorDesc desc{};
        auto answer_of = [&](uint64_t got) {
            const std::string text = bytes_of(got) + "|" +
                std::to_string(nodus_tensor_describe(got, &desc) == NODUS_OK ? desc.total_bytes : 99);
            nodus_tensor_destroy(got);
            return text;
        };
        std::vector<std::string> answers;
        if (const uint64_t got = unpacker.tick({packed_a, bad, packed_b})) answers.push_back(answer_of(got));
        nodus_tensor_destroy(bad);
        // Tick until the row says the empty answer is owed, then go on ticking long enough for the good span behind
        // it to have finished: only the answer in front of the failure may come back meanwhile.
        auto said_owed = [&] { size_t n = 0; for (const std::string& l : host.lines) n += l.find("no empty answer could be made") != std::string::npos; return n; };
        const auto owed_deadline = Clock::now() + std::chrono::seconds(30);
        while (said_owed() == 0 && Clock::now() < owed_deadline) {
            if (const uint64_t got = unpacker.tick({})) answers.push_back(answer_of(got));
            else std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        check(said_owed() == 1, "the host log says the empty answer could not be made");
        const auto hold_until = Clock::now() + std::chrono::milliseconds(1500);
        while (Clock::now() < hold_until) {
            if (const uint64_t got = unpacker.tick({})) answers.push_back(answer_of(got));
            else std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        check(answers.size() == 1 && answers[0] == "first|5", "while the empty answer is owed, the good span behind it waits");
        check(said_owed() == 1, "and the log says so once, however often the row is ticked");
        if (fail_empty) fail_empty(0);
        const auto rest_deadline = Clock::now() + std::chrono::seconds(30);
        while (answers.size() < 3 && Clock::now() < rest_deadline) {
            if (const uint64_t got = unpacker.tick({})) answers.push_back(answer_of(got));
            else std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        check(answers.size() == 3 && answers[0] == "first|5" && answers[1] == "|0" && answers[2] == "third|5",
              "once it can be made, the owed empty answer comes in its place, then the good one");
        check(unpacker.wait_for_span(300) == 0, "and no fourth answer comes");
        size_t exit_lines = 0;
        for (const std::string& l : host.lines) exit_lines += l.find("exit code") != std::string::npos;
        check(exit_lines == 1, "the failure itself is reported once");
        if (packed_a) nodus_tensor_destroy(packed_a);
        if (packed_b) nodus_tensor_destroy(packed_b);
    }

    // The settings are the tool's saved state.
    {
        Row row(unpack, file);
        const std::string saved = scratch + "/exec_row_saved.bin";
        { FileOutputArchive out(saved.c_str()); check(row.tool->serialize(out), "the row saves its settings"); }
        FileInputArchive in(saved.c_str());
        nodus::exec::RowSettings read;
        check(nodus::exec::read_settings(in, read) && read.program == compressor && read.arguments == unpack.arguments &&
              read.working_dir == scratch && read.most_at_once == 2, "and they read back the same");
    }
    if (!ffmpeg.empty()) {
        const std::string declaration = scratch + "/ffmpeg_exec_rows.txt";
        { std::ofstream out(declaration);
          out << "row exec.radio.hls\nname Radio HLS\nprogram " << ffmpeg << "\n"
              << "directory " << scratch << "\nmode stream\nqueue_bytes 1048576\n"; }
        std::vector<nodus::exec::DeclaredRow> declared;
        std::string why;
        check(nodus::exec::read_declared_rows(declaration, declared, why) && declared.size() == 1 &&
              declared[0].settings.stream && declared[0].settings.queue_bytes == 1048576,
              "declared streaming row parses from the host's row file");
        // FFmpeg must see multiple PCM tensors on one still-open stdin and publish HLS before shutdown.
        const std::string stem = "exec_stream_" + std::to_string(test_process_id());
        const std::string playlist = scratch + "/" + stem + ".m3u8";
        nodus::exec::RowSettings hls{ffmpeg,
            {"-hide_banner", "-loglevel", "error", "-probesize", "32", "-analyzeduration", "0",
             "-f", "s16le", "-ar", "48000", "-ac", "2",
             "-i", "pipe:0", "-c:a", "aac", "-b:a", "96k", "-f", "hls", "-hls_time", "1",
             "-hls_list_size", "3", "-hls_segment_filename", scratch + "/" + stem + "_%03d.ts",
             "-y", playlist}, scratch, 1, true, 1u << 20};
        Row row(hls, file);
        check(row.tool->port_count() == 1 && row.tool->port_spec(0).kind == ToolPortKind::Argument,
              "stream row has an input and no return port");
        {
            auto limited = hls;
            limited.queue_bytes = 1;
            Row bounded(limited, scratch + "/exec_stream_limited.bin");
            const uint64_t too_large = tensor_of("too large");
            bool succeeded = true;
            check(bounded.tick({too_large}, &succeeded) == too_large && !succeeded,
                  "a full stream queue refuses input without taking its tensor");
            nodus_tensor_destroy(too_large);
        }
        std::string pcm(192000, '\0'); // One second of 48 kHz, stereo, signed 16-bit PCM.
        bool accepted = true;
        for (int i = 0; i < 4; ++i) {
            const uint64_t span = tensor_of(pcm);
            bool succeeded = false;
            row.tick({span}, &succeeded);
            accepted = accepted && succeeded;
            nodus_tensor_destroy(span);
        }
        check(accepted, "successive PCM tensors enter one open FFmpeg pipe");
        bool published = false;
        const auto deadline = Clock::now() + std::chrono::seconds(15);
        while (!published && Clock::now() < deadline) {
            bool succeeded = true;
            row.tick({}, &succeeded);
            if (!succeeded) break;
            std::ifstream file_in(playlist);
            const std::string listing((std::istreambuf_iterator<char>(file_in)), std::istreambuf_iterator<char>());
            published = listing.find(".ts") != std::string::npos;
            if (!published) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (!published) for (const std::string& line : host.lines) std::printf("     host: %s\n", line.c_str());
        check(published, "FFmpeg publishes HLS while the row remains open");
        nodus::exec::RowSettings read;
        { FileOutputArchive out((scratch + "/exec_stream_saved.bin").c_str()); check(row.tool->serialize(out), "stream settings save"); }
        { FileInputArchive in((scratch + "/exec_stream_saved.bin").c_str());
          check(nodus::exec::read_settings(in, read) && read.stream && read.queue_bytes == hls.queue_bytes,
                "stream mode and queue limit restore"); }
    }
    std::printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}

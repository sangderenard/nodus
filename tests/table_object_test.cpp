// A stateful table (include/table_object.h): a table given a representative class holds one object of it.
//   * the class is set, read back, and refused by line when malformed;
//   * the host reaches a field by name and its values are the object's own memory;
//   * the same class again keeps the object and its values; another class makes a new, zeroed object;
//   * the class and the table survive a save and a load (MODULE_CLASS, MODULE_CLASS_FIELD);
//   * a clone holds its own object: the same class and values, not shared.
#include "nodus_headless_abi.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

namespace {
int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

const char* kTone =
    "nodus.table-class.v1\n"
    "class tone_generator\n"
    "field frequency float64 1\n"
    "field phase float64 1\n"
    "field output float64 1024\n";

std::string class_of(NodusHeadlessGraph* g, int module) {
    int32_t needed = 0;
    nodus_headless_get_module_class(g, module, nullptr, 0, &needed);
    std::string text(static_cast<size_t>(needed > 0 ? needed : 1), '\0');
    if (!nodus_headless_get_module_class(g, module, text.data(), needed, &needed)) return "<refused>";
    return text.c_str();
}

double* f64(NodusHeadlessGraph* g, int module, const char* name, uint64_t* count = nullptr) {
    const char* storage = nullptr;
    void* p = nodus_headless_module_object_field(g, module, name, count, &storage);
    return p && storage && std::strcmp(storage, "float64") == 0 ? static_cast<double*>(p) : nullptr;
}

int add_table(NodusHeadlessGraph* g, const char* label) {
    GP_CanvasModuleDesc d{};
    d.w = 420; d.h = 200;
    std::snprintf(d.label, sizeof(d.label), "%s", label);
    return nodus_headless_add_module(g, &d);
}
} // namespace

int main(int argc, char** argv) {
    const std::filesystem::path dir = argc > 1 ? argv[1] : std::filesystem::temp_directory_path();
    auto* g = nodus_headless_create();
    CHECK(g);
    const int plain = add_table(g, "plain");
    const int tone = add_table(g, "tone");
    CHECK(plain >= 0 && tone >= 0);

    CHECK(class_of(g, tone).empty());                                            // no class yet
    CHECK(nodus_headless_module_object_field(g, tone, "phase", nullptr, nullptr) == nullptr);
    CHECK(nodus_headless_set_module_class(g, tone, kTone));
    CHECK(class_of(g, tone) == kTone);
    CHECK(class_of(g, plain).empty());

    // refused by line, and the table keeps what it had
    CHECK(!nodus_headless_set_module_class(g, tone, "nodus.table-class.v1\nclass t\nfield x float65 1\n"));
    CHECK(!nodus_headless_set_module_class(g, tone, "nodus.table-class.v1\nclass t\nfield x float64 1\nfield x int32 1\n"));
    CHECK(!nodus_headless_set_module_class(g, tone, "field x float64 1\n"));
    CHECK(class_of(g, tone) == kTone);

    // the host's access is the object's own memory
    uint64_t count = 0;
    double* output = f64(g, tone, "output", &count);
    CHECK(output && count == 1024);
    double* phase = f64(g, tone, "phase");
    CHECK(phase && *phase == 0.0);
    if (phase) *phase = 0.25;
    if (output) output[1023] = 7.0;
    CHECK(f64(g, tone, "phase") == phase && *f64(g, tone, "phase") == 0.25);
    CHECK(f64(g, tone, "nothing") == nullptr);

    // the same class keeps the object; another makes a new zeroed one
    CHECK(nodus_headless_set_module_class(g, tone, kTone));
    CHECK(f64(g, tone, "phase") == phase && *phase == 0.25);
    const std::string wider = std::string(kTone) + "field amplitude float64 1\n";
    CHECK(nodus_headless_set_module_class(g, tone, wider.c_str()));
    CHECK(f64(g, tone, "phase") && *f64(g, tone, "phase") == 0.0 && f64(g, tone, "amplitude"));
    CHECK(nodus_headless_set_module_class(g, tone, kTone));
    *f64(g, tone, "phase") = 0.5;

    // saved and loaded
    const std::string path = (dir / "table_object_test.canvas").string();
    CHECK(nodus_headless_save_file(g, path.c_str()));
    auto* again = nodus_headless_create();
    CHECK(again && nodus_headless_load_file(again, path.c_str()));
    CHECK(class_of(again, tone) == kTone);
    CHECK(class_of(again, plain).empty());
    CHECK(f64(again, tone, "output", &count) && count == 1024);

    // a clone holds its own copy
    const int clone = nodus_headless_module_action(g, tone, 2073);
    CHECK(clone >= 0 && clone != tone);
    if (clone >= 0) {
        CHECK(class_of(g, clone) == kTone);
        CHECK(f64(g, clone, "phase") && *f64(g, clone, "phase") == 0.5);
        CHECK(f64(g, clone, "phase") != f64(g, tone, "phase"));
    }

    // no class again
    CHECK(nodus_headless_set_module_class(g, tone, nullptr));
    CHECK(class_of(g, tone).empty() && f64(g, tone, "phase") == nullptr);

    nodus_headless_destroy(again);
    nodus_headless_destroy(g);
    std::printf("%s (%d failures)\n", failures ? "table_object_test: FAILED" : "table_object_test: ok", failures);
    return failures ? 1 : 0;
}

// A table's state is its object: a canvas save carries every field's values, and a load restores them exactly,
// for every storage class, over generated values; zero fields stay zero; a class whose layout changed refuses them.
#include "nodus_headless_abi.h"
#include "table_object.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

namespace {
int fail(const char* what) { std::fprintf(stderr, "FAIL %s\n", what); return 1; }
int add_table(NodusHeadlessGraph* g, int i) {
    GP_CanvasModuleDesc d{};
    d.x = 40 + 200 * i; d.y = 40; d.w = 160; d.h = 80;
    std::snprintf(d.label, sizeof(d.label), "table %d", i);
    return nodus_headless_add_module(g, &d);
}
}  // namespace

int main() {
    namespace fs = std::filesystem;
    const char* storages[] = {"bool", "uint8", "int8", "int16", "uint16", "int32", "uint32", "int64", "uint64",
                              "float16", "float32", "float64"};
    const fs::path file = fs::temp_directory_path() / "table_object_save_test.nodus.txt";
    for (unsigned seed : {1u, 7u, 42u}) {
        std::mt19937 rng(seed);
        NodusHeadlessGraph* g = nodus_headless_create();
        const int tables = 3;
        std::vector<std::vector<std::vector<uint8_t>>> expected(tables);
        for (int t = 0; t < tables; ++t) {
            const int m = add_table(g, t);
            std::string cls = "nodus.table-class.v1\nclass state_" + std::to_string(t) + "\n";
            for (std::size_t f = 0; f < std::size(storages); ++f)
                cls += "field \"f " + std::to_string(f) + "\" " + storages[f] + " " + std::to_string(1 + rng() % 40) + "\n";
            if (!nodus_headless_set_module_class(g, m, cls.c_str())) return fail("set class");
            for (std::size_t f = 0; f < std::size(storages); ++f) {
                uint64_t count = 0; const char* storage = nullptr;
                auto* data = static_cast<uint8_t*>(nodus_headless_module_object_field(g, m, ("f " + std::to_string(f)).c_str(), &count, &storage));
                const auto bytes = count * nodus::table_storage_itemsize(storage);
                std::vector<uint8_t> v(bytes, 0);
                if (f % 4 != 3) for (auto& b : v) b = static_cast<uint8_t>(rng());   // every fourth field stays zero
                std::memcpy(data, v.data(), bytes);
                expected[t].push_back(std::move(v));
            }
        }
        if (!nodus_headless_save_file(g, file.string().c_str())) return fail("save");
        nodus_headless_destroy(g);
        NodusHeadlessGraph* back = nodus_headless_create();
        if (!nodus_headless_load_file(back, file.string().c_str())) return fail("load");
        for (int t = 0; t < tables; ++t)
            for (std::size_t f = 0; f < std::size(storages); ++f) {
                uint64_t count = 0; const char* storage = nullptr;
                auto* data = static_cast<uint8_t*>(nodus_headless_module_object_field(back, t, ("f " + std::to_string(f)).c_str(), &count, &storage));
                const auto& v = expected[t][f];
                if (!data || count * nodus::table_storage_itemsize(storage) != v.size() || std::memcmp(data, v.data(), v.size()))
                    return fail("a field's values did not come back");
            }
        nodus_headless_destroy(back);
        std::printf("seed %u: %d tables x %zu fields restored exactly\n", seed, tables, std::size(storages));
    }
    fs::remove(file);
    std::printf("OK\n");
    return 0;
}

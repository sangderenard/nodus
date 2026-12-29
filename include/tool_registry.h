#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "tool_api.h"
#include "tool_ir.h"

class ToolRegistry {
public:
    using Factory = std::function<std::unique_ptr<ITool, std::function<void(ITool*)>>()>;

    struct Entry {
        std::string id;
        std::string name;
        ToolCaps caps = ToolCaps::None;
        std::string source_path;
        Factory factory;
        // The catalogue row this tool is a configured instance of, for a tool registered in memory from settings (a
        // machine's law or feed row): a canvas saves the row under this id, and the row's saved state (ROW_STATE) makes
        // the blank row of that category this tool again. Empty for a tool that is its own row.
        std::string category;
        int auto_mouse_ports = 0;
        int auto_keyboard_ports = 0;
        // The library the tool was loaded from, empty for a tool compiled into an image. The registry is one per process
        // (nodus_tensor_core), so a canvas save finds a row's library here whichever image's plugin loader loaded it.
        std::string library_path;

        bool interprets_python() const {
            if ((caps & ToolCaps::PythonInterpreter) != ToolCaps::None) return true;
            // Legacy interpreter deployment exports the retained .py path and
            // builds a versioned _cpython library. Authored source alone is insufficient.
            const std::string_view source(source_path), library(library_path);
            const auto filename = library.substr(library.find_last_of("/\\") + 1);
            const auto marker = filename.rfind("_cpython");
            return source.ends_with(".py") && marker != std::string_view::npos &&
                   (filename.substr(marker + 8).starts_with("-") ||
                    filename.substr(marker + 8).starts_with("."));
        }
    };

    bool register_tool(Entry entry);
    const Entry* find(const std::string& id) const;
    std::unique_ptr<ITool, std::function<void(ITool*)>> create(const std::string& id) const;
    std::vector<Entry> entries() const;
    bool set_source_path(const std::string& id, const std::string& path);

    bool unregister_tool(const std::string& id);

    // Alias layer (boundary error register, E13): canvas ROWS and definition
    // modules name bare catalog ids ("abstract_tensor.tanh"), while
    // PluginLoader registers versioned unique ids so multiple loads coexist.
    // An alias makes a loaded tool answer to its bare id. Resolution policy,
    // stated once and enforced here:
    //   - find()/create() resolve exact real entries FIRST; an alias never
    //     shadows a real entry (an in-image reference implementation keeps
    //     priority over any loaded witness of the same id);
    //   - registering an alias whose name collides with a real entry is
    //     refused;
    //   - re-registering an existing alias re-points it (latest load wins;
    //     earlier versions stay reachable by their unique ids);
    //   - unregister_tool() drops every alias that points at the removed id.
    // Resolution is exactly one hop: aliases to aliases are refused.
    bool register_alias(const std::string& alias, const std::string& target_id);
    // The id find()/create() would act on for `id` (identity for real
    // entries, target for aliases, empty if unknown).
    std::string resolve(const std::string& id) const;

private:
    std::unordered_map<std::string, Entry> entries_;
    std::unordered_map<std::string, std::string> aliases_;
};

ToolRegistry& tool_registry_global();

namespace tool_ir { ToolRegistry::Entry make_registry_entry(std::shared_ptr<ToolIR> ir); }

// Helper to register a ToolIR directly.
inline bool register_tool_ir(std::shared_ptr<ToolIR> ir) {
    if (!ir) return false;
    return tool_registry_global().register_tool(tool_ir::make_registry_entry(ir));
}

class ToolRegistrar {
public:
    ToolRegistrar(const char* id, const char* name, ToolCaps caps, ToolRegistry::Factory factory);
};

#define REGISTER_TOOL(CLASS, ID, NAME, CAPS) \
    static ToolRegistrar g_tool_registrar_##CLASS(ID, NAME, CAPS, [] { \
        return std::unique_ptr<ITool, std::function<void(ITool*)>>(new CLASS(), [](ITool* p){ delete p; }); \
    })


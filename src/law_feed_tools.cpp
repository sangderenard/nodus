// The law feed rows in the tool registry (include/law_feed_tools.h). The rows themselves are the plugin sources
// module_library/source/tools/law_feed_write.cpp and module_library/source/tools/law_feed_read.cpp, compiled into this
// image the way a composed plugin source is: NODUS_PLUGIN_COMPOSITE with each source's exports renamed (as
// src/fabric_spring_state_tool.cpp does for its rows).
#define NODUS_PLUGIN_COMPOSITE 1
#define NODUS_PLUGIN_FACTORY_NAME nodus_law_feed_write_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_law_feed_write_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_law_feed_write_source
#include "../module_library/source/tools/law_feed_write.cpp"
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME nodus_law_feed_read_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_law_feed_read_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_law_feed_read_source
#include "../module_library/source/tools/law_feed_read.cpp"
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME nodus_law_feed_previous_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_law_feed_previous_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_law_feed_previous_source
#include "../module_library/source/tools/law_feed_previous.cpp"

#include <functional>
#include <memory>

namespace nodus::gpu {
bool register_law_feed_write(ToolRegistry& registry, TensorStateLibraryTool& library, const LawFeedSettings& settings) {
    if (!settings.valid()) return false;
    ToolRegistry::Entry item;
    item.id = settings.id; item.name = "Law feed write"; item.caps = ToolCaps::None;
    item.source_path = nodus_law_feed_write_source();
    item.factory = [&library, settings] {
        return std::unique_ptr<ITool, std::function<void(ITool*)>>(new LawFeedWriteTool(library, settings),
                                                                   [](ITool* t) { nodus_law_feed_write_destroy(t); });
    };
    return registry.register_tool(std::move(item));
}
bool register_law_feed_read(ToolRegistry& registry, TensorStateLibraryTool& library, const LawFeedSettings& settings) {
    if (!settings.valid()) return false;
    ToolRegistry::Entry item;
    item.id = settings.id; item.name = "Law feed read"; item.caps = ToolCaps::None;
    item.source_path = nodus_law_feed_read_source();
    item.factory = [&library, settings] {
        return std::unique_ptr<ITool, std::function<void(ITool*)>>(new LawFeedReadTool(library, settings),
                                                                   [](ITool* t) { nodus_law_feed_read_destroy(t); });
    };
    return registry.register_tool(std::move(item));
}
bool register_law_feed_write(ToolRegistry& registry, const LawFeedSettings& settings) {
    if (!settings.valid() || !settings.object_mode()) return false;
    ToolRegistry::Entry item;
    item.id = settings.id; item.name = "Law feed write"; item.caps = ToolCaps::None; item.category = "nodus.law.feed.write";
    item.source_path = nodus_law_feed_write_source();
    item.factory = [settings] {
        return std::unique_ptr<ITool, std::function<void(ITool*)>>(new LawFeedWriteTool(settings),
                                                                   [](ITool* t) { nodus_law_feed_write_destroy(t); });
    };
    return registry.register_tool(std::move(item));
}
bool register_law_feed_read(ToolRegistry& registry, const LawFeedSettings& settings) {
    if (!settings.valid() || !settings.object_mode()) return false;
    ToolRegistry::Entry item;
    item.id = settings.id; item.name = "Law feed read"; item.caps = ToolCaps::None; item.category = "nodus.law.feed.read";
    item.source_path = nodus_law_feed_read_source();
    item.factory = [settings] {
        return std::unique_ptr<ITool, std::function<void(ITool*)>>(new LawFeedReadTool(settings),
                                                                   [](ITool* t) { nodus_law_feed_read_destroy(t); });
    };
    return registry.register_tool(std::move(item));
}
bool register_law_feed_previous(ToolRegistry& registry, const LawFeedSettings& settings) {
    if (!settings.valid() || !settings.object_mode() || settings.columns.size() % 2) return false;
    ToolRegistry::Entry item;
    item.id = settings.id; item.name = "Law feed previous"; item.caps = ToolCaps::None; item.category = "nodus.law.feed.previous";
    item.source_path = nodus_law_feed_previous_source();
    item.factory = [settings] {
        return std::unique_ptr<ITool, std::function<void(ITool*)>>(new LawFeedPreviousTool(settings),
                                                                   [](ITool* t) { nodus_law_feed_previous_destroy(t); });
    };
    return registry.register_tool(std::move(item));
}
// The categories themselves: each a blank row, made with no settings, which its saved state configures.
bool register_law_categories(ToolRegistry& registry) {
    struct Category { const char* id; const char* name; ITool* (*make)(); void (*destroy)(ITool*); const char* (*source)(); };
    const Category all[] = {
        {"nodus.law.feed.write", "Law feed write", [] { return static_cast<ITool*>(new LawFeedWriteTool()); },
         [](ITool* t) { nodus_law_feed_write_destroy(t); }, [] { return nodus_law_feed_write_source(); }},
        {"nodus.law.feed.read", "Law feed read", [] { return static_cast<ITool*>(new LawFeedReadTool()); },
         [](ITool* t) { nodus_law_feed_read_destroy(t); }, [] { return nodus_law_feed_read_source(); }},
        {"nodus.law.feed.previous", "Law feed previous", [] { return static_cast<ITool*>(new LawFeedPreviousTool()); },
         [](ITool* t) { nodus_law_feed_previous_destroy(t); }, [] { return nodus_law_feed_previous_source(); }},
    };
    bool ok = true;
    for (const auto& c : all) {
        if (registry.find(c.id)) continue;
        ToolRegistry::Entry item;
        item.id = c.id; item.name = c.name; item.caps = ToolCaps::None; item.source_path = c.source();
        const auto make = c.make; const auto destroy = c.destroy;
        item.factory = [make, destroy] { return std::unique_ptr<ITool, std::function<void(ITool*)>>(make(), destroy); };
        ok = registry.register_tool(std::move(item)) && ok;
    }
    return ok;
}
}  // namespace nodus::gpu

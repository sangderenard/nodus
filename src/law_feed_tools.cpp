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
    item.id = settings.id; item.name = "Law feed write"; item.caps = ToolCaps::None;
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
    item.id = settings.id; item.name = "Law feed read"; item.caps = ToolCaps::None;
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
    item.id = settings.id; item.name = "Law feed previous"; item.caps = ToolCaps::None;
    item.source_path = nodus_law_feed_previous_source();
    item.factory = [settings] {
        return std::unique_ptr<ITool, std::function<void(ITool*)>>(new LawFeedPreviousTool(settings),
                                                                   [](ITool* t) { nodus_law_feed_previous_destroy(t); });
    };
    return registry.register_tool(std::move(item));
}
}  // namespace nodus::gpu

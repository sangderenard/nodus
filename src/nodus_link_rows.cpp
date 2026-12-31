// The Nodus link's registration and endpoint table (include/nodus_link_rows.h). The rows themselves are the plugin
// source module_library/source/tools/nodus_link.cpp, compiled into this image the way a composed plugin source is:
// NODUS_PLUGIN_COMPOSITE with its exports renamed (as src/tcp_byte_stream_tool.cpp does for its row).
// Research case 98d49cb8520e44d092c5d134c37c3c32, stage 2.
#define NODUS_PLUGIN_COMPOSITE 1
#define NODUS_PLUGIN_FACTORY_NAME nodus_link_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_link_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_link_source
#include "../module_library/source/tools/nodus_link.cpp"
// The metrics row (module_library/source/tools/link_metrics.cpp), likewise: registered per link as <id>.metrics.
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME nodus_link_metrics_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_link_metrics_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_link_metrics_source
#include "../module_library/source/tools/link_metrics.cpp"
// The route row (module_library/source/tools/link_route.cpp), likewise: registered per hosted link as <id>.route when the
// host has a front route map (set_link_route_map).
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME nodus_link_route_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_link_route_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_link_route_source
#include "../module_library/source/tools/link_route.cpp"
// The returns row and the mint (module_library/source/tools/tensor_returns.cpp, tensor_mint.cpp), likewise, under
// their own ids: "nodus.link.returns" sits on a link's send tables and hands what a send row used up to
// "nodus.link.trash", a mint with no size, which frees it (owner, 2026-11-23: "send the copied into transit data to a
// mint to be disposed of").
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME nodus_link_returns_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_link_returns_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_link_returns_source
#include "../module_library/source/tools/tensor_returns.cpp"
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME nodus_link_trash_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_link_trash_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_link_trash_source
#include "../module_library/source/tools/tensor_mint.cpp"
// The rows that let linked instances look at each other's graphs (graph_peer.h), likewise. Registered once; a table has
// them only where the canvas's owner put them (nodus_headless_share_graph, nodus_headless_view_graph).
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME nodus_graph_sort_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_graph_sort_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_graph_sort_source
#include "../module_library/source/tools/graph_sort.cpp"
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME nodus_root_concentrator_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_root_concentrator_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_root_concentrator_source
#include "../module_library/source/tools/root_concentrator.cpp"
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME nodus_graph_share_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_graph_share_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_graph_share_source
#include "../module_library/source/tools/graph_share.cpp"
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME nodus_graph_view_peer_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_graph_view_peer_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_graph_view_peer_source
#include "../module_library/source/tools/graph_view_peer.cpp"
// The law worker (law_worker.h), likewise: compiled in, so an instance can offer its processors with no compiler of its own.
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME nodus_law_worker_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_law_worker_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_law_worker_source
#include "../module_library/source/tools/law_worker.cpp"
// Rows that travel (row_program.h): the worker that builds and runs them, and the row that hands them over.
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME nodus_row_worker_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_row_worker_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_row_worker_source
#include "../module_library/source/tools/row_worker.cpp"
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME nodus_work_shift_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_work_shift_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_work_shift_source
#include "../module_library/source/tools/work_shift.cpp"
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME nodus_kit_plant_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_kit_plant_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_kit_plant_source
#include "../module_library/source/tools/kit_plant.cpp"
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME nodus_kit_pack_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_kit_pack_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_kit_pack_source
#include "../module_library/source/tools/kit_pack.cpp"
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME nodus_fuse_keeper_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_fuse_keeper_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_fuse_keeper_source
#include "../module_library/source/tools/fuse_keeper.cpp"
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME nodus_graph_page_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_graph_page_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_graph_page_source
#include "../module_library/source/tools/graph_page.cpp"
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME nodus_graph_rest_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_graph_rest_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_graph_rest_source
#include "../module_library/source/tools/graph_rest.cpp"
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME nodus_bytes_as_tensor_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_bytes_as_tensor_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_bytes_as_tensor_source
#include "../module_library/source/tools/bytes_as_tensor.cpp"
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME nodus_tune_offer_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_tune_offer_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_tune_offer_source
#include "../module_library/source/tools/tune_offer.cpp"
// The hub's two rows (module_library/source/tools/link_hub.cpp, registered per link as <id>.hub, and link_hub_sort.cpp), likewise.
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME nodus_link_hub_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_link_hub_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_link_hub_source
#include "../module_library/source/tools/link_hub.cpp"
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME nodus_link_hub_sort_create
#define NODUS_PLUGIN_DESTROY_NAME nodus_link_hub_sort_destroy
#define NODUS_PLUGIN_SOURCE_NAME nodus_link_hub_sort_source
#include "../module_library/source/tools/link_hub_sort.cpp"

namespace nodus::link {
namespace {

std::mutex& endpoints_mutex() { static std::mutex m; return m; }
std::unordered_map<std::string, std::shared_ptr<LinkEndpoint>>& endpoints() {
    static std::unordered_map<std::string, std::shared_ptr<LinkEndpoint>> e; return e;
}
std::unordered_map<std::string, int32_t>& metrics_channels() {   // guarded by endpoints_mutex()
    static std::unordered_map<std::string, int32_t> c; return c;
}
int32_t metrics_channel_of(const std::string& id) {
    std::lock_guard<std::mutex> g(endpoints_mutex());
    auto it = metrics_channels().find(id);
    return it == metrics_channels().end() ? 0 : it->second;
}

// The rows no link owns: the send tables' returns row and their trash (nodus_headless_compose_link_tables), the graph
// records' rows, the workers, the work shift and the kit planter. Registering them again changes nothing.
void shared_rows(ToolRegistry& registry) {
    ToolRegistry::Entry returns;
    returns.id = "nodus.link.returns"; returns.name = "Link returns"; returns.caps = ToolCaps::None;
    returns.source_path = nodus_link_returns_source();
    returns.factory = [] {
        return std::unique_ptr<ITool, std::function<void(ITool*)>>(new TensorReturnsTool("nodus.link.returns"), [](ITool* t) { nodus_link_returns_destroy(t); });
    };
    registry.register_tool(std::move(returns));
    ToolRegistry::Entry trash;
    trash.id = "nodus.link.trash"; trash.name = "Link trash"; trash.caps = ToolCaps::None;
    trash.source_path = nodus_link_trash_source();
    trash.factory = [] {
        return std::unique_ptr<ITool, std::function<void(ITool*)>>(new TensorMintTool("nodus.link.trash"), [](ITool* t) { nodus_link_trash_destroy(t); });
    };
    registry.register_tool(std::move(trash));
    const auto graph_row = [&](const char* row, const char* name, const char* source, ITool* (*make)(), void (*destroy)(ITool*)) {
        ToolRegistry::Entry e;
        e.id = row; e.name = name; e.caps = ToolCaps::None; e.source_path = source;
        e.factory = [make, destroy] { return std::unique_ptr<ITool, std::function<void(ITool*)>>(make(), destroy); };
        registry.register_tool(std::move(e));
    };
    graph_row("nodus.root.concentrator", "Root concentrator", nodus_root_concentrator_source(),
              []() -> ITool* { return new RootConcentratorTool("nodus.root.concentrator"); }, nodus_root_concentrator_destroy);
    graph_row("nodus.graph.sort", "Graph records", nodus_graph_sort_source(),
              []() -> ITool* { return new GraphSortTool("nodus.graph.sort"); }, [](ITool* t) { nodus_graph_sort_destroy(t); });
    graph_row("nodus.graph.share", "Share this graph", nodus_graph_share_source(),
              []() -> ITool* { return new GraphShareTool("nodus.graph.share"); }, [](ITool* t) { nodus_graph_share_destroy(t); });
    graph_row("nodus.graph.view", "Look at a linked graph", nodus_graph_view_peer_source(),
              []() -> ITool* { return new GraphViewPeerTool("nodus.graph.view"); }, [](ITool* t) { nodus_graph_view_peer_destroy(t); });
    graph_row("nodus.link.hub.sort", "Hub packets", nodus_link_hub_sort_source(),
              []() -> ITool* { return new LinkHubSortTool("nodus.link.hub.sort"); }, [](ITool* t) { nodus_link_hub_sort_destroy(t); });
    graph_row("nodus.law.worker", "Law worker", nodus_law_worker_source(),
              []() -> ITool* { return new LawWorkerTool(); }, [](ITool* t) { nodus_law_worker_destroy(t); });
    graph_row("nodus.row.worker", "Row worker", nodus_row_worker_source(),
              []() -> ITool* { return nodus_row_worker_create(); }, [](ITool* t) { nodus_row_worker_destroy(t); });
    graph_row("nodus.work.shift", "Work shift", nodus_work_shift_source(),
              []() -> ITool* { return nodus_work_shift_create(); }, [](ITool* t) { nodus_work_shift_destroy(t); });
    graph_row("nodus.kit.plant", "Kit planter", nodus_kit_plant_source(),
              []() -> ITool* { return nodus_kit_plant_create(); }, [](ITool* t) { nodus_kit_plant_destroy(t); });
    graph_row("nodus.kit.pack", "Kit packer", nodus_kit_pack_source(),
              []() -> ITool* { return nodus_kit_pack_create(); }, [](ITool* t) { nodus_kit_pack_destroy(t); });
    graph_row("nodus.fuse.keeper", "Fuses its canvas", nodus_fuse_keeper_source(),
              []() -> ITool* { return nodus_fuse_keeper_create(); }, [](ITool* t) { nodus_fuse_keeper_destroy(t); });
    graph_row("nodus.graph.page", "Graph page", nodus_graph_page_source(),
              []() -> ITool* { return nodus_graph_page_create(); }, [](ITool* t) { nodus_graph_page_destroy(t); });
    graph_row("nodus.tune.offer", "May be tuned", nodus_tune_offer_source(),
              []() -> ITool* { return nodus_tune_offer_create(); }, [](ITool* t) { nodus_tune_offer_destroy(t); });
    graph_row("nodus.graph.rest", "Rests until watched", nodus_graph_rest_source(),
              []() -> ITool* { return nodus_graph_rest_create(); }, [](ITool* t) { nodus_graph_rest_destroy(t); });
    graph_row("nodus.bytes.as_tensor", "Bytes as tensors", nodus_bytes_as_tensor_source(),
              []() -> ITool* { return nodus_bytes_as_tensor_create(); }, [](ITool* t) { nodus_bytes_as_tensor_destroy(t); });
}

bool register_rows(ToolRegistry& registry, const std::string& id, std::shared_ptr<LinkEndpoint> ep, std::string* error) {
    {
        std::lock_guard<std::mutex> g(endpoints_mutex());
        if (endpoints().count(id)) { if (error) *error = "link " + id + " is already registered"; return false; }
    }
    constexpr LinkRowRole kRoles[4] = {LinkRowRole::ControlSend, LinkRowRole::ControlReceive, LinkRowRole::BulkSend,
                                       LinkRowRole::BulkReceive};
    for (size_t r = 0; r < 4; ++r) {
        const LinkRowRole role = kRoles[r];
        ToolRegistry::Entry entry;
        entry.id = id + link_row_suffix(role);
        entry.name = LinkRow(std::string(), role, nullptr).name_cstr();
        entry.caps = ToolCaps::None;
        entry.source_path = nodus_link_source();
        entry.factory = [rid = entry.id, role, ep] {
            return std::unique_ptr<ITool, std::function<void(ITool*)>>(new LinkRow(rid, role, ep), [](ITool* t) { nodus_link_destroy(t); });
        };
        if (!registry.register_tool(std::move(entry))) {
            for (size_t k = 0; k < r; ++k) registry.unregister_tool(id + link_row_suffix(kRoles[k]));
            if (error) *error = "tool registry refused " + id + link_row_suffix(role);
            return false;
        }
    }
    {   // The metrics row bound to this link, and the generic one (a canvas-loaded copy takes its link from saved state).
        ToolRegistry::Entry entry;
        entry.id = id + ".metrics"; entry.name = "Link metrics"; entry.caps = ToolCaps::Table;
        entry.source_path = nodus_link_metrics_source();
        entry.factory = [rid = entry.id, id] {
            return std::unique_ptr<ITool, std::function<void(ITool*)>>(new LinkMetricsRow(rid, id, LinkMetricsRow::kDefaultWindow, metrics_channel_of(id)), [](ITool* t) { nodus_link_metrics_destroy(t); });
        };
        if (!registry.register_tool(std::move(entry))) {
            for (LinkRowRole role : kRoles) registry.unregister_tool(id + link_row_suffix(role));
            if (error) *error = "tool registry refused " + id + ".metrics";
            return false;
        }
        ToolRegistry::Entry generic;
        generic.id = "nodus.link.metrics"; generic.name = "Link metrics"; generic.caps = ToolCaps::Table;
        generic.source_path = nodus_link_metrics_source();
        generic.factory = [] {
            return std::unique_ptr<ITool, std::function<void(ITool*)>>(new LinkMetricsRow(), [](ITool* t) { nodus_link_metrics_destroy(t); });
        };
        registry.register_tool(std::move(generic));   // already there from an earlier link: fine
    }
    {   // This link's end of its hub; a table has it only where one was asked for (nodus_headless_link_hub).
        ToolRegistry::Entry hub;
        hub.id = id + ".hub"; hub.name = "Link hub"; hub.caps = ToolCaps::None; hub.source_path = nodus_link_hub_source();
        hub.factory = [rid = hub.id, id] {
            return std::unique_ptr<ITool, std::function<void(ITool*)>>(new LinkHubRow(rid, id), [](ITool* t) { nodus_link_hub_destroy(t); });
        };
        registry.register_tool(std::move(hub));
    }
    shared_rows(registry);
    std::lock_guard<std::mutex> g(endpoints_mutex());
    endpoints()[id] = std::move(ep);
    return true;
}

}  // namespace

void register_shared_rows(ToolRegistry& registry) { shared_rows(registry); }

bool register_link_host(ToolRegistry& registry, LinkHostConfig config, uint16_t* listen_port, std::string* error) {
    if (config.id.empty() || config.prefix.empty() || !config.maximum_bulk_bytes) { if (error) *error = "id, prefix and size are required"; return false; }
    std::shared_ptr<LinkEndpoint> ep;
    std::string id = config.id;
    try { ep = std::make_shared<LinkEndpoint>(std::move(config)); }
    catch (const std::exception& e) { if (error) *error = e.what(); return false; }
    if (listen_port) *listen_port = ep->listen_port();
    return register_rows(registry, id, std::move(ep), error);
}

bool register_link_dialer(ToolRegistry& registry, LinkDialConfig config, std::string* error) {
    const bool target_ok = !config.offered.empty() ? !config.hub.empty() : config.udp ? !config.udp_target.broker_host.empty() && !config.udp_target.prefix.empty() && config.udp_target.broker_port
                         : config.wss ? !config.wss_target.host.empty() && !config.wss_target.prefix.empty() && config.wss_target.port
                                      : !config.target.prefix.empty() && config.target.port;
    if (config.id.empty() || !target_ok || !config.maximum_bulk_bytes) {
        if (error) *error = "id, prefix, port and size are required"; return false;
    }
    std::shared_ptr<LinkEndpoint> ep;
    std::string id = config.id;
    try { ep = std::make_shared<LinkEndpoint>(std::move(config)); }
    catch (const std::exception& e) { if (error) *error = e.what(); return false; }
    return register_rows(registry, id, std::move(ep), error);
}

bool register_link_route(ToolRegistry& registry, const std::string& id, const std::string& name, const std::string& map,
                         std::string* error) {
    if (!LinkRouteRow::valid_name(name) || map.empty()) { if (error) *error = "a route needs a name of [A-Za-z0-9._-]{1,64} and a map"; return false; }
    ToolRegistry::Entry entry;
    entry.id = id + ".route"; entry.name = "Link route"; entry.caps = ToolCaps::None;
    entry.source_path = nodus_link_route_source();
    entry.factory = [rid = entry.id, id, name, map] {
        return std::unique_ptr<ITool, std::function<void(ITool*)>>(new LinkRouteRow(rid, id, name, map), [](ITool* t) { nodus_link_route_destroy(t); });
    };
    if (!registry.register_tool(std::move(entry))) { if (error) *error = "tool registry refused " + id + ".route"; return false; }
    return true;
}

static std::shared_ptr<LinkEndpoint> find_endpoint(const std::string& id) {
    std::lock_guard<std::mutex> g(endpoints_mutex());
    auto it = endpoints().find(id);
    return it == endpoints().end() ? nullptr : it->second;
}

bool renew_link_dialer(const std::string& id, const TicketBytes& control, const TicketBytes& bulk) {
    auto ep = find_endpoint(id);
    if (!ep) return false;
    std::lock_guard<std::mutex> g(ep->mutex());
    return ep->renew(control, bulk);
}

bool renew_link_udp_dialer(const std::string& id, const LinkId& link_id, uint64_t expires_at, const Key& key) {
    auto ep = find_endpoint(id);
    if (!ep) return false;
    std::lock_guard<std::mutex> g(ep->mutex());
    return ep->renew(link_id, expires_at, key);
}

bool link_endpoint_report(const std::string& id, EndpointReport* out) {
    auto ep = find_endpoint(id);
    if (!ep) return false;
    std::lock_guard<std::mutex> g(ep->mutex());
    if (out) *out = ep->report();
    return true;
}

EndpointTransport link_endpoint_transport(const std::string& id) {
    auto endpoint = find_endpoint(id);
    if (!endpoint) return EndpointTransport::Unresolved;
    std::lock_guard<std::mutex> lock(endpoint->mutex());
    return endpoint->transport();
}

bool arm_play_link(const std::string& id, const LinkId& link, uint64_t account, uint64_t until, bool renew) {
    auto ep = find_endpoint(id);
    if (!ep || !leased_link_name(id)) return false;
    std::lock_guard<std::mutex> lock(ep->mutex());
    return ep->arm_play(link, account, until, renew);
}
bool disarm_play_link(const std::string& id, const LinkId& link) {
    auto ep = find_endpoint(id);
    if (!ep || !leased_link_name(id)) return false;
    std::lock_guard<std::mutex> lock(ep->mutex());
    return ep->disarm_play(link);
}

bool set_link_buffer(const std::string& id, uint64_t out, uint64_t in) {
    auto ep = find_endpoint(id);
    if (!ep) return false;
    std::lock_guard<std::mutex> g(ep->mutex());
    ep->set_buffer(out, in);
    return true;
}

bool set_link_options(const std::string& id, const LinkOptions& options) {
    auto ep = find_endpoint(id);
    if (!ep || options.pack < -1 || options.pack > 1 || options.repair < -1 || options.repair > kUdpMostRepair || options.seal < 0 || options.seal > 1) return false;
    std::lock_guard<std::mutex> g(ep->mutex());
    return ep->set_options(options);
}
bool link_options(const std::string& id, LinkOptions* out) {
    auto ep = find_endpoint(id);
    if (!ep || !out) return false;
    std::lock_guard<std::mutex> g(ep->mutex());
    *out = ep->options();
    return true;
}

// The endpoints of one hub, by the name both sides know: each locked alone, never under endpoints_mutex().
template <class F> static void each_on_hub(const std::string& hub, F&& f) {
    std::vector<std::pair<std::string, std::shared_ptr<LinkEndpoint>>> all;
    {
        std::lock_guard<std::mutex> g(endpoints_mutex());
        all.assign(endpoints().begin(), endpoints().end());
    }
    for (auto& [id, ep] : all) {
        std::lock_guard<std::mutex> g(ep->mutex());
        if (ep->hub() == hub) f(ep->offered().empty() ? id : ep->offered(), *ep);
    }
}
bool offer_link(const std::string& id, const std::string& hub, uint8_t kind, const std::string& host, uint16_t port) {
    auto ep = find_endpoint(id);
    if (!ep || id == hub || !find_endpoint(hub) || host.empty() || host.size() > 100 || !port) return false;
    std::lock_guard<std::mutex> g(ep->mutex());
    return ep->offer(hub, kind, host, port);
}
bool link_introduction(const std::string& hub, const std::string& id, LinkIntroduction* out) {
    auto ep = find_endpoint(id);
    if (!ep || !out) return false;
    std::lock_guard<std::mutex> g(ep->mutex());
    if (!ep->offers() || ep->hub() != hub) return false;
    *out = ep->introduction();
    return true;
}
std::vector<std::string> links_wanted(const std::string& hub) {
    std::vector<std::string> names;
    each_on_hub(hub, [&](const std::string& name, LinkEndpoint& ep) { if (ep.wanted()) names.push_back(name); });
    return names;
}
void introduce_link(const std::string& hub, const std::string& name, const LinkIntroduction& to) {
    each_on_hub(hub, [&](const std::string&, LinkEndpoint& ep) { if (ep.offered() == name) ep.introduce(to); });
}
void link_refused(const std::string& hub, const std::string& name) {
    each_on_hub(hub, [&](const std::string&, LinkEndpoint& ep) { if (ep.offered() == name) ep.refused(); });
}
std::vector<std::pair<std::string, LinkPeerState>> hub_links(const std::string& hub) {
    std::vector<std::pair<std::string, LinkPeerState>> all;
    each_on_hub(hub, [&](const std::string& name, LinkEndpoint& ep) { all.push_back({name, ep.standing()}); });
    return all;
}
void set_link_peer_state(const std::string& hub, const std::string& name, const LinkPeerState& state) {
    each_on_hub(hub, [&](const std::string& n, LinkEndpoint& ep) { if (n == name) ep.peer = state; });
}
bool link_peer_state(const std::string& id, LinkPeerState* out) {
    auto ep = find_endpoint(id);
    if (!ep || !out) return false;
    std::lock_guard<std::mutex> g(ep->mutex());
    if (!ep->peer) return false;
    *out = *ep->peer;
    return true;
}

void set_link_metrics_channel(const std::string& id, int32_t channel) {
    std::lock_guard<std::mutex> g(endpoints_mutex());
    if (channel > 0) metrics_channels()[id] = channel; else metrics_channels().erase(id);
}

bool close_link(ToolRegistry& registry, const std::string& id) {
    auto ep = find_endpoint(id);
    if (!ep) return false;
    { std::lock_guard<std::mutex> g(ep->mutex()); ep->shut(); }
    unregister_link(registry, id);
    return true;
}

void unregister_link(ToolRegistry& registry, const std::string& id) {
    for (LinkRowRole role : {LinkRowRole::ControlSend, LinkRowRole::ControlReceive, LinkRowRole::BulkSend, LinkRowRole::BulkReceive})
        registry.unregister_tool(id + link_row_suffix(role));
    registry.unregister_tool(id + ".metrics");
    registry.unregister_tool(id + ".hub");
    registry.unregister_tool(id + ".route");   // registered only for a routed host; absent is fine
    std::lock_guard<std::mutex> g(endpoints_mutex());
    endpoints().erase(id);
    metrics_channels().erase(id);
}

}  // namespace nodus::link

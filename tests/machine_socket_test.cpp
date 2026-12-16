// A cabled machine socket keeps its contacts whether or not a chip is fitted.
//
//   socket:  Input x inputs | feed write | <chip, when fitted> | feed read | Output x outputs
//
// The cables on the contacts are made once, with the socket empty. A chip is fitted, removed and fitted again; the
// same cables carry every packet, in order, and the table fires only when its inputs hold a packet each.
#include "machine_table.h"
#include "nodus_headless_abi.h"
#include "tool_registry.h"
#define NODUS_PLUGIN_COMPOSITE 1
#define NODUS_PLUGIN_FACTORY_NAME machine_socket_test_canvas_row_create
#define NODUS_PLUGIN_DESTROY_NAME machine_socket_test_canvas_row_destroy
#define NODUS_PLUGIN_SOURCE_NAME machine_socket_test_canvas_row_source
#include "../module_library/source/tools/canvas_row.cpp"
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME machine_socket_test_air_tx_create
#define NODUS_PLUGIN_DESTROY_NAME machine_socket_test_air_tx_destroy
#define NODUS_PLUGIN_SOURCE_NAME machine_socket_test_air_tx_source
namespace air_tx {
#include "../module_library/source/tools/air_transmit.cpp"
}
#undef NODUS_PLUGIN_FACTORY_NAME
#undef NODUS_PLUGIN_DESTROY_NAME
#undef NODUS_PLUGIN_SOURCE_NAME
#define NODUS_PLUGIN_FACTORY_NAME machine_socket_test_air_rx_create
#define NODUS_PLUGIN_DESTROY_NAME machine_socket_test_air_rx_destroy
#define NODUS_PLUGIN_SOURCE_NAME machine_socket_test_air_rx_source
namespace air_rx {
#include "../module_library/source/tools/air_receive.cpp"
}

#include <array>
#include <cstdio>
#include <string>
#include <vector>

namespace {
int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

// The chip: sum = a + b, on the table's fields.
class Adder final : public ITool {
public:
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = false;
        if (!context.object) return;
        const auto& object = *context.object;
        uint64_t count = 0;
        const char* storage = nullptr;
        const auto* a = static_cast<const double*>(object.field(object.host, "a", &count, &storage));
        const auto* b = static_cast<const double*>(object.field(object.host, "b", &count, &storage));
        auto* sum = static_cast<double*>(object.field(object.host, "sum", &count, &storage));
        if (!a || !b || !sum) return;
        *sum = *a + *b;
        context.succeeded = true;
    }
};

bool push(NodusHeadlessGraph* graph, const char* port, double value, std::vector<std::uint64_t>& sent) {
    const std::uint64_t shape[1] = {1};
    const auto h = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
    nodus_tensor_write(h, 0, &value, sizeof(value));
    NodusHeadlessPublishResult result{};
    sent.push_back(h);
    return nodus_headless_push_token_ex(graph, port, &h, sizeof(h), &result) && result.accepted;
}

bool pull(NodusHeadlessGraph* graph, double& value) {
    std::uint64_t h = 0;
    std::size_t n = 0;
    if (!nodus_headless_pull_token(graph, "sum", &h, sizeof(h), &n) || n != sizeof(h)) return false;
    const bool read = nodus_tensor_read(h, 0, &value, sizeof(value)) == sizeof(value);
    nodus_tensor_destroy(h);
    return read;
}
}  // namespace

int main() {
    nodus::machine::MachineTable table;
    table.machine = "socket-test";
    table.class_text = "nodus.table-class.v1\nclass socket_test\nfield a float64 1\nfield b float64 1\nfield sum float64 1\n";
    table.frame = 1;
    table.inputs = {{"a", "a"}, {"b", "b"}};
    table.outputs = {{"sum", "sum"}};
    table.stages.emplace_back().socketed = true;
    CHECK(tool_registry_global().register_tool({"test.socket.adder", "Adder", ToolCaps::None, {}, [] {
        return ToolRegistry::Factory::result_type(new Adder, [](ITool* tool) { delete tool; });
    }}));

    auto* graph = nodus_headless_create();
    CHECK(graph && nodus_headless_set_scheduler_mode(graph, 1));
    std::string why;
    const int t = nodus::machine::add_cabled_machine_socket(graph, table, "socket", &why);
    CHECK(t >= 0);
    if (t < 0) { std::fprintf(stderr, "%s\n", why.c_str()); return 1; }
    const NodusHeadlessFifoConfig fifo{8, 8, 0, nodus_headless_abstract_tensor_type_id(), 2, 16, 0};
    CHECK(nodus_headless_declare_input_port_ex(graph, "a", t, nodus::machine::machine_contact(table, "a"), &fifo));
    CHECK(nodus_headless_declare_input_port_ex(graph, "b", t, nodus::machine::machine_contact(table, "b"), &fifo));
    CHECK(nodus_headless_declare_output_port_ex(graph, "sum", t, nodus::machine::machine_contact(table, "sum"), &fifo, 1));

    std::vector<std::uint64_t> sent;
    double value = -1;

    // Empty socket: the packets pass through the fields; no law touches them.
    CHECK(push(graph, "a", 2, sent) && push(graph, "b", 3, sent));
    CHECK(nodus_headless_step(graph, 0.));
    CHECK(pull(graph, value) && value == 0.);
    CHECK(!pull(graph, value));

    // Fit the chip: the same cables now reach it.
    CHECK(nodus::machine::bind_machine_socket_tool(graph, t, table, "test.socket.adder", &why));
    CHECK(push(graph, "a", 2, sent) && push(graph, "b", 3, sent));
    CHECK(nodus_headless_step(graph, 0.));
    CHECK(pull(graph, value) && value == 5.);

    // No packets, no firing.
    CHECK(nodus_headless_step(graph, 0.));
    CHECK(!pull(graph, value));

    // Two work orders queued before the table runs come back in order.
    CHECK(push(graph, "a", 1, sent) && push(graph, "b", 1, sent));
    CHECK(push(graph, "a", 10, sent) && push(graph, "b", 20, sent));
    std::vector<double> answers;
    for (int tick = 0; tick < 4 && answers.size() < 2; ++tick) {
        CHECK(nodus_headless_step(graph, 0.));
        while (pull(graph, value)) answers.push_back(value);
    }
    CHECK(answers.size() == 2 && answers[0] == 2. && answers[1] == 30.);

    // Remove the chip and fit it again: the contacts and their cables are still there.
    CHECK(nodus::machine::bind_machine_socket_tool(graph, t, table, {}, &why));
    CHECK(nodus::machine::bind_machine_socket_tool(graph, t, table, "test.socket.adder", &why));
    CHECK(push(graph, "a", 7, sent) && push(graph, "b", 8, sent));
    CHECK(nodus_headless_step(graph, 0.));
    CHECK(pull(graph, value) && value == 15.);

    for (const auto h : sent) nodus_tensor_destroy(h);
    nodus_headless_destroy(graph);
    sent.clear();

    // Places: the shed is a place in the yard, the lab another place of the house. The tool in the shed adds a and b;
    // its sum crosses out of the shed and the yard into the lab, where the relay adds c. Every crossing is an edge.
    CHECK(tool_registry_global().register_tool({nodus::canvas_row::kCanvasRowToolId, "Canvas row", ToolCaps::None, {}, [] {
        return ToolRegistry::Factory::result_type(new nodus::canvas_row::CanvasRow, [](ITool* tool) { delete tool; });
    }}));
    nodus::machine::MachineBench bench;
    bench.identity = "places";
    bench.frame = 1;
    bench.kinds["adder"] = table;
    bench.machines.push_back({"tool", "adder", "", {}});
    bench.machines.push_back({"relay", "adder", "", {}});
    bench.places = {{"yard", ""}, {"shed", "yard"}, {"lab", ""}};
    bench.at = {{"tool", "shed"}, {"relay", "lab"}};
    bench.chips = {{"tool", "test.socket.adder"}, {"relay", "test.socket.adder"}};
    bench.cables.push_back({"tool", "sum", "relay", "a", 0, 0, "ribbon"});
    bench.ports = {{"a", "tool", "a", true}, {"b", "tool", "b", true}, {"c", "relay", "b", true},
                   {"total", "relay", "sum", false}};
    auto* house = nodus_headless_create();
    CHECK(house && nodus_headless_set_scheduler_mode(house, 1));
    nodus::machine::BenchGraph built;
    const bool made = nodus::machine::add_machine_bench(house, bench, -1, 8, built, &why);
    CHECK(made);
    if (!made) std::fprintf(stderr, "%s\n", why.c_str());
    CHECK(built.place.size() == 3 && built.standing.size() == 2);
    const auto give = [&](const char* port, double v) {
        const std::uint64_t shape[1] = {1};
        const auto h = nodus_tensor_create(NODUS_DTYPE_F64, 1, shape);
        nodus_tensor_write(h, 0, &v, sizeof(v));
        sent.push_back(h);
        return nodus_headless_canvas_port_publish(house, port, &h, sizeof(h)) != 0;
    };
    std::vector<double> totals;
    if (made) {
        CHECK(give("a", 2) && give("b", 3) && give("c", 4));
        CHECK(give("a", 10) && give("b", 20) && give("c", 30));
        for (int tick = 0; tick < 64 && totals.size() < 2; ++tick) {
            CHECK(nodus_headless_step(house, 1. / 60.));
            for (;;) {
                std::uint64_t h = 0;
                std::size_t n = 0;
                if (!nodus_headless_canvas_port_consume(house, "total", &h, sizeof(h), &n) || n != sizeof(h)) break;
                double v = 0;
                if (nodus_tensor_read(h, 0, &v, sizeof(v)) == sizeof(v)) totals.push_back(v);
                nodus_tensor_destroy(h);
            }
        }
    }
    CHECK(totals.size() == 2 && totals[0] == 9. && totals[1] == 60.);
    std::printf("places: %zu totals through shed > yard > house > lab\n", totals.size());
    nodus_headless_destroy(house);
    house = nullptr;

    // The same bench with the tool's sum sent by Bluetooth: no port is declared on the shed, the yard or the lab; the
    // pair is an edge into the transmitter, the air, and an edge out of the receiver.
    CHECK(tool_registry_global().register_tool({"nodus.air.transmit", "Air transmit", ToolCaps::None, {}, [] {
        return ToolRegistry::Factory::result_type(air_tx::machine_socket_test_air_tx_create(), [](ITool* t) { delete t; });
    }}));
    CHECK(tool_registry_global().register_tool({"nodus.air.receive", "Air receive", ToolCaps::None, {}, [] {
        return ToolRegistry::Factory::result_type(air_rx::machine_socket_test_air_rx_create(), [](ITool* t) { delete t; });
    }}));
    bench.identity = "radio";
    bench.cables[0].medium = "bluetooth";
    house = nodus_headless_create();
    CHECK(house && nodus_headless_set_scheduler_mode(house, 1));
    nodus::machine::BenchGraph paired;
    const bool radio = nodus::machine::add_machine_bench(house, bench, -1, 8, paired, &why);
    CHECK(radio);
    if (!radio) std::fprintf(stderr, "%s\n", why.c_str());
    CHECK(nodus_headless_canvas_port_count(paired.place["shed"]) == 2);   // a and b come in; the sum goes by air
    CHECK(nodus_headless_canvas_port_count(paired.place["lab"]) == 2);    // c in, total out
    totals.clear();
    if (radio) {
        CHECK(give("a", 1) && give("b", 2) && give("c", 3));
        CHECK(give("a", 100) && give("b", 200) && give("c", 300));
        for (int tick = 0; tick < 64 && totals.size() < 2; ++tick) {
            CHECK(nodus_headless_step(house, 1. / 60.));
            for (;;) {
                std::uint64_t h = 0;
                std::size_t n = 0;
                if (!nodus_headless_canvas_port_consume(house, "total", &h, sizeof(h), &n) || n != sizeof(h)) break;
                double v = 0;
                if (nodus_tensor_read(h, 0, &v, sizeof(v)) == sizeof(v)) totals.push_back(v);
                nodus_tensor_destroy(h);
            }
        }
    }
    CHECK(totals.size() == 2 && totals[0] == 6. && totals[1] == 600.);
    std::printf("radio: %zu totals over the paired air\n", totals.size());
    for (const auto h : sent) nodus_tensor_destroy(h);
    nodus_headless_destroy(house);
    std::printf("%s\n", failures ? "machine_socket_test: FAILED" : "machine_socket_test: ok");
    return failures ? 1 : 0;
}

// The list of running instances (module_library/source/tools/house/running_services.cpp), with this test as the canvas's hook port.
#undef NDEBUG
#include <thread>
#include "house_row_test_ports.h"
#include "../module_library/source/tools/house/running_services.cpp"

namespace {
using namespace nodus;
using namespace nodus::house;
house_test::Ports ports;
std::vector<std::string> running;
int asked = 0;

void canvas() {
    while (!ports.outputs[1].empty()) {
        const auto h = ports.take<std::uint64_t>(1);
        NodusTensorDesc d{};
        nodus_tensor_describe(h, &d);
        std::vector<std::uint8_t> b(std::size_t(d.shape[0])), answer;
        nodus_tensor_read(h, 0, b.data(), b.size());
        nodus_tensor_destroy(h);
        canvas_hook::RequestHead head;
        std::string text;
        const std::uint8_t* data = nullptr;
        assert(canvas_hook::parse(b.data(), b.size(), head, text, data));
        assert(canvas_hook::Op(head.op) == canvas_hook::Op::PeerGraph && head.a == -2 && !(head.tag & graph_peer::kLookLinkTopology));
        ++asked;
        canvas_hook::Result r;
        r.op = head.op; r.tag = head.tag; r.status = 1; r.value = int(running.size());
        graph_peer::Peer peer;
        if (head.row < int(running.size())) {
            peer.name = running[std::size_t(head.row)];
            peer.snapshot.canvases = {{-1, -1, -1, 0, 1}};      // a service has its top canvas at least
            assert(graph_peer::encode_peer(r, peer, answer));
        } else {
            answer.resize(sizeof(r));
            std::memcpy(answer.data(), &r, sizeof(r));
        }
        const std::uint64_t shape[1]{answer.size()};
        const auto out = nodus_tensor_create(NODUS_DTYPE_U8, 1, shape);
        nodus_tensor_write(out, 0, answer.data(), answer.size());
        ports.send(0, out);
    }
}
std::vector<std::string> round(ITool& row) {
    for (int k = 0; k < 300; ++k) {
        ports.run(row);
        canvas();
        if (!ports.outputs[2].empty()) {
            const auto h = ports.take<std::uint64_t>(2);
            NodusTensorDesc d{};
            assert(nodus_tensor_describe(h, &d) == NODUS_OK && d.dtype == NODUS_DTYPE_F64 && d.rank == 2 && d.shape[0] == 24 && d.shape[1] == 6);
            std::array<char, 24 * 48> text{};
            assert(nodus_tensor_read(h, 0, text.data(), text.size()) == std::int64_t(text.size()));
            nodus_tensor_destroy(h);
            std::vector<std::string> names;
            for (std::size_t n = 0; n < 24; ++n) if (text[n * 48]) names.emplace_back(text.data() + n * 48);
            return names;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    assert(!"no answer");
    return {};
}
}

int main() {
    ports.available.fill(true);
    std::unique_ptr<ITool> row(make_running_services());
    assert(round(*row).empty());
    running = {"signal", "holodeck", "house", "holodeck"};
    assert((round(*row) == std::vector<std::string>{"holodeck", "house", "signal"}));
    const int before = asked;
    running = {"house"};
    assert(round(*row) == std::vector<std::string>{"house"});
    assert(asked == before + 1);
    running.clear();
    for (int k = 0; k < 30; ++k) running.push_back("instance " + std::to_string(100 + k));
    assert(round(*row).size() == 24);
    std::puts("running services: ok");
}

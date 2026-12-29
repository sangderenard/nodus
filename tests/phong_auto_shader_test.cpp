// The SHADER switch's AUTO, on the Phong board's panel chip: frame times go in on its profile pin, the shader each lane
// draws with comes out in its panel record.
#include "house/phong_board.h"
#include "house/board_timing_card.h"
#include "nodus_shell_contract.h"
#include "gpu_work_row_tool.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house_row_test_ports.h"
#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <string_view>
using namespace studio::machines;

namespace {
// The PhongStack columns the panel chip reads (tools/house_build/build_compute.cpp).
struct Board {
    struct Column { std::vector<double> real; std::vector<std::int64_t> whole; };
    std::map<std::string,Column,std::less<>> columns;
    Board() {
        for (const char* name : {"powered","coverage","aa","redraw","lane","shader","layers","marks"}) columns[name].whole.resize(1);
        for (const char* name : {"bounce","ev","softness"}) columns[name].real.resize(1);
        columns["digit_mask"].whole.resize(30);
        columns["auto_fast"].whole.resize(phong_lanes);
        columns["lanes"].real.resize(phong_lane_fields*phong_lanes);
        columns["knobs"].real.resize(10);
        columns["profile"].real.resize(6);
        columns["auto_rule"].real.resize(5);
        columns["auto_frames"].real.resize(phong_auto_window*phong_lanes);
        columns["auto_state"].real.resize(phong_auto_fields*phong_lanes);
    }
    Board(const Board&) = delete;
    ToolTableObject object{this,nullptr,[](void* host,const char* name,std::uint64_t* count,const char** storage) -> void* {
        auto& board = *static_cast<Board*>(host);
        const auto found = board.columns.find(std::string_view(name));
        if (found == board.columns.end()) return nullptr;
        auto& column = found->second;
        *count = column.real.empty() ? column.whole.size() : column.real.size();
        *storage = column.real.empty() ? "int64" : "float64";
        return column.real.empty() ? static_cast<void*>(column.whole.data()) : static_cast<void*>(column.real.data());
    }};
};

struct Rig {
    Board board;
    house_test::Ports ports;
    std::unique_ptr<ITool> chip{make_phong_panel()};
    PhongPanelState panel{};
    double clock = 0.;
    Rig() { ports.available[2] = true; turn(); }
    void turn() {
        ports.send(4,ClockSample{clock,0.});
        ports.run(*chip,&board.object);
        while (!ports.outputs[2].empty()) panel = ports.take<PhongPanelState>(2);
        assert(panel.revision);
    }
    void frame(int feed, double ms) { ports.send(0,PhongProfile{ms,ms,-1.,-1.,-1.,double(feed)}); }
    // A frame drawn, shown, and the room clock moved on by its time.
    void draw(int feed, double ms) { clock += ms*.001; frame(feed,ms); turn(); }
    void click(int action, int steps) { ports.send(1,PhongControl{action,steps}); turn(); }
    void set_auto(int feed) {
        click(phong_lane,-phong_lanes);
        if (feed) click(phong_lane,feed);
        click(phong_shader,phong_shader_auto);
    }
    std::int64_t shader(int feed) const { return panel.lanes[std::size_t(feed)].shader; }
};

// Until AUTO is chosen every lane draws with Marble Studio Phong however slow it is.
void starts_on_studio() {
    Rig rig;
    for (int k = 0; k < 200; ++k) rig.draw(0,80.);
    for (int feed = 0; feed < phong_lanes; ++feed) assert(rig.shader(feed) == phong_shader_studio);
}

// Thirty slow frames turn the lane to Base, not twenty-nine; quick frames bring it back after the least stay on Base.
void trips_and_returns() {
    Rig rig;
    rig.set_auto(0);
    assert(rig.shader(0) == phong_shader_studio);
    for (int k = 0; k < 29; ++k) rig.draw(0,40.);
    assert(rig.shader(0) == phong_shader_studio);
    rig.draw(0,40.);
    assert(rig.shader(0) == phong_shader_base);
    const double tripped = rig.clock;
    while (rig.shader(0) == phong_shader_base && rig.clock < tripped+60.) rig.draw(0,8.);
    assert(rig.shader(0) == phong_shader_studio);
    const double stay = rig.clock-tripped;
    assert(stay > 9.9 && stay < 10.2);
}

// Quick drawing has to last: a lane long past its least stay still needs three seconds of it.
void return_needs_quick_seconds() {
    Rig rig;
    rig.set_auto(0);
    for (int k = 0; k < 30; ++k) rig.draw(0,40.);
    for (int k = 0; k < 1000; ++k) rig.draw(0,20.);   // twenty seconds, neither slow nor quick
    assert(rig.shader(0) == phong_shader_base);
    const double quick = rig.clock;
    while (rig.shader(0) == phong_shader_base && rig.clock < quick+60.) rig.draw(0,8.);
    assert(rig.shader(0) == phong_shader_studio);
    assert(rig.clock-quick > 2.9 && rig.clock-quick < 3.5);
}

// Frame times that wander across a mark do not make the shader flap.
void boundary_does_not_flap() {
    for (const double mark : {33.,12.}) {
        Rig rig;
        rig.set_auto(0);
        if (mark == 12.) for (int k = 0; k < 30; ++k) rig.draw(0,40.);
        int turns = 0;
        double last = rig.clock;
        auto now = rig.shader(0);
        for (int k = 0; rig.clock < last+120. && k < 20000; ++k) {
            rig.draw(0,mark+2.*std::sin(k*.7));
            if (rig.shader(0) == now) continue;
            now = rig.shader(0);
            ++turns;
            last = rig.clock;
        }
        assert(turns <= 1);
    }
}

// A view that is always slow with Studio and quick with Base: every stay is at least the rule's.
void heavy_view_keeps_its_stays() {
    Rig rig;
    rig.set_auto(0);
    auto now = rig.shader(0);
    double since = -1e9;
    int turns = 0;
    while (rig.clock < 120.) {
        rig.draw(0,now == phong_shader_base ? 8. : 40.);
        if (rig.shader(0) == now) continue;
        const double stay = rig.clock-since;
        assert(stay >= (now == phong_shader_base ? 9.9 : 2.9));
        now = rig.shader(0);
        since = rig.clock;
        ++turns;
    }
    assert(turns >= 2 && turns <= 20);
}

// Everything queued on the pin is taken in one turn.
void takes_the_whole_queue() {
    Rig rig;
    rig.set_auto(0);
    for (int k = 0; k < 40; ++k) rig.frame(0,40.);
    rig.turn();
    assert(rig.ports.inputs[0].empty());
    assert(rig.shader(0) == phong_shader_base);
}

// Each lane goes by its own feed; a lane whose feed is not drawn does not turn, and turns no other.
void lanes_are_their_own() {
    Rig rig;
    rig.set_auto(0);
    rig.set_auto(1);
    for (int k = 0; k < 60; ++k) rig.draw(1,40.);
    assert(rig.shader(0) == phong_shader_studio && rig.shader(1) == phong_shader_base);
    for (int k = 0; k < 60; ++k) rig.draw(0,8.);
    assert(rig.shader(0) == phong_shader_studio && rig.shader(1) == phong_shader_base);
    rig.clock += 600.;   // nobody watches lane 1 for ten minutes, then it draws one quick frame
    rig.draw(0,8.);
    rig.draw(1,8.);
    assert(rig.shader(1) == phong_shader_base);
}

// The rule is the board's column.
void rule_is_adjustable() {
    Rig rig;
    const double rule[5]{5.,20.,10.,1.,2.};
    std::copy_n(rule,5,rig.board.columns["auto_rule"].real.data());
    rig.set_auto(0);
    for (int k = 0; k < 5; ++k) rig.draw(0,25.);
    assert(rig.shader(0) == phong_shader_base);
    const double tripped = rig.clock;
    while (rig.shader(0) == phong_shader_base && rig.clock < tripped+60.) rig.draw(0,8.);
    assert(rig.clock-tripped > 1.9 && rig.clock-tripped < 2.2);
}

// A lane taken off AUTO draws with its switch's shader at once, and starts again on Studio when put back.
void switch_wins() {
    Rig rig;
    rig.set_auto(0);
    for (int k = 0; k < 30; ++k) rig.draw(0,40.);
    assert(rig.shader(0) == phong_shader_base);
    rig.click(phong_shader,-1);
    assert(rig.shader(0) == phong_shader_cartoon);
    rig.draw(0,40.);
    rig.click(phong_shader,1);
    assert(rig.shader(0) == phong_shader_studio);
}

void frame_quality_selector_orders() {
    Rig rig;
    auto resolve = std::unique_ptr<ITool>(make_phong_resolve());
    PhongSettings settings{};
    settings.addresses = {1,2,3,4,5,8,4096};
    settings.addresses.devices.push_back({1,""});
    MemoryOutputArchive setup;
    assert(settings.serialize(setup));
    MemoryInputArchive input(setup.bytes);
    assert(resolve->deserialize(input));

    house_test::Ports worker;
    worker.available[0] = true;
    worker.access.connected = [](void*,int pin) -> int32_t { return pin != phong_mirror_pin; };
    worker.send(8,NodusShellGpu{});
    const auto expect_level = [&](std::uint64_t frame, std::uint64_t cap) {
        if (frame > 1) worker.send(9,PhongSettled{1,2,frame-1,0});
        worker.send(3,PhongRequest{1280,720,1,0,double(frame)});
        worker.run(*resolve,&rig.board.object);
        unsigned orders = 0;
        while (!worker.outputs[0].empty()) {
            const auto handle = worker.take<std::uint64_t>(0);
            NodusTensorDesc desc{};
            assert(nodus_tensor_describe(handle,&desc) == NODUS_OK);
            if (desc.dtype == NODUS_DTYPE_U64) {
                std::array<std::uint64_t,8> ticket{};
                assert(desc.total_bytes == sizeof(ticket));
                assert(nodus_tensor_read(handle,0,ticket.data(),sizeof(ticket)) == sizeof(ticket));
                assert(ticket[1] == settings.addresses.frame && ticket[3] == frame && ticket[7] == cap);
                ++orders;
            }
            nodus_tensor_destroy(handle);
        }
        assert(orders == 1);
    };
    expect_level(1,phong_levels);  // An old saved board has no switch column.
    rig.board.columns["manual_quality"].whole.resize(1);
    expect_level(2,phong_levels);
    for (std::uint64_t level = 0; level <= phong_levels; ++level) {
        rig.click(phong_manual_quality,0);
        expect_level(3+level,nodus::gpu::kFixedWorkLevel | level);
    }
    rig.click(phong_manual_quality,1);
    expect_level(11,nodus::gpu::kFixedWorkLevel | phong_levels);
    rig.click(phong_manual_quality,0);
    expect_level(12,phong_levels);
    rig.click(phong_manual_quality,4);
    expect_level(13,nodus::gpu::kFixedWorkLevel | 3);
    rig.click(phong_manual_quality,-4);
    expect_level(14,phong_levels);
}
} // namespace

int main() {
    starts_on_studio();
    trips_and_returns();
    return_needs_quick_seconds();
    boundary_does_not_flap();
    heavy_view_keeps_its_stays();
    takes_the_whole_queue();
    lanes_are_their_own();
    rule_is_adjustable();
    switch_wins();
    frame_quality_selector_orders();
    std::puts("phong_auto_shader_test: 10 cases passed");
}

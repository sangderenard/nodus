// What a stopped geometry reader does to the player's picture: the Phong board and the raster row, joined by the mirror
// wire as build_compute.cpp lays it (512 packets, none dropped), with nobody asking for a picture while the house's state
// goes on changing. No scene is loaded and nothing is drawn, so no graphics card is needed.
#include "house/phong_raster.cpp"
#include "nodus_shell_contract.h"
#include "house/phong_board.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house_row_test_ports.h"
#include <cstdio>
#include <iterator>
#include <memory>
using namespace studio::machines;

namespace {
constexpr std::size_t mirror_slots=512;

struct House {
    std::unique_ptr<ITool> board{make_phong_resolve()};
    PhongRasterRowImpl raster;
    house_test::Ports at_board, at_raster;
    std::int64_t powered=1;
    ToolTableObject table{&powered,nullptr,[](void* host,const char*,std::uint64_t* n,const char** type)->void* {
        *n=1; *type="int64"; return host;
    }};
    PhongAddresses addresses{1,2,3,4,5,8,4096};
    std::uint64_t ordered=0;

    House() {
        addresses.devices.push_back({1,""});
        PhongSettings board_settings{};
        board_settings.addresses=addresses;
        load(*board,board_settings);
        PhongRasterSettings raster_settings{};
        raster_settings.phong.addresses=addresses;
        load(raster,raster_settings);
        // The mirror wire takes packets until its slots are full.
        at_board.access.can_publish=[](void* host,int pin,int)->int32_t {
            const auto& p=*static_cast<house_test::Ports*>(host);
            return pin==phong_mirror_pin ? p.outputs[pin].size()<mirror_slots : p.available[pin];
        };
        at_board.available[0]=at_board.available[10]=at_board.available[phong_mirror_pin]=true;
        at_board.send(8,NodusShellGpu{});
    }
    template<class Row,class Settings> static void load(Row& row,const Settings& settings) {
        MemoryOutputArchive out;
        assert(settings.serialize(out));
        MemoryInputArchive in(out.bytes);
        assert(row.deserialize(in));
    }
    // One turn: a changed state record in, the board, then the raster's pass without a ticket.
    void turn(bool changed) {
        if(changed) {
            const std::uint64_t size=8;
            const auto record=nodus_tensor_create(NODUS_DTYPE_U8,1,&size);
            static std::uint64_t value=0;
            ++value;
            assert(record && nodus_tensor_write(record,0,&value,size)==std::int64_t(size));
            at_board.send(phong_state_pin,record);
        }
        at_board.run(*board,&table);
        while(!at_board.outputs[0].empty())nodus_tensor_destroy(at_board.take<std::uint64_t>(0));
        while(!at_board.outputs[10].empty())ordered=at_board.take<PhongWorkState>(10).issued;
        std::swap(at_board.outputs[phong_mirror_pin],at_raster.inputs[5]);
        RawStackFrame frame{};
        raw_stack_init_frame(frame,4096);
        ToolStackContext context{};
        context.stack.raw=&frame;
        context.row_ports=&at_raster.access;
        raster.execute_stack(context);
        assert(context.succeeded);
        raw_stack_free_mask(frame);
        if(frame.backend)gp_mem_backend_release(frame.backend);
        std::swap(at_board.outputs[phong_mirror_pin],at_raster.inputs[5]);
    }
    // Whether the geometry wire has room.
    void reader(bool takes) { at_raster.available[raster_data_geometry_pin]=takes; }
    bool draws(double sequence) {
        at_board.send(3,PhongRequest{1280,720,1,0,sequence});
        for(int k=0;k<100;++k)turn(false);
        return ordered==std::uint64_t(sequence);
    }
};
} // namespace

int main() {
    {
        House house;
        house.reader(true);
        for(int k=0;k<1000;++k)house.turn(true);
        assert(house.at_board.outputs[phong_mirror_pin].empty());
        assert(house.draws(41));
    }
    {
        House house;
        house.reader(false);
        // Up to a full mirror a picture is still ordered.
        for(int k=0;k<100;++k)house.turn(true);
        assert(house.at_board.outputs[phong_mirror_pin].size()>=100);
        assert(house.draws(41));
    }
    {
        House house;
        house.reader(false);
        for(int k=0;k<1000;++k)house.turn(true);
        // The board waits on the raster, the raster on the reader: the player's request is not even read.
        assert(house.at_board.outputs[phong_mirror_pin].size()==mirror_slots);
        assert(!house.draws(41));
        assert(house.at_board.inputs[3].size()==1);
        house.reader(true);
        for(int k=0;k<4;++k)house.turn(false);
        assert(house.ordered==41);
    }
    std::puts("PASS a geometry wire that refuses packets stops the player's picture once the mirror wire is full");
    return 0;
}

#ifdef NDEBUG
#undef NDEBUG
#endif
#include "house/fabricator_job.h"
#include "house_row_test_ports.h"
#include <cmath>
#include <limits>
#include <memory>

using namespace studio::machines;
using house_test::Ports;

namespace {
struct StockBoard {
    std::array<double,2> stock{10.,0.};
    ToolTableObject object{this,nullptr,[](void* host,const char* name,std::uint64_t* count,const char** type)->void* {
        if(std::string_view(name)!="stock")return nullptr;
        *count=2;*type="float64";return static_cast<StockBoard*>(host)->stock.data();
    }};
};
FabricatorOrder order(std::int64_t ticket,std::uint64_t count=1) {
    FabricatorOrder result{};result.ticket=ticket;result.count=count;
    std::strcpy(result.recipe,"cut");std::strcpy(result.order,"actual-cut-order");return result;
}
void step(ITool& job,Ports& ports,StockBoard& board,double dt,bool success=true) {
    ToolStackContext context{};context.dt=dt;context.object=&board.object;context.row_ports=&ports.access;
    job.execute_stack(context);assert(context.succeeded==success);
}
void reloaded(std::unique_ptr<ITool>& row,StockBoard& board) {
    MemoryOutputArchive archive;assert(row->serialize(archive));row.reset(make_fabricator_job());
    MemoryInputArchive in(archive.bytes);assert(row->deserialize(in));
    board.stock={10.,0.}; // the canvas reload's authored opening stock values
}
}

int main() {
    FabricatorJobSettings settings;settings.lanes={"heat-a","offcut"};
    settings.recipes={{"cut","sheet/test","",2.,{{"heat-a",2.}},{{"offcut",.5}}}};
    auto job=std::unique_ptr<ITool>(make_fabricator_job());
    MemoryOutputArchive config;assert(settings.serialize(config));MemoryInputArchive initial(config.bytes);assert(job->deserialize(initial));
    StockBoard board;Ports ports;
    ports.send(0,order(7));ports.send(0,order(8,2));step(*job,ports,board,.25);
    assert(board.stock[0]==8.&&board.stock[1]==0.&&ports.outputs[1].empty());
    reloaded(job,board);step(*job,ports,board,.5);
    assert(board.stock[0]==8.&&board.stock[1]==0.); // active job did not draw twice
    step(*job,ports,board,1.25);assert(board.stock[0]==8.&&board.stock[1]==.5&&ports.outputs[1].empty());
    reloaded(job,board);step(*job,ports,board,.5); // pending completed job and second queued job survive
    assert(board.stock[0]==4.&&board.stock[1]==.5);
    ports.available[1]=ports.available[3]=true;step(*job,ports,board,.5);
    const auto first=ports.take<FabricatorJobDone>(1);
    assert(first.ticket==7&&first.count==1&&std::string_view(first.lot)=="heat-a"&&std::string_view(first.order)=="actual-cut-order");
    assert(ports.take<FabricatorJobReport>(3).kind==FabricatorJobReport::accepted);
    assert(ports.take<FabricatorJobReport>(3).kind==FabricatorJobReport::accepted);
    assert(ports.take<FabricatorJobReport>(3).kind==FabricatorJobReport::finished);
    step(*job,ports,board,3.);
    const auto second=ports.take<FabricatorJobDone>(1);
    assert(second.ticket==8&&second.count==2&&board.stock[0]==4.&&board.stock[1]==1.5);
    assert(ports.take<FabricatorJobReport>(3).kind==FabricatorJobReport::finished);
    step(*job,ports,board,.25);assert(ports.outputs[1].empty());

    board.stock[0]=std::numeric_limits<double>::quiet_NaN();ports.send(0,order(9));step(*job,ports,board,.1);
    assert(std::isnan(board.stock[0])&&ports.outputs[1].empty());
    assert(ports.take<FabricatorJobReport>(3).kind==FabricatorJobReport::accepted);
    const auto refused=ports.take<FabricatorJobReport>(3);
    assert(refused.kind==FabricatorJobReport::refused&&std::string_view(refused.text)=="invalid stock heat-a");
    board.stock={4.,std::numeric_limits<double>::quiet_NaN()};ports.send(0,order(10));
    step(*job,ports,board,2.,false);assert(board.stock[0]==2.&&ports.outputs[1].empty());
    reloaded(job,board);step(*job,ports,board,0.,false);assert(board.stock[0]==2.&&std::isnan(board.stock[1]));
    board.stock[1]=1.5;step(*job,ports,board,0.);
    assert(ports.take<FabricatorJobDone>(1).ticket==10&&board.stock[0]==2.&&board.stock[1]==2.);

    // The old settings archive is still accepted; it contains configuration
    // only, so its machine starts with the authored stock on its first turn.
    MemoryOutputArchive old;house::Writer writer{old};
    const auto& recipe=settings.recipes[0];
    assert(house::open_settings(writer,house::magic("FJOB"),1)&&writer(settings.stock_field)(settings.lanes)(std::uint64_t(1))
        (recipe.name)(recipe.product)(recipe.cost_lane)(recipe.seconds)(std::uint64_t(1))
        (recipe.requires_[0].lane)(recipe.requires_[0].count)(std::uint64_t(1))(recipe.produces[0].lane)(recipe.produces[0].count).ok);
    MemoryInputArchive previous(old.bytes);assert(job->deserialize(previous));
    board.stock={6.,0.};Ports legacy;legacy.available[1]=legacy.available[3]=true;
    legacy.send(0,order(11));step(*job,legacy,board,2.);
    assert(legacy.take<FabricatorJobDone>(1).ticket==11&&board.stock[0]==4.&&board.stock[1]==.5);
}

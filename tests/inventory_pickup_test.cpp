// Inventory and its pose row under backpressure. Exercise each row through its own ports; no house clock is needed.
#include "module_library/source/tools/house/inventory.h"
#include "module_library/source/tools/house/inventory_poses.h"
#include "module_library/source/tools/house/pose_change.h"
#include "module_library/source/tools/house/house_map.h"
#include "module_library/source/tools/house/projectile_signals.h"
#include "tools/house_build/player_permissions.h"

#include <algorithm>
#include <array>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include "house_row_test_ports.h"
#include <cstring>
#include <deque>
#include <memory>
#include <string_view>
#include <vector>

using namespace studio::machines;

namespace {
using house_test::Ports;

InventoryEdit release(int profile,std::string_view revision_and_code) {
    InventoryEdit e{};
    e.kind=InventoryEdit::release;
    e.index=profile;
    assert(revision_and_code.size()<e.text.size());
    std::memcpy(e.text.data(),revision_and_code.data(),revision_and_code.size());
    return e;
}
std::vector<std::int64_t> state(Ports& p, int pin) {
    const auto id=p.take<std::uint64_t>(pin);
    NodusTensorDesc desc{};
    assert(nodus_tensor_describe(id,&desc)==NODUS_OK && desc.rank==1 && desc.dtype==NODUS_DTYPE_I64);
    std::vector<std::int64_t> v(desc.shape[0]);
    const auto bytes=std::int64_t(v.size()*sizeof(std::int64_t));
    assert(nodus_tensor_read(id,0,v.data(),bytes)==bytes);
    nodus_tensor_destroy(id);
    return v;
}
std::vector<PoseChange> poses(Ports& inventory, Ports& pose_ports, ITool& pose_row) {
    pose_ports.send(0,inventory.take<std::uint64_t>(5));
    pose_ports.run(pose_row);
    const auto id=pose_ports.take<std::uint64_t>(1);
    NodusTensorDesc desc{};
    assert(nodus_tensor_describe(id,&desc)==NODUS_OK && desc.rank==1 && desc.dtype==NODUS_DTYPE_U8);
    std::vector<PoseChange> v(desc.shape[0]/sizeof(PoseChange));
    assert(nodus_tensor_read(id,0,v.data(),desc.shape[0])==std::int64_t(desc.shape[0]));
    nodus_tensor_destroy(id);
    return v;
}
bool hidden(const std::vector<PoseChange>& changes,std::uint32_t pose) {
    return std::ranges::any_of(changes,[&](const auto& c){return c.pose==pose && c.matrix==pose_hidden();});
}

void guest_permissions() {
    std::vector<std::istringstream> roots,permissions;
    roots.emplace_back("\"Service cabinet/Safe\"");
    permissions.emplace_back("\"Service cabinet/Safe/button\" \"pickup\" 1");
    permissions.emplace_back("\"Service cabinet/Safe tool/grip\" \"pickup\" 1");
    permissions.emplace_back("\"Service cabinet/Safe tool/grip\" \"hold\" 0");
    const house_build::PlayerPermissions policy(std::move(roots),std::move(permissions));
    assert(!policy.permits("Service cabinet/Safe/button","pickup"));
    assert(policy.permits("Service cabinet/Safe tool/grip","pickup"));
    assert(!policy.permits("Service cabinet/Safe tool/grip","hold"));
    assert(!policy.permits("Service cabinet/Safe tool/grip","fire"));
    InventoryConfig c;
    c.actors=3; c.width=10;
    c.revisions={"fitted","behind","grip"};
    c.output_items=c.workpieces=c.fixed_bins={false,false,false};
    c.portable={true,true,true};
    c.pickup_targets={{0,{1,{.5,0.,0.},{-1.,0.,0.},.1}},
                      {1,{2,{1.,0.,0.},{-1.,0.,0.},.1}},
                      {2,{3,{1.,1.,0.},{-1.,0.,0.},.1}}};
    c.guest_actions={0,InventoryConfig::pickup,InventoryConfig::pickup|InventoryConfig::hold};
    MemoryOutputArchive saved;
    assert(inventory_format::save(c,saved));
    MemoryInputArchive in(saved.bytes);
    auto inventory=std::unique_ptr<ITool>(make_inventory());
    assert(inventory->deserialize(in));
    Ports p; p.available[1]=p.available[10]=p.available[19]=true;
    const InventoryPickupRay blocked{{0.,0.,0.},{1.,0.,0.},1.65,-1};
    const InventoryPickupRay grip{{0.,1.,0.},{1.,0.,0.},1.65,-1};
    p.send(9,ActorUseRay{blocked,{1,true}});
    p.send(9,ActorUseRay{grip,{1,true}});
    p.run(*inventory);
    auto held=state(p,19);
    assert(held[2]==1&&held[held.size()-3]==2&&held.back()==3&&p.outputs[10].empty());
    p.send(0,InventoryOrder{1,{1,true},1,0});
    p.send(0,InventoryOrder{2,{1,true},inventory_hold,2});
    p.send(0,InventoryOrder{3,{2,true},inventory_hold,2});
    p.send(0,InventoryOrder{4,std::uint64_t(ActorAccess{1,true}),inventory_hold,2});
    p.run(*inventory);
    assert(p.take<InventoryReceipt>(1).result==0&&p.take<InventoryReceipt>(1).result==1);
    assert(p.take<InventoryReceipt>(1).result==0&&p.take<InventoryReceipt>(1).result==0);
    while(!p.outputs[19].empty())state(p,19);
    p.send(9,ActorUseRay{blocked,2});
    p.run(*inventory);
    assert(state(p,19)[2]==2);
}

void fixed_cabinet_service() {
    constexpr std::int64_t chassis=0, cover=1, left=2, right=3, driver=4, wrench=5;
    InventoryConfig config;
    config.width=10;
    config.actors=2;
    config.revisions={"", "", "", "", "driver"};
    config.output_items=config.workpieces=config.fixed_bins=config.portable=std::vector<bool>(5,false);
    config.release={{chassis,{}},{cover,{left,right}}};
    config.covers.emplace(cover,std::nullopt);
    config.bench_parent={{cover,chassis},{left,chassis},{right,chassis}};
    config.cover_of_fastener={{left,cover},{right,cover}};
    config.fixed_service={{cover,"small-spanner-revision"}};
    for (int item : {cover,left,right})
        config.pickup_targets.emplace(item,InventoryPickupTarget{10+item,{1.,.25*item,0.},{-1.,0.,0.},.05});
    config.initial.resize(std::size_t(InventoryField::count));
    for (std::size_t f=0; f<config.initial.size(); ++f)
        config.initial[f].resize(f==std::size_t(InventoryField::selected)?2:
            f==std::size_t(InventoryField::slots)?20:f==std::size_t(InventoryField::workbench)?1:5);
    config.initial[std::size_t(InventoryField::tool)][driver]=1;
    config.initial[std::size_t(InventoryField::requires_tool)][left]=1;
    config.initial[std::size_t(InventoryField::requires_tool)][right]=1;
    config.initial[std::size_t(InventoryField::installed)][cover]=cover+1;
    MemoryOutputArchive saved;
    assert(inventory_format::save(config,saved));
    MemoryInputArchive start(saved.bytes);
    auto inventory=std::unique_ptr<ITool>(make_inventory());
    assert(inventory->deserialize(start));
    InventoryPosesSettings settings{{{-1,0,0},{11,1,0},{12,0,0},{13,0,0},{-1,0,0}}};
    MemoryOutputArchive pose_settings;
    assert(settings.serialize(pose_settings));
    MemoryInputArchive pose_start(pose_settings.bytes);
    auto pose_row=std::unique_ptr<ITool>(make_inventory_poses());
    assert(pose_row->deserialize(pose_start));
    Ports p, pose_ports;
    p.available[1]=true;
    pose_ports.available[1]=true;
    std::int64_t ticket{};
    const auto order = [&](std::int64_t action,std::int64_t item) {
        p.send(0,InventoryOrder{++ticket,0,action,item});
        p.run(*inventory);
        const auto reply=p.take<InventoryReceipt>(1);
        assert(reply.ticket==ticket);
        return reply.result;
    };
    const auto use = [&](std::int64_t item,std::int64_t aim,ActorAccess actor=0,double reach=1.5) {
        p.send(20,InventoryServiceOrder{{++ticket,actor,inventory_use,item},{{0.,.25*aim,0.},{1.,0.,0.},reach,-1}});
        p.run(*inventory);
        const auto reply=p.take<InventoryReceipt>(1);
        assert(reply.ticket==ticket);
        return reply.result;
    };
    const auto picture = [&] {
        p.available[5]=true;
        p.run(*inventory);
        p.available[5]=false;
        return poses(p,pose_ports,*pose_row);
    };
    assert(use(cover,cover)==-2 && use(left,left)==-1);
    assert(order(inventory_use,driver)==1 && order(inventory_hold,driver)==1);
    assert(use(left,left)==-1 && order(inventory_use,chassis)==0);
    InventoryEdit arrival=release(0,"small-spanner-revision\tunit-spanner");
    arrival.kind=InventoryEdit::append;
    p.send(2,arrival);
    assert(order(4,wrench)==1 && order(inventory_hold,wrench)==1);
    assert(order(inventory_use,left)==0 && use(left,right)==0 && use(left,left,0,.25)==0);
    assert(use(left,left,{1,true})==0 && use(left,left,1)==-1);
    assert(use(left,left)==1 && use(cover,cover)==-2);
    auto removed=picture();
    assert(hidden(removed,12) && !hidden(removed,11) && !hidden(removed,13));
    assert(use(right,right)==1 && use(cover,cover)==1 && use(left,left)==-4);
    removed=picture();
    assert(hidden(removed,11) && hidden(removed,12) && hidden(removed,13));
    assert(use(cover,cover)==-8 && order(inventory_hold,cover)==1 && use(cover,cover)==2);
    assert(order(inventory_hold,wrench)==1 && use(left,left)==2);
    MemoryOutputArchive checkpoint;
    assert(inventory->serialize(checkpoint));
    MemoryInputArchive restored(checkpoint.bytes);
    inventory.reset(make_inventory());
    assert(inventory->deserialize(restored));
    assert(use(right,right)==2);
    removed=picture();
    assert(!hidden(removed,11) && !hidden(removed,12) && !hidden(removed,13));
}

void actor_custody_survives_reload(bool guest=false) {
    InventoryConfig config;
    config.actors = 3; // local control and two admitted remote players
    config.width = 10;
    config.revisions = {"first", "second"};
    config.output_items = config.workpieces = config.fixed_bins = {false, false};
    config.portable = {true, true};
    if (guest) config.guest_actions={InventoryConfig::pickup|InventoryConfig::hold,InventoryConfig::pickup|InventoryConfig::hold};
    config.pickup_targets = {
        {0, {10, {1., 0., 0.}, {-1., 0., 0.}, .1}},
        {1, {11, {1., 1., 0.}, {-1., 0., 0.}, .1}},
    };
    MemoryOutputArchive empty;
    assert(inventory_format::save(config, empty));
    auto inventory = std::unique_ptr<ITool>(make_inventory());
    MemoryInputArchive starting(empty.bytes);
    assert(inventory->deserialize(starting));
    Ports ports;
    ports.available[19] = true;
    ports.run(*inventory);
    state(ports, 19);

    const auto actor_pickup = [&](std::uint64_t actor, double height) {
        for (int pin = 0; pin < inventory->row_port_count(); ++pin) {
            if (std::string_view(inventory->row_port(pin).name) == "actor pickup") {
                ports.send(pin, ActorUseRay{{{0., height, 0.}, {1., 0., 0.}, 1.65, -1}, {actor,guest}});
                return;
            }
        }
        assert(false && "Missing inventory actor pickup port");
    };
    actor_pickup(1, 0.);
    actor_pickup(2, 1.);
    ports.run(*inventory);
    const auto held = state(ports, 19);
    assert(held[0] == 3 && held[1] == 10 && held[2] == 2);
    const std::size_t carried = inventory_belongings + 3 * 11;
    assert((std::vector<std::int64_t>(held.begin() + carried, held.end()) ==
            std::vector<std::int64_t>{2, 1, 1, 3, 2, 2}));
    MemoryOutputArchive checkpoint;
    assert(inventory->serialize(checkpoint));
    inventory.reset(make_inventory());
    MemoryInputArchive restored(checkpoint.bytes);
    assert(inventory->deserialize(restored));
    ports.run(*inventory);
    assert(state(ports, 19) == held);
}
}

int main() {
    guest_permissions();
    fixed_cabinet_service();
    actor_custody_survives_reload();
    actor_custody_survives_reload(true);
    InventoryConfig config;
    config.actors=1;
    config.width=10;
    config.revisions={"ordinary","formed","cracked"};
    config.output_items={false,true,true};
    config.workpieces={false,true,false};
    config.fixed_bins={false,false,false};
    config.portable={false,false,false};
    config.pickup_targets={{1,{11,{1.,0.,0.},{-1.,0.,0.},.1}},
                           {2,{12,{1.,.5,0.},{-1.,0.,0.},.1}}};
    MemoryOutputArchive saved;
    assert(inventory_format::save(config,saved));
    auto inventory=std::unique_ptr<ITool>(make_inventory());
    MemoryInputArchive start(saved.bytes);
    assert(inventory->deserialize(start));
    InventoryPosesSettings placement{{{10,0,0},{11,0,1},{12,0,1}}};
    MemoryOutputArchive pose_settings;
    assert(placement.serialize(pose_settings));
    auto pose_row=std::unique_ptr<ITool>(make_inventory_poses());
    MemoryInputArchive pose_start(pose_settings.bytes);
    assert(pose_row->deserialize(pose_start));
    Ports p, pose_ports;
    p.available[1]=p.available[5]=pose_ports.available[1]=true;
    // The external state wire is full/unread. The pose consumer still sees initial availability.
    p.run(*inventory);
    auto changes=poses(p,pose_ports,*pose_row);
    assert(!hidden(changes,10) && hidden(changes,11) && hidden(changes,12));
    assert(p.outputs[4].empty());
    // The camera was blocked while the raster received the initial set.
    pose_ports.available[2]=true;
    pose_ports.run(*pose_row);
    const auto id=pose_ports.take<std::uint64_t>(2);
    std::vector<PoseChange> camera(changes.size());
    const auto bytes=std::int64_t(camera.size()*sizeof(PoseChange));
    assert(nodus_tensor_read(id,0,camera.data(),bytes)==bytes && camera==changes);
    nodus_tensor_destroy(id);
    assert(pose_ports.outputs[1].empty());
    pose_ports.available[2]=false;
    p.available[5]=false;
    p.available[4]=true;
    p.send(2,release(1,"formed\tunit-1"));
    InventoryEdit held{InventoryEdit::set,InventoryField::held_by,0,1};
    p.send(2,held);
    p.run(*inventory);
    auto v=state(p,4);
    assert(v[0]==3 && v[3]==1 && v[3+2*3+1]==1);
    assert(p.outputs[5].empty());
    // No further edit is needed to retry the pose wire.
    p.available[5]=true;
    p.run(*inventory);
    changes=poses(p,pose_ports,*pose_row);
    assert(hidden(changes,10) && !hidden(changes,11) && hidden(changes,12));
    // An E pickup is bounded by the walker's ray. A wall before the target blocks it.
    const InventoryPickupRay blocked{{0.,0.,0.},{1.,0.,0.},.4,99};
    p.send(6,blocked);
    p.run(*inventory);
    assert(p.outputs[4].empty());
    assert(p.outputs[7].empty()); // the downstream use wire is full, retaining the original wall bound
    p.available[7]=true;
    p.run(*inventory);
    auto unclaimed=p.take<InventoryPickupRay>(7);
    assert(unclaimed.eye==blocked.eye && unclaimed.direction==blocked.direction &&
           unclaimed.reach==blocked.reach && unclaimed.blocked_pose==blocked.blocked_pose);
    const InventoryPickupRay aimed{{0.,0.,0.},{1.,0.,0.},1.65,-1};
    p.send(6,aimed);
    p.run(*inventory);
    v=state(p,4);
    assert(v[4]==1);
    assert(p.outputs[7].empty()); // a successful pickup cannot also open a door
    changes=poses(p,pose_ports,*pose_row);
    assert(hidden(changes,11));
    // The next unit has a distinct inventory index. Its authored geometry returns to the tray.
    p.send(2,release(1,"formed\tunit-2"));
    p.send(2,release(1,"formed\tunit-2")); // duplicate receipt
    p.send(2,release(2,"cracked\tunit-3"));
    p.run(*inventory);
    v=state(p,4);
    assert(v[0]==4 && v[4]==1 && v[6]==0 && v[3+2*4+3]==1);
    changes=poses(p,pose_ports,*pose_row);
    assert(hidden(changes,10) && !hidden(changes,11) && !hidden(changes,12));
    p.send(6,aimed);
    p.run(*inventory);
    v=state(p,4);
    assert(v[6]==1); // index 3 was collected, not the first unit again
    changes=poses(p,pose_ports,*pose_row);
    assert(hidden(changes,11) && !hidden(changes,12));
    // An incompatible release cannot occupy the formed profile.
    p.send(2,release(1,"cracked\tunit-4"));
    p.run(*inventory);
    v=state(p,4);
    assert(v[0]==5);
    pose_ports.send(0,p.take<std::uint64_t>(5));
    pose_ports.run(*pose_row);
    assert(pose_ports.outputs[1].empty()); // no new visible formed part
    // Save/load retains the exact unit code and all held indices, so duplicate receipts remain harmless.
    MemoryOutputArchive after;
    assert(inventory->serialize(after));
    inventory.reset(make_inventory());
    MemoryInputArchive resume(after.bytes);
    assert(inventory->deserialize(resume));
    p.send(2,release(1,"formed\tunit-2"));
    p.run(*inventory);
    v=state(p,4);
    assert(v[0]==5 && v[4]==1 && v[6]==1);
    nodus_tensor_destroy(p.take<std::uint64_t>(5));

    // A broken part may be collected from its own geometry. It cannot occupy the sound cover's chassis seat.
    config.covers[0]=1;
    config.release[0]={};
    config.mount_revisions[0]="formed";
    config.revisions.push_back("chassis");
    config.output_items.push_back(false);
    config.workpieces.push_back(false);
    config.fixed_bins.push_back(false);
    config.portable.push_back(false);
    config.release[3]={};
    config.bench_parent[0]=3;
    config.initial.resize(std::size_t(InventoryField::count));
    for (int f=0; f<int(InventoryField::count); ++f) {
        auto field=InventoryField(f);
        config.initial[f].resize(field==InventoryField::slots ? config.width :
                                 field==InventoryField::selected || field==InventoryField::workbench ? 1 : 4);
    }
    config.initial[std::size_t(InventoryField::installed)][0]=1;
    MemoryOutputArchive mounts;
    assert(inventory_format::save(config,mounts));
    inventory.reset(make_inventory());
    MemoryInputArchive mount_start(mounts.bytes);
    assert(inventory->deserialize(mount_start));
    InventoryPosesSettings mounted_placement;
    mounted_placement.parts={
        {10,1,0,20,1,0,3},
        {11,0,1,-1,-1,-1,-1,1,{1.,0.,0.}},
        {12,0,1},
        {13,0,0,-1,-1,-1,-1,1,{3.,0.,0.}}};
    mounted_placement.has_workbench=1;
    mounted_placement.workbench={5.,1.,0.};
    MemoryOutputArchive mounted_pose_settings;
    assert(mounted_placement.serialize(mounted_pose_settings));
    MemoryInputArchive mounted_pose_start(mounted_pose_settings.bytes);
    assert(pose_row->deserialize(mounted_pose_start));
    Ports station, mounted_poses;
    station.available[1]=station.available[5]=mounted_poses.available[1]=true;
    std::vector<PoseChange> mounted_changes;
    const auto refresh=[&] {
        while (!station.outputs[5].empty()) mounted_poses.send(0,station.take<std::uint64_t>(5));
        mounted_poses.run(*pose_row);
        if (mounted_poses.outputs[1].empty()) return;
        const auto id=mounted_poses.take<std::uint64_t>(1);
        NodusTensorDesc desc{};
        assert(nodus_tensor_describe(id,&desc)==NODUS_OK && desc.rank==1 && desc.dtype==NODUS_DTYPE_U8);
        mounted_changes.resize(desc.shape[0]/sizeof(PoseChange));
        assert(nodus_tensor_read(id,0,mounted_changes.data(),desc.shape[0])==std::int64_t(desc.shape[0]));
        nodus_tensor_destroy(id);
    };
    const auto moved=[&](std::uint32_t pose,float x,float y,float z) {
        return std::ranges::any_of(mounted_changes,[&](const auto& change) {
            return change.pose==pose && change.mode==pose_multiply && change.matrix[12]==x &&
                   change.matrix[13]==y && change.matrix[14]==z;
        });
    };
    station.run(*inventory);
    refresh();
    assert(!hidden(mounted_changes,10) && hidden(mounted_changes,20) && hidden(mounted_changes,11));
    std::int64_t ticket=0;
    auto order=[&](std::int64_t action,std::int64_t target) {
        station.send(0,InventoryOrder{++ticket,0,action,target});
        station.run(*inventory);
        const auto receipt=station.take<InventoryReceipt>(1);
        assert(receipt.ticket==ticket);
        return receipt.result;
    };
    assert(order(1,3)==1 && order(5,3)==1 && order(3,3)==1);
    refresh();
    assert(moved(10,2.,1.,0.) && hidden(mounted_changes,20));
    station.send(2,release(2,"cracked\tunit-crack"));
    assert(order(4,2)==1 && order(1,0)==1 && order(5,2)==1);
    assert(order(1,0)==-8);
    refresh();
    assert(hidden(mounted_changes,10) && hidden(mounted_changes,20));
    station.send(2,release(1,"formed\tunit-sound"));
    station.run(*inventory);
    refresh();
    assert(!hidden(mounted_changes,11) && hidden(mounted_changes,20));
    assert(order(4,1)==1 && order(5,1)==1);
    refresh();
    assert(hidden(mounted_changes,11) && hidden(mounted_changes,20));
    assert(order(1,0)==2);
    refresh();
    assert(hidden(mounted_changes,10) && !hidden(mounted_changes,20) && hidden(mounted_changes,11));
    station.send(2,release(1,"formed\tunit-next"));
    station.run(*inventory);
    refresh();
    assert(!hidden(mounted_changes,11) && !hidden(mounted_changes,20));
    assert(order(4,4)==1 && order(1,0)==1 && order(5,4)==1 && order(1,0)==2);
    refresh();
    assert(hidden(mounted_changes,10) && !hidden(mounted_changes,20) && hidden(mounted_changes,11));
    // Revision equality is enforced by custody when a saved/edited unit no longer matches the sound seat.
    InventoryEdit bad_revision{};
    bad_revision.kind=InventoryEdit::revision;
    bad_revision.index=4;
    std::memcpy(bad_revision.text.data(),"cracked",7);
    station.send(2,bad_revision);
    station.run(*inventory);
    refresh();
    assert(hidden(mounted_changes,10) && hidden(mounted_changes,20));
    bad_revision.text.fill(0);
    std::memcpy(bad_revision.text.data(),"formed",6);
    station.send(2,bad_revision);
    station.run(*inventory);
    refresh();
    assert(!hidden(mounted_changes,20));
    // Holding the assembled chassis hides both its chassis and its sound mount, and placing it on the bench
    // translates the chosen mounted pose by the same authored offset.
    assert(order(1,3)==1 && order(5,3)==1);
    refresh();
    assert(hidden(mounted_changes,13) && hidden(mounted_changes,20));
    assert(order(3,3)==1);
    refresh();
    assert(!hidden(mounted_changes,20) && moved(20,2.,1.,0.) && moved(13,2.,1.,0.));
    // A sound tray unit also follows its own workbench origin, while the mounted replacement stays on its chassis.
    assert(order(1,3)==1 && order(5,3)==1 && order(1,3)==2);
    assert(order(5,1)==1 && order(3,1)==1);
    refresh();
    assert(moved(11,4.,1.,0.) && !hidden(mounted_changes,20) && !moved(20,2.,1.,0.));
    assert(order(1,1)==1);
    refresh();
    assert(hidden(mounted_changes,11) && !hidden(mounted_changes,20));

    // Original pose packets contained only the inventory fields (and later the availability suffix).
    // They still identify an authored replacement by its installed index without a profile suffix.
    std::vector<std::int64_t> legacy_state(3+6*4+1+10+1,0);
    legacy_state[0]=4; legacy_state[1]=1; legacy_state[2]=10;
    legacy_state[3+4]=2; // seat 0 holds the authored sound part 1
    legacy_state[3+2*4+1]=1;
    const std::uint64_t legacy_shape=legacy_state.size();
    const auto legacy_tensor=nodus_tensor_create(NODUS_DTYPE_I64,1,&legacy_shape);
    const auto legacy_bytes=std::int64_t(legacy_state.size()*sizeof(std::int64_t));
    assert(legacy_tensor && nodus_tensor_write(legacy_tensor,0,legacy_state.data(),legacy_bytes)==legacy_bytes);
    mounted_poses.send(0,legacy_tensor);
    refresh();
    assert(hidden(mounted_changes,10) && !hidden(mounted_changes,20) && hidden(mounted_changes,11));

    // Two coplanar brake-fragment grips can overlap in projected radius. A ray aimed at the rear one's actual
    // center must collect it, not the closer center of its neighbor.
    InventoryConfig fragments;
    fragments.actors=1; fragments.width=10;
    fragments.revisions={"rear","front"};
    fragments.output_items={true,true};
    fragments.workpieces={true,true};
    fragments.fixed_bins={false,false}; fragments.portable={false,false};
    fragments.pickup_targets={{0,{11,{0.,.8572,.689745575},{0.,1.,0.},.12}},
                              {1,{12,{0.,.8572,.59440885},{0.,1.,0.},.12}}};
    MemoryOutputArchive fragment_settings;
    assert(inventory_format::save(fragments,fragment_settings));
    inventory.reset(make_inventory());
    MemoryInputArchive fragment_start(fragment_settings.bytes);
    assert(inventory->deserialize(fragment_start));
    Ports tray; tray.available[4]=true;
    tray.send(2,release(0,"rear\tfragment-rear"));
    tray.send(2,release(1,"front\tfragment-front"));
    const double down=.8572-1.65, forward=.85, length=std::hypot(down,forward);
    const InventoryPickupRay fragment_ray{{0.,1.65,.689745575-.85},{0.,down/length,forward/length},1.65,-1};
    tray.send(6,fragment_ray);
    tray.run(*inventory);
    const auto picked=state(tray,4);
    assert(picked[3]==1 && picked[4]==0);

    // The same use ray collects a loose, already existing tool through the ordinary custody rule.
    InventoryConfig tools;
    tools.actors=1; tools.width=3;
    tools.revisions={"driver"}; tools.output_items={false}; tools.workpieces={false};
    tools.fixed_bins={false}; tools.portable={false};
    tools.pickup_targets={{0,{20,{1.,0.,0.},{0.,0.,0.},.1}}};
    MemoryOutputArchive tool_settings;
    assert(inventory_format::save(tools,tool_settings));
    inventory.reset(make_inventory());
    MemoryInputArchive tool_start(tool_settings.bytes);
    assert(inventory->deserialize(tool_start));
    Ports bench; bench.available[4]=bench.available[7]=true;
    bench.send(2,InventoryEdit{InventoryEdit::set,InventoryField::tool,0,1});
    bench.send(6,aimed);
    bench.run(*inventory);
    assert(state(bench,4)[3]==1 && bench.outputs[7].empty());
    bench.send(6,aimed);
    bench.run(*inventory);
    assert(bench.take<InventoryPickupRay>(7).eye==aimed.eye); // the carried tool is no longer a target

    // A portable lift key grants access only while held by the configured player. Its signal can wait
    // independently of receipts, the state/pose outputs, and an ordinary inventory load.
    InventoryConfig key;
    key.actors=2; key.width=3; key.pickup_actor=1;
    key.revisions={""}; key.output_items={false}; key.workpieces={false};
    key.fixed_bins={false}; key.portable={true}; key.lift_key=0;
    key.pickup_targets={{0,{21,{1.,0.,0.},{0.,0.,0.},.1}}};
    MemoryOutputArchive key_settings;
    assert(inventory_format::save(key,key_settings));
    inventory.reset(make_inventory());
    MemoryInputArchive key_start(key_settings.bytes);
    assert(inventory->deserialize(key_start));
    Ports lift; lift.available[1]=lift.available[8]=true;
    lift.run(*inventory);
    assert(lift.take<std::uint8_t>(8)==0);
    lift.available[4]=true;
    lift.send(9,ActorUseRay{aimed,0}); // a different admitted actor picks up the same authored key
    lift.run(*inventory);
    assert(state(lift,4)[3]==1 && lift.outputs[8].empty());
    lift.available[4]=false;
    lift.send(0,InventoryOrder{2,0,7,0}); // return to its authored place
    lift.send(6,aimed);
    lift.available[8]=false;
    lift.run(*inventory);
    assert(lift.take<InventoryReceipt>(1).result==1 && lift.outputs[8].empty());
    lift.available[8]=true;
    lift.run(*inventory);
    assert(lift.take<std::uint8_t>(8)==1);
    lift.run(*inventory);
    assert(lift.outputs[8].empty());
    lift.available[4]=true;
    lift.run(*inventory);
    const auto held_key=lift.take<std::uint64_t>(4);
    lift.send(0,InventoryOrder{3,1,7,0});
    lift.run(*inventory);
    assert(lift.take<InventoryReceipt>(1).result==1 && lift.take<std::uint8_t>(8)==0);
    nodus_tensor_destroy(lift.take<std::uint64_t>(4));
    lift.send(3,held_key);
    lift.run(*inventory);
    assert(lift.take<std::uint8_t>(8)==1 && state(lift,4)[3]==2);
    MemoryOutputArchive key_resume;
    assert(inventory->serialize(key_resume));
    inventory.reset(make_inventory());
    MemoryInputArchive key_restored(key_resume.bytes);
    assert(inventory->deserialize(key_restored));
    lift.run(*inventory);
    assert(lift.take<std::uint8_t>(8)==1 && state(lift,4)[3]==2);

    // The admitted actor's actual equipped pistol is the only source of a
    // shot. A blocked output must leave its input and loaded state intact.
    InventoryConfig weapons;
    weapons.actors=2; weapons.width=10;
    weapons.revisions={"first","second","wrong","matching","slug","primer","filler"};
    weapons.output_items.assign(7,false); weapons.workpieces.assign(7,true);
    weapons.fixed_bins.assign(7,false); weapons.portable.assign(7,true);
    weapons.game_items={{0,{"pistol","mode-a",1}},{1,{"pistol","mode-b",1}},
        {2,{"case","mode-b",0}},{3,{"case","mode-a",0}},{4,{"slug","mode-a",0}},
        {5,{"primer","",0}},{6,{"filler","",0}}};
    MemoryOutputArchive weapon_settings;
    assert(inventory_format::save(weapons,weapon_settings));
    inventory.reset(make_inventory());
    MemoryInputArchive weapon_start(weapon_settings.bytes);
    assert(inventory->deserialize(weapon_start));
    Ports game;
    game.available[1]=true;
    game.send(0,InventoryOrder{1,0,1,0}); game.send(0,InventoryOrder{2,0,5,0});
    game.send(0,InventoryOrder{3,1,1,1}); game.send(0,InventoryOrder{4,1,5,1});
    game.run(*inventory);
    for(int i=0;i<4;++i)assert(game.take<InventoryReceipt>(1).result==1);
    const AdmittedFire first_fire{0,{1.,2.,3.},{1.,0.,0.}};
    game.available[12]=true;
    game.send(11,AdmittedFire{{0,true},first_fire.eye,first_fire.direction});
    game.run(*inventory);
    assert(game.outputs[12].empty());
    game.available[12]=false;
    game.send(11,first_fire);
    game.run(*inventory);
    assert(game.inputs[11].size()==1 && game.outputs[12].empty());
    game.available[12]=true;
    game.run(*inventory);
    const auto first_shot=game.take<ActorShotRequest>(12);
    assert(first_shot.actor==0 && first_shot.item==0 && first_shot.request.ticket==1 && first_shot.request.eye==first_fire.eye &&
        first_shot.request.direction==first_fire.direction && std::string(first_shot.request.calibre.data())=="mode-a");
    game.send(11,first_fire);
    game.run(*inventory);
    assert(game.outputs[12].empty()); // already spent
    MemoryOutputArchive weapon_resume;
    assert(inventory->serialize(weapon_resume));
    inventory.reset(make_inventory());
    MemoryInputArchive weapon_restored(weapon_resume.bytes);
    assert(inventory->deserialize(weapon_restored));
    game.send(11,first_fire);
    game.send(11,AdmittedFire{1,{4.,5.,6.},{0.,1.,0.}});
    game.run(*inventory);
    assert(game.outputs[12].size()==1);
    const auto second_shot=game.take<ActorShotRequest>(12);
    assert(second_shot.actor==1 && second_shot.item==1 && second_shot.request.ticket==2 &&
           std::string(second_shot.request.calibre.data())=="mode-b");
    // The physical station's actor-bound control consumes only that actor's
    // compatible game tokens. Another actor's token or an incompatible mode
    // cannot complete the abstract game transaction.
    for (int item : {2,4,5,6}) game.send(0,InventoryOrder{10+item,0,1,item});
    game.send(0,InventoryOrder{17,1,1,3});
    game.send(13,std::uint64_t(0)); game.run(*inventory);
    for(int i=0;i<5;++i)assert(game.take<InventoryReceipt>(1).result==1);
    game.send(11,first_fire); game.run(*inventory);
    assert(game.outputs[12].empty());
    game.send(0,InventoryOrder{18,1,7,3});
    game.send(0,InventoryOrder{19,0,1,3});
    game.send(13,std::uint64_t(0)); game.run(*inventory);
    for(int i=0;i<2;++i)assert(game.take<InventoryReceipt>(1).result==1);
    game.send(11,first_fire); game.run(*inventory);
    assert(game.take<ActorShotRequest>(12).request.ticket==3);
    // Consumed tokens are no longer loose props or player inventory. A
    // second cycle and an ordinary pickup of the consumed matching slot fail.
    game.send(0,InventoryOrder{20,0,1,3});
    game.send(13,std::uint64_t(0)); game.run(*inventory);
    assert(game.take<InventoryReceipt>(1).result==0);
    game.send(11,first_fire); game.run(*inventory);
    assert(game.outputs[12].empty());
    // Discarding and collecting a spent physical item never creates ammunition.
    game.send(0,InventoryOrder{5,0,7,0});
    game.send(0,InventoryOrder{6,1,1,0}); game.send(0,InventoryOrder{7,1,5,0});
    game.send(11,AdmittedFire{1,{1.,2.,3.},{1.,0.,0.}});
    game.run(*inventory);
    for(int i=0;i<3;++i)assert(game.take<InventoryReceipt>(1).result==1);
    assert(game.outputs[12].empty());
}

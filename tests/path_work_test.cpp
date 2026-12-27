// path_work_test: a walking job written, carried out and added up by the three rows (house/path_work.h).
//   1 a small map: every node, object side and grid point is walked to; no line touches the rack; a wire with no room waits
//   2 the same job in any number of hands, or by one order at a time, gives the same pictures
//   3 a second job starts the sums again; a whole job comes back from the row's saved settings; listed places are walked,
//     from the pin or from a list, and drawn once
//   4 an order that is not one is answered, not run
//   5 a map's own job is walked when its pictures are not held, and not when they are; places come from them, spaced by how
//     much is walked, never on the rack, the same ones each time, no more than allowed; they are marked in the drawing
// With a file of the pather row's settings it runs that map instead: path_work_test <settings> <grid> <threads> <folder to draw in>.
#include "house/path_work.h"
#undef HOUSE_ROW_PLUGIN
#define HOUSE_ROW_PLUGIN(row)
#include "module_library/source/tools/path_orders.cpp"
#include "module_library/source/tools/path_flood.cpp"
#include "module_library/source/tools/path_sum.cpp"
#include "module_library/source/tools/path_places.cpp"
#include "module_library/source/tools/path_picture.cpp"
#include "house_row_test_ports.h"
#include <fstream>
#include <iostream>

static int failures=0;
#define CHECK(c) do { if(!(c)) { std::printf("FAIL %d %s\n",__LINE__,#c);++failures; } } while(0)
using namespace studio;
using namespace studio::navigation;

struct Line3 {
    PathOrders orders;PathFlood flood;PathSum sum;
    house_test::Ports a,b,c;
    double longest{};                      // the orders row's longest visit, ms
    Line3(const Card& map,std::uint32_t threads,const std::string& list={},const std::string& pictures={}) {
        MemoryOutputArchive set;CHECK((paths::PathOrdersSettings{list,pictures,map}.serialize(set)));
        MemoryInputArchive in(set.bytes);CHECK(orders.deserialize(in));
        set.bytes.clear();CHECK(paths::PathFloodSettings{threads}.serialize(set));
        MemoryInputArchive hands(set.bytes);CHECK(flood.deserialize(hands));
        set.bytes.clear();CHECK(paths::PathSumSettings{}.serialize(set));
        MemoryInputArchive none(set.bytes);CHECK(sum.deserialize(none));
        b.available[1]=c.available[2]=true;
    }
    static void carry(house_test::Ports& from,int out,house_test::Ports& to,int in) {
        while(!from.outputs[out].empty()){to.inputs[in].push_back(std::move(from.outputs[out].front()));from.outputs[out].pop_front();}
    }
    // Until the pictures of the jobs are out. The orders' wire holds four.
    std::map<int,paths::Picture> run(std::size_t rooms,double seconds=60.) {
        std::map<int,paths::Picture> all;
        for(const auto began=std::chrono::steady_clock::now();all.size()<rooms;) {
            const auto at=std::chrono::steady_clock::now();
            if(std::chrono::duration<double>(at-began).count()>seconds){CHECK(!"the job did not end");break;}
            a.available[2]=b.inputs[0].size()<4;a.available[3]=true;
            a.run(orders);
            longest=std::max(longest,std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-at).count());
            carry(a,2,b,0);carry(a,3,c,1);
            b.run(flood);carry(b,1,c,0);c.run(sum);
            while(!c.outputs[2].empty()) {
                paths::Picture p;CHECK(paths::read_picture(paths::take_bytes(c.take<std::uint64_t>(2)),p));
                CHECK(all.emplace(p.head.room,p).second);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return all;
    }
};
static std::vector<studio::MapPlace> places_of(const std::map<int,paths::Picture>& all,paths::PathPlacesSettings set={},const std::string& drawn={}) {
    PathPlaces row;MemoryOutputArchive b;CHECK(set.serialize(b));
    MemoryInputArchive in(b.bytes);CHECK(row.deserialize(in));
    house_test::Ports wire;wire.available[1]=wire.available[2]=true;
    const auto send=[&](house_test::Ports& to){for(auto entry:all){entry.second.head.rooms=int(all.size());to.send(0,paths::byte_tensor(paths::bytes_of(entry.second)));}};
    send(wire);
    wire.run(row);wire.run(row);
    CHECK(wire.outputs[1].size()==1&&wire.outputs[2].size()==1);
    const auto bytes=paths::take_bytes(wire.take<std::uint64_t>(1));
    std::vector<studio::MapPlace> out(bytes.size()/sizeof(studio::MapPlace));
    std::memcpy(out.data(),bytes.data(),bytes.size());
    if(drawn.empty())paths::take_bytes(wire.take<std::uint64_t>(2));
    else {
        PathPicture picture;MemoryOutputArchive s;CHECK(paths::PathPictureSettings{drawn}.serialize(s));
        MemoryInputArchive from(s.bytes);CHECK(picture.deserialize(from));
        house_test::Ports pin;send(pin);pin.run(picture);pin.run(picture);
        pin.send(1,wire.take<std::uint64_t>(2));pin.run(picture);picture.shutdown();
    }
    return out;
}
static double apart(const paths::Picture& a,const paths::Picture& b) {
    if(a.metres.size()!=b.metres.size())return 1e30;
    double worst=0.;for(std::size_t i=0;i<a.metres.size();++i)worst=std::max(worst,double(std::abs(a.metres[i]-b.metres[i])));
    return worst;
}
static int real_map(int argc,char** argv) {
    std::ifstream file(argv[1],std::ios::binary);
    const std::vector<std::uint8_t> map((std::istreambuf_iterator<char>(file)),{});
    Card card;MemoryInputArchive in(map);if(!card.deserialize(in)){std::puts("not a pather's settings");return 1;}
    const auto rooms=std::ranges::count_if(card.rooms,[](const Room& r){return !r.floor.empty();});
    Line3 line(card,argc>3?std::uint32_t(std::atoi(argv[3])):0);
    paths::Job job{1,argc>2?std::atof(argv[2]):.25};
    const auto began=std::chrono::steady_clock::now();
    line.a.send(0,job);
    const auto all=line.run(std::size_t(rooms),3000.);
    std::printf("%zu rooms in %.1f s, longest visit of the orders row %.1f ms\n",all.size(),std::chrono::duration<double>(std::chrono::steady_clock::now()-began).count(),line.longest);
    const auto placing=std::chrono::steady_clock::now();
    const auto places=places_of(all,{},argc>4?argv[4]:"");
    std::printf("%zu places in %.1f s\n",places.size(),std::chrono::duration<double>(std::chrono::steady_clock::now()-placing).count());
    return failures!=0;
}
int main(int argc,char** argv) {
    if(argc>1)return real_map(argc,argv);
    Card card;
    card.rooms={{"lab",{{{0,0,0},{6,0,0},{0,0,6}}}},{"hall",{{{6,0,0},{3,0,0},{0,0,6}}}}};
    card.doors={{0,1,{6,0,3}}};
    Collider rack{};
    rack.center={3,1,3};rack.radius={.5,1.,.5};rack.axes={Vec{1,0,0},Vec{0,1,0},Vec{0,0,1}};rack.update(identity);
    card.solids={rack};card.object_occluders={rack};card.object_archive="lab.objects";
    card.object_faces={{"lab/rack.front_panel","lab/rack",0,0,{3,1.,3.5},{0,0,1},.25},{"lab/rack.back_panel","lab/rack",0,0,{3,1.,2.5},{0,0,-1},.25}};

    Line3 many(card,4);
    many.a.send(0,paths::Job{7,.45});
    const auto first=many.run(2);
    CHECK(first.size()==2);
    if(first.size()!=2)return 1;
    const auto& lab=first.at(0);
    // The doorway and the rack's four sides are walked from; 13 x 13 grid points less those the rack covers are walked to.
    // (No point lies on a starting place, nor on the edge of the rack's clearance, where a cell's rounding would decide.)
    int free=0;
    for(const auto& p:paths::grid_of(card,0,.45))free+=!WalkState::overlaps(rack,p[0],p[2]);
    CHECK(lab.head.ticket==7&&lab.head.starts==5&&lab.head.unreachable==0&&lab.head.lines==std::uint64_t(5*(4+free)));
    CHECK(lab.head.metres>0.&&lab.head.width==120&&lab.head.height==120);
    int touched=0,walked=0;
    for(int j=0;j<lab.head.height;++j)for(int i=0;i<lab.head.width;++i)if(lab.metres[std::size_t(j)*lab.head.width+i]>0.f) {
        ++walked;
        const double x=lab.head.x0+(i+.5)*lab.head.cell,z=lab.head.z0+(j+.5)*lab.head.cell;
        touched+=std::abs(x-3.)<.7&&std::abs(z-3.)<.7;            // the rack and the body's radius, less a cell
    }
    CHECK(!touched&&walked>5000);
    CHECK(first.at(1).head.starts==1&&first.at(1).head.lines>60);

    Line3 single(card,1);
    single.a.send(0,paths::Job{7,.45});
    const auto same=single.run(2);
    CHECK(same.size()==2&&apart(same.at(0),lab)<1e-5&&apart(same.at(1),first.at(1))<1e-5&&same.at(0).head.lines==lab.head.lines);

    // Kept with the row, and given out again when it loads.
    MemoryOutputArchive saved;CHECK(many.sum.serialize(saved));
    PathSum again;house_test::Ports port;port.available[2]=true;
    MemoryInputArchive back(saved.bytes);CHECK(again.deserialize(back));
    port.run(again);
    CHECK(port.outputs[2].size()==2);
    paths::Picture kept;CHECK(paths::read_picture(paths::take_bytes(port.take<std::uint64_t>(2)),kept)&&apart(kept,lab)==0.);
    paths::take_bytes(port.take<std::uint64_t>(2));

    // Only the listed places: two of them, in the hall.
    const double listed[3][3]={{7,0,1},{8,0,5},{50,0,50}};const std::uint64_t shape[2]={3,3};   // the last is nowhere
    const auto t=nodus_tensor_create(NODUS_DTYPE_F64,2,shape);nodus_tensor_write(t,0,listed,sizeof(listed));
    many.a.send(1,t);many.a.send(0,paths::Job{8,.5,paths::listed_places});
    const auto hall=many.run(1);
    CHECK(hall.size()==1&&hall.contains(1)&&hall.at(1).head.ticket==8&&hall.at(1).head.starts==2&&hall.at(1).head.lines==2);

    // The same from a list, drawn; and once it is drawn, not walked again.
    const auto home=std::filesystem::temp_directory_path()/("path_work_test_"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto name=(home/"list.txt").generic_string(),shown=(home/"walks").generic_string();
    std::filesystem::create_directories(home);
    std::ofstream(home/"list.txt")<<"# two places\njob 9 .5\n\nplace 7 0 1\nplace 8 0 5\n";
    {
        Line3 file(card,2,name,shown);
        const auto drawn=file.run(1);
        CHECK(drawn.size()==1&&drawn.contains(1)&&drawn.at(1).head.lines==2&&apart(drawn.at(1),hall.at(1))==0.);
        PathPicture picture;MemoryOutputArchive set;CHECK(paths::PathPictureSettings{shown}.serialize(set));
        MemoryInputArchive in(set.bytes);CHECK(picture.deserialize(in));
        house_test::Ports wire;
        for(const auto& entry:drawn)wire.send(0,paths::byte_tensor(paths::bytes_of(entry.second)));
        for(const auto& entry:first)if(auto p=entry.second;entry.first==0){p.head.ticket=9;wire.send(0,paths::byte_tensor(paths::bytes_of(p)));}
        const studio::MapPlace mark{studio::map_place_mark|1,1,0,{7.,1.6,1.}};
        std::vector<std::uint8_t> marks(sizeof(mark));std::memcpy(marks.data(),&mark,sizeof(mark));
        wire.send(1,paths::byte_tensor(marks));
        wire.run(picture);wire.run(picture);picture.shutdown();
        std::ifstream bmp(home/"walks"/"walks-9-0.bmp",std::ios::binary);
        const std::vector<char> bytes((std::istreambuf_iterator<char>(bmp)),{});
        CHECK(bytes.size()>54&&bytes[0]=='B'&&*reinterpret_cast<const std::int32_t*>(&bytes[18])==9*20+12&&*reinterpret_cast<const std::int32_t*>(&bytes[22])==6*20+12);
        if(const char* keep=std::getenv("PATH_WORK_PICTURE"))std::filesystem::copy_file(home/"walks"/"walks-9-0.bmp",keep,std::filesystem::copy_options::overwrite_existing);
    }
    Line3 done(card,1,name,shown);
    done.a.available[2]=done.a.available[3]=true;
    for(int i=0;i<20;++i)done.a.run(done.orders);
    CHECK(done.a.outputs[2].empty()&&done.a.outputs[3].empty());
    std::ofstream(home/"list.txt")<<"job 10 .5 nodes\nplace here\n";                 // a list with a mistake walks nothing
    Line3 wrong(card,1,name,shown);
    wrong.a.available[2]=wrong.a.available[3]=true;
    for(int i=0;i<20;++i)wrong.a.run(wrong.orders);
    CHECK(wrong.a.outputs[2].empty()&&wrong.a.outputs[3].empty());
    std::filesystem::remove_all(home);

    // The map's own job.
    {
        const auto own=[&](const std::vector<std::uint8_t>* held) {
            auto line=std::make_unique<Line3>(card,4);
            paths::PathOrdersSettings set{"","",card,{0,.45,paths::map_nodes|paths::object_sides|paths::floor_grid}};
            MemoryOutputArchive b;CHECK(set.serialize(b));MemoryInputArchive in(b.bytes);CHECK(line->orders.deserialize(in));
            if(held){MemoryInputArchive s(*held);CHECK(line->sum.deserialize(s));}
            line->c.available[3]=true;line->c.run(line->sum);line->carry(line->c,3,line->a,4);
            return line;
        };
        auto fresh=own(nullptr);
        const auto all=fresh->run(2);
        CHECK(all.size()==2&&apart(all.at(0),lab)<1e-5&&all.at(0).head.rooms==2&&all.at(0).head.ticket&1);
        MemoryOutputArchive kept_sum;CHECK(fresh->sum.serialize(kept_sum));
        auto again_line=own(&kept_sum.bytes);
        CHECK(again_line->run(2).size()==2);                       // out of the settings
        for(int i=0;i<20;++i)again_line->a.run(again_line->orders);
        CHECK(again_line->a.outputs[2].empty());                   // and nothing is walked for them

        const auto places=places_of(all),same_places=places_of(all);
        CHECK(places.size()>8&&places.size()<=400&&same_places.size()==places.size()&&!std::memcmp(places.data(),same_places.data(),places.size()*sizeof(studio::MapPlace)));
        std::set<std::uint64_t> names;
        double least=1e30,early=0.,late=0.;
        for(std::size_t i=0;i<places.size();++i) {
            const auto& p=places[i];
            names.insert(p.ticket);
            CHECK((p.ticket&studio::map_place_mark)&&std::abs(p.eye[1]-WalkActor::eye_height)<1e-9&&!WalkState::overlaps(rack,p.eye[0],p.eye[2]));
            double nearest=1e30;
            for(std::size_t k=0;k<places.size();++k)if(k!=i&&places[k].room==p.room)nearest=std::min(nearest,std::hypot(places[k].eye[0]-p.eye[0],places[k].eye[2]-p.eye[2]));
            least=std::min(least,nearest);(i<places.size()/2?early:late)+=nearest;
        }
        CHECK(names.size()==places.size()&&least>=1.-1e-9&&late>early);
        paths::PathPlacesSettings few;few.most=6;
        const auto limited=places_of(all,few);
        CHECK(limited.size()<=6&&!limited.empty());
        few.denser=true;
        const auto thickened=places_of(all,few);
        CHECK(thickened.size()>limited.size()&&thickened.size()<=12);
        CHECK(!std::memcmp(limited.data(),thickened.data(),limited.size()*sizeof(studio::MapPlace)));
        for(auto i=limited.size();i<thickened.size();++i)CHECK(thickened[i].tier==studio::map_place_extra);
    }

    // Not an order.
    nodus::link::WorkItem w;w.id=5;w.definition=1234;
    many.b.send(0,paths::byte_tensor(nodus::link::encode_work(w)));
    w.definition=paths::flood_program;
    many.b.send(0,paths::byte_tensor(nodus::link::encode_work(w)));
    for(int i=0;i<2000&&many.b.outputs[1].size()<2;++i){many.b.run(many.flood);std::this_thread::sleep_for(std::chrono::milliseconds(1));}
    std::set<std::uint64_t> said;
    while(!many.b.outputs[1].empty()){nodus::link::WorkOutputs o;CHECK(nodus::link::decode_outputs(paths::take_bytes(many.b.take<std::uint64_t>(1)),o)&&o.id==5);said.insert(o.status);}
    CHECK((said==std::set<std::uint64_t>{2,3}));
    if(!failures)std::puts("path work ok");
    return failures!=0;
}

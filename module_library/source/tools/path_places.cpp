#include "house/path_work.h"
#include "house/map_places.h"
#include <cstdio>
#include <deque>
#include <map>
#include <unordered_map>

// path_places (house/path_work.h): where to stand for a picture of everywhere. It takes a whole job's room pictures, softens
// each, and picks places from the most walked cell down, each its own spacing from those before it: `near_` metres apart
// where the walking is densest, `far_` where it is thinnest, by the cell's rank among all cells walked. When that is more
// than `most_`, all spacings grow together until it is not. A cell nobody walked has no place, and no room's places
// count in another's.
namespace {
using namespace studio::navigation;
class PathPlaces final : public ITool {
    paths::PathPlacesSettings set_;
    std::map<int,paths::Picture> rooms_;
    std::uint64_t ticket_{};
    std::deque<std::pair<int,std::uint64_t>> leaving_;       // a pin and the tensor that waits for room on it
    struct Cell { float density;int room;std::int32_t at; };
    // A Gaussian of `soften` metres, divided by its own weight over walked cells, so nothing bleeds through a wall.
    static std::vector<float> softened(const paths::Picture& p,double soften) {
        const int w=p.head.width,h=p.head.height,reach=std::max(1,int(std::ceil(2.5*soften/p.head.cell)));
        std::vector<float> g(std::size_t(reach)+1);
        for(int i=0;i<=reach;++i)g[i]=float(std::exp(-.5*std::pow(i*p.head.cell/soften,2.)));
        const float each=1.f/float(std::max(1,p.head.starts));
        std::vector<float> value(p.metres.size()),weight(p.metres.size()),v2(p.metres.size()),w2(p.metres.size());
        for(int j=0;j<h;++j)for(int i=0;i<w;++i) {
            float v=0.f,s=0.f;const auto row=std::size_t(j)*w;
            for(int k=std::max(0,i-reach);k<=std::min(w-1,i+reach);++k)if(const float m=p.metres[row+k];m>0.f){const float q=g[std::abs(k-i)];v+=q*m*each;s+=q;}
            value[row+i]=v;weight[row+i]=s;
        }
        for(int j=0;j<h;++j)for(int k=std::max(0,j-reach);k<=std::min(h-1,j+reach);++k) {
            const float q=g[std::abs(k-j)];const auto to=std::size_t(j)*w,from=std::size_t(k)*w;
            for(int i=0;i<w;++i){v2[to+i]+=q*value[from+i];w2[to+i]+=q*weight[from+i];}
        }
        for(std::size_t i=0;i<v2.size();++i)v2[i]=p.metres[i]>0.f?v2[i]/w2[i]:0.f;
        return v2;
    }
    std::vector<studio::MapPlace> choose() const {
        std::vector<Cell> cells;
        for(const auto& [room,p]:rooms_) {
            const auto soft=softened(p,set_.soften);
            for(std::size_t i=0;i<soft.size();++i)if(soft[i]>0.f)cells.push_back({soft[i],room,std::int32_t(i)});
        }
        std::ranges::sort(cells,[](const Cell& a,const Cell& b){return a.density!=b.density?a.density>b.density:a.room!=b.room?a.room<b.room:a.at<b.at;});
        std::vector<studio::MapPlace> out;
        const auto fill=[&](double wider,std::size_t limit,bool extra) {
            const double box=set_.far_*wider;                // no spacing is more, so near places are in the nine boxes around
            std::unordered_map<std::uint64_t,std::vector<Point2>> placed;
            const auto key=[](int room,int a,int b){return (std::uint64_t(std::uint32_t(room))<<40)^(std::uint64_t(std::uint32_t(a)&0xFFFFFu)<<20)^(std::uint32_t(b)&0xFFFFFu);};
            for(const auto& place:out) {
                const int a=int(std::floor(place.eye[0]/box)),b=int(std::floor(place.eye[2]/box));
                placed[key(place.room,a,b)].push_back({place.eye[0],place.eye[2]});
            }
            for(std::size_t i=0;i<cells.size()&&out.size()<limit;++i) {
                const auto& c=cells[i];const auto& h=rooms_.at(c.room).head;
                const double x=h.x0+(c.at%h.width+.5)*h.cell,z=h.z0+(c.at/h.width+.5)*h.cell;
                const double apart=(set_.near_+(set_.far_-set_.near_)*double(i)/double(cells.size()))*wider;
                const int a=int(std::floor(x/box)),b=int(std::floor(z/box));
                bool free=true;
                for(int da=-1;da<=1&&free;++da)for(int db=-1;db<=1&&free;++db)
                    if(const auto it=placed.find(key(c.room,a+da,b+db));it!=placed.end())
                        for(const auto& q:it->second)if(std::hypot(q.x-x,q.z-z)<apart){free=false;break;}
                if(!free)continue;
                placed[key(c.room,a,b)].push_back({x,z});
                studio::MapPlace place;
                place.room=c.room;place.eye={x,h.floor+studio::WalkActor::eye_height,z};
                if(extra) place.tier=studio::map_place_extra;
                std::uint64_t name=ticket_*0x9E3779B97F4A7C15ull+std::uint64_t(c.room)*0xC2B2AE3D27D4EB4Full+std::uint64_t(c.at);
                name^=name>>31;name*=0xBF58476D1CE4E5B9ull;name^=name>>29;
                place.ticket=(name&(studio::map_place_mark-1))|studio::map_place_mark;
                out.push_back(place);
            }
        };
        for(double wider=1.;;wider*=1.1) {
            out.clear();
            fill(wider,std::size_t(set_.most)+1,false);
            if(out.size()>set_.most)continue;
            if(set_.denser)fill(wider*.5,std::size_t(set_.most)*2,true);
            return out;
        }
    }
    struct Point2 { double x,z; };
    void drop() {for(const auto& e:leaving_)nodus_tensor_destroy(e.second);leaving_.clear();}
public:
    ~PathPlaces() override { drop(); }
    const char* id_cstr() const noexcept override { return "path_places"; }
    const char* name_cstr() const noexcept override { return "Path places"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override {return set_.serialize(out);}
    bool deserialize(InputArchive& in) override {
        paths::PathPlacesSettings set;
        if(!set.deserialize(in))return false;
        set_=set;rooms_.clear();ticket_=0;drop();
        return true;
    }
    int32_t row_port_count() const override { return 3; }
    ToolRowPort row_port(int32_t p) const override {
        if(!p)return {ToolPortKind::Argument,0.f,.5f,"pictures",sizeof(std::uint64_t)};
        if(p==1)return {ToolPortKind::Return,1.f,.3f,"places",sizeof(std::uint64_t)};
        if(p==2)return {ToolPortKind::Return,1.f,.7f,"marks",sizeof(std::uint64_t)};
        return {};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded=true;
        if(!ctx.row_ports)return;
        const auto& p=*ctx.row_ports;
        std::size_t bytes{};
        while(!leaving_.empty()) {
            if(!p.publish(p.host,leaving_.front().first,&leaving_.front().second,sizeof(std::uint64_t)))return;
            leaving_.pop_front();
        }
        for(std::uint64_t h{};p.consume(p.host,0,&h,sizeof(h),&bytes);) {
            paths::Picture picture;
            if(!paths::read_picture(paths::take_bytes(h),picture))throw std::runtime_error("Invalid path picture");
            if(picture.head.ticket!=ticket_){rooms_.clear();ticket_=picture.head.ticket;}
            const int room=picture.head.room,all=picture.head.rooms;
            rooms_.insert_or_assign(room,std::move(picture));
            if(int(rooms_.size())!=all)continue;
            const auto places=choose();
            const auto coarse=std::ranges::count_if(places,[](const auto& place){return !place.tier;});
            std::fprintf(stderr,"[path places] job %llu: %zu places in %zu rooms\n",(unsigned long long)ticket_,std::size_t(coarse),rooms_.size());
            if(set_.denser)std::fprintf(stderr,"[path places] %zu additional places for downtime bakes\n",places.size()-std::size_t(coarse));
            rooms_.clear();
            std::vector<std::uint8_t> b(places.size()*sizeof(studio::MapPlace));
            if(b.empty())continue;
            std::memcpy(b.data(),places.data(),b.size());
            for(const int pin:{1,2}) {
                if(p.connected&&!p.connected(p.host,pin))continue;
                const auto t=paths::byte_tensor(b);
                if(!t)throw std::runtime_error("Cannot write the map's places");
                leaving_.push_back({pin,t});
            }
        }
    }
};
}
HOUSE_ROW_PLUGIN(new PathPlaces)

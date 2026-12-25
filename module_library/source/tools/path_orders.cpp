#include "house/path_work.h"
#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <sstream>

// path_orders (house/path_work.h): a job in, its orders out. It works a few milliseconds a visit (a visit that
// opens a room took up to 25 ms on the house's map) and writes no order before there is room for it. Its settings hold
// the pather's own map, so the two always agree, and may name a list, read here as the row loads.
namespace {
using namespace studio;
using namespace studio::navigation;
class PathOrders final : public ITool {
    using Clock=std::chrono::steady_clock;
    static constexpr std::size_t starts_an_order=8;
    paths::PathOrdersSettings set_;
    Card& card_=set_.card;
    std::vector<std::vector<Vec>> listed_;
    std::deque<paths::Job> jobs_;
    std::optional<paths::Job> job_;
    paths::Written written_{};
    // The room at hand.
    int room_{};
    bool open_{};
    Card part_;
    std::vector<std::uint8_t> map_;
    std::vector<ObjectFace> faces_;
    std::vector<Collider> occluders_,leaves_;
    std::size_t face_{},sent_{};
    std::vector<Vec> starts_,destinations_;
    std::uint64_t order_{},own_{};          // own_: the ticket of the map's standing job; 0 once it is seen to
    void add_start(const Vec& p) {
        for(const auto& q:starts_)if(std::abs(q[1]-p[1])<.5&&std::hypot(q[0]-p[0],q[2]-p[2])<.2)return;
        starts_.push_back(p);
    }
    void open_room() {
        open_=true;face_=sent_=0;starts_.clear();destinations_.clear();faces_.clear();occluders_.clear();map_.clear();
        if(card_.rooms[room_].floor.empty())return;
        part_=paths::room_part(card_,room_);
        leaves_=part_.posed_leaves(std::vector<double>(part_.door_opening_count,1.),-1);
        if(job_->what&paths::map_nodes)for(const auto& p:paths::nodes_of(card_,room_))add_start(p);
        if(job_->what&paths::listed_places)for(const auto& p:listed_[room_])add_start(p);
        if(job_->what&paths::object_sides) {
            faces_=paths::faces_of(card_,room_);
            // What can hide a face from someone in this room is near the room.
            Vec low{1e30,1e30,1e30},high{-1e30,-1e30,-1e30};
            for(const auto& f:card_.rooms[room_].floor)for(const auto& p:{f.origin,f.origin+f.u,f.origin+f.v,f.origin+f.u+f.v})
                for(int k=0;k<3;++k){low[k]=std::min(low[k],p[k]-3.);high[k]=std::max(high[k],p[k]+3.);}
            for(const auto& b:card_.object_occluders) {
                bool near_room=true;
                for(int k=0;k<3;++k)near_room=near_room&&b.minimum[k]<=high[k]&&b.maximum[k]>=low[k];
                if(near_room)occluders_.push_back(b);
            }
        }
    }
    void stand_at(const ObjectFace& face) {
        const auto hidden=[&](const Vec& from,const Vec& ray,double reach,int own) {
            return std::ranges::any_of(occluders_,[&](const Collider& b){return (own==0||b.pose!=own)&&b.ray_hit(identity,from,ray,reach);});
        };
        const auto places=part_.standing_places(room_,face,WalkActor::eye_height,hidden,leaves_);
        if(!places.empty())add_start(places.front());
    }
    // A place belongs to the room whose floor is under it.
    bool list(const Vec& p) {
        const int room=paths::room_of(card_,p);
        if(room<0)return false;
        listed_[std::size_t(room)].push_back(p);
        return true;
    }
    void forget() {for(auto& r:listed_)r.clear();}
    void load() {
        if(set_.list.empty())return;
        std::ifstream file(std::filesystem::u8path(set_.list));
        paths::Job job{0,.25,0};
        std::size_t places=0,outside=0;
        int number=0;
        for(std::string line;std::getline(file,line);) {
            ++number;
            std::istringstream words(line);std::string word;
            if(!(words>>word)||word[0]=='#')continue;
            bool good=false;
            if(word=="job"&&!job.ticket) {
                good=bool(words>>job.ticket>>job.grid)&&job.ticket&&job.grid>=.1&&job.grid<=10.;
                while(good&&words>>word) {
                    const std::uint32_t one=word=="nodes"?paths::map_nodes:word=="objects"?paths::object_sides:word=="grid"?paths::floor_grid:0;
                    good=one!=0;job.what|=one;
                }
            } else if(Vec p{};word=="place"&&words>>p[0]>>p[1]>>p[2]&&std::isfinite(p[0]+p[1]+p[2])) {
                good=true;++places;outside+=!list(p);
            }
            if(!good) {
                std::fprintf(stderr,"[path orders] line %d of %s is no job and no place; nothing is walked\n",number,set_.list.c_str());
                return forget();
            }
        }
        if(places)job.what|=paths::listed_places;
        if(outside)std::fprintf(stderr,"[path orders] %zu of %zu listed places are on no room's floor\n",outside,places);
        if(!job.ticket||!job.what)return forget();
        // Pictures are drawn once their whole job is walked, so one that is there says the job is done.
        std::error_code error;
        const auto mark="walks-"+std::to_string(job.ticket)+"-";
        for(const auto& kept:std::filesystem::directory_iterator(std::filesystem::u8path(set_.pictures),error))
            if(kept.path().extension()==".bmp"&&kept.path().stem().string().starts_with(mark))return forget();
        jobs_.push_back(job);
    }
    // One piece of the job. False when it must wait for room on the wire.
    bool work(const ToolRowPortAccess& p) {
        if(room_==int(card_.rooms.size())) {
            if(!p.can_publish(p.host,3,1)||!p.publish(p.host,3,&written_,sizeof(written_)))return false;
            std::fprintf(stderr,"[path orders] job %llu: %llu starting places, %llu destinations, %llu orders\n",
                         (unsigned long long)written_.ticket,(unsigned long long)written_.starts,(unsigned long long)written_.destinations,(unsigned long long)written_.orders);
            for(auto& r:listed_)r.clear();
            job_.reset();
            return true;
        }
        if(!open_){open_room();return true;}
        if(face_<faces_.size()){stand_at(faces_[face_++]);return true;}
        if(starts_.empty()){open_=false;++room_;return true;}
        if(map_.empty()) {
            destinations_=starts_;
            // The whole floor's grid: whoever walks the order leaves out what a walker cannot stand on.
            if(job_->what&paths::floor_grid)for(const auto& g:paths::grid_of(card_,room_,job_->grid))destinations_.push_back(g);
            map_=paths::map_bytes(part_);
            if(map_.empty())throw std::runtime_error("Cannot write a room's map");
            written_.starts+=starts_.size();written_.destinations+=destinations_.size();
            return true;
        }
        if(!p.can_publish(p.host,2,1))return false;
        const auto end=std::min(starts_.size(),sent_+starts_an_order);
        const auto t=paths::byte_tensor(paths::write_order(order_+1,job_->ticket,room_,map_,{starts_.begin()+sent_,starts_.begin()+end},destinations_));
        if(!t)throw std::runtime_error("Cannot write a path order");
        if(!p.publish(p.host,2,&t,sizeof(t))){nodus_tensor_destroy(t);return false;}
        ++order_;++written_.orders;
        if((sent_=end)==starts_.size()){open_=false;++room_;}
        return true;
    }
public:
    const char* id_cstr() const noexcept override { return "path_orders"; }
    const char* name_cstr() const noexcept override { return "Path orders"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return set_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        paths::PathOrdersSettings set;
        if(!set.deserialize(in))return false;
        for(auto& b:set.card.solids)b.update(identity);
        for(auto& b:set.card.object_occluders)b.update(identity);
        set_=std::move(set);
        listed_.assign(card_.rooms.size(),{});jobs_.clear();job_.reset();open_=false;own_=0;
        if(set_.standing.what) {
            own_=14695981039346656037ull;
            const auto name=[&](const void* p,std::size_t n){for(auto* b=static_cast<const std::uint8_t*>(p);n--;++b)own_=(own_^*b)*1099511628211ull;};
            const auto map=paths::map_bytes(card_);
            name(map.data(),map.size());name(&set_.standing.grid,sizeof(double));name(&set_.standing.what,4);
            own_|=1;
        }
        load();
        return true;
    }
    int32_t row_port_count() const override { return 5; }
    ToolRowPort row_port(int32_t p) const override {
        switch(p) {
        case 0:return {ToolPortKind::Argument,0.f,.3f,"job",sizeof(paths::Job)};
        case 1:return {ToolPortKind::Argument,0.f,.7f,"listed places",sizeof(std::uint64_t)};
        case 2:return {ToolPortKind::Return,1.f,.3f,"orders",sizeof(std::uint64_t)};
        case 3:return {ToolPortKind::Return,1.f,.7f,"written",sizeof(paths::Written)};
        case 4:return {ToolPortKind::Argument,0.f,.9f,"held",sizeof(std::uint64_t)};
        }
        return {};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded=true;
        if(!ctx.row_ports||card_.rooms.empty())return;
        const auto& p=*ctx.row_ports;
        std::size_t bytes{};
        for(std::uint64_t handle{};!job_&&p.consume(p.host,1,&handle,sizeof(handle),&bytes);) {
            NodusTensorDesc d{};
            std::vector<Vec> rows;
            if(nodus_tensor_describe(handle,&d)==NODUS_OK&&d.dtype==NODUS_DTYPE_F64&&d.rank==2&&d.shape[1]==3&&d.shape[0]<=1000000) {
                rows.resize(std::size_t(d.shape[0]));
                if(!rows.empty()&&nodus_tensor_read(handle,0,rows.data(),rows.size()*24)!=std::int64_t(rows.size()*24))rows.clear();
            }
            if(handle)nodus_tensor_destroy(handle);
            std::size_t outside=0;
            for(const auto& r:rows)outside+=!(std::isfinite(r[0]+r[1]+r[2])&&list(r));
            if(outside)std::fprintf(stderr,"[path orders] %zu of %zu listed places are on no room's floor\n",outside,rows.size());
        }
        for(paths::Job job;p.consume(p.host,0,&job,sizeof(job),&bytes);) {
            if(bytes!=sizeof(job)||!job.ticket||!(job.grid>=.1)||!(job.grid<=10.)||!job.what)throw std::runtime_error("Invalid path job");
            jobs_.push_back(job);
        }
        for(std::uint64_t held{};p.consume(p.host,4,&held,sizeof(held),&bytes);) {
            if(own_&&held!=own_)jobs_.push_back({own_,set_.standing.grid,set_.standing.what});
            own_=0;
        }
        if(!job_&&!jobs_.empty()){job_=jobs_.front();jobs_.pop_front();written_={job_->ticket};room_=0;open_=false;}
        for(const auto began=Clock::now();job_&&work(p)&&Clock::now()-began<std::chrono::milliseconds(4););
    }
};
}
HOUSE_ROW_PLUGIN(new PathOrders)

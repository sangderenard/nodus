#include "house/path_work.h"
#include "house/map_places.h"
#include <atomic>
#include <filesystem>
#include <fstream>
#include <map>
#include <thread>

// path_picture (house/path_work.h): the rooms' pictures joined by storey and drawn, one file a storey, in the folder its
// settings name: walks-<job>-<storey's height in cm>.bmp. Brightness is spread over its whole range on each storey: most
// of it by rank, so a quiet corner shows as well as a busy door, the rest by how much was walked. Where places are cabled to it,
// it waits for them and marks each. Pictures that are there for the job are not drawn again.
namespace {
using namespace studio::navigation;
class PathPicture final : public ITool {
    std::string folder_;                     // UTF-8
    using Rooms=std::map<int,paths::Picture>;
    std::map<int,Rooms> storeys_;            // by height, cm
    bool changed_{};
    std::uint64_t ticket_{};
    std::vector<studio::MapPlace> places_;
    std::atomic<bool> busy_{};
    std::jthread hand_;
    void add(paths::Picture p) {
        if(p.head.ticket!=ticket_){storeys_.clear();changed_=false;ticket_=p.head.ticket;}
        if(p.metres.empty())return;
        int storey=int(std::lround(p.head.floor*100.));
        for(const auto& entry:storeys_)if(std::abs(entry.first-storey)<100){storey=entry.first;break;}
        const int room=p.head.room;
        storeys_[storey].insert_or_assign(room,std::move(p));
        changed_=true;
    }
    static std::filesystem::path name_of(const std::string& folder,std::uint64_t ticket,int storey,const char* end) {
        return std::filesystem::u8path(folder)/("walks-"+std::to_string(ticket)+"-"+std::to_string(storey)+end);
    }
    // Every picture is written before any takes its name, so one that is there says all are.
    static void draw_all(const std::string& folder,std::uint64_t ticket,const std::map<int,Rooms>& storeys,const std::vector<studio::MapPlace>& places) {
        std::error_code error;
        if(std::ranges::all_of(storeys,[&](const auto& e){return std::filesystem::exists(name_of(folder,ticket,e.first,".bmp"),error);}))return;
        std::filesystem::create_directories(std::filesystem::u8path(folder),error);
        for(const auto& entry:storeys)draw(name_of(folder,ticket,entry.first,".part"),entry.second,places);
        for(const auto& entry:storeys) {
            std::filesystem::rename(name_of(folder,ticket,entry.first,".part"),name_of(folder,ticket,entry.first,".bmp"),error);
            if(error)std::fprintf(stderr,"[path picture] cannot keep storey %d in %s\n",entry.first,folder.c_str());
        }
        std::fprintf(stderr,"[path picture] job %llu: %zu storeys drawn in %s\n",(unsigned long long)ticket,storeys.size(),folder.c_str());
    }
    static void draw(const std::filesystem::path& path,const Rooms& rooms,const std::vector<studio::MapPlace>& places) {
        const double cell=paths::picture_cell;
        double x0=1e30,z0=1e30,x1=-1e30,z1=-1e30;
        for(const auto& entry:rooms) {
            const auto& h=entry.second.head;
            x0=std::min(x0,h.x0);z0=std::min(z0,h.z0);x1=std::max(x1,h.x0+h.width*h.cell);z1=std::max(z1,h.z0+h.height*h.cell);
        }
        const int margin=6,width=int(std::ceil((x1-x0)/cell))+2*margin,height=int(std::ceil((z1-z0)/cell))+2*margin;
        if(width>16384||height>16384){std::fprintf(stderr,"[path picture] a storey of %d x %d is too large to draw\n",width,height);return;}
        std::vector<float> sum(std::size_t(width)*height);
        for(const auto& entry:rooms) {
            const auto& [h,metres]=entry.second;
            const int at_x=margin+int(std::lround((h.x0-x0)/cell)),at_z=margin+int(std::lround((h.z0-z0)/cell));
            for(int j=0;j<h.height;++j)for(int i=0;i<h.width;++i)
                if(at_z+j<height&&at_x+i<width)sum[std::size_t(at_z+j)*width+at_x+i]+=metres[std::size_t(j)*h.width+i]/float(std::max(1,h.starts));
        }
        // Three cells' softening, only among cells that were walked, so nothing bleeds through a wall.
        std::vector<float> soft(sum.size());
        for(int j=1;j<height-1;++j)for(int i=1;i<width-1;++i) {
            const auto k=std::size_t(j)*width+i;
            if(sum[k]<=0.f)continue;
            float v=0.f,w=0.f;
            for(int b=-1;b<=1;++b)for(int a=-1;a<=1;++a)if(const float s=sum[k+b*width+a];s>0.f){const float g=float((2-std::abs(a))*(2-std::abs(b)));v+=g*s;w+=g;}
            soft[k]=std::log(v/w);
        }
        std::vector<float> order;
        for(std::size_t k=0;k<sum.size();++k)if(sum[k]>0.f)order.push_back(soft[k]);
        if(order.empty())return;
        std::ranges::sort(order);
        const float low=order[order.size()/200],high=order[order.size()-1-order.size()/500];
        constexpr double stops[5][3]={{16,21,31},{31,58,99},{47,127,168},{127,208,176},{253,243,192}};
        const std::uint32_t line=(std::uint32_t(width)*3+3)&~3u,pixels=line*std::uint32_t(height);
        std::vector<std::uint8_t> file(54+std::size_t(pixels));
        const auto put=[&](std::size_t at,std::uint32_t v,int n){for(int i=0;i<n;++i)file[at+i]=std::uint8_t(v>>(8*i));};
        file[0]='B';file[1]='M';put(2,54+pixels,4);put(10,54,4);put(14,40,4);put(18,std::uint32_t(width),4);put(22,std::uint32_t(height),4);
        put(26,1,2);put(28,24,2);put(34,pixels,4);
        for(int j=0;j<height;++j)for(int i=0;i<width;++i) {
            const auto k=std::size_t(j)*width+i;
            auto* out=&file[54+std::size_t(height-1-j)*line+std::size_t(i)*3];
            if(sum[k]<=0.f){out[0]=20;out[1]=14;out[2]=11;continue;}
            const double rank=double(std::ranges::lower_bound(order,soft[k])-order.begin())/double(order.size());
            const double amount=high>low?std::clamp(double(soft[k]-low)/double(high-low),0.,1.):1.;
            const double tone=(.65*rank+.35*amount)*4.;
            const int s=std::min(3,int(tone));
            for(int c=0;c<3;++c)out[2-c]=std::uint8_t(std::lround(stops[s][c]+(stops[s+1][c]-stops[s][c])*(tone-s)));
        }
        // A place: a dot 25 cm across, ringed dark.
        for(const auto& place:places)if(rooms.contains(place.room)) {
            const int x=margin+int((place.eye[0]-x0)/cell),z=margin+int((place.eye[2]-z0)/cell);
            for(int b=-3;b<=3;++b)for(int a=-3;a<=3;++a) {
                const int i=x+a,j=z+b,d=a*a+b*b;
                if(d>11||i<0||j<0||i>=width||j>=height)continue;
                auto* out=&file[54+std::size_t(height-1-j)*line+std::size_t(i)*3];
                if(d>6){out[0]=20;out[1]=14;out[2]=11;}else{out[0]=60;out[1]=70;out[2]=240;}
            }
        }
        std::ofstream(path,std::ios::binary).write(reinterpret_cast<const char*>(file.data()),std::streamsize(file.size()));
    }
public:
    const char* id_cstr() const noexcept override { return "path_picture"; }
    const char* name_cstr() const noexcept override { return "Path picture"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {if(hand_.joinable())hand_.join();}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override {return paths::PathPictureSettings{folder_}.serialize(out);}
    bool deserialize(InputArchive& in) override {
        paths::PathPictureSettings set;
        if(!set.deserialize(in)||set.folder.empty())return false;
        folder_=std::move(set.folder);storeys_.clear();places_.clear();changed_=false;ticket_=0;
        return true;
    }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t p) const override {
        if(!p)return {ToolPortKind::Argument,0.f,.3f,"pictures",sizeof(std::uint64_t)};
        if(p==1)return {ToolPortKind::Argument,0.f,.7f,"marks",sizeof(std::uint64_t)};
        return {};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded=true;
        if(!ctx.row_ports||folder_.empty())return;
        const auto& p=*ctx.row_ports;
        std::size_t bytes{};
        bool more=false;
        for(std::uint64_t h{};p.consume(p.host,0,&h,sizeof(h),&bytes);more=true) {
            paths::Picture picture;
            if(!paths::read_picture(paths::take_bytes(h),picture))throw std::runtime_error("Invalid path picture");
            add(std::move(picture));
        }
        for(std::uint64_t h{};p.consume(p.host,1,&h,sizeof(h),&bytes);) {
            const auto b=paths::take_bytes(h);
            places_.resize(b.size()/sizeof(studio::MapPlace));
            if(!places_.empty())std::memcpy(places_.data(),b.data(),places_.size()*sizeof(studio::MapPlace));
        }
        if(places_.empty()&&p.connected&&p.connected(p.host,1))return;
        // Once no more rooms are coming: drawn beside the graph's clock, one job at a time.
        if(more||!changed_||busy_)return;
        changed_=false;busy_=true;
        hand_=std::jthread([this,folder=folder_,ticket=ticket_,storeys=storeys_,places=std::exchange(places_,{})]{draw_all(folder,ticket,storeys,places);busy_=false;});
    }
};
}
HOUSE_ROW_PLUGIN(new PathPicture)

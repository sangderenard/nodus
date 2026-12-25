#include "house/path_work.h"
#include <deque>
#include <map>

// path_sum (house/path_work.h): a job's answers added up, a picture for each room. When every order the job wrote has been
// answered, the pictures leave one by one and stay here, saved with the row, until the next job's first answer.
namespace {
using namespace studio::navigation;
class PathSum final : public ITool {
    std::map<int,paths::Picture> rooms_;
    std::uint64_t ticket_{},answered_{},failed_{};
    std::optional<paths::Written> written_;
    std::deque<int> leaving_,drawing_;       // for whoever counts with them, and for whoever draws them
    bool told_{};                            // which job's pictures it loaded with, once
    bool whole() const {return written_&&answered_>=written_->orders;}
    void begin(std::uint64_t ticket) {
        if(ticket==ticket_)return;
        rooms_.clear();leaving_.clear();drawing_.clear();written_.reset();answered_=failed_=0;ticket_=ticket;
    }
    void add(std::uint64_t handle) {
        nodus::link::WorkOutputs w;
        if(!nodus::link::decode_outputs(paths::take_bytes(handle),w))throw std::runtime_error("Invalid path answer");
        paths::Picture p;
        if(w.status||w.state.size()!=1||!paths::read_picture(w.state[0].second,p)){++answered_;++failed_;return;}
        begin(p.head.ticket);
        ++answered_;
        const auto [it,first]=rooms_.try_emplace(p.head.room,p);
        if(first)return;
        auto& sum=it->second;
        if(sum.metres.size()!=p.metres.size()||sum.head.width!=p.head.width)throw std::runtime_error("Path pictures of one room differ in size");
        for(std::size_t i=0;i<sum.metres.size();++i)sum.metres[i]+=p.metres[i];
        sum.head.starts+=p.head.starts;sum.head.lines+=p.head.lines;sum.head.unreachable+=p.head.unreachable;sum.head.metres+=p.head.metres;
    }
public:
    const char* id_cstr() const noexcept override { return "path_sum"; }
    const char* name_cstr() const noexcept override { return "Path sum"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    // Only a whole job is kept.
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        const bool keep=whole();
        if(!paths::PathSumSettings{keep?ticket_:0,std::uint32_t(keep?rooms_.size():0)}.serialize(out))return false;
        if(keep)for(const auto& entry:rooms_){const auto b=paths::bytes_of(entry.second);if(!w(std::uint64_t(b.size())).ok||!out.write(b.data(),b.size()))return false;}
        return true;
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        paths::PathSumSettings set;
        if(!set.deserialize(in))return false;
        const auto ticket=set.ticket;
        std::map<int,paths::Picture> rooms;
        for(std::uint32_t i=0;i<set.pictures;++i) {
            std::uint64_t n{};paths::Picture p;
            if(!r(n).ok||n>(1u<<27))return false;
            std::vector<std::uint8_t> b(static_cast<std::size_t>(n));
            if(!in.read(b.data(),b.size())||!paths::read_picture(b,p))return false;
            rooms.emplace(p.head.room,std::move(p));
        }
        told_=false;rooms_=std::move(rooms);ticket_=ticket;answered_=failed_=0;written_.reset();leaving_.clear();drawing_.clear();
        if(!rooms_.empty()){written_=paths::Written{ticket};for(const auto& entry:rooms_)leaving_.push_back(entry.first);drawing_=leaving_;}
        return true;
    }
    int32_t row_port_count() const override { return 5; }
    ToolRowPort row_port(int32_t p) const override {
        if(!p)return {ToolPortKind::Argument,0.f,.3f,"results",sizeof(std::uint64_t)};
        if(p==1)return {ToolPortKind::Argument,0.f,.7f,"written",sizeof(paths::Written)};
        if(p==2)return {ToolPortKind::Return,1.f,.5f,"pictures",sizeof(std::uint64_t)};
        if(p==3)return {ToolPortKind::Return,1.f,.9f,"held",sizeof(std::uint64_t)};
        if(p==4)return {ToolPortKind::Return,1.f,.7f,"drawn pictures",sizeof(std::uint64_t)};
        return {};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded=true;
        if(!ctx.row_ports)return;
        const auto& p=*ctx.row_ports;
        std::size_t bytes{};
        const auto had=whole()?ticket_:0;
        if(!told_)told_=p.publish(p.host,3,&had,sizeof(had));
        for(std::uint64_t h{};p.consume(p.host,0,&h,sizeof(h),&bytes);)add(h);
        // The count comes after the job's last order, but may overtake its answers; it waits for an earlier job's.
        if(paths::Written w;(!written_||whole())&&p.consume(p.host,1,&w,sizeof(w),&bytes)){begin(w.ticket);written_=w;}
        if(whole()&&ticket_!=had) {
            std::uint64_t lines=0,unreachable=0;double metres=0.;
            for(const auto& [room,q]:rooms_){leaving_.push_back(room);drawing_.push_back(room);lines+=q.head.lines;unreachable+=q.head.unreachable;metres+=q.head.metres;}
            std::fprintf(stderr,"[path sum] job %llu: %llu walks, %.0f km, %llu pairs with no way, %llu orders failed, %zu rooms\n",(unsigned long long)ticket_,
                         (unsigned long long)lines,metres/1000.,(unsigned long long)unreachable,(unsigned long long)failed_,rooms_.size());
        }
        for(const int pin:{2,4})for(auto& leaving=pin==2?leaving_:drawing_;!leaving.empty()&&p.can_publish(p.host,pin,1);leaving.pop_front()) {
            auto& picture=rooms_.at(leaving.front());
            picture.head.rooms=int(rooms_.size());
            const auto t=paths::byte_tensor(paths::bytes_of(picture));
            if(!t)throw std::runtime_error("Cannot write a path picture");
            if(!p.publish(p.host,pin,&t,sizeof(t))){nodus_tensor_destroy(t);break;}
        }
    }
};
}
HOUSE_ROW_PLUGIN(new PathSum)

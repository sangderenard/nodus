// PATHER expansion card. One scheduled turn consumes a bounded slice of work.
// The pather has no graph or shell references.
#include "house/walk_world.cpp"
#include "house/pather.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include <cstdlib>
namespace studio::navigation {
class Pather final : public ITool {
    Routes routes_;
    std::optional<Query> active_;
    std::optional<Answer> reply_;
    std::optional<JourneyHeader> journey_;
    RoomSearch journey_search_;
    std::uint64_t journey_reply_{};
    Decisions decisions_{};
    bool shown_=false, dirty_=true;
    int total_{};
public:
    const char* id_cstr() const noexcept override { return "pather"; }
    const char* name_cstr() const noexcept override { return "PATHER"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {
        if (journey_reply_) nodus_tensor_destroy(journey_reply_);
        journey_reply_=0;
        journey_.reset();
    }
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return routes_.card.serialize(out); }
    bool deserialize(InputArchive& in) override {
        Card config;
        if (!config.deserialize(in)) return false;
        for (auto& b:config.solids) b.update(identity);
        routes_.install(std::move(config));
        total_=routes_.remaining();
        shutdown();
        active_.reset(); reply_.reset(); shown_=false; dirty_=true;
        return true;
    }
    int32_t row_port_count() const override { return 10; }
    ToolRowPort row_port(int32_t p) const override {
        switch (p) {
        case 0:return {ToolPortKind::Argument,0.f,.15f,"walker",sizeof(Position)};
        case 1:return {ToolPortKind::Argument,0.f,.40f,"show signs",1};
        case 2:return {ToolPortKind::Argument,0.f,.75f,"path query",sizeof(Query)};
        case 3:return {ToolPortKind::Return,1.f,.75f,"path result",sizeof(Answer)};
        case 4:return {ToolPortKind::Return,1.f,.25f,"door signs",sizeof(Signs)};
        case 5:return {ToolPortKind::Argument,0.f,.85f,"journey request",sizeof(JourneyRequest)};
        case 6:return {ToolPortKind::Return,1.f,.85f,"journey plan",sizeof(std::uint64_t)};
        case 7:return {ToolPortKind::Return,1.f,.90f,"decisions",sizeof(Decisions)};
        case 8:return {ToolPortKind::Argument,0.f,.95f,"room decision query",sizeof(DecisionQuery)};
        default:return {ToolPortKind::Return,1.f,.95f,"room decision answer",sizeof(DecisionAnswer)};
        }
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded=true;
        if (!ctx.row_ports || routes_.card.rooms.empty()) return;
        const auto& p=*ctx.row_ports;
        size_t bytes{};
        for (Position at{};p.consume(p.host,0,&at,sizeof(at),&bytes);)
            if (bytes==sizeof(at)) dirty_|=routes_.observe(at);
        DecisionQuery query{};
        if (p.can_publish(p.host,9,1) && p.consume(p.host,8,&query,sizeof(query),&bytes) && bytes==sizeof(query)) {
            const DecisionAnswer answer{query.ticket,routes_.decisions_at(query.room==-1?routes_.card.spawn:query.room)};
            if (!p.publish(p.host,9,&answer,sizeof(answer))) throw std::runtime_error("Cannot publish room decisions");
        }
        for (uint8_t show{};p.consume(p.host,1,&show,1,&bytes);)
            if (bytes==1 && shown_!=bool(show)) { shown_=show!=0; dirty_=true; }
        if (!journey_ && !journey_reply_) {
            JourneyRequest request{};
            if (p.consume(p.host,5,&request,sizeof(request),&bytes) && bytes==sizeof(request))
                journey_=routes_.begin_journey(request,journey_search_);
        }
        if (!active_ && !reply_) {
            Query q{};
            if (p.consume(p.host,2,&q,sizeof(q),&bytes) && bytes==sizeof(q)) active_=q;
        }
        const int before=routes_.remaining();
        if (journey_) {
            if (journey_->action==JourneyAction::blocked || journey_search_.step(routes_.card,4096)) {
                auto points=routes_.complete_journey(*journey_,journey_search_);
                if (points.empty() || routes_.room()!=journey_->room) {
                    points.clear();
                    journey_->action=JourneyAction::blocked;
                }
                journey_->count=points.size();
                const std::uint64_t size=sizeof(JourneyHeader)+points.size()*sizeof(Vec);
                journey_reply_=nodus_tensor_create(NODUS_DTYPE_U8,1,&size);
                if (!journey_reply_ ||
                    nodus_tensor_write(journey_reply_,0,&*journey_,sizeof(JourneyHeader))!=sizeof(JourneyHeader) ||
                    (!points.empty() && nodus_tensor_write(journey_reply_,sizeof(JourneyHeader),points.data(),
                     points.size()*sizeof(Vec))!=static_cast<int64_t>(points.size()*sizeof(Vec)))) {
                    if (journey_reply_) nodus_tensor_destroy(journey_reply_);
                    journey_reply_=0;
                    throw std::runtime_error("Cannot allocate PATHER journey result");
                }
                journey_.reset();
                journey_search_={};
            }
        } else if (active_) {
            Answer a{};
            if (routes_.service(*active_,a)) { reply_=a; active_.reset(); }
        } else if (!reply_) routes_.idle();
        if (reply_ && p.can_publish(p.host,3,1) && p.publish(p.host,3,&*reply_,sizeof(Answer))) reply_.reset();
        if (journey_reply_ && p.can_publish(p.host,6,1) &&
            p.publish(p.host,6,&journey_reply_,sizeof(journey_reply_))) journey_reply_=0;
        const auto page=routes_.decisions();
        if (std::memcmp(&page,&decisions_,sizeof(page)) && p.can_publish(p.host,7,1) &&
            p.publish(p.host,7,&page,sizeof(page))) decisions_=page;
        if (routes_.remaining()!=before) {
            dirty_|=shown_;
            if (!routes_.remaining() && std::getenv("NODUS_VIDEO_PROFILE"))
                std::fprintf(stderr,"[pather] finished %d pairs, %d reachable\n",total_,routes_.reachable());
        }
        if (dirty_ && p.can_publish(p.host,4,1)) {
            const Signs page=shown_ ? routes_.signs() : Signs{};
            if (p.publish(p.host,4,&page,sizeof(page))) {
                dirty_=false;
                if (std::getenv("NODUS_VIDEO_PROFILE"))
                    std::fprintf(stderr,"[pather] room=%d shown=%d panels=%d remaining=%d\n",
                                 routes_.room(),int(shown_),page.count,routes_.remaining());
            }
        }
    }
};
}
HOUSE_ROW_PLUGIN(new studio::navigation::Pather())

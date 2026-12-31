// PATHER expansion card. One scheduled turn consumes a bounded slice of work.
// The pather has no graph or shell references.
#include "house/walk_world.cpp"
#include "house/pather.h"
#include "house/fps_pather.h"
#include "house/archive_node.h"
#include "house/house_map.h"
#include "house/hal_panel.h"
#include "house/pose_change.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include <cstdlib>
namespace studio::navigation {
class Pather final : public ITool {
    Routes routes_;
    std::optional<Position> fps_position_;
    std::optional<FpsPather> fps_route_;
    std::optional<PlayerJourneySeat> fps_seat_;
    std::uint64_t fps_reply_{};
    std::optional<Query> active_;
    std::optional<Answer> reply_;
    std::optional<JourneyHeader> journey_;
    std::optional<ObjectJourneyRequest> last_object_;
    RoomSearch journey_search_;
    std::uint64_t journey_reply_{};
    Decisions decisions_{};
    std::optional<ActorNavigation> resident_;
    std::optional<ResidentNavigationReport> resident_report_;
    std::optional<studio::machines::HalSupply> resident_supply_;
    std::vector<double> door_openings_;
    std::set<int> required_poses_;
    std::map<int,Mat> live_poses_;
    Decisions resident_decisions_{};
    bool resident_journey_{};
    bool shown_=false, dirty_=true;
    int total_{};
    int unready_{};                                     // runs in a row with journeys held back
public:
    const char* id_cstr() const noexcept override { return "pather"; }
    const char* name_cstr() const noexcept override { return "PATHER"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {
        if (journey_reply_) nodus_tensor_destroy(journey_reply_);
        journey_reply_=0;
        if (fps_reply_) nodus_tensor_destroy(fps_reply_);
        fps_reply_=0;
        fps_position_.reset();
        fps_route_.reset();
        fps_seat_.reset();
        journey_.reset();
        last_object_.reset();
        resident_journey_=false;
        resident_.reset();
        resident_report_.reset();
        resident_supply_.reset();
        door_openings_.clear();
        live_poses_.clear();required_poses_.clear();
        resident_decisions_={};
    }
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    // The card, then what has come in as changes only: whoever sends the poses does not send them all again, so a row
    // made from this one's state (fused, swapped, or cloned) has to be given them.
    bool serialize(OutputArchive& out) const override {
        if(!routes_.card.serialize(out))return false;
        house::Writer w{out};
        w(house::magic("LIVE"))(door_openings_)(std::uint64_t(live_poses_.size()));
        for(const auto& [pose,matrix]:live_poses_)w(pose)(matrix);
        return w.ok;
    }
    bool deserialize(InputArchive& in) override {
        Card config;
        if (!config.deserialize(in)) return false;
        for (auto& b:config.solids) b.update(identity);
        routes_.install(std::move(config));
        total_=routes_.remaining();
        shutdown();
        if(routes_.card.live_pose_backup)required_poses_=routes_.card.navigation_pose_ids();
        house::Reader r{in};
        std::uint32_t live{};std::uint64_t count{};
        if(r(live).ok) {                                // a card saved before there was any ends at the card
            std::vector<double> openings;
            if(live!=house::magic("LIVE")||!r(openings)(count).ok||count>house::Reader::kMaxCount)return false;
            if(openings.size()==routes_.card.door_opening_count)door_openings_=std::move(openings);
            for(int pose{};count--;) {
                Mat matrix{};
                if(!r(pose)(matrix).ok)return false;
                if(required_poses_.contains(pose))live_poses_[pose]=matrix;
            }
        }
        active_.reset(); reply_.reset(); shown_=false; dirty_=true;
        return true;
    }
    int32_t row_port_count() const override { return routes_.card.player_journeys ? 25 : 23; }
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
        case 9:return {ToolPortKind::Return,1.f,.95f,"room decision answer",sizeof(DecisionAnswer)};
        case 10:return {ToolPortKind::Argument,0.f,.99f,"object journey request",sizeof(ObjectJourneyRequest)};
        case 11:return {ToolPortKind::Argument,0.f,.99f,"Resident navigation",sizeof(ResidentNavigationReport)};
        case 12:return {ToolPortKind::Argument,0.f,.99f,"Resident journey request",sizeof(JourneyRequest)};
        case 13:return {ToolPortKind::Return,1.f,.99f,"Resident journey plan",sizeof(std::uint64_t)};
        case 14:return {ToolPortKind::Return,1.f,.99f,"Resident decisions",sizeof(Decisions)};
        case 15:return {ToolPortKind::Argument,0.f,.99f,"Resident journey supply",sizeof(studio::machines::HalSupply)};
        case 16:return {ToolPortKind::Return,1.f,.99f,"Resident report",sizeof(ResidentNavigationReport)};
        case 17:return {ToolPortKind::Argument,0.f,.99f,"door openings",sizeof(std::uint64_t)};
        case 18:return {ToolPortKind::Return,1.f,.99f,"pond door openings",sizeof(std::uint64_t)};
        case 19:return {ToolPortKind::Argument,0.f,.99f,"geometry backup",sizeof(std::uint64_t)};
        case 20:return {ToolPortKind::Argument,0.f,.99f,"FPS navigation",sizeof(Position)};
        case 21:return {ToolPortKind::Argument,0.f,.99f,"FPS destination",sizeof(FpsDestination)};
        case 22:return {ToolPortKind::Return,1.f,.99f,"FPS route",sizeof(std::uint64_t)};
        case 23:if (routes_.card.player_journeys) return {ToolPortKind::Argument,0.f,.99f,"player journey request",sizeof(PlayerJourneyRequest)}; break;
        case 24:if (routes_.card.player_journeys) return {ToolPortKind::Return,1.f,.99f,"player journey route",sizeof(std::uint64_t)}; break;
        default:return {};
        }
        return {};
    }
    void execute_stack(ToolStackContext& ctx) override {
        ctx.succeeded=true;
        if (!ctx.row_ports || routes_.card.rooms.empty()) return;
        const auto& p=*ctx.row_ports;
        size_t bytes{};
        for(std::uint64_t handle{};p.consume(p.host,19,&handle,sizeof(handle),&bytes);) {
            using studio::machines::PoseChange;
            NodusTensorDesc desc{};
            std::vector<PoseChange> changes;
            if(bytes==sizeof(handle)&&handle&&nodus_tensor_describe(handle,&desc)==NODUS_OK&&
                desc.dtype==NODUS_DTYPE_U8&&desc.rank==1&&desc.total_bytes&&desc.total_bytes%sizeof(PoseChange)==0&&
                desc.total_bytes<=std::uint64_t(1u<<24)*sizeof(PoseChange)) {
                changes.resize(desc.total_bytes/sizeof(PoseChange));
                if(nodus_tensor_read(handle,0,changes.data(),desc.total_bytes)!=std::int64_t(desc.total_bytes))changes.clear();
            }
            if(handle)nodus_tensor_destroy(handle);
            if(changes.empty()||!std::ranges::all_of(changes,[](const auto& change){
                return change.mode==studio::machines::pose_replace&&std::ranges::all_of(change.matrix,[](float value){return std::isfinite(value);});
            }))throw std::runtime_error("Invalid live navigation geometry backup");
            for(const auto& change:changes)if(change.pose<=std::numeric_limits<int>::max()&&required_poses_.contains(int(change.pose)))
                live_poses_[int(change.pose)]=change.matrix;
        }
        PoseLookup live_pose;
        if(routes_.card.live_pose_backup)live_pose=[&](int pose)->std::optional<Mat> {
            if(pose==0)return identity;
            const auto it=live_poses_.find(pose);
            return it==live_poses_.end()?std::optional<Mat>{}:std::optional<Mat>{it->second};
        };
        for (Position at{};p.consume(p.host,0,&at,sizeof(at),&bytes);)
            if (bytes==sizeof(at)) dirty_|=routes_.observe(at);
        const bool pond=p.connected && p.connected(p.host,18);
        for(std::uint64_t handle{};(!pond||p.can_publish(p.host,18,1))&&p.consume(p.host,17,&handle,sizeof(handle),&bytes);) {
            NodusTensorDesc desc{};
            if(bytes==sizeof(handle)&&handle&&nodus_tensor_describe(handle,&desc)==NODUS_OK&&desc.dtype==NODUS_DTYPE_F64&&
               desc.rank==1&&desc.shape[0]==routes_.card.door_opening_count) {
                std::vector<double> openings(desc.shape[0]);
                if(nodus_tensor_read(handle,0,openings.data(),openings.size()*sizeof(double))==static_cast<int64_t>(openings.size()*sizeof(double))&&
                   std::ranges::all_of(openings,[](double value){return std::isfinite(value)&&value>=0.&&value<=1.;}))
                    door_openings_=std::move(openings);
            }
            if(pond && bytes==sizeof(handle) && handle) {
                if(!p.publish(p.host,18,&handle,sizeof(handle))) {
                    nodus_tensor_destroy(handle);
                    throw std::runtime_error("Cannot forward pond door openings");
                }
            } else if(handle)nodus_tensor_destroy(handle);
        }
        if(!resident_report_) {
            ResidentNavigationReport report{};
            if(p.consume(p.host,11,&report,sizeof(report),&bytes)&&bytes==sizeof(report)) {
                resident_=report.actor;
                resident_report_=report;
            }
        }
        if(resident_report_ && p.can_publish(p.host,16,1)&&p.publish(p.host,16,&*resident_report_,sizeof(*resident_report_)))
            resident_report_.reset();
        if(!resident_supply_) {
            studio::machines::HalSupply supply{};
            if(p.consume(p.host,15,&supply,sizeof(supply),&bytes)&&bytes==sizeof(supply))resident_supply_=supply;
        }
        // Forward each actual supply change on the same ordered plan wire.
        // A waiting power event cannot be overtaken by a new Resident plan.
        bool sent_supply=false;
        if(resident_supply_ && p.can_publish(p.host,13,1)) {
            const auto kind=ResidentJourneyKind::supply;
            const std::uint64_t size=sizeof(kind)+sizeof(*resident_supply_);
            auto handle=nodus_tensor_create(NODUS_DTYPE_U8,1,&size);
            if(!handle || nodus_tensor_write(handle,0,&kind,sizeof(kind))!=sizeof(kind)||
               nodus_tensor_write(handle,sizeof(kind),&*resident_supply_,sizeof(*resident_supply_))!=sizeof(*resident_supply_)) {
                if(handle)nodus_tensor_destroy(handle);
                throw std::runtime_error("Cannot allocate Resident supply packet");
            }
            if(p.publish(p.host,13,&handle,sizeof(handle))) {resident_supply_.reset();sent_supply=true;}
            else nodus_tensor_destroy(handle);
        }
        const auto resident_ready=[&] {
            using namespace studio::machines::map_console;
            return resident_ && resident_->present && !(resident_->flags&(frozen|banned|unconscious));
        };
        DecisionQuery query{};
        if (p.can_publish(p.host,9,1) && p.consume(p.host,8,&query,sizeof(query),&bytes) && bytes==sizeof(query)) {
            const DecisionAnswer answer{query.ticket,routes_.decisions_at(query.room==-1?routes_.card.spawn:query.room)};
            if (!p.publish(p.host,9,&answer,sizeof(answer))) throw std::runtime_error("Cannot publish room decisions");
        }
        for (uint8_t show{};p.consume(p.host,1,&show,1,&bytes);)
            if (bytes==1 && shown_!=bool(show)) { shown_=show!=0; dirty_=true; }
        const bool ready=door_openings_.size()==routes_.card.door_opening_count && live_poses_.size()==required_poses_.size();
        if(ready)unready_=0;
        else if(++unready_==600) {
            const auto missing=std::ranges::find_if(required_poses_,[&](int pose){return !live_poses_.contains(pose);});
            std::fprintf(stderr,"[pather] no journey can start: %zu of %zu poses have come (first without one: %d), %zu of %u doors\n",
                live_poses_.size(),required_poses_.size(),missing==required_poses_.end()?0:*missing,door_openings_.size(),routes_.card.door_opening_count);
        }
        for (Position at{};p.consume(p.host,20,&at,sizeof(at),&bytes);)
            if (bytes==sizeof(at)) fps_position_=at;
        if (!fps_route_ && !fps_reply_ && ready) {
            PlayerJourneyRequest player{};
            if (routes_.card.player_journeys && p.consume(p.host,23,&player,sizeof(player),&bytes)) {
                if (bytes==sizeof(player) && player.seat.session && player.seat.identity.front() &&
                    player.seat.identity.back()=='\0' && player.destination.ticket) {
                    fps_seat_=player.seat;
                    const auto& at=player.position;
                    if (std::isfinite(at.x) && std::isfinite(at.y) && std::isfinite(at.z) &&
                        std::isfinite(at.height) && at.height>0.) {
                        fps_route_.emplace(routes_,player.destination,at,door_openings_,live_poses_);
                    } else {
                        fps_reply_=pack_fps_route({{JourneyHeader{player.destination.ticket,-1,-1},{}}},&*fps_seat_);
                        if (!fps_reply_) throw std::runtime_error("Cannot allocate blocked player route");
                    }
                }
            } else if (fps_position_) {
                FpsDestination request{};
                if (p.consume(p.host,21,&request,sizeof(request),&bytes) && bytes==sizeof(request))
                    fps_route_.emplace(routes_,request,*fps_position_,door_openings_,live_poses_);
            }
        }
        const bool fps_planning=fps_route_.has_value();
        if (fps_route_) {
            if (auto plan=fps_route_->step(routes_)) {
                fps_reply_=pack_fps_route(*plan,fps_seat_?&*fps_seat_:nullptr);
                fps_route_.reset();
                if (!fps_reply_) throw std::runtime_error("Cannot allocate FPS route");
            }
        }
        const int fps_output=fps_seat_?24:22;
        if (fps_reply_ && p.can_publish(p.host,fps_output,1) && p.publish(p.host,fps_output,&fps_reply_,sizeof(fps_reply_))) {
            fps_reply_=0;
            fps_seat_.reset();
        }
        if (!journey_ && !journey_reply_ && ready) {
            JourneyRequest request{};
            if(p.consume(p.host,12,&request,sizeof(request),&bytes) && bytes==sizeof(request)) {
                resident_journey_=true;
                auto obstacles=routes_.card.live_obstacles(door_openings_,request.portal,live_pose);
                journey_=resident_ready()?routes_.begin_actor_journey(request,journey_search_,resident_->position,resident_->room,
                    std::move(obstacles.dynamic),std::move(obstacles.replaced)):
                    JourneyHeader{request.ticket,request.room,request.portal};
            } else if (p.consume(p.host,5,&request,sizeof(request),&bytes) && bytes==sizeof(request)) {
                last_object_.reset();
                auto obstacles=routes_.card.live_obstacles(door_openings_,request.portal,live_pose);
                journey_=routes_.begin_journey(request,journey_search_,std::move(obstacles.dynamic),std::move(obstacles.replaced));
            } else {
                ObjectJourneyRequest clicked{};
                if(p.consume(p.host,10,&clicked,sizeof(clicked),&bytes) && bytes==sizeof(clicked)) {
                    journey_=JourneyHeader{clicked.ticket,clicked.room,-1};
                    if(clicked.object>=0) {
                        auto obstacles=routes_.card.live_obstacles(door_openings_,-1,live_pose);
                        journey_=routes_.begin_named_journey(clicked,journey_search_,live_pose,
                            std::move(obstacles.dynamic),std::move(obstacles.replaced));
                    } else if(!routes_.card.object_archive.empty() && clicked.source_node) {
                        const auto root=std::filesystem::u8path(routes_.card.object_archive);
                        const auto source=studio::machines::object_journey_source(root,clicked);
                        if(source) {
                            std::vector<std::uint32_t> ids;
                            for(const auto& box:routes_.card.object_occluders)
                                if(box.pose>=0)ids.push_back(static_cast<std::uint32_t>(box.pose));
                            for(const auto& face:routes_.card.object_faces)
                                if(face.room==clicked.room)ids.push_back(static_cast<std::uint32_t>(face.pose));
                            const auto poses=studio::machines::geometry_archive_poses(root.parent_path()/"geometry-log",*source->geometry,ids);
                            if(poses) {
                                const auto pose=[&](int index)->std::optional<Mat> {
                                    if(index<0)return {};
                                    const auto found=poses->find(static_cast<std::uint32_t>(index));
                                    return found==poses->end()?std::optional<Mat>{}:std::optional<Mat>{found->second};
                                };
                                const bool retry=last_object_&&*last_object_==clicked;
                                auto obstacles=routes_.card.live_obstacles(door_openings_,-1,live_pose);
                                journey_=routes_.begin_object_journey(clicked,journey_search_,source->eye,pose,
                                    std::move(obstacles.dynamic),retry,std::move(obstacles.replaced),live_pose);
                                if(journey_->action==JourneyAction::approach_object)last_object_=clicked;
                            }
                        }
                    }
                }
            }
        }
        if (!active_ && !reply_) {
            Query q{};
            if (p.consume(p.host,2,&q,sizeof(q),&bytes) && bytes==sizeof(q)) active_=q;
        }
        const int before=routes_.remaining();
        if (journey_) {
            if (journey_->action==JourneyAction::blocked || journey_search_.step(routes_.card,4096)) {
                const int room=resident_journey_?(resident_ready()?resident_->room:-1):routes_.room();
                auto points=routes_.complete_actor_journey(*journey_,journey_search_,room);
                if (points.empty() || room!=journey_->room) {
                    points.clear();
                    journey_->action=JourneyAction::blocked;
                }
                journey_->count=points.size();
                const auto kind=ResidentJourneyKind::plan;
                const std::uint64_t offset=resident_journey_?sizeof(kind):0;
                const std::uint64_t size=offset+sizeof(JourneyHeader)+points.size()*sizeof(Vec);
                journey_reply_=nodus_tensor_create(NODUS_DTYPE_U8,1,&size);
                if (!journey_reply_ ||
                    (offset&&nodus_tensor_write(journey_reply_,0,&kind,sizeof(kind))!=sizeof(kind)) ||
                    nodus_tensor_write(journey_reply_,offset,&*journey_,sizeof(JourneyHeader))!=sizeof(JourneyHeader) ||
                    (!points.empty() && nodus_tensor_write(journey_reply_,offset+sizeof(JourneyHeader),points.data(),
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
        } else if (!reply_ && !fps_planning) routes_.idle();
        if (reply_ && p.can_publish(p.host,3,1) && p.publish(p.host,3,&*reply_,sizeof(Answer))) reply_.reset();
        const int plan_pin=resident_journey_?13:6;
        if (journey_reply_ && (!resident_journey_||(!resident_supply_&&!sent_supply)) && p.can_publish(p.host,plan_pin,1) &&
            p.publish(p.host,plan_pin,&journey_reply_,sizeof(journey_reply_))) {
            journey_reply_=0;resident_journey_=false;
        }
        const auto page=routes_.decisions();
        if (std::memcmp(&page,&decisions_,sizeof(page)) && p.can_publish(p.host,7,1) &&
            p.publish(p.host,7,&page,sizeof(page))) decisions_=page;
        if(resident_) {
            auto text=routes_.decisions_at(resident_->room,resident_->position);
            if(!resident_ready())for(auto& exit:text.exits)exit.available=0;
            if(std::memcmp(&text,&resident_decisions_,sizeof(text)) && p.can_publish(p.host,14,1) &&
               p.publish(p.host,14,&text,sizeof(text)))resident_decisions_=text;
        }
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

#include "house/projectile_terminal.h"
#include "house/data_dish.h"
#include "common/tensors/abstraction/tensor_abi.h"
#include <algorithm>
#include <cmath>
#include <optional>

namespace studio::machines {
namespace {
bool finite(const ShotVector& a) {return std::ranges::all_of(a,[](double x){return std::isfinite(x);});}
ShotVector difference(const ShotVector& a,const ShotVector& b) {return {a[0]-b[0],a[1]-b[1],a[2]-b[2]};}
ShotVector along(const ShotVector& a,const ShotVector& delta,double t) {return {a[0]+t*delta[0],a[1]+t*delta[1],a[2]+t*delta[2]};}
double dot(const ShotVector& a,const ShotVector& b) {return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];}
ShotVector cross(const ShotVector& a,const ShotVector& b) {return {a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]};}

// The inverse of the exact archived body transform, including any scale.
std::optional<ShotVector> local_point(const GeometryPose& m,const ShotVector& world) {
    const ShotVector a{m[0],m[1],m[2]},b{m[4],m[5],m[6]},c{m[8],m[9],m[10]};
    const auto delta=difference(world,{m[12],m[13],m[14]});
    const auto bc=cross(b,c);const double determinant=dot(a,bc);
    if(!std::isfinite(determinant)||determinant==0.)return {};
    const ShotVector local{dot(delta,bc)/determinant,dot(delta,cross(c,a))/determinant,dot(delta,cross(a,b))/determinant};
    return finite(local)?std::optional{local}:std::nullopt;
}

// Exact closest point between two finite segments. Endpoint candidates cover
// the clamped and parallel cases, and the interior solution covers crossing.
double point_segment_parameter(const ShotVector& point,const ShotVector& a,const ShotVector& b) {
    const auto d=difference(b,a);const double length2=dot(d,d);
    return length2?std::clamp(dot(difference(point,a),d)/length2,0.,1.):0.;
}
double point_segment2(const ShotVector& point,const ShotVector& a,const ShotVector& b) {
    const auto nearest=along(a,difference(b,a),point_segment_parameter(point,a,b));
    const auto gap=difference(point,nearest);return dot(gap,gap);
}
struct SegmentContact {double distance2{},path_parameter{};};
SegmentContact segments2(const ShotVector& a,const ShotVector& b,const ShotVector& c,const ShotVector& d) {
    SegmentContact result{point_segment2(a,c,d),0.};
    const auto consider=[&](double distance2,double parameter){if(distance2<result.distance2)result={distance2,parameter};};
    consider(point_segment2(b,c,d),1.);
    consider(point_segment2(c,a,b),point_segment_parameter(c,a,b));
    consider(point_segment2(d,a,b),point_segment_parameter(d,a,b));
    const auto u=difference(b,a),v=difference(d,c),w=difference(a,c);
    const double uu=dot(u,u),vv=dot(v,v),uv=dot(u,v),uw=dot(u,w),vw=dot(v,w);
    const double determinant=uu*vv-uv*uv;
    if(determinant>0.) {
        const double s=(uv*vw-vv*uw)/determinant,t=(uu*vw-uv*uw)/determinant;
        if(s>=0.&&s<=1.&&t>=0.&&t<=1.) {
            const auto gap=difference(along(a,u,s),along(c,v,t));consider(dot(gap,gap),s);
        }
    }
    return result;
}

class ProjectileTerminal final : public ITool {
public:
    enum Pin {bound_in,impact_out,classification_in,resolution_out,hit_out,wound_out,prep_first,prep_result=prep_first+6,pins=prep_result+10};
    ~ProjectileTerminal() override{clear();}
    const char* id_cstr() const noexcept override{return "projectile_terminal";}
    const char* name_cstr() const noexcept override{return "Projectile terminal custody";}
    bool serialize(OutputArchive& out) const override{return settings_.serialize(out);}
    bool deserialize(InputArchive& in) override {
        ProjectileTerminalSettings next;house::Reader r{in};
        if(!house::open_settings(r,house::magic("HPTM"),1)||!r(next.geometry_log)(next.fluids).ok||
           !next.anatomy.read(r)||next.geometry_log.empty())return false;
        for(std::size_t i=0;i<next.fluids.size();++i) {
            const auto& f=next.fluids[i];
            if(f.instance!=i||f.present>1||!std::isfinite(f.pressure_pa)||f.pressure_pa<=0.||
               !std::isfinite(f.density_kg_m3)||f.density_kg_m3<0.||!std::isfinite(f.drag)||f.drag<0.)return false;
        }
        for(const auto& line:next.anatomy.lines)
            if(line.from>=next.anatomy.junctions.size()||line.to>=next.anatomy.junctions.size()||
               !std::isfinite(line.diameter_m)||line.diameter_m<=0.)return false;
        clear();settings_=std::move(next);return true;
    }
    void initialize(const ToolInitContext&) override{}
    void shutdown() override{clear();}
    void tick(double,HostAPI&) override{}
    void render(RenderContext&) override{}
    int32_t row_port_count() const override{return pins;}
    ToolRowPort row_port(int32_t pin) const override {
        static constexpr const char* names[]{"bound impact","impact order","classified impact","impact resolution","confirmed avatar impact","wounds",
            "crossed_m","segment_direction","projectile_velocity","normal","has_shell","shell_wall_m",
            "resisting","fluid_path","incidence_cos","incidence_angle","direction_x","direction_y","direction_z","reflected_x","reflected_y","reflected_z"};
        if(pin<0||pin>=pins)return {};
        const bool output=pin==impact_out||pin==resolution_out||pin==hit_out||pin==wound_out||(pin>=prep_first&&pin<prep_result);
        constexpr std::uint32_t sizes[]{sizeof(BoundProjectileImpact),sizeof(ImpactRequest),sizeof(ClassifiedProjectileImpact),
            sizeof(ProjectileFlightResolution),sizeof(ConfirmedAvatarImpact),sizeof(AvatarVesselWound)};
        return {output?ToolPortKind::Return:ToolPortKind::Argument,output?1.f:0.f,float(pin+1)/float(pins+1),
                names[pin],pin<prep_first?sizes[pin]:8u};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;if(!context.row_ports)return;
        if(failed_){context.succeeded=false;return;}
        const auto& p=*context.row_ports;
        if(!bound_) {
            BoundProjectileImpact value{};std::size_t bytes{};
            if(!p.consume(p.host,bound_in,&value,sizeof(value),&bytes))return;
            if(bytes!=sizeof(value)||value.traversal.instance>=settings_.fluids.size()||value.terminal.has_shell>1||
                !value.ordinal||value.traversal.ticket!=value.segment.end.ticket||value.traversal.shot!=value.segment.end.shot) {
                context.succeeded=false;return;
            }
            bound_=value;
            const auto& crossing=value.traversal;
            crossed_=crossing.t_out_m-crossing.t_in_m;
            segment_direction_=difference(value.segment.end.position,value.segment.start);
            has_shell_=value.terminal.has_shell!=0;
        }
        if(sent_<6&&!publish_preparation(p)){if(failed_)context.succeeded=false;return;}
        if(received_<10&&!receive_preparation(p)){if(failed_)context.succeeded=false;return;}
        if(!impact_sent_) {
            const auto& b=*bound_;const auto& medium=settings_.fluids[b.traversal.instance];
            request_={b.segment.end,b.traversal,b.segment.speed_m_s,preparation_[0],preparation_[2],preparation_[3],
                b.terminal.toughness_j_m3,b.terminal.hardness_pa,b.terminal.ductility,b.terminal.ricochet_angle_deg,
                medium.present?medium.density_kg_m3:0.,medium.present?medium.drag:0.,medium.pressure_pa,medium.present?preparation_[1]:0.};
            if(!publish(p,impact_out,request_))return;
            impact_sent_=true;
        }
        if(!resolution_) {
            ClassifiedProjectileImpact reply{};std::size_t bytes{};
            if(!p.consume(p.host,classification_in,&reply,sizeof(reply),&bytes))return;
            if(bytes!=sizeof(reply)||!same_request(reply.impact.request)||!complete(reply)) {
                failed_=true;context.succeeded=false;return;
            }
        }
        while(wound_sent_<wounds_.size()) {
            if(!publish(p,wound_out,wounds_[wound_sent_]))return;
            ++wound_sent_;
        }
        if(hit_&&!publish(p,hit_out,*hit_))return;
        hit_.reset();
        if(publish(p,resolution_out,*resolution_))clear();
    }
private:
    template<class T> bool publish(const ToolRowPortAccess& p,int pin,const T& value) {
        return p.can_publish(p.host,pin,1)&&p.publish(p.host,pin,&value,sizeof(value));
    }
    bool publish_preparation(const ToolRowPortAccess& p) {
        const std::uint64_t vector_shape[]{3};
        const auto& b=*bound_;
        const void* values[]{&crossed_,segment_direction_.data(),b.segment.end.velocity.data(),b.traversal.normal.data(),&has_shell_,&b.terminal.shell_wall_m};
        while(sent_<6) {
            const int pin=prep_first+int(sent_);if(!p.can_publish(p.host,pin,1))return false;
            const bool vector=sent_>=1&&sent_<=3,flag=sent_==4;
            const auto size=vector?24u:flag?1u:8u;
            if(!handle_) {
                handle_=nodus_tensor_create(flag?NODUS_DTYPE_BOOL:NODUS_DTYPE_F64,vector?1:0,vector?vector_shape:nullptr);
                if(!handle_||nodus_tensor_write(handle_,0,values[sent_],size)!=size){failed_=true;return false;}
            }
            if(!p.publish(p.host,pin,&handle_,sizeof(handle_)))return false;
            handle_=0;++sent_;
        }
        return true;
    }
    bool receive_preparation(const ToolRowPortAccess& p) {
        while(received_<10) {
            std::uint64_t token{};std::size_t bytes{};
            if(!p.consume(p.host,prep_result+int(received_),&token,sizeof(token),&bytes))return false;
            NodusTensorDesc desc{};
            constexpr auto size=sizeof(double);
            double* target=received_<4?&preparation_[received_]:received_<7?&direction_[received_-4]:&reflected_[received_-7];
            const bool valid=bytes==sizeof(token)&&token&&nodus_tensor_describe(token,&desc)==NODUS_OK&&
                desc.dtype==NODUS_DTYPE_F64&&desc.rank==0&&desc.total_bytes==size&&
                nodus_tensor_read(token,0,target,size)==size;
            if(token)nodus_tensor_destroy(token);
            if(!valid){failed_=true;return false;}
            ++received_;
        }
        if(!std::ranges::all_of(preparation_,[](double v){return std::isfinite(v)&&v>=0.;})||!finite(direction_)||!finite(reflected_)) {
            failed_=true;return false;
        }
        return true;
    }
    bool same_request(const ImpactRequest& r) const {
        return r.state.ticket==request_.state.ticket&&r.state.shot==request_.state.shot&&
            r.traversal.instance==request_.traversal.instance&&r.traversal.entry==request_.traversal.entry&&
            r.traversal.exit==request_.traversal.exit&&r.state.flight_s==request_.state.flight_s;
    }
    bool complete(const ClassifiedProjectileImpact& reply) {
        const auto& b=*bound_;const auto& tr=b.traversal;
        const double diameter=reply.impact.values.diameter_after_m;
        if(!std::isfinite(diameter)||diameter<=0.||reply.speed_m_s<0.||reply.integrity<0.||reply.integrity>1.||
           !std::isfinite(reply.depth_m)||reply.depth_m<0.||!std::isfinite(reply.speed_m_s)||!std::isfinite(reply.integrity))return false;
        auto state=request_.state;
        const auto& direction=reply.ricocheted?reflected_:direction_;
        const double thickness=reply.impact.values.effective_thickness_m;
        const double fraction=reply.perforated?1.:thickness>0.?std::clamp(reply.depth_m/thickness,0.,1.):0.;
        state.position=along(tr.entry,difference(tr.exit,tr.entry),fraction);
        for(std::size_t i=0;i<3;++i)state.velocity[i]=direction[i]*reply.speed_m_s;
        state.diameter_m=diameter;state.yaw_rad=reply.yaw_rad;state.tumble_rad_s=reply.tumble_rad_s;state.integrity=reply.integrity;
        resolution_=ProjectileFlightResolution{state,b.geometry_stream,b.geometry_sequence,b.ordinal,
            std::uint32_t(reply.perforated&&!reply.ricocheted&&!reply.disrupted&&reply.speed_m_s>0.)};
        const auto part=std::ranges::find(settings_.anatomy.parts,std::uint64_t(tr.instance),&AvatarVesselPart::instance);
        if(part==settings_.anatomy.parts.end())return true;
        hit_=ConfirmedAvatarImpact{reply.impact,b.actor,b.item,b.ordinal,0,0};
        if(reply.ricocheted||reply.depth_m<=0.)return true;
        const auto pose=geometry_archive_pose(std::filesystem::u8path(settings_.geometry_log),{b.geometry_stream,b.geometry_sequence},std::uint32_t(part->pose));
        if(!pose)return false;
        const auto entry=local_point(*pose,tr.entry),end=local_point(*pose,state.position);
        if(!entry||!end)return false;
        AvatarVesselWound tissue{};
        tissue.ticket=state.ticket;tissue.shot=state.shot;tissue.ordinal=b.ordinal;tissue.actor=part->actor;
        tissue.instance=part->instance;tissue.aperture_m=diameter;tissue.local_entry=*entry;
        wounds_.push_back(tissue);
        for(std::size_t i=0;i<settings_.anatomy.lines.size();++i) {
            const auto& line=settings_.anatomy.lines[i];
            if(line.region!=part->region||(line.kind!=AvatarVesselLine::arterial&&line.kind!=AvatarVesselLine::venous))continue;
            const auto& a=settings_.anatomy.junctions[line.from];const auto& c=settings_.anatomy.junctions[line.to];
            const double radius=(line.diameter_m+diameter)*.5;
            const auto contact=segments2(*entry,*end,a,c);
            if(contact.distance2>radius*radius)continue;
            auto wound=tissue;wound.kind=AvatarVesselWound::vessel_hit;wound.vessel=i;
            wound.aperture_m=std::min(line.diameter_m,diameter);
            wound.local_entry=along(*entry,difference(*end,*entry),contact.path_parameter);wounds_.push_back(wound);
        }
        return true;
    }
    void clear() {
        if(handle_)nodus_tensor_destroy(handle_);handle_=0;
        bound_.reset();resolution_.reset();hit_.reset();wounds_.clear();
        sent_=received_=wound_sent_=0;impact_sent_=failed_=false;
    }
    ProjectileTerminalSettings settings_;
    std::optional<BoundProjectileImpact> bound_;
    std::optional<ProjectileFlightResolution> resolution_;
    std::optional<ConfirmedAvatarImpact> hit_;
    std::vector<AvatarVesselWound> wounds_;
    ImpactRequest request_{};
    ShotVector segment_direction_{},direction_{},reflected_{};
    std::array<double,4> preparation_{};
    double crossed_{};bool has_shell_{};
    std::uint64_t handle_{};
    std::size_t sent_{},received_{},wound_sent_{};
    bool impact_sent_{},failed_{};
};
}
ITool* make_projectile_terminal(){return new ProjectileTerminal();}
}
HOUSE_ROW_PLUGIN(studio::machines::make_projectile_terminal())

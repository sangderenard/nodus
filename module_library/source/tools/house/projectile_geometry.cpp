#include "projectile_geometry.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <utility>

namespace studio::machines {
namespace {
bool finite_vector(const ShotVector& vector) {
    return std::ranges::all_of(vector,[](double value){return std::isfinite(value);});
}
double dot(const ShotVector& a,const ShotVector& b) {
    return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];
}
ShotVector transform_vector(const GeometryPose& matrix,const ShotVector& vector,bool point) {
    ShotVector result{};
    for(std::size_t row=0;row<3;++row) {
        for(std::size_t column=0;column<3;++column)
            result[row]+=double(matrix[column*4+row])*vector[column];
        if(point)result[row]+=matrix[12+row];
    }
    return result;
}
}

PosedProjectileRay::PosedProjectileRay(ProjectileGeometryQuery query,std::size_t width,double t_min)
    :query_(std::move(query)),width_(width) {
    const auto& start=query_.segment.start;
    const auto& end=query_.segment.end.position;
    if(!query_.segment.end.ticket||!query_.segment.end.shot||
       !query_.geometry_stream||!query_.geometry_sequence||
       !width||width>std::numeric_limits<std::size_t>::max()/3||
       !finite_vector(start)||!finite_vector(end)||
       !std::isfinite(t_min)||t_min<0.)return;
    columns_.origin=start;
    ShotVector delta{end[0]-start[0],end[1]-start[1],end[2]-start[2]};
    distance_=std::hypot(delta[0],delta[1],delta[2]);
    if(!std::isfinite(distance_)||distance_<=0.)return;
    for(std::size_t i=0;i<3;++i)columns_.direction[i]=delta[i]/distance_;
    columns_.t_min=t_min;
    columns_.v0.resize(width*3);
    columns_.e1.resize(width*3);
    columns_.e2.resize(width*3);
    pending_.reserve(width);
    valid_=true;
}

bool PosedProjectileRay::prepare(std::span<const PosedProjectileTriangle> triangles) {
    if(!valid_||pending()||triangles.empty()||triangles.size()>width_)return false;
    std::fill(columns_.v0.begin(),columns_.v0.end(),0.);
    std::fill(columns_.e1.begin(),columns_.e1.end(),0.);
    std::fill(columns_.e2.begin(),columns_.e2.end(),0.);
    for(std::size_t i=0;i<triangles.size();++i) {
        const auto& triangle=triangles[i];
        if(!finite_vector(triangle.normal)||
           !std::ranges::all_of(triangle.vertices,finite_vector)) {
            valid_=false;
            return false;
        }
        for(std::size_t axis=0;axis<3;++axis) {
            const double origin=triangle.vertices[0][axis];
            columns_.v0[3*i+axis]=origin;
            columns_.e1[3*i+axis]=triangle.vertices[1][axis]-origin;
            columns_.e2[3*i+axis]=triangle.vertices[2][axis]-origin;
        }
    }
    pending_.assign(triangles.begin(),triangles.end());
    columns_.count=pending_.size();
    return true;
}

bool PosedProjectileRay::accept(std::span<const double> distances,std::span<const std::uint8_t> mask) {
    if(!valid_||!pending()||distances.size()!=width_||mask.size()!=width_)return false;
    for(std::size_t i=0;i<width_;++i) {
        if(mask[i]>1 || (i>=pending_.size() && mask[i]) ||
           (mask[i] && (!std::isfinite(distances[i])||distances[i]<=columns_.t_min))) {
            valid_=false;
            return false;
        }
    }
    for(std::size_t i=0;i<pending_.size();++i) {
        if(!mask[i])continue;
        const auto& triangle=pending_[i];
        hits_.push_back({distances[i],triangle.part,triangle.instance,triangle.normal,
                         dot(triangle.normal,columns_.direction)<0.});
    }
    pending_.clear();
    columns_.count=0;
    return true;
}

ProjectileGeometryResult PosedProjectileRay::finish() const {
    ProjectileGeometryResult result;
    result.segment=query_.segment;
    result.geometry_stream=query_.geometry_stream;
    result.geometry_sequence=query_.geometry_sequence;
    if(!valid_||pending())return result;

    // Engine Sim RayMesh.traversals sorts intersections along the ray,
    // retains the first still-open entry for each part and closes it at
    // an exit of that same part. Geometry may extend beyond this flight
    // segment; only the entry is required to lie within this advance.
    auto ordered=hits_;
    std::stable_sort(ordered.begin(),ordered.end(),[](const Hit& a,const Hit& b){
        return a.distance<b.distance;
    });
    std::map<std::uint64_t,Hit> opened;
    std::optional<std::pair<Hit,Hit>> nearest;
    for(const auto& hit:ordered) {
        if(!hit.part) {
            if(hit.distance<=distance_)return result;
            continue;
        }
        if(hit.entering) {
            opened.try_emplace(hit.part,hit);
        } else if(const auto it=opened.find(hit.part);it!=opened.end()) {
            const auto& entry=it->second;
            if(entry.distance<=distance_ &&
               (!nearest || entry.distance<nearest->first.distance))
                nearest=std::pair{entry,hit};
            opened.erase(it);
        }
    }
    if(!nearest) {
        result.kind=ProjectileGeometryResult::Kind::miss;
        return result;
    }
    const auto& [entry,exit]=*nearest;
    auto& traversal=result.traversal;
    traversal.ticket=query_.segment.end.ticket;
    traversal.shot=query_.segment.end.shot;
    // RayMesh's material is the exiting hit's installed material. Preserve
    // that exact placement for the Material Library query.
    traversal.instance=exit.instance;
    traversal.normal=entry.normal;
    traversal.t_in_m=entry.distance;
    traversal.t_out_m=exit.distance;
    for(std::size_t i=0;i<3;++i) {
        traversal.entry[i]=columns_.origin[i]+columns_.direction[i]*entry.distance;
        traversal.exit[i]=columns_.origin[i]+columns_.direction[i]*exit.distance;
    }
    result.kind=ProjectileGeometryResult::Kind::crossing;
    return result;
}

ArchivedProjectileScene::ArchivedProjectileScene(const std::filesystem::path& log,
    const ArchivedRenderPackageIdentity& package,std::uint64_t mesh,
    std::span<const ProjectilePlacement> placements,std::span<const double> bounds,
    const ProjectileGeometryQuery& query)
    :placements_(placements),bounds_(bounds),query_(query),mesh_(mesh) {
    NodusTensorDesc desc{};
    if(!mesh_||nodus_tensor_describe(mesh_,&desc)!=NODUS_OK||desc.rank!=1||
       (desc.dtype!=NODUS_DTYPE_U8&&desc.dtype!=NODUS_DTYPE_F32)||
       desc.total_bytes%(6*sizeof(float))||
       placements_.empty()||bounds_.size()!=placements_.size()*5)return;
    mesh_bytes_=desc.total_bytes;
    const RecordedGeometryReference reference{query.geometry_stream,query.geometry_sequence};
    const auto index=geometry_archive_index(log,reference);
    if(!index||geometry_archive_package(log,{reference.source_stream,index->keyframe_sequence})!=
               std::optional{package})return;
    std::vector<std::uint32_t> wanted;
    wanted.reserve(placements_.size());
    for(const auto& placement:placements_)wanted.push_back(placement.pose);
    std::sort(wanted.begin(),wanted.end());
    wanted.erase(std::unique(wanted.begin(),wanted.end()),wanted.end());
    auto poses=geometry_archive_poses(log,reference,wanted);
    auto changes=geometry_archive_mesh_headers(log,reference,nullptr,&ranges_);
    if(!poses||!changes)return;
    poses_=std::move(*poses);
    changed_=std::move(*changes);
    std::vector<std::pair<std::uint64_t,std::uint64_t>> intervals;
    intervals.reserve(ranges_.size());
    for(const auto& range:ranges_)
        intervals.emplace_back(range.header.first,std::uint64_t(range.header.first)+range.header.vertices);
    std::sort(intervals.begin(),intervals.end());
    for(const auto& interval:intervals) {
        if(interval.first==interval.second)continue;
        if(changed_ranges_.empty()||interval.first>changed_ranges_.back().second)
            changed_ranges_.push_back(interval);
        else
            changed_ranges_.back().second=std::max(changed_ranges_.back().second,interval.second);
    }
    archive_.open(log/("geometry-"+std::to_string(reference.source_stream))/"packets.sgd",std::ios::binary);
    if(!archive_)return;
    const auto& start=query.segment.start;
    const auto& end=query.segment.end.position;
    ShotVector delta{end[0]-start[0],end[1]-start[1],end[2]-start[2]};
    const auto length=std::hypot(delta[0],delta[1],delta[2]);
    if(!std::isfinite(length)||length<=0.)return;
    for(std::size_t axis=0;axis<3;++axis)direction_[axis]=delta[axis]/length;
    valid_=true;
}

bool ArchivedProjectileScene::ray_may_cross(std::size_t placement,const GeometryPose& pose) const {
    const auto& p=placements_[placement];
    // The authored bound describes the static mesh and both detail levels.
    // A changed allocation may exceed that bound, so its live range is
    // retained for the numerical chip without rejecting it here.
    const auto overlaps=[&](std::uint32_t first,std::uint32_t vertices) {
        const auto end=std::uint64_t(first)+vertices;
        const auto at=std::lower_bound(changed_ranges_.begin(),changed_ranges_.end(),first,
            [](const auto& interval,std::uint64_t value){return interval.second<=value;});
        return at!=changed_ranges_.end()&&at->first<end;
    };
    if(overlaps(p.first,p.vertices)||
       (p.detail_vertices&&overlaps(p.detail_first,p.detail_vertices)))return true;
    const auto* bound=bounds_.data()+placement*5;
    ShotVector center=transform_vector(pose,{bound[0],bound[1],bound[2]},true);
    double scale_squared=0.;
    for(std::size_t column=0;column<3;++column)
        for(std::size_t row=0;row<3;++row)
            scale_squared+=double(pose[column*4+row])*pose[column*4+row];
    const auto radius=bound[3]*std::sqrt(scale_squared);
    if(!finite_vector(center)||!std::isfinite(radius)||radius<0.)return true;
    ShotVector delta;
    for(std::size_t axis=0;axis<3;++axis)delta[axis]=center[axis]-query_.segment.start[axis];
    if(!finite_vector(delta))return true;
    if(dot(delta,direction_)+radius<0.)return false;
    const auto perpendicular=std::hypot(
        delta[1]*direction_[2]-delta[2]*direction_[1],
        delta[2]*direction_[0]-delta[0]*direction_[2],
        delta[0]*direction_[1]-delta[1]*direction_[0]);
    return !std::isfinite(perpendicular)||perpendicular<=radius;
}

bool ArchivedProjectileScene::begin_placement() {
    const auto& placement=placements_[placement_];
    const auto pose=poses_.find(placement.pose);
    if(pose==poses_.end())return false;
    if(!ray_may_cross(placement_,pose->second))return true;
    model_=pose_product(pose->second,placement.transform);
    // The shared pose_hidden transform collapses every vertex to one point.
    if(model_==pose_hidden())return true;
    first_=placement.detail_vertices?placement.detail_first:placement.first;
    remaining_=placement.detail_vertices?placement.detail_vertices:placement.vertices;
    if(const auto change=changed_.find(first_);change!=changed_.end())
        remaining_=change->second.vertices;
    const auto end=std::uint64_t(first_)+remaining_;
    return remaining_%3==0 && end<=std::numeric_limits<std::uint32_t>::max() &&
        end<=mesh_bytes_/(6*sizeof(float));
}

bool ArchivedProjectileScene::read_vertices(std::uint32_t first,std::span<float> vertices) {
    if(vertices.size()%6)return false;
    const auto count=vertices.size()/6;
    const auto begin=std::uint64_t(first)*6*sizeof(float);
    const auto bytes=vertices.size_bytes();
    if(begin>mesh_bytes_||bytes>mesh_bytes_-begin||
       nodus_tensor_read(mesh_,begin,vertices.data(),bytes)!=std::int64_t(bytes))return false;
    for(const auto& range:ranges_) {
        const auto low=std::max<std::uint64_t>(first,range.header.first);
        const auto high=std::min<std::uint64_t>(std::uint64_t(first)+count,
                                              std::uint64_t(range.header.first)+range.header.vertices);
        if(low>=high)continue;
        constexpr auto stride=6*sizeof(float);
        archive_.clear();
        archive_.seekg(std::streamoff(range.file_offset+(low-range.header.first)*stride));
        if(!archive_.read(reinterpret_cast<char*>(vertices.data()+(low-first)*6),
                          std::streamsize((high-low)*stride)))return false;
    }
    return true;
}

std::optional<std::vector<PosedProjectileTriangle>> ArchivedProjectileScene::next(
    std::size_t triangle_limit,std::size_t placement_limit) {
    if(!valid_||!triangle_limit||!placement_limit)return {};
    std::vector<PosedProjectileTriangle> result;
    result.reserve(triangle_limit);
    std::size_t inspected=0;
    while(!complete()&&result.size()<triangle_limit) {
        if(!remaining_) {
            if(inspected++>=placement_limit)break;
            if(!begin_placement()){valid_=false;return {};}
            if(!remaining_){++placement_;continue;}
        }
        const auto triangles=std::min<std::size_t>(remaining_/3,triangle_limit-result.size());
        std::vector<float> vertices(triangles*3*6);
        if(!read_vertices(first_,vertices)){valid_=false;return {};}
        const auto& placement=placements_[placement_];
        for(std::size_t t=0;t<triangles;++t) {
            PosedProjectileTriangle triangle;
            triangle.part=placement.part;
            triangle.instance=placement.instance;
            for(std::size_t corner=0;corner<3;++corner) {
                const auto* vertex=vertices.data()+(t*3+corner)*6;
                triangle.vertices[corner]=transform_vector(model_,{vertex[0],vertex[1],vertex[2]},true);
                const auto normal=transform_vector(model_,{vertex[3],vertex[4],vertex[5]},false);
                for(std::size_t axis=0;axis<3;++axis)triangle.normal[axis]+=normal[axis];
            }
            for(auto& axis:triangle.normal)axis/=3.;
            result.push_back(triangle);
        }
        first_+=static_cast<std::uint32_t>(triangles*3);
        remaining_-=static_cast<std::uint32_t>(triangles*3);
        if(!remaining_)++placement_;
    }
    return result;
}

namespace {
void destroy_tensor(std::uint64_t& token) {
    if(token)nodus_tensor_destroy(token);
    token=0;
}

template<class T>
std::uint64_t make_tensor(std::uint32_t dtype,std::span<const std::uint64_t> shape,
                          std::span<const T> values) {
    auto token=nodus_tensor_create(dtype,static_cast<std::uint32_t>(shape.size()),shape.data());
    if(token && nodus_tensor_write(token,0,values.data(),values.size_bytes())!=std::int64_t(values.size_bytes()))
        destroy_tensor(token);
    return token;
}

template<class T>
bool receive_vector(const ToolRowPortAccess& ports,int pin,std::uint32_t dtype,
                    std::size_t length,std::vector<T>& result,bool& malformed) {
    std::size_t bytes{};
    std::uint64_t token{};
    if(!ports.consume(ports.host,pin,&token,sizeof(token),&bytes))return false;
    NodusTensorDesc desc{};
    if(bytes!=sizeof(token)||!token||nodus_tensor_describe(token,&desc)!=NODUS_OK||
       desc.dtype!=dtype||desc.rank!=1||desc.total_bytes!=length*sizeof(T)) {
        malformed=true;
    } else {
        result.resize(length);
        if(nodus_tensor_read(token,0,result.data(),result.size()*sizeof(T))!=std::int64_t(result.size()*sizeof(T)))
            malformed=true;
    }
    destroy_tensor(token);
    return true;
}

class ProjectileGeometry final : public ITool {
public:
    enum Pin {query_in,mesh_in,backup_in,v0_out,e1_out,e2_out,origin_out,direction_out,
              t_min_out,distance_in,mask_in,result_out,pins};
    ~ProjectileGeometry() override {clear();}
    const char* id_cstr() const noexcept override{return "projectile_geometry";}
    const char* name_cstr() const noexcept override{return "Projectile posed geometry";}
    bool serialize(OutputArchive& out) const override{return settings_.serialize(out);}
    bool deserialize(InputArchive& in) override {
        ProjectileGeometrySettings next;
        house::Reader r{in};
        if(!house::open_settings(r,house::magic("HPGM"),1)||
           !r(next.geometry_log)(next.package)(next.placements)(next.tile_width)(next.t_min).ok||
           next.geometry_log.empty()||next.placements.empty()||!next.tile_width||
           !std::isfinite(next.t_min)||next.t_min<0.||
           !std::ranges::all_of(next.package,[](char c){return (c>='0'&&c<='9')||(c>='a'&&c<='f');}))
            return false;
        for(std::size_t i=0;i<next.placements.size();++i) {
            const auto& placement=next.placements[i];
            if(placement.instance!=i||placement.vertices%3||placement.detail_vertices%3||
               !std::ranges::all_of(placement.transform,[](float v){return std::isfinite(v);}))
                return false;
        }
        clear();
        settings_=std::move(next);
        return true;
    }
    void initialize(const ToolInitContext&) override{}
    void shutdown() override{clear();}
    void tick(double,HostAPI&) override{}
    void render(RenderContext&) override{}
    int32_t row_port_count() const override{return pins;}
    ToolRowPort row_port(int32_t pin) const override {
        static constexpr const char* names[]{"query","mesh","geometry backup","v0","e1","e2","origin","direction",
                                            "t min","distance","mask","result"};
        if(pin<0||pin>=pins)return {};
        const bool output=(pin>=v0_out&&pin<=t_min_out)||pin==result_out;
        const auto size=pin==query_in?sizeof(ProjectileGeometryQuery):
                        pin==result_out?sizeof(ProjectileGeometryResult):sizeof(std::uint64_t);
        return {output?ToolPortKind::Return:ToolPortKind::Argument,output?1.f:0.f,
                float(pin+1)/float(pins+1),names[pin],static_cast<std::uint32_t>(size)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if(!context.row_ports)return;
        const auto& ports=*context.row_ports;
        if(result_) {
            if(ports.can_publish(ports.host,result_out,1)&&
               ports.publish(ports.host,result_out,&*result_,sizeof(*result_)))reset_query();
            return;
        }
        if(!query_) {
            receive_setup(ports);
            if(!mesh_||bounds_.size()!=settings_.placements.size()*5)return;
            ProjectileGeometryQuery query{};
            std::size_t bytes{};
            if(!ports.consume(ports.host,query_in,&query,sizeof(query),&bytes))return;
            if(bytes!=sizeof(query)){context.succeeded=false;return;}
            query_=query;
        }
        if(!ray_) {
            if(!query_->geometry_stream||query_->geometry_sequence<query_->geometry_stream) {
                unavailable();
                return;
            }
            // The Data Dish may not yet have accepted the producer's latest
            // packet. Keep the query until that exact source index arrives.
            const auto log=std::filesystem::u8path(settings_.geometry_log);
            if(!geometry_archive_index(log,{query_->geometry_stream,query_->geometry_sequence}))return;
            ray_.emplace(*query_,settings_.tile_width,settings_.t_min);
            scene_.emplace(log,settings_.package,mesh_,settings_.placements,bounds_,*query_);
            if(!ray_->valid()||!scene_->valid()){unavailable();return;}
        }
        if(ray_->pending()) {
            if(!tile_prepared_&&!prepare_handles())return;
            if(!send_handles(ports))return;
            if(!received_distance_)received_distance_=receive_vector(ports,distance_in,NODUS_DTYPE_F64,
                settings_.tile_width,distances_,malformed_);
            if(!received_mask_)received_mask_=receive_vector(ports,mask_in,NODUS_DTYPE_BOOL,
                settings_.tile_width,mask_,malformed_);
            if(!received_distance_||!received_mask_)return;
            tile_prepared_=received_distance_=received_mask_=false;
            if(malformed_||!ray_->accept(distances_,mask_)){unavailable();return;}
        }
        if(scene_->complete()) {result_=ray_->finish();return;}
        auto triangles=scene_->next(settings_.tile_width,256);
        if(!triangles){unavailable();return;}
        if(!triangles->empty()&&!ray_->prepare(*triangles)){unavailable();return;}
    }
private:
    void receive_setup(const ToolRowPortAccess& ports) {
        std::uint64_t token{};
        std::size_t bytes{};
        if(ports.consume(ports.host,mesh_in,&token,sizeof(token),&bytes)) {
            if(bytes==sizeof(token)&&token) {
                destroy_tensor(mesh_);
                mesh_=token;
            } else destroy_tensor(token);
        }
        bool malformed=false;
        if(receive_vector(ports,backup_in,NODUS_DTYPE_F64,settings_.placements.size()*5,
                          bounds_,malformed)&&malformed)bounds_.clear();
    }
    bool prepare_handles() {
        const auto& column=ray_->columns();
        const std::uint64_t tile_shape[]{settings_.tile_width,3};
        const std::uint64_t vector_shape[]{3};
        handles_={
            make_tensor(NODUS_DTYPE_F64,tile_shape,std::span<const double>(column.v0)),
            make_tensor(NODUS_DTYPE_F64,tile_shape,std::span<const double>(column.e1)),
            make_tensor(NODUS_DTYPE_F64,tile_shape,std::span<const double>(column.e2)),
            make_tensor(NODUS_DTYPE_F64,vector_shape,std::span<const double>(column.origin)),
            make_tensor(NODUS_DTYPE_F64,vector_shape,std::span<const double>(column.direction)),
            make_tensor(NODUS_DTYPE_F64,{},std::span<const double>(&column.t_min,1)),
        };
        tile_prepared_=std::ranges::all_of(handles_,[](auto token){return token!=0;});
        if(!tile_prepared_)for(auto& token:handles_)destroy_tensor(token);
        return tile_prepared_;
    }
    bool send_handles(const ToolRowPortAccess& ports) {
        for(std::size_t i=0;i<handles_.size();++i) {
            auto& token=handles_[i];
            if(!token)continue;
            const int pin=v0_out+static_cast<int>(i);
            if(!ports.can_publish(ports.host,pin,1)||!ports.publish(ports.host,pin,&token,sizeof(token)))return false;
            token=0;
        }
        return true;
    }
    void unavailable() {
        ProjectileGeometryResult result;
        result.segment=query_->segment;
        result.geometry_stream=query_->geometry_stream;
        result.geometry_sequence=query_->geometry_sequence;
        result_=result;
    }
    void reset_query() {
        scene_.reset();
        ray_.reset();
        query_.reset();
        result_.reset();
        for(auto& token:handles_)destroy_tensor(token);
        tile_prepared_=received_distance_=received_mask_=malformed_=false;
        distances_.clear();
        mask_.clear();
    }
    void clear() {
        reset_query();
        destroy_tensor(mesh_);
        bounds_.clear();
    }
    ProjectileGeometrySettings settings_;
    std::uint64_t mesh_{};
    std::vector<double> bounds_,distances_;
    std::vector<std::uint8_t> mask_;
    std::optional<ProjectileGeometryQuery> query_;
    std::optional<ProjectileGeometryResult> result_;
    std::optional<PosedProjectileRay> ray_;
    std::optional<ArchivedProjectileScene> scene_;
    std::array<std::uint64_t,6> handles_{};
    bool tile_prepared_{},received_distance_{},received_mask_{},malformed_{};
};
}

ITool* make_projectile_geometry(){return new ProjectileGeometry();}

} // namespace studio::machines

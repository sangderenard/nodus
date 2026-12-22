#pragma once
// Native archived Studio preview source. The map's existing retained package,
// pose and mesh indices determine the exact selected geometry, and the same
// Camera Rack frustum is used for a different accepted viewing direction.
#include "browser_phong_preview.h"
#include "house_map.h"
#include "camera_rack.h"
#include "phong_board.h"
#include "panorama_projection.h"
#include "browser_phong_preview_settings.h"
#include "archive_render_input.h"
#include "render_package_archive.h"
#include "studio_view_geometry.h"

namespace studio::machines {
class BrowserArchivedView {
public:
    const char* failure() const noexcept{return failure_;}
    std::optional<BrowserPreviewBootstrap> prepare(const std::filesystem::path& archive,const PlaybackPresented& presented,
        std::uint64_t base,std::uint64_t result_address,const BrowserPhongPreviewOrder* resident,
        std::span<const BrowserPreviewRange> resident_ranges,std::uint64_t width=640,std::uint64_t height=360,
        const std::filesystem::path& installed_package={},std::span<const std::uint32_t> resident_selection={},
        const std::array<std::uint64_t,8>& limits=studio_browser_preview_legacy_limits) {
        failure_="trusted camera and geometry";
        const ArchiveNodeReference node{presented.take_ticket,presented.frame_ordinal};
        const auto source=archived_node(archive,node);
        if(!source || !source->geometry || !source->geometry_index || !archive_node_detail::finite(presented.direction) ||
            std::abs(studio_view_dot(presented.direction,presented.direction)-1.)>1e-6)return {};
        if(source->camera && !source->camera->panoramic && studio_view_dot(source->camera->direction,presented.direction)<1.-1e-6)return {};
        failure_="retained package";
        const auto log=archive.parent_path()/"geometry-log";
        const auto package=geometry_archive_package(log,{source->geometry->source_stream,source->geometry_index->keyframe_sequence});
        if(!package || !load(log,*package,installed_package))return {};
        failure_="recorded exposure and view";
        const auto exposure=geometry_archive_exact_input<ArchivedRenderExposure>(log,*source->geometry,render_selected_exposure_channel);
        if(!exposure || !valid_archived_render_exposure(*exposure) || !exposure->view_slot)return {};
        if(node.frame_ordinal==playback_panorama_frame?exposure->kind!=ArchivedExposureKind::arrival:
           exposure->kind!=ArchivedExposureKind::traversal || !source->camera || exposure->frame_order!=source->camera->frame_order)return {};
        const auto bytes=read_input(log,*source->geometry,render_view_channel+exposure->view_slot,8ull<<20);
        if(!bytes || bytes->size()%sizeof(double) || bytes->size()<2*sizeof(double))return {};
        std::vector<double> words(bytes->size()/sizeof(double));std::memcpy(words.data(),bytes->data(),bytes->size());
        if(!(words[0]>=1. && words[0]<=double(words.size()-1)) || words[0]!=std::floor(words[0]))return {};
        const std::span<const double> view(words.data()+1,std::size_t(words[0]));
        if(!phong_view_valid(view) || view[phong_view_visible]!=double(placements_.size()) ||
           view[phong_view_fov]<=0. || view[phong_view_fov]>=179.)return {};
        const StudioViewVector original_eye{view[1],view[2],view[3]},original_direction{view[4],view[5],view[6]};
        const bool same_view=original_eye==source->eye && studio_view_dot(original_direction,presented.direction)>1.-1e-6 &&
            std::abs(view[phong_view_aspect]-double(width)/double(height))<1e-6 && view[11]!=0.;
        return pack(log,*source->geometry,node,source->eye,presented.direction,view[phong_view_fov],view,same_view,{},
            base,result_address,resident,resident_ranges,width,height,resident_selection,limits);
    }
    std::optional<BrowserPreviewBootstrap> prepare_live(const std::filesystem::path& archive,RecordedGeometryReference reference,
        const MapActorMovement& movement,std::uint64_t base,std::uint64_t result_address,const BrowserPhongPreviewOrder* resident,
        std::span<const BrowserPreviewRange> resident_ranges,std::uint64_t width,std::uint64_t height,
        const std::filesystem::path& installed_package,std::span<const std::uint32_t> resident_selection) {
        failure_="native live actor and geometry";
        if(!movement.keyed||movement.actor_slot==UINT64_MAX||!archive_node_detail::finite(movement.eye)||!archive_node_detail::finite(movement.direction)||
           std::abs(studio_view_dot(movement.direction,movement.direction)-1.)>1e-6)return {};
        const auto log=archive.parent_path()/"geometry-log";
        const auto index=geometry_archive_index(log,reference);if(!index)return {};
        const auto package=geometry_archive_package(log,{reference.source_stream,index->keyframe_sequence});
        if(!package||!load(log,*package,installed_package))return {};
        // The current native Camera status is independent of display and
        // VCR orders. Use its actual optical parameters at this browser's aspect.
        failure_="native live camera optics";
        const auto bytes=read_input(log,reference,render_mirror_channel+phong_state_camera,8ull<<20);
        if(!bytes||bytes->size()%sizeof(double)||bytes->size()<camera_status::player_optics_words*sizeof(double))return {};
        std::vector<double> words(bytes->size()/sizeof(double));std::memcpy(words.data(),bytes->data(),bytes->size());
        const auto lens=std::span<const double>(words).last(camera_status::player_optics_words);
        if(lens.back()!=camera_status::player_optics_tag||!std::ranges::all_of(lens,[](double x){return std::isfinite(x);})||
           lens[2]<0.||lens[2]>4.||std::floor(lens[2])!=lens[2])return {};
        double fov=lens[0];const double aspect=double(width)/height;
        if(lens[3]!=0.) {
            const auto field=panorama::perspective_field(static_cast<panorama::Projection>(int(lens[2])),lens[1],aspect);
            if(!field)return {}; // the current browser program is a single perspective exposure
            fov=*field;
        } else if(lens[4]!=0.)fov=CameraOptics{lens[5],lens[6],lens[7],lens[8],lens[9],lens[10],lens[11],lens[12]}.field(aspect);
        if(!(fov>0.&&fov<179.))return {};
        return pack(log,reference,{},movement.eye,movement.direction,fov,{},false,movement.actor_slot,
            base,result_address,resident,resident_ranges,width,height,resident_selection,studio_browser_preview_limits);
    }
private:
    std::optional<BrowserPreviewBootstrap> pack(const std::filesystem::path& log,RecordedGeometryReference reference,
        ArchiveNodeReference node,const StudioViewVector& eye,const StudioViewVector& direction,double fov,std::span<const double> view,
        bool same_view,std::optional<std::uint64_t> live_slot,std::uint64_t base,std::uint64_t result_address,
        const BrowserPhongPreviewOrder* resident,std::span<const BrowserPreviewRange> resident_ranges,std::uint64_t width,std::uint64_t height,
        std::span<const std::uint32_t> resident_selection,const std::array<std::uint64_t,8>& limits) {
        failure_="verified Blueprint bounds";
        if(!same_view && bounds_.size()!=placements_.size()*5)return {}; // old takes can only use their actual native filter
        const StudioViewFrustum frustum(eye,direction,fov,double(width)/height);
        std::vector<std::uint32_t> pose_ids;pose_ids.reserve(placements_.size());
        for(const auto& placement:placements_)pose_ids.push_back(std::uint32_t(placement.instance.pose));
        std::sort(pose_ids.begin(),pose_ids.end());pose_ids.erase(std::unique(pose_ids.begin(),pose_ids.end()),pose_ids.end());
        failure_="indexed pose and mesh changes";
        const auto poses=geometry_archive_poses(log,reference,pose_ids);
        std::vector<ArchivedGeometryMeshRange> changes;
        const auto latest=geometry_archive_mesh_headers(log,reference,nullptr,&changes);
        if(!poses || !latest)return {};
        failure_="native material assignments";
        auto assignments=read_input(log,reference,40,4ull<<20);
        std::map<std::uint32_t,std::int32_t> material_by_instance;
        if(assignments) {
            if(assignments->size()%8)return {};
            for(std::size_t at=0;at<assignments->size();at+=8) {
                std::uint32_t pair[2];std::memcpy(pair,assignments->data()+at,sizeof(pair));
                if(pair[0]>=placements_.size() || pair[1]>INT32_MAX)return {};
                material_by_instance[pair[0]]=std::int32_t(pair[1]);
            }
        }
        std::vector<double> visible(placements_.size(),1.);
        std::vector<double> posed;
        if(!same_view) {
            posed=bounds_;
            for(std::size_t i=0;i<placements_.size();++i) {
                auto bound=std::span<double>(posed).subspan(i*5,5);
                const auto& placed=placements_[i];const auto& pose=poses->at(placed.instance.pose);
                StudioViewVector center{bound[0],bound[1],bound[2]};
                if(bound[4]>0. && placed.instance.pose>0) {
                    center=studio_view_transformed(pose,center,1.);bound[3]*=studio_view_radius_scale(pose);
                } else if(bound[4]<0. && placed.instance.pose>0) {
                    for(int axis=0;axis<3;++axis)center[axis]+=pose[12+axis];
                }
                std::copy(center.begin(),center.end(),bound.begin());bound[4]=0.;
                if(latest->contains(placed.first)) {bound[4]=1.;continue;}
                visible[i]=frustum.intersects(center,bound[3]);
            }
            const std::array<double,6> camera{eye[0],eye[1],eye[2],direction[0],direction[1],direction[2]};
            const std::array<double,2> lens{fov,double(width)/height};double covered_depth{};
            const auto hidden=studio_view_occluded(posed,occluders_,camera,visible,[](auto b){return StudioViewVector{b[0],b[1],b[2]};},lens,covered_depth);
            for(const auto index:hidden)visible[index]=0.;
        }
        struct Glass {Instance instance;double depth{};std::size_t source{};};
        struct Selected {std::uint32_t vertices{};std::vector<Instance> instances;std::vector<std::uint32_t> origins;std::vector<Glass> glass;};
        failure_="selected geometry";
        std::map<std::uint32_t,Selected> selected;
        std::uint32_t max_pose{};
        const auto own=live_slot?avatar_slots_.find(*live_slot):avatar_slots_.end();
        const auto own_pose=own!=avatar_slots_.end()?own->second:-1;
        for(std::size_t i=0;i<placements_.size();++i) {
            const auto& placed=placements_[i];const auto& pose=poses->at(placed.instance.pose);
            if(live_slot? own_pose==placed.instance.pose : avatar_poses_.contains(placed.instance.pose))continue;
            // The live raster suppresses inventory and unlit glyphs with a
            // collapsed native pose. Their exact archived pose is the same.
            bool collapsed=true;for(int column=0;column<3;++column)for(int row=0;row<3;++row)collapsed&=pose[column*4+row]==0.f;
            if(collapsed)continue;
            auto vertices=placed.vertices;
            if(const auto modified=latest->find(placed.first);modified!=latest->end())vertices=modified->second.vertices;
            if(!vertices)continue;
            if(same_view) {if(view[phong_view_header+i]<=0.)continue;}
            else if(!visible[i])continue;
            auto& group=selected[placed.first];if(group.vertices && group.vertices!=vertices)return {};
            group.vertices=vertices;auto instance=placed.instance;
            if(const auto changed=material_by_instance.find(std::uint32_t(i));changed!=material_by_instance.end())instance.material=changed->second;
            if(placed.opaque){group.instances.push_back(instance);group.origins.push_back(std::uint32_t(i));}
            else {
                const auto center=studio_view_transformed(pose,studio_view_transformed(instance.transform,placed.center,1.),1.);
                StudioViewVector delta{center[0]-eye[0],center[1]-eye[1],center[2]-eye[2]};
                group.glass.push_back({instance,studio_view_dot(delta,direction),i});
            }
            max_pose=std::max(max_pose,std::uint32_t(instance.pose));
        }
        if(selected.empty())return {};
        BrowserPreviewBootstrap result;
        auto& draw=result.draw;draw.base=base;draw.first=selected.begin()->first;draw.width=width;draw.height=height;
        draw.node=node;draw.geometry=reference;draw.ranges=selected.size();draw.poses=std::uint64_t(max_pose)+1;
        draw.result={result_address,0,width*height*4};draw.model_view=studio_view_look(eye.data(),direction.data());
        draw.model_view_projection=pose_product(studio_view_perspective(double(width)/height,fov),draw.model_view);
        std::vector<BrowserPreviewRange> ranges;ranges.reserve(selected.size());
        failure_="selected geometry capacity";
        struct GlassDraw {double depth;std::size_t source;BrowserPreviewRange range;};
        std::vector<GlassDraw> glass_draws;
        for(auto& [first,group]:selected) {
            const auto opaque=group.instances.size(),total=opaque+group.glass.size();
            ranges.push_back({first,draw.vertices,group.vertices,draw.instances,total,opaque,0});
            result.selection.insert(result.selection.end(),group.origins.begin(),group.origins.end());
            for(const auto& glass:group.glass) {
                glass_draws.push_back({glass.depth,glass.source,{first,draw.vertices,group.vertices,draw.instances+group.instances.size(),1,0,1}});
                group.instances.push_back(glass.instance);result.selection.push_back(std::uint32_t(glass.source));
            }
            draw.vertices+=group.vertices;draw.instances+=total;
        }
        std::sort(glass_draws.begin(),glass_draws.end(),[](const auto& a,const auto& b){return a.depth!=b.depth?a.depth>b.depth:a.source<b.source;});
        for(const auto& glass:glass_draws)ranges.push_back(glass.range);
        draw.ranges=ranges.size();
        if(draw.vertices>limits[0]/24 || draw.instances>limits[1]/sizeof(Instance)) {
            std::fprintf(stderr,"[browser archive view] selected %llu mesh bytes, %llu instance bytes, %llu ranges exceed card capacity\n",
                (unsigned long long)(draw.vertices*24),(unsigned long long)(draw.instances*sizeof(Instance)),(unsigned long long)draw.ranges);
            return {};
        }
        // Keep the browser's ordinary resident resource ranges when the
        // selected native instances and their actual mesh bytes are unchanged.
        // A newer source index alone does not require retransferring geometry.
        bool reuse=resident && resident->geometry.source_stream==draw.geometry.source_stream &&
            std::ranges::equal(resident_selection,result.selection) && resident_ranges.size()==ranges.size() &&
            !std::memcmp(resident_ranges.data(),ranges.data(),ranges.size()*sizeof(BrowserPreviewRange));
        if(reuse&&resident->geometry.sequence==draw.geometry.sequence) {
            draw.resources=resident->resources;draw.writes=0;failure_="";return result;
        }
        if(reuse) {
            std::vector<ArchivedGeometryMeshRange> older;
            if(!geometry_archive_mesh_headers(log,resident->geometry,nullptr,&older))reuse=false;
            else {
                const auto relevant=[&](const ArchivedGeometryMeshRange& patch) {
                    const auto finish=std::uint64_t(patch.header.first)+patch.header.vertices;
                    return std::ranges::any_of(selected,[&](const auto& entry){return entry.first<finish&&std::uint64_t(entry.first)+entry.second.vertices>patch.header.first;});
                };
                std::erase_if(older,[&](const auto& patch){return !relevant(patch);});
                std::vector<ArchivedGeometryMeshRange> current;
                std::ranges::copy_if(changes,std::back_inserter(current),relevant);
                reuse=std::ranges::equal(older,current,[](const auto& a,const auto& b){return a.file_offset==b.file_offset&&a.header.first==b.header.first&&a.header.vertices==b.header.vertices&&a.header.revision==b.header.revision;}) &&
                    assignments==read_input(log,resident->geometry,40,4ull<<20);
            }
        }
        draw.writes=reuse?124u:255u;
        if(reuse)draw.resources=resident->resources;
        else {
            auto& vertices=result.resources[0];vertices.resize(std::size_t(draw.vertices)*24);
            auto& instances=result.resources[1];instances.resize(std::size_t(draw.instances)*sizeof(Instance));
            failure_="retained selected mesh bytes";
            std::ifstream mesh(package_->directory/"geometry.f32",std::ios::binary);
            std::ifstream patch(log/("geometry-"+std::to_string(reference.source_stream))/"packets.sgd",std::ios::binary);
            std::size_t index=0;
            for(const auto& [first,group]:selected) {
                const auto& range=ranges[index++];const auto bytes=std::uint64_t(group.vertices)*24;
                auto* target=vertices.data()+std::size_t(range.vertex_offset)*24;
                mesh.seekg(std::streamoff(std::uint64_t(first)*24));if(!mesh.read(reinterpret_cast<char*>(target),std::streamsize(bytes)))return {};
                const auto end=std::uint64_t(first)+group.vertices;
                for(const auto& changed:changes) {
                    const auto begin=std::max<std::uint64_t>(first,changed.header.first),finish=std::min(end,std::uint64_t(changed.header.first)+changed.header.vertices);
                    if(finish<=begin)continue;
                    patch.clear();patch.seekg(std::streamoff(changed.file_offset+(begin-changed.header.first)*24));
                    if(!patch.read(reinterpret_cast<char*>(target+(begin-first)*24),std::streamsize((finish-begin)*24)))return {};
                }
                std::memcpy(instances.data()+std::size_t(range.instance_offset)*sizeof(Instance),group.instances.data(),group.instances.size()*sizeof(Instance));
            }
            result.resources[7].resize(ranges.size()*sizeof(BrowserPreviewRange));
            std::memcpy(result.resources[7].data(),ranges.data(),result.resources[7].size());
        }
        auto& pose_bytes=result.resources[2];pose_bytes.resize(std::size_t(draw.poses)*sizeof(GeometryPose));
        for(const auto& [pose,matrix]:*poses)if(pose<draw.poses)std::memcpy(pose_bytes.data()+std::size_t(pose)*sizeof(matrix),matrix.data(),sizeof(matrix));
        failure_="retained material tables";
        for(std::size_t i=0;i<4;++i) {
            const auto table=read_input(log,reference,8+i,256ull<<10);if(!table || table->empty())return {};
            result.resources[i+3]=*table;
        }
        for(std::size_t i=0;i<result.resources.size();++i)if(draw.writes&(1ull<<i))draw.resources[i]={base+i,0,result.resources[i].size()};
        failure_="";return result;
    }

    struct Instance {std::array<float,16> transform{};std::int32_t material{},pose{},segment{},emitter{};float gain{1};};
    static_assert(sizeof(Instance)==84);
    struct Placement {std::uint32_t first{},vertices{};Instance instance;StudioViewVector center{};bool opaque{};};
    bool load(const std::filesystem::path& log,const ArchivedRenderPackageIdentity& identity,const std::filesystem::path& installed) {
        const std::string id(identity.begin(),identity.end());if(package_ && package_->identity==id)return true;
        const auto package=verify_render_package(log,id);if(!package)return false;
        std::ifstream scene(package->directory/"studio-property.sdl.txt");
        std::vector<Placement> placements;std::vector<double> bounds;std::set<int> avatar_poses;std::map<std::uint64_t,int> avatar_slots;
        int occupant_slot=0,resident_slot=-1;
        for(std::string line;std::getline(scene,line);) {
            if(line.starts_with("map_occupant ")) {std::istringstream row(line);std::string tag,name;row>>tag>>std::quoted(name);if(name=="Resident")resident_slot=occupant_slot;++occupant_slot;continue;}
            if(line.starts_with("resident ") || line.starts_with("map_avatar_pose ")) {
                std::istringstream row(line);std::string tag;int slot{},pose{},local{};row>>tag;
                if(tag=="resident"){row>>pose;slot=resident_slot>=0?resident_slot:1;}else row>>slot>>pose>>local;
                if(!row || pose<=0)return false;avatar_poses.insert(pose);avatar_slots[std::uint64_t(slot)]=pose;continue;
            }
            if(!line.starts_with("instance "))continue;
            std::istringstream row(line);std::string tag;Placement placed;std::int32_t opaque{};
            std::array<float,3> translation{};std::array<float,9> basis{};
            auto& instance=placed.instance;instance.segment=-1;
            if(!(row>>tag>>placed.first>>placed.vertices>>instance.material>>instance.pose>>opaque) || instance.pose<0)return false;
            placed.opaque=opaque!=0;for(auto& value:placed.center)if(!(row>>value))return false;
            for(auto& value:translation)if(!(row>>value))return false;
            for(auto& value:basis)if(!(row>>value))return false;
            row>>instance.segment>>instance.emitter;
            for(int column=0;column<3;++column)std::copy_n(basis.begin()+column*3,3,instance.transform.begin()+column*4);
            std::copy(translation.begin(),translation.end(),instance.transform.begin()+12);instance.transform[15]=1;
            placements.push_back(placed);
        }
        if(placements.empty())return false;
        auto filter_package=package->directory;
        if(!std::filesystem::exists(filter_package/"blueprint-geometry-bounds.f64")) {
            // A retained superset must include every original authored byte.
            // Older recordings retain their original identity unchanged.
            std::set<std::string> original;
            std::ifstream manifest(package->directory/"render-package.manifest");
            for(std::string line;std::getline(manifest,line);)original.insert(line);
            std::error_code ec;
            for(const auto& entry:std::filesystem::directory_iterator(log/"packages",ec)) {
                if(!entry.is_directory(ec) || !std::filesystem::exists(entry.path()/"blueprint-geometry-bounds.f64"))continue;
                std::set<std::string> candidate;
                std::ifstream file(entry.path()/"render-package.manifest");
                for(std::string line;std::getline(file,line);)candidate.insert(line);
                if(!std::includes(candidate.begin(),candidate.end(),original.begin(),original.end()))continue;
                const auto verified=verify_render_package(log,entry.path().filename().string());
                if(verified) { filter_package=verified->directory;break; }
            }
        }
        if(!std::filesystem::exists(filter_package/"blueprint-geometry-bounds.f64") && !installed.empty()) {
            // An older installed package is usable only when all retained
            // source assets and every authored layout placement agree.
            const auto records=render_package_detail::records(installed);
            if(records) {
                std::set<std::string> candidate;
                std::istringstream lines(render_package_detail::manifest(*records));
                for(std::string line;std::getline(lines,line);)candidate.insert(line);
                std::ifstream manifest(package->directory/"render-package.manifest");
                bool matches=true;
                for(std::string line;std::getline(manifest,line);)if(!candidate.contains(line)){matches=false;break;}
                if(matches)filter_package=installed;
            }
        }
        if(std::filesystem::exists(filter_package/"blueprint-geometry-bounds.f64")) {
            std::ifstream layout(filter_package/"blueprint-geometry-layout.f64",std::ios::binary);
            std::array<double,18> row{};
            for(const auto& p:placements)if(!layout.read(reinterpret_cast<char*>(row.data()),sizeof(row)) ||
                row[0]!=p.first || row[1]!=p.vertices || row[4]!=p.instance.pose || row[5]!=p.instance.material)return false;
            if(layout.peek()!=EOF)return false;
        }
        if(std::ifstream file(filter_package/"blueprint-geometry-bounds.f64",std::ios::binary);file) {
            bounds.resize(placements.size()*5);if(!file.read(reinterpret_cast<char*>(bounds.data()),std::streamsize(bounds.size()*sizeof(double))) || file.peek()!=EOF)return false;
        }
        std::vector<double> occluders;
        if(std::ifstream file(filter_package/"blueprint-geometry-occluders.f64",std::ios::binary|std::ios::ate);file) {
            const auto bytes=file.tellg();if(bytes<0 || bytes%std::streamoff(12*sizeof(double)))return false;
            occluders.resize(std::size_t(bytes)/sizeof(double));file.seekg(0);
            if(!occluders.empty() && !file.read(reinterpret_cast<char*>(occluders.data()),bytes))return false;
        }
        package_=package;placements_=std::move(placements);bounds_=std::move(bounds);occluders_=std::move(occluders);avatar_poses_=std::move(avatar_poses);avatar_slots_=std::move(avatar_slots);return true;
    }
    static std::optional<std::vector<std::uint8_t>> read_input(const std::filesystem::path& log,RecordedGeometryReference source,
        std::uint64_t channel,std::uint64_t maximum) {
        const auto location=geometry_archive_latest_input(log,source,channel);
        if(!location || location->range.bytes>maximum)return {};
        std::ifstream file(log/("geometry-"+std::to_string(source.source_stream))/"packets.sgd",std::ios::binary);
        file.seekg(std::streamoff(location->range.file_offset));std::vector<std::uint8_t> bytes(std::size_t(location->range.bytes));
        if(!bytes.empty() && !file.read(reinterpret_cast<char*>(bytes.data()),std::streamsize(bytes.size())))return {};
        return bytes;
    }
    std::optional<RenderPackageArchive> package_;
    std::vector<Placement> placements_;
    std::vector<double> bounds_,occluders_;
    std::set<int> avatar_poses_;
    std::map<std::uint64_t,int> avatar_slots_;
    const char* failure_="";
};
}

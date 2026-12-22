#include "house/archive_replay.h"
#include "tensor_state_library_tool.h"
#include "house/heavens_atmosphere.h"
#include "house/heavens_clouds.h"
#include <algorithm>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <vector>

namespace studio::machines {
namespace {
using Library=nodus::gpu::TensorStateLibraryTool;
constexpr std::size_t replay_chunk=1u<<20;
struct MeshRange {
    GeometrySliceHeader header{};
    std::uint64_t offset{};
};
struct PacketRanges {
    GeometryHeader header{};
    std::uint64_t poses_offset{};
    std::vector<MeshRange> meshes;
    std::vector<GeometryArchivedInputRange> inputs;
};
struct LibraryPacket {
    std::uint64_t token{}, address{};
    std::vector<ArchiveReplayRegion> regions;
};
bool fits(const ArchiveReplayBinding& binding,std::uint64_t at,std::uint64_t bytes) {
    return binding.address && at<=binding.capacity && bytes<=binding.capacity-at &&
        binding.offset<=UINT64_MAX-at && bytes<=UINT64_MAX-binding.offset-at;
}

class ReplayCursor {
public:
    ReplayCursor(const std::filesystem::path& archive,ArchiveReplayOrder order,bool seed_static_mesh)
        : log_(archive.parent_path()/"geometry-log"),order_(std::move(order)) {
        const auto resolved=archive_refinement_source(archive,order_.target.request);
        if(!resolved || resolved->package!=order_.resident_package ||
           resolved->geometry.source_stream!=order_.target.geometry.source_stream ||
           resolved->geometry.sequence!=order_.target.geometry.sequence ||
           !order_.card || !order_.process)throw ArchiveReplayStatus::invalid_source;
        order_.target=*resolved;
        const auto& target=order_.target;
        const bool fresh=!order_.applied.source_stream && !order_.applied.sequence;
        const bool forward=!fresh && order_.applied.source_stream==target.geometry.source_stream &&
            order_.applied.sequence>=target.index.keyframe_sequence && order_.applied.sequence<=target.geometry.sequence;
        std::optional<GeometryArchiveIndex> prior;
        if(!fresh) {
            prior=geometry_archive_index(log_,order_.applied);
            if(!prior || (!forward && !seed_static_mesh) ||
               geometry_archive_package(log_,{order_.applied.source_stream,prior->keyframe_sequence})!=
                   std::optional{target.package})throw ArchiveReplayStatus::invalid_source;
        }
        replay_after_=forward?order_.applied.sequence:0;
        if(!fits(order_.input_lengths,0,sizeof(lengths_)) ||
           order_.poses.offset%sizeof(GeometryPose))throw ArchiveReplayStatus::invalid_binding;
        file_.open(log_/("geometry-"+std::to_string(target.geometry.source_stream))/"packets.sgd",std::ios::binary);
        if(!file_)throw ArchiveReplayStatus::archive_read;
        sequence_=target.index.keyframe_sequence;
        zero_lengths_=!forward;
        if(!forward && seed_static_mesh) {
            const auto first=ranges(sequence_);
            const auto bytes=first.header.vertex_count*6*sizeof(float);
            const std::string package(target.package.begin(),target.package.end());
            base_.open(log_/"packages"/package/"geometry.f32",std::ios::binary|std::ios::ate);
            if(!base_ || base_.tellg()<0 || std::uint64_t(base_.tellg())!=bytes)throw ArchiveReplayStatus::archive_read;
            if(fresh)base_ranges_.emplace_back(0,bytes);
            else {
                // Rewind or another stream of the same retained package:
                // only ranges the previous source actually modified need
                // restoration. All static untouched vertices stay resident.
                std::map<std::uint32_t,std::uint32_t> changed;
                if(!geometry_archive_mesh_headers(log_,order_.applied,&changed))throw ArchiveReplayStatus::archive_read;
                for(const auto& [first,count]:changed) {
                    const std::uint64_t begin=std::uint64_t(first)*6*sizeof(float),end=begin+std::uint64_t(count)*6*sizeof(float);
                    if(end>bytes)throw ArchiveReplayStatus::archive_read;
                    if(begin==end)continue;
                    if(!base_ranges_.empty() && begin<=base_ranges_.back().second)
                        base_ranges_.back().second=std::max(base_ranges_.back().second,end);
                    else base_ranges_.emplace_back(begin,end);
                }
            }
            if(!base_ranges_.empty())base_done_=base_ranges_.front().first;
            else base_.close();
        }
    }
    const auto& order() const{return order_;}
    bool complete() const{return complete_;}
    std::uint64_t pose_bytes() const{return pose_bytes_;}
    std::uint64_t mesh_bytes() const{return mesh_bytes_;}

    // One bounded native request or one packet-index advance per invocation.
    // The row does not run another graph or wait for a library receipt here.
    std::optional<LibraryPacket> next() {
        if(complete_)return {};
        if(zero_lengths_) {
            zero_lengths_=false;
            return write_memory(order_.input_lengths,0,lengths_.data(),sizeof(lengths_));
        }
        if(base_at_<base_ranges_.size()) {
            const auto count=std::min<std::uint64_t>(replay_chunk,base_ranges_[base_at_].second-base_done_);
            auto result=allocate(Library::Operation::WriteRegion,order_.mesh.address,count,order_.mesh.offset+base_done_,0);
            try {
                base_.seekg(std::streamoff(base_done_));
                std::array<std::uint8_t,64*1024> bytes;
                for(std::uint64_t at=0;at<count;) {
                    const auto step=std::min<std::uint64_t>(bytes.size(),count-at);
                    if(!base_.read(reinterpret_cast<char*>(bytes.data()),std::streamsize(step)))throw ArchiveReplayStatus::archive_read;
                    write(result,at,bytes.data(),std::size_t(step));
                    at+=step;
                }
            } catch(...) {nodus_tensor_destroy(result.token);throw;}
            result.regions.push_back({order_.card,order_.mesh.address,order_.mesh.offset+base_done_,count});
            base_done_+=count;
            if(base_done_==base_ranges_[base_at_].second) {
                if(++base_at_==base_ranges_.size())base_.close();
                else base_done_=base_ranges_[base_at_].first;
            }
            return result;
        }
        if(!packet_) {
            if(sequence_>order_.target.geometry.sequence) {
                validate_inputs();
                complete_=true;
                return {};
            }
            packet_=ranges(sequence_);
            pose_bytes_=std::uint64_t(packet_->header.pose_count)*sizeof(GeometryPose);
            mesh_bytes_=packet_->header.vertex_count*6*sizeof(float);
            pose_done_=mesh_at_=mesh_done_=input_at_=input_done_=0;
            for(const auto& input:packet_->inputs) {
                if(input.channel==render_package_identity_channel)continue;
                const auto slot=archive_replay_slot(input.channel);
                if(!slot)throw ArchiveReplayStatus::invalid_source;
                latest_[*slot]=input;
                lengths_[*slot]=input.bytes;
            }
            if(sequence_<=replay_after_) {
                packet_.reset();
                ++sequence_;
                return {};
            }
        }
        const auto& packet=*packet_;
        if(pose_done_<packet.header.pose_changes)return scatter_poses(packet);
        if(mesh_at_<packet.meshes.size()) {
            const auto& mesh=packet.meshes[mesh_at_];
            const auto bytes=std::uint64_t(mesh.header.vertices)*6*sizeof(float);
            if(mesh_done_<bytes) {
                const auto count=std::min<std::uint64_t>(replay_chunk,bytes-mesh_done_);
                const auto offset=std::uint64_t(mesh.header.first)*6*sizeof(float)+mesh_done_;
                const auto result=write_file(order_.mesh,offset,mesh.offset+mesh_done_,count);
                mesh_done_+=count;
                return result;
            }
            ++mesh_at_;mesh_done_=0;
            return {};
        }
        if(input_at_<packet.inputs.size()) {
            const auto& input=packet.inputs[input_at_];
            if(input.channel==render_package_identity_channel) {++input_at_;return {};}
            const auto slot=*archive_replay_slot(input.channel);
            if(input_done_<input.bytes) {
                if(!fits(order_.inputs[slot],0,input.bytes))throw ArchiveReplayStatus::invalid_binding;
                const auto count=std::min<std::uint64_t>(replay_chunk,input.bytes-input_done_);
                const auto result=write_file(order_.inputs[slot],input_done_,input.file_offset+input_done_,count);
                input_done_+=count;
                return result;
            }
            ++input_at_;input_done_=0;
            return write_memory(order_.input_lengths,slot*sizeof(std::uint64_t),&input.bytes,sizeof(input.bytes));
        }
        packet_.reset();
        ++sequence_;
        return {};
    }

private:
    void read(std::uint64_t offset,void* data,std::size_t size) {
        if(offset>std::uint64_t(std::numeric_limits<std::streamoff>::max()))throw ArchiveReplayStatus::archive_read;
        file_.clear();
        file_.seekg(std::streamoff(offset));
        if(!file_.read(reinterpret_cast<char*>(data),std::streamsize(size)))throw ArchiveReplayStatus::archive_read;
    }
    PacketRanges ranges(std::uint64_t sequence) {
        const RecordedGeometryReference reference{order_.target.geometry.source_stream,sequence};
        const auto index=geometry_archive_index(log_,reference);
        if(!index || index->keyframe_sequence!=order_.target.index.keyframe_sequence)throw ArchiveReplayStatus::archive_read;
        std::uint64_t size{};
        read(index->packet_offset,&size,sizeof(size));
        const auto start=index->packet_offset+sizeof(size);
        PacketRanges result;
        auto& header=result.header;
        read(start,&header,sizeof(header));
        const bool key=sequence==order_.target.index.keyframe_sequence;
        if(header.version!=2 || header.sequence!=sequence || header.flags!=(key?geometry_keyframe:0u) ||
           header.base_sequence!=(key?0:sequence-1) || (key && header.pose_changes!=header.pose_count) ||
           header.pose_changes>header.pose_count || !header.pose_count ||
           header.vertex_count>UINT64_MAX/(6*sizeof(float)) ||
           !fits(order_.poses,0,std::uint64_t(header.pose_count)*sizeof(GeometryPose)) ||
           !fits(order_.mesh,0,header.vertex_count*6*sizeof(float)))throw ArchiveReplayStatus::invalid_binding;
        std::uint64_t offset=sizeof(header);
        const auto skip=[&](std::uint64_t bytes) {
            if(offset>size || bytes>size-offset)throw ArchiveReplayStatus::archive_read;
            const auto at=start+offset;
            offset+=bytes;
            return at;
        };
        result.poses_offset=skip(std::uint64_t(header.pose_changes)*sizeof(PoseChange));
        for(std::uint32_t i=0;i<header.mesh_changes;++i) {
            GeometrySliceHeader mesh{};
            read(skip(sizeof(mesh)),&mesh,sizeof(mesh));
            if(mesh.first>header.vertex_count || mesh.vertices>header.vertex_count-mesh.first)
                throw ArchiveReplayStatus::archive_read;
            result.meshes.push_back({mesh,skip(std::uint64_t(mesh.vertices)*6*sizeof(float))});
        }
        auto inputs=geometry_archive_render_inputs(log_,reference);
        if(!inputs)throw ArchiveReplayStatus::archive_read;
        result.inputs=std::move(*inputs);
        return result;
    }
    LibraryPacket allocate(Library::Operation operation,std::uint64_t address,std::uint64_t extent,
                           std::uint64_t a=0,std::uint64_t b=0) {
        std::array<std::uint64_t,Library::kRequestWords> header{
            std::uint64_t(operation),order_.card,order_.process,address,a,b};
        const std::uint64_t shape[]{sizeof(header)+extent};
        const auto token=nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
        if(!token || nodus_tensor_write(token,0,header.data(),sizeof(header))!=sizeof(header)) {
            if(token)nodus_tensor_destroy(token);
            throw ArchiveReplayStatus::library_rejected;
        }
        return {token,address};
    }
    void write(const LibraryPacket& packet,std::uint64_t offset,const void* data,std::size_t bytes) {
        if(nodus_tensor_write(packet.token,Library::kRequestWords*sizeof(std::uint64_t)+offset,data,bytes)!=std::int64_t(bytes))
            throw ArchiveReplayStatus::library_rejected;
    }
    LibraryPacket write_memory(const ArchiveReplayBinding& binding,std::uint64_t offset,const void* bytes,std::uint64_t size) {
        if(!fits(binding,offset,size))throw ArchiveReplayStatus::invalid_binding;
        auto packet=allocate(Library::Operation::WriteRegion,binding.address,size,binding.offset+offset);
        packet.regions.push_back({order_.card,binding.address,binding.offset+offset,size});
        try {write(packet,0,bytes,std::size_t(size));}
        catch(...) {nodus_tensor_destroy(packet.token);throw;}
        return packet;
    }
    LibraryPacket write_file(const ArchiveReplayBinding& binding,std::uint64_t offset,std::uint64_t source,std::uint64_t size) {
        if(!fits(binding,offset,size))throw ArchiveReplayStatus::invalid_binding;
        auto packet=allocate(Library::Operation::WriteRegion,binding.address,size,binding.offset+offset);
        packet.regions.push_back({order_.card,binding.address,binding.offset+offset,size});
        try {
            std::array<std::uint8_t,64*1024> bytes;
            for(std::uint64_t at=0;at<size;) {
                const auto n=std::min<std::uint64_t>(bytes.size(),size-at);
                read(source+at,bytes.data(),std::size_t(n));
                write(packet,at,bytes.data(),std::size_t(n));
                at+=n;
            }
        } catch(...) {nodus_tensor_destroy(packet.token);throw;}
        return packet;
    }
    LibraryPacket scatter_poses(const PacketRanges& packet) {
        constexpr std::size_t batch=1024;
        const auto count=std::min<std::size_t>(batch,packet.header.pose_changes-pose_done_);
        std::array<PoseChange,batch> changes;
        read(packet.poses_offset+pose_done_*sizeof(PoseChange),changes.data(),count*sizeof(PoseChange));
        std::array<std::uint64_t,batch> indices;
        std::array<GeometryPose,batch> poses;
        for(std::size_t i=0;i<count;++i) {
            if(changes[i].mode!=pose_replace || changes[i].pose>=packet.header.pose_count)
                throw ArchiveReplayStatus::archive_read;
            indices[i]=order_.poses.offset/sizeof(GeometryPose)+changes[i].pose;
            poses[i]=changes[i].matrix;
        }
        auto result=allocate(Library::Operation::Scatter,order_.poses.address,
            count*(sizeof(std::uint64_t)+sizeof(GeometryPose)),count,sizeof(GeometryPose));
        try {
            write(result,0,indices.data(),count*sizeof(std::uint64_t));
            write(result,count*sizeof(std::uint64_t),poses.data(),count*sizeof(GeometryPose));
        } catch(...) {nodus_tensor_destroy(result.token);throw;}
        std::sort(indices.begin(),indices.begin()+std::ptrdiff_t(count));
        for(std::size_t i=0;i<count;++i) {
            const auto offset=indices[i]*sizeof(GeometryPose);
            if(!result.regions.empty() && result.regions.back().offset+result.regions.back().bytes==offset)
                result.regions.back().bytes+=sizeof(GeometryPose);
            else result.regions.push_back({order_.card,order_.poses.address,offset,sizeof(GeometryPose)});
        }
        pose_done_+=count;
        return result;
    }
    void validate_inputs() {
        for(std::size_t slot=0;slot<latest_.size();++slot)
            if(order_.required[slot] && !latest_[slot])throw ArchiveReplayStatus::invalid_source;
        for(std::size_t slot=8;slot<=11;++slot)
            if(!lengths_[slot])throw ArchiveReplayStatus::invalid_source;
        SkyState sky{};
        if(lengths_[15]!=sizeof(sky))throw ArchiveReplayStatus::invalid_source;
        read(latest_[15]->file_offset,&sky,sizeof(sky));
        if(std::memcmp(&sky,&order_.target.environment.sky,sizeof(sky))!=0)throw ArchiveReplayStatus::invalid_source;
        const auto texture=[&](std::size_t slot,std::size_t size,double revision) {
            if(!revision)return;
            double actual{};
            if(lengths_[slot]!=size)throw ArchiveReplayStatus::invalid_source;
            read(latest_[slot]->file_offset,&actual,sizeof(actual));
            if(actual!=revision)throw ArchiveReplayStatus::invalid_source;
        };
        texture(13,sizeof(SkyTexture),order_.target.environment.sky_texture_revision);
        texture(14,sizeof(CloudTexture),order_.target.environment.cloud_texture_revision);
    }
    std::filesystem::path log_;
    ArchiveReplayOrder order_;
    std::ifstream file_,base_;
    std::vector<std::pair<std::uint64_t,std::uint64_t>> base_ranges_;
    std::size_t base_at_{};
    std::uint64_t base_done_{},replay_after_{};
    std::optional<PacketRanges> packet_;
    std::array<std::optional<GeometryArchivedInputRange>,archive_replay_inputs> latest_{};
    std::array<std::uint64_t,archive_replay_inputs> lengths_{};
    std::uint64_t sequence_{},mesh_done_{},input_done_{},pose_bytes_{},mesh_bytes_{};
    std::size_t pose_done_{},mesh_at_{},input_at_{};
    bool zero_lengths_{},complete_{};
};

class ArchiveReplay final : public ITool {
public:
    ~ArchiveReplay() override {
        if(packet_)nodus_tensor_destroy(packet_->token);
        if(event_)nodus_tensor_destroy(event_);
    }
    const char* id_cstr() const noexcept override {return "archive_replay";}
    const char* name_cstr() const noexcept override {return "Archive replay";}
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override{return settings_.serialize(out);}
    bool deserialize(InputArchive& in) override{return settings_.deserialize(in);}
    int32_t row_port_count() const override{return 4;}
    ToolRowPort row_port(int32_t pin) const override {
        switch(pin) {
        case 0:return {ToolPortKind::Argument,0.f,.3f,"archive source and resident ranges",sizeof(ArchiveReplayOrder)};
        case 1:return {ToolPortKind::Return,1.f,.3f,"library request",sizeof(std::uint64_t)};
        case 2:return {ToolPortKind::Argument,0.f,.7f,"library settled",sizeof(Library::Settled)};
        case 3:return {ToolPortKind::Return,1.f,.7f,settings_.emit_regions?"replayed regions and source":"replayed source",
            std::uint32_t(settings_.emit_regions?sizeof(std::uint64_t):sizeof(ArchiveReplayReceipt))};
        default:return {};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if(!context.row_ports)return;
        const auto& port=*context.row_ports;
        if(receipt_ || (!waiting_ && region_at_<regions_.size())) {
            output(port);
            return;
        }
        if(waiting_) {
            Library::Settled settled{};
            std::size_t bytes{};
            while(port.consume(port.host,2,&settled,sizeof(settled),&bytes)) {
                if(bytes!=sizeof(settled) || settled[0]!=cursor_->order().card || settled[1]!=waiting_ || settled[2])continue;
                waiting_=0;
                if(settled[3]){regions_.clear();region_at_=0;complete(ArchiveReplayStatus::library_rejected,settled[3]);return;}
                if(settings_.emit_regions && !regions_.empty()) {
                    output(port);
                    return;
                }
                regions_.clear();
                break;
            }
            if(waiting_)return;
        }
        if(!cursor_) {
            if(!port.connected || !port.connected(port.host,1) ||
               !port.connected(port.host,3) || !port.can_publish(port.host,1,1) || !port.can_publish(port.host,3,1))return;
            ArchiveReplayOrder order{};
            pose_bytes_=mesh_bytes_=0;
            std::size_t bytes{};
            if(!port.consume(port.host,0,&order,sizeof(order),&bytes))return;
            if(bytes!=sizeof(order)){receipt_=ArchiveReplayReceipt{order,ArchiveReplayStatus::invalid_source};return;}
            try {cursor_.emplace(std::filesystem::u8path(settings_.archive),order,settings_.seed_static_mesh);}
            catch(ArchiveReplayStatus status){receipt_=ArchiveReplayReceipt{order,status};return;}
        }
        if(!port.can_publish(port.host,1,1))return;
        try {
            if(!packet_)packet_=cursor_->next();
            if(cursor_->complete()){complete(ArchiveReplayStatus::complete);return;}
        } catch(ArchiveReplayStatus status){complete(status);return;}
        if(packet_ && port.publish(port.host,1,&packet_->token,sizeof(packet_->token))) {
            waiting_=packet_->address;
            regions_=std::move(packet_->regions);
            region_at_=0;
            packet_.reset();
        }
    }
private:
    void output(const ToolRowPortAccess& port) {
        if(!port.can_publish(port.host,3,1))return;
        if(!settings_.emit_regions) {
            if(receipt_ && port.publish(port.host,3,&*receipt_,sizeof(*receipt_)))receipt_.reset();
            return;
        }
        const bool region=region_at_<regions_.size();
        if(!event_)event_=region?archive_replay_event_tensor(ArchiveReplayEventKind::region,regions_[region_at_]):
            archive_replay_event_tensor(ArchiveReplayEventKind::receipt,ArchiveReplayTerminal{*receipt_,pose_bytes_,mesh_bytes_},2);
        if(!event_ || !port.publish(port.host,3,&event_,sizeof(event_)))return;
        event_=0;
        if(region) {
            if(++region_at_==regions_.size()) {regions_.clear();region_at_=0;}
        } else receipt_.reset();
    }
    void complete(ArchiveReplayStatus status,std::uint64_t library_status=0) {
        receipt_=ArchiveReplayReceipt{cursor_->order(),status,0,library_status};
        pose_bytes_=status==ArchiveReplayStatus::complete?cursor_->pose_bytes():0;
        mesh_bytes_=status==ArchiveReplayStatus::complete?cursor_->mesh_bytes():0;
        if(packet_){nodus_tensor_destroy(packet_->token);packet_.reset();}
        waiting_=0;
        cursor_.reset();
    }
    ArchiveReplaySettings settings_;
    std::optional<ReplayCursor> cursor_;
    std::optional<LibraryPacket> packet_;
    std::optional<ArchiveReplayReceipt> receipt_;
    std::vector<ArchiveReplayRegion> regions_;
    std::size_t region_at_{};
    std::uint64_t waiting_{},event_{},pose_bytes_{},mesh_bytes_{};
};
}
ITool* make_archive_replay(){return new ArchiveReplay();}
}
HOUSE_ROW_PLUGIN(studio::machines::make_archive_replay())
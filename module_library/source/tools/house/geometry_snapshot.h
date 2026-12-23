#pragma once
// The whole geometry at one source sequence, held in memory: every pose, every changed mesh range, and the
// renderer's inputs. Snapshots share what did not change, so a history of them costs about what changed.
//
// A view that is kept keeps one of these beside it (GeometryKeeper), complete in itself: no log to walk back through.
// The rolling packet log (GeometryArchive) is a separate, optional recording of every change.
#include "data_dish.h"
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>

namespace studio::machines {
struct GeometrySnapshot {
    static constexpr std::size_t block=64;
    using Poses=std::array<GeometryPose,block>;
    using Bytes=std::vector<std::uint8_t>;
    RecordedGeometryReference reference{};
    std::uint64_t vertices{},order{};
    std::uint32_t pose_count{};
    std::vector<std::shared_ptr<const Poses>> poses;
    std::map<std::uint32_t,std::shared_ptr<const GeometrySlice>> meshes;
    std::map<std::uint64_t,std::shared_ptr<const Bytes>> inputs;

    const GeometryPose* pose(std::uint32_t index) const {
        return index<pose_count?&(*poses[index/block])[index%block]:nullptr;
    }
    std::span<const std::uint8_t> input(std::uint64_t channel) const {
        const auto found=inputs.find(channel);
        return found==inputs.end()?std::span<const std::uint8_t>{}:std::span<const std::uint8_t>(*found->second);
    }
    std::optional<ArchivedRenderPackageIdentity> package() const {
        const auto bytes=input(render_package_identity_channel);
        ArchivedRenderPackageIdentity identity{};
        if(bytes.size()!=identity.size())return {};
        std::memcpy(identity.data(),bytes.data(),bytes.size());
        if(!std::ranges::all_of(identity,[](char c){return (c>='0'&&c<='9')||(c>='a'&&c<='f');}))return {};
        return identity;
    }
    // The changed ranges in the order they were made: a later one covers an earlier one.
    std::vector<const GeometrySlice*> ordered() const {
        std::vector<const GeometrySlice*> result;
        result.reserve(meshes.size());
        for(const auto& [first,mesh]:meshes){(void)first;result.push_back(mesh.get());}
        std::sort(result.begin(),result.end(),[](const auto* a,const auto* b){return a->order<b->order;});
        return result;
    }
    // One complete packet, under the source's own sequence. A live reader is sent the inputs it uses and no pictures.
    std::uint64_t tensor(bool live) const {
        std::vector<PoseChange> changes;
        changes.reserve(pose_count);
        for(std::uint32_t i=0;i<pose_count;++i)changes.push_back({i,pose_replace,*pose(i)});
        std::vector<GeometryRenderInput> state;
        for(const auto& [channel,bytes]:inputs) {
            std::span<const std::uint8_t> part(*bytes);
            if(live && channel>=render_mirror_channel && channel!=render_package_identity_channel) {
                if(channel>=render_screen_size_channel)continue;
                part=part.last(std::min(part.size(),live_mirror_tail)); // a status mirror's own record ends it
            }
            state.push_back({channel,part});
        }
        GeometryHeader h;
        h.version=2;h.flags=geometry_keyframe;h.sequence=reference.sequence;h.pose_count=pose_count;h.vertex_count=vertices;
        return geometry_tensor(h,changes,ordered(),state);
    }
    static constexpr std::size_t live_mirror_tail=256*sizeof(double);
};
using GeometrySnapshotPtr=std::shared_ptr<const GeometrySnapshot>;

// The snapshot a packet makes of the one before it; a keyframe needs none. Null when the packet does not follow.
inline GeometrySnapshotPtr geometry_snapshot(std::uint64_t token,const GeometrySnapshotPtr& before,std::uint64_t stream=0) {
    NodusTensorDesc desc{};
    GeometryHeader h;
    if(!token || nodus_tensor_describe(token,&desc)!=NODUS_OK || desc.dtype!=NODUS_DTYPE_U8 || desc.rank!=1 ||
       desc.total_bytes<sizeof(h) || nodus_tensor_read(token,0,&h,sizeof(h))!=sizeof(h) || h.magic!=geometry_magic ||
       (h.version!=1 && h.version!=2) || !h.sequence || !h.pose_count || h.pose_count>(1u<<24) ||
       h.pose_changes>h.pose_count || h.mesh_changes>desc.total_bytes/sizeof(GeometrySliceHeader))return {};
    const bool key=h.flags==geometry_keyframe;
    if(key?h.pose_changes!=h.pose_count:!before || h.base_sequence!=before->reference.sequence ||
       h.pose_count!=before->pose_count || h.vertex_count!=before->vertices)return {};
    auto next=std::make_shared<GeometrySnapshot>();
    if(!key)*next=*before;
    else if(before)next->order=before->order;
    // A producer that began again names a new stream by its first sequence.
    const bool follows=before && h.sequence==before->reference.sequence+1;
    if(!key && !follows)return {};
    next->reference={stream?stream:follows?before->reference.source_stream:h.sequence,h.sequence};
    next->pose_count=h.pose_count;next->vertices=h.vertex_count;
    next->poses.resize((h.pose_count+GeometrySnapshot::block-1)/GeometrySnapshot::block);
    std::uint64_t at=sizeof(h);
    const auto read=[&](void* into,std::uint64_t bytes) {
        if(at>desc.total_bytes || bytes>desc.total_bytes-at)return false;
        if(bytes && nodus_tensor_read(token,at,into,bytes)!=std::int64_t(bytes))return false;
        at+=bytes;return true;
    };
    std::vector<PoseChange> changes(h.pose_changes);
    if(!read(changes.data(),changes.size()*sizeof(PoseChange)))return {};
    std::map<std::size_t,std::shared_ptr<GeometrySnapshot::Poses>> written;
    for(const auto& change:changes) {
        if(change.pose>=h.pose_count || change.mode!=pose_replace)return {};
        const auto block=change.pose/GeometrySnapshot::block;
        auto& target=written[block];
        if(!target)target=next->poses[block]?std::make_shared<GeometrySnapshot::Poses>(*next->poses[block]):
                                              std::make_shared<GeometrySnapshot::Poses>();
        (*target)[change.pose%GeometrySnapshot::block]=change.matrix;
    }
    for(auto& [block,target]:written)next->poses[block]=std::move(target);
    for(std::uint32_t i=0;i<h.mesh_changes;++i) {
        auto slice=std::make_shared<GeometrySlice>();
        if(!read(&slice->header,sizeof(slice->header)) || slice->header.first>h.vertex_count ||
           slice->header.vertices>h.vertex_count-slice->header.first ||
           std::uint64_t(slice->header.vertices)*6*sizeof(float)>desc.total_bytes-at)return {};
        slice->vertices.resize(std::size_t(slice->header.vertices)*6);
        if(!read(slice->vertices.data(),slice->vertices.size()*sizeof(float)))return {};
        slice->order=++next->order;
        const auto first=slice->header.first;
        next->meshes[first]=std::move(slice);
    }
    if(h.version==2) {
        std::uint64_t count{};
        if(!read(&count,sizeof(count)) || count>4096)return {};
        for(std::uint64_t i=0;i<count;++i) {
            GeometryRenderInputHeader item{};
            if(!read(&item,sizeof(item)) || item.bytes>desc.total_bytes-at)return {};
            auto bytes=std::make_shared<GeometrySnapshot::Bytes>(std::size_t(item.bytes));
            if(!read(bytes->data(),item.bytes))return {};
            next->inputs[item.channel]=std::move(bytes);
        }
    }
    return at==desc.total_bytes?next:GeometrySnapshotPtr{};
}

// The last moments of geometry, so a reader can ask for the exact state its picture or its shot was made from.
class GeometryHistory {
public:
    explicit GeometryHistory(std::uint64_t limit=64ull<<20):limit_(limit){}
    void clear(){held_.clear();bytes_=0;}
    bool absorb(std::uint64_t token) {
        NodusTensorDesc desc{};
        if(nodus_tensor_describe(token,&desc)!=NODUS_OK)return false;
        auto next=geometry_snapshot(token,held_.empty()?GeometrySnapshotPtr{}:held_.back().snapshot);
        if(!next)return false;
        if(next->reference.source_stream!=latest().source_stream)clear();
        held_.push_back({std::move(next),desc.total_bytes});bytes_+=desc.total_bytes;
        while(held_.size()>1 && bytes_>limit_){bytes_-=held_.front().bytes;held_.pop_front();}
        return true;
    }
    RecordedGeometryReference latest() const{return held_.empty()?RecordedGeometryReference{}:held_.back().snapshot->reference;}
    bool ahead(RecordedGeometryReference r) const {return r.source_stream==latest().source_stream && r.sequence>latest().sequence;}
    GeometrySnapshotPtr find(RecordedGeometryReference r) const {
        if(held_.empty() || r.source_stream!=latest().source_stream)return {};
        const auto at=std::lower_bound(held_.begin(),held_.end(),r.sequence,
            [](const Held& held,std::uint64_t sequence){return held.snapshot->reference.sequence<sequence;});
        return at!=held_.end() && at->snapshot->reference.sequence==r.sequence?at->snapshot:GeometrySnapshotPtr{};
    }
private:
    struct Held {GeometrySnapshotPtr snapshot;std::uint64_t bytes{};};
    std::deque<Held> held_;
    std::uint64_t bytes_{},limit_{};
};

// A kept view's geometry on the disk: one stream of one keyframe, named by its own sequence, in the packet log's format
// and place, so every reader of recorded geometry opens it as it is. The writing is done beside the graph: a slow disk
// makes the file late, never the tick.
class GeometryKeeper {
public:
    ~GeometryKeeper(){stop();}
    static RecordedGeometryReference kept(RecordedGeometryReference live){return {live.sequence,live.sequence};}
    void configure(const GeometryArchiveSettings& settings) {
        stop();
        settings_=settings;settings_.record=true;
    }
    bool keep(GeometrySnapshotPtr snapshot) {
        if(!snapshot || settings_.directory.empty())return false;
        {
            std::lock_guard lock(mutex_);
            if(waiting_.size()>=16)return false;
            waiting_.push_back(std::move(snapshot));
            if(!thread_.joinable()){stopping_=false;thread_=std::thread([this]{run();});}
        }
        wake_.notify_one();
        return true;
    }
    void stop() { // finishes what was asked for
        {std::lock_guard lock(mutex_);stopping_=true;}
        wake_.notify_one();
        if(thread_.joinable())thread_.join();
    }
private:
    void run() {
        for(;;) {
            GeometrySnapshotPtr snapshot;
            {
                std::unique_lock lock(mutex_);
                wake_.wait(lock,[&]{return stopping_ || !waiting_.empty();});
                if(waiting_.empty())return;
                snapshot=std::move(waiting_.front());waiting_.pop_front();
            }
            const auto token=snapshot->tensor(false);
            GeometryHeader h;
            GeometryArchive file;
            file.configure(settings_);
            if(!token || nodus_tensor_read(token,0,&h,sizeof(h))!=sizeof(h) || !file.append(token,h))
                std::fprintf(stderr,"[data dish] could not keep geometry %llu with its view\n",
                             static_cast<unsigned long long>(snapshot->reference.sequence));
            if(token)nodus_tensor_destroy(token);
        }
    }
    GeometryArchiveSettings settings_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<GeometrySnapshotPtr> waiting_;
    std::thread thread_;
    bool stopping_{};
};
}  // namespace studio::machines

#pragma once
// The existing Studio albedo diagnostic is a qualified browser presentation
// program. A native owner supplies the exact draw plan and resident writes;
// the library loans these ranges to a selected, authenticated browser lane.
// Its result is an ordinary library-owned RGBA range, not a full HDR variant.
#include "nodus_link_volunteer_lane.h"
#include "archive_replay.h"

namespace studio::machines {
struct BrowserPhongPreviewOrder {
    std::uint64_t base{}, first{}, vertices{}, instances{}, poses{}, width{}, height{},ranges{};
    ArchiveNodeReference node{};
    RecordedGeometryReference geometry{};
    std::array<ArchiveReplayBinding,8> resources{};
    ArchiveReplayBinding result{};
    std::array<float,16> model_view{},model_view_projection{};
    // Actual owner-written resource ranges in the ordered request. A first
    // loan supplies all eight, a subsequent draw can reuse resident ranges.
    std::uint64_t writes{};
    std::uint64_t browser_request{};
};
// Each draw range names its native global mesh address and compact resource
// offsets into this owner's selected vertex/instance buffers.
struct BrowserPreviewRange {std::uint64_t first{},vertex_offset{},vertices{},instance_offset{},instances{},opaque_instances{},glass{};};
static_assert(sizeof(BrowserPreviewRange)==56);
struct BrowserPreviewBootstrap {
    BrowserPhongPreviewOrder draw{};
    std::array<std::vector<std::uint8_t>,8> resources{};
    std::vector<std::uint32_t> selection;
};

class BrowserPhongPreviewOwner {
public:
    using Lane=nodus::link::LibraryVolunteerLane;
    using Library=nodus::gpu::TensorStateLibraryTool;
    BrowserPhongPreviewOwner(Library& library,std::uint64_t card,std::uint64_t program,std::uint64_t request=0)
        :library_(library),card_(card),program_(program),request_(request){}
    bool authorized(const Lane::Slot& slot){const auto order=read_order(slot);return order&&(!request_||order->browser_request==request_);}
    std::optional<nodus::link::WorkItem> prepare(const Lane::Slot& slot) {
        const auto order=read_order(slot);
        if(!order || (request_&&order->browser_request!=request_))return {};
        const auto writes=resident_base_ && *resident_base_==order->base?order->writes:255ull;
        nodus::link::WorkItem work;work.id=slot[4];work.definition=program_;work.card=card_;
        const std::vector<std::uint64_t> control{order->base,order->first,order->width,order->height,order->ranges,
            order->node.take_ticket,order->node.frame_ordinal};
        work.inputs.push_back(nodus::link::tensor1(NODUS_DTYPE_U64,control));
        nodus::link::TensorBytes matrices;matrices.dtype=NODUS_DTYPE_F32;matrices.shape={2,16};
        matrices.bytes.resize(32*sizeof(float));
        std::memcpy(matrices.bytes.data(),order->model_view.data(),16*sizeof(float));
        std::memcpy(matrices.bytes.data()+16*sizeof(float),order->model_view_projection.data(),16*sizeof(float));
        work.inputs.push_back(std::move(matrices));
        const std::array<std::uint64_t,4> material_stride{16,16,8,16};
        std::uint64_t transferred=4096; // fixed WorkItem and tensor descriptors fit in this extent
        for(std::size_t i=0;i<order->resources.size();++i) {
            if(!(writes&(1ull<<i)))continue;
            const auto& binding=order->resources[i];
            if(binding.capacity>nodus::link::BulkMux::kMaxStreamBytes-transferred)return {};
            transferred+=binding.capacity;
            nodus::link::TensorBytes tensor;
            tensor.dtype=i==1?NODUS_DTYPE_U8:i==7?NODUS_DTYPE_U64:NODUS_DTYPE_F32;
            if(i==0)tensor.shape={order->vertices,6};
            else if(i==1)tensor.shape={order->instances,84};
            else if(i==2)tensor.shape={order->poses,16};
            else if(i==7)tensor.shape={order->ranges,7};
            else {
                const auto stride=material_stride[i-3];
                if(binding.capacity%(stride*sizeof(float)))return {};
                tensor.shape={binding.capacity/(stride*sizeof(float)),stride};
            }
            const auto loan=library_.borrow_cpu_region(card_,binding.address,std::size_t(binding.offset),std::size_t(binding.capacity),false,true,true);
            if(!loan || loan.bytes()!=binding.capacity)return {};
            const auto* bytes=static_cast<const std::uint8_t*>(loan.data());
            tensor.bytes.assign(bytes,bytes+loan.bytes());
            work.puts.emplace_back(binding.address,std::move(tensor));
        }
        return work;
    }
    bool admit(const Lane::Slot& slot,const nodus::link::WorkOutputs& output) {
        const auto exact=read_order(slot);
        if(!exact || (request_&&exact->browser_request!=request_) || output.id!=slot[4] || output.status || !output.state.empty() ||
           output.row_output.dtype!=NODUS_DTYPE_U8 || output.row_output.shape!=std::vector<std::uint64_t>{exact->height,exact->width,4} ||
           output.row_output.bytes.size()!=exact->result.capacity)return false;
        auto loan=library_.borrow_cpu_region(card_,exact->result.address,std::size_t(exact->result.offset),std::size_t(exact->result.capacity),true,true,true);
        if(!loan || loan.bytes()!=exact->result.capacity)return false;
        std::memcpy(loan.data(),output.row_output.bytes.data(),loan.bytes());
        resident_base_=exact->base;
        return true;
    }
private:
    std::optional<BrowserPhongPreviewOrder> read_order(const Lane::Slot& slot) {
        if(slot[1]!=card_ || slot[7]!=program_ || !slot[2] || !slot[4])return {};
        const auto loan=library_.borrow_cpu_region(card_,slot[2],0,sizeof(BrowserPhongPreviewOrder),false,true,true);
        if(!loan)return {};
        BrowserPhongPreviewOrder order{};std::memcpy(&order,loan.data(),sizeof(order));
        if(!order.base || order.base>UINT64_MAX-7 || !order.vertices || !order.instances || !order.poses || !order.ranges ||
           !order.width || order.width>4096 || !order.height || order.height>4096 || order.writes>255 ||
           order.vertices>SIZE_MAX/24 || order.instances>SIZE_MAX/84 || order.poses>SIZE_MAX/64 ||
           order.result.capacity!=order.width*order.height*4 || !order.result.address || order.result.offset>SIZE_MAX-order.result.capacity)return {};
        for(std::size_t i=0;i<order.resources.size();++i) {
            const auto& binding=order.resources[i];
            if(binding.address!=order.base+i || !binding.capacity || binding.capacity>SIZE_MAX || binding.offset>SIZE_MAX-binding.capacity)return {};
        }
        if(order.resources[0].capacity!=order.vertices*24 || order.resources[1].capacity!=order.instances*84 ||
           order.resources[2].capacity!=order.poses*64 || order.ranges>SIZE_MAX/sizeof(BrowserPreviewRange) ||
           order.resources[7].capacity!=order.ranges*sizeof(BrowserPreviewRange) ||
           !std::ranges::all_of(order.model_view,[](float v){return std::isfinite(v);}) ||
           !std::ranges::all_of(order.model_view_projection,[](float v){return std::isfinite(v);}))return {};
        return order;
    }
    Library& library_;
    std::uint64_t card_,program_,request_;
    std::optional<std::uint64_t> resident_base_;
};
} // namespace studio::machines

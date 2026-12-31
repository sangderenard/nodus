// tensor_state_library: the tensor state library row (include/tensor_state_library_tool.h).
// The row tool's source, in the module library: the Menu lists it, the canvas compiler inlines it, it builds as its own
// plugin DLL, and the image registers it from it (src/tensor_state_library_tool.cpp).
// Its settings (budgets) are its saved state (serialize/deserialize); a row made with no settings has the defaults.
#include "house/video_profile.h"
#include "nodus_work_records.h"   // winsock2.h before windows.h
#include "tensor_state_library_tool.h"
#include "gpu_work_row_tool.h"    // VolunteerSlots: the batch slot's form
#include "kernel_vulkan_runner.h"

#include <algorithm>
#include <set>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

namespace nodus::gpu {
namespace {
std::optional<OpenGLDeviceIdentity> actual_opengl_identity(gp_mem_backend_handle_t context) {
    kernels::VulkanBackendStatus status{};
    std::string error;
    if(!kernels::query_vulkan_backend_status(context,&status,&error))return {};
    OpenGLDeviceIdentity identity{};
#if defined(_WIN32)
    if(!status.device.luid_valid || !status.device.node_mask)return {};
    identity.adapter=status.device.luid;
    identity.node_mask=status.device.node_mask;
#else
    if(!status.device.uuid_valid)return {};
    std::copy_n(status.device.uuid.begin(),identity.adapter.size(),identity.adapter.begin());
    identity.node_mask=1;
#endif
    return identity;
}
}

std::optional<TensorStateLibraryTool::ResidencyChoice>
TensorStateLibraryTool::choose_resident_locked(
    std::uint64_t card,std::size_t device,
    std::span<const Candidate> candidates) const {
    const auto client=cards_.find(card);
    if(!library_||client==cards_.end()||
       device>=client->second.gpu_quota.size())return {};
    std::optional<ResidencyChoice> best;
    for(std::size_t row=0;row<candidates.size();++row){
        const auto base=candidates[row].base,count=candidates[row].fields;
        if(!base||!count||count>256||base>UINT64_MAX-count+1)continue;
        std::uint64_t total=0,resident=0,extra=0;
        bool owned=true;
        for(std::uint64_t field=0;field<count;++field){
            const auto address=base+field;
            const auto owner=address_card_.find(address);
            const auto size=address_bytes_.find(address);
            if(owner==address_card_.end()||owner->second!=card||
               size==address_bytes_.end()||size->second>UINT64_MAX-total){
                owned=false;break;
            }
            total+=size->second;
            resident+=library_->resident_bytes(address,device);
            if(!pins_.contains({address,device}))extra+=size->second;
        }
        if(!owned||extra>client->second.gpu_quota[device]-
                          client->second.gpu_pinned[device]-
                          client->second.gpu_leased[device])continue;
        const bool full=resident==total;
        const bool best_full=best&&best->resident_bytes==best->total_bytes;
        if(!best||(full&&!best_full)||
           (full==best_full&&resident>best->resident_bytes))
            best=ResidencyChoice{row,base,resident,total,count};
    }
    return best;
}

std::optional<TensorStateLibraryTool::ResidencyChoice>
TensorStateLibraryTool::choose_resident(
    std::uint64_t card,std::size_t device,
    std::span<const Candidate> candidates) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return choose_resident_locked(card,device,candidates);
}

void TensorStateLibraryTool::configure(std::uint64_t ram_budget_bytes,
    std::vector<std::uint64_t> device_budget_bytes,bool include_gpu){
    std::lock_guard<std::mutex> lock(mutex_);
    ram_budget_=ram_budget_bytes;
    device_budget_bytes_=std::move(device_budget_bytes);
    include_gpu_=include_gpu;
}
// Saved state: the row's settings (magic "TSL1", version 3, RAM budget, include_gpu, device budget count, device budgets,
// then its worker targets and its order port names: the ports a canvas cables, so a loaded library has them again).
// Version 1 (budgets only) still loads. Version 6 adds each law's levels and the level, routing and time budget numbers;
// a library that has none of them is written as the version it was before. Version 7 adds the look-again number, where it is
// not the usual one. Version 8 adds the levels of the programs that travel in batches, where any has them.
namespace {
constexpr std::uint32_t kTensorLibrarySettingsMagic=0x314c5354,kTensorLibrarySettingsVersion=8;
constexpr std::uint64_t kLongestBudgetNs=3600ull*1000000000ull;   // an hour
}
bool TensorStateLibraryTool::serialize(OutputArchive& out) const {
    std::lock_guard cycle(cycle_mutex_);   // the laws and their numbers; taken before mutex_, as the cycle itself takes them
    std::lock_guard<std::mutex> lock(mutex_);
    auto u32=[&](std::uint32_t v){return out.write(&v,sizeof(v));};
    auto u64=[&](std::uint64_t v){return out.write(&v,sizeof(v));};
    const bool levelled=!level_now_.empty() || law_trial_!=1 || !lean_.empty() || !budget_ns_.empty() ||
        std::ranges::any_of(laws_,[](const auto& law){return !law.second.levels.empty();});
    const auto version=!batch_levels_.empty()?kTensorLibrarySettingsVersion:look_again_!=kLookAgain?7u:levelled?6u:!laws_.empty()?5u:order_replies_.empty()?3u:4u;
    if(!u32(kTensorLibrarySettingsMagic)||!u32(version)||
       !u64(ram_budget_)||!u64(include_gpu_?1:0)||!u64(device_budget_bytes_.size()))return false;
    for(const auto budget:device_budget_bytes_)if(!u64(budget))return false;
    if(!u64(worker_targets_.size()))return false;
    for(const auto target:worker_targets_)if(!u64(target))return false;
    if(!u64(order_ports_.size()))return false;
    for(const auto& name:order_ports_)
        if(!u64(name.size())||(!name.empty()&&!out.write(name.data(),name.size())))return false;
    if(!u64(program_targets_.size()))return false;
    for(const auto& [program,targets]:program_targets_){
        if(!u64(program)||!u64(targets.size()))return false;
        for(const auto target:targets)if(!u64(target))return false;
    }
    if(version>=4) {
        if(!u64(order_replies_.size()))return false;
        for(const auto& [order,name]:order_replies_)
            if(!u64(order) || !u64(name.size()) || !out.write(name.data(),name.size()))return false;
    }
    if(version>=5) {
        const auto buffers=[&](const std::vector<work::LawBuffer>& all){
            if(!u64(all.size()))return false;
            for(const auto& buffer:all) {
                if(!u32(std::uint32_t(buffer.dtype)) || !u32(std::uint32_t(buffer.shape.size())))return false;
                for(const auto extent:buffer.shape)if(!u64(extent))return false;
            }
            return true;
        };
        if(!u32(law_at_once_) || !u32(law_patience_ms_) || !u64(laws_.size()))return false;
        for(const auto& [program,law]:laws_)
            if(!u64(program) || !buffers(law.inputs) || !buffers(law.outputs))return false;
    }
    if(version>=6) {
        const auto places=[&](const std::vector<std::uint32_t>& all){
            if(!u32(std::uint32_t(all.size())))return false;
            for(const auto place:all)if(!u32(place))return false;
            return true;
        };
        for(const auto& [program,law]:laws_) {
            if(!u32(std::uint32_t(law.levels.size())))return false;
            for(const auto& level:law.levels)if(!places(level.inputs) || !places(level.outputs))return false;
        }
        if(!u32(law_trial_) || !u64(level_now_.size()))return false;
        for(const auto& [program,level]:level_now_)if(!u64(program) || !u64(level))return false;
        if(!u64(lean_.size()))return false;
        for(const auto& [target,lean]:lean_)if(!u64(target) || !u32(lean))return false;
        if(!u64(budget_ns_.size()))return false;
        for(const auto& [program,ns]:budget_ns_)if(!u64(program) || !u64(ns))return false;
    }
    if(version>=7 && !u32(look_again_))return false;
    if(version>=8) {
        if(!u64(batch_levels_.size()))return false;
        for(const auto& [program,levels]:batch_levels_)if(!u64(program) || !u64(levels))return false;
    }
    return true;
}
bool TensorStateLibraryTool::deserialize(InputArchive& in) {
    auto u32=[&](std::uint32_t& v){return in.read(&v,sizeof(v));};
    auto u64=[&](std::uint64_t& v){return in.read(&v,sizeof(v));};
    std::uint32_t magic=0,version=0;
    std::uint64_t ram=0,gpu=0,count=0;
    if(!u32(magic)||!u32(version)||magic!=kTensorLibrarySettingsMagic||
       (version<1||version>kTensorLibrarySettingsVersion)||!u64(ram)||!u64(gpu)||gpu>1||
       !u64(count)||count>64)return false;
    std::vector<std::uint64_t> budgets(static_cast<std::size_t>(count));
    for(auto& budget:budgets)if(!u64(budget))return false;
    std::vector<std::uint64_t> targets;
    std::vector<std::string> orders;
    if(version>=2){
        std::uint64_t n=0;
        if(!u64(n)||n>64)return false;
        targets.resize(static_cast<std::size_t>(n));
        for(auto& target:targets)if(!u64(target))return false;
        if(!u64(n)||n>64)return false;
        for(std::uint64_t i=0;i<n;++i){
            std::uint64_t size=0;
            if(!u64(size)||size>256)return false;
            std::string name(static_cast<std::size_t>(size),'\0');
            if(size&&!in.read(name.data(),static_cast<std::size_t>(size)))return false;
            orders.push_back(std::move(name));
        }
    }
    std::map<std::uint64_t,std::vector<std::uint64_t>> programs;
    if(version>=3){
        std::uint64_t n=0;
        if(!u64(n)||n>1024)return false;
        for(std::uint64_t i=0;i<n;++i){
            std::uint64_t program=0,count=0;
            if(!u64(program)||!program||!u64(count)||!count||count>64||programs.contains(program))return false;
            auto& allowed=programs[program];
            allowed.resize(count);
            for(auto& target:allowed)if(!u64(target)||!target)return false;
        }
    }
    std::map<std::size_t,std::string> replies;
    if(version>=4) {
        std::uint64_t count=0;
        if(!u64(count) || count>orders.size())return false;
        for(std::uint64_t i=0;i<count;++i) {
            std::uint64_t order=0,size=0;
            if(!u64(order) || order>=orders.size() || replies.contains(std::size_t(order)) ||
               !u64(size) || !size || size>256)return false;
            std::string name(std::size_t(size),'\0');
            if(!in.read(name.data(),std::size_t(size)))return false;
            replies.emplace(std::size_t(order),std::move(name));
        }
    }
    std::vector<Law> laws;
    std::uint32_t at_once=64,patience=10000;
    if(version>=5) {
        const auto buffers=[&](std::vector<work::LawBuffer>& all){
            std::uint64_t n=0;
            if(!u64(n) || n>1024)return false;
            all.resize(std::size_t(n));
            for(auto& buffer:all) {
                std::uint32_t dtype=0,rank=0;
                if(!u32(dtype) || !u32(rank) || rank>NODUS_TENSOR_MAX_RANK)return false;
                buffer.dtype=std::int32_t(dtype);
                buffer.shape.resize(rank);
                for(auto& extent:buffer.shape)if(!u64(extent))return false;
            }
            return true;
        };
        std::uint64_t n=0;
        if(!u32(at_once) || !u32(patience) || !u64(n) || n>1024)return false;
        laws.resize(std::size_t(n));
        for(auto& law:laws)if(!u64(law.program) || !buffers(law.inputs) || !buffers(law.outputs))return false;
    }
    std::uint32_t trial=1;
    std::map<std::uint64_t,std::uint64_t> stripped;
    std::map<std::uint64_t,std::uint32_t> leans;
    std::map<std::uint64_t,std::uint64_t> back_in;
    if(version>=6) {
        const auto places=[&](std::vector<std::uint32_t>& all){
            std::uint32_t held=0;
            if(!u32(held) || held>1024)return false;
            all.resize(held);
            for(auto& place:all)if(!u32(place))return false;
            return true;
        };
        for(auto& law:laws) {
            std::uint32_t held=0;
            if(!u32(held) || held>work::LawLevel::kMost)return false;
            law.levels.resize(held);
            for(auto& level:law.levels)if(!places(level.inputs) || !places(level.outputs))return false;
        }
        std::uint64_t held=0;
        if(!u32(trial) || !u64(held) || held>1024)return false;
        for(std::uint64_t i=0;i<held;++i) {
            std::uint64_t program=0,level=0;
            if(!u64(program) || !u64(level) || !level || level>work::LawLevel::kMost)return false;
            stripped[program]=level;
        }
        if(!u64(held) || held>1024)return false;
        for(std::uint64_t i=0;i<held;++i) {
            std::uint64_t target=0;
            std::uint32_t lean=0;
            if(!u64(target) || !u32(lean) || !lean)return false;
            leans[target]=lean;
        }
        if(!u64(held) || held>1024)return false;
        for(std::uint64_t i=0;i<held;++i) {
            std::uint64_t program=0,ns=0;
            if(!u64(program) || !u64(ns) || !ns || ns>kLongestBudgetNs)return false;
            back_in[program]=ns;
        }
    }
    std::uint32_t look=kLookAgain;
    if(version>=7 && (!u32(look) || look>65536))return false;
    std::map<std::uint64_t,std::uint64_t> batch_levels;
    if(version>=8) {
        std::uint64_t held=0;
        if(!u64(held) || held>1024)return false;
        for(std::uint64_t i=0;i<held;++i) {
            std::uint64_t program=0,levels=0;
            if(!u64(program) || !u64(levels))return false;
            batch_levels[program]=levels;
        }
    }
    configure(ram,std::move(budgets),gpu!=0);
    if(version>=2){
        configure_worker_ports(std::move(targets));
        configure_order_ports(std::move(orders));
    }
    configure_program_targets(std::move(programs));
    if(!configure_laws(std::move(laws),at_once,patience) || !configure_program_levels(std::move(batch_levels)) ||
       !configure_order_replies(std::move(replies)))return false;
    std::lock_guard lock(cycle_mutex_);
    if(!trial || trial>65536)return false;
    law_trial_=trial;level_now_=std::move(stripped);lean_=std::move(leans);budget_ns_=std::move(back_in);look_again_=look;
    return true;
}

void TensorStateLibraryTool::initialize(const ToolInitContext& ctx) {
    if(ctx.serialized_path&&ctx.serialized_path[0]!='\0'){
        FileInputArchive in(ctx.serialized_path);
        if(in.ok())deserialize(in);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if(library_)return;
    std::vector<TensorStateLibrary::Device> devices;
    std::vector<kernels::VulkanDeviceInfo> inventory;
    std::string error;
    // One bank per physical device: the Vulkan inventory can list a device twice (two ICDs; e.g. each NVIDIA card on
    // this machine), and a second bank for the same device would duplicate its state and fall outside the card's
    // GPU quota words (volunteer case a11b5c9b1be74c9b9fb684790f7fd5a3, stage 4).
    std::vector<std::array<std::uint8_t,16>> opened;
    if(include_gpu_&&kernels::enumerate_vulkan_devices(&inventory,&error))
        for(const auto& item:inventory){
            if(!item.compute)continue;
            if(item.uuid_valid&&std::find(opened.begin(),opened.end(),item.uuid)!=opened.end())continue;
            gp_mem_backend_vulkan_params_t params{item.index,GP_VULKAN_ALLOC_DEVICE_LOCAL};
            kernels::VulkanDeviceInfo selected;
            auto* context=kernels::create_vulkan_backend(&params,&selected,&error);
            if(!context)continue;
            if(item.uuid_valid&&(!selected.uuid_valid||item.uuid!=selected.uuid)){
                gp_mem_backend_release(context);continue;
            }
            const auto suggested=VulkanStateBank::suggested_budget(context,.5);
            const auto slot=devices.size();
            const auto budget=slot<device_budget_bytes_.size()&&
                              device_budget_bytes_[slot]
                ? std::min(suggested,device_budget_bytes_[slot]) : suggested;
            if(!budget){gp_mem_backend_release(context);continue;}
            if(item.uuid_valid)opened.push_back(item.uuid);
            contexts_.emplace_back(context,&gp_mem_backend_release);
            device_identities_.push_back(actual_opengl_identity(context));
            devices.push_back({context,budget});
        }
    library_=std::make_unique<TensorStateLibrary>(std::move(devices),ram_budget_);
    completion_windows_.resize(library_->device_count());
}

void TensorStateLibraryTool::shutdown() {
    {   // Batches still in hand are this row's own: the last one back stays until the next step returns it to the mint.
        std::lock_guard<std::mutex> cycle(cycle_mutex_);
        for(const auto batch:batches_)nodus_tensor_destroy(batch);
        batches_.clear();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if(!library_)return;
    if(inflight_gpu_loans_){
        std::fputs("Nodus tensor state library shutdown with GPU loans in flight\n",stderr);
        return;
    }
    if(!library_->flush_all()) {
        std::fputs("Nodus tensor state library shutdown with an active or unsaved lease\n",stderr);
        return;
    }
    for(const auto& [address,_]:address_card_)
        if(!library_->remove(address)){
            std::fputs("Nodus tensor state library could not release an address\n",stderr);
            return;
        }
    address_card_.clear();address_bytes_.clear();cards_.clear();pins_.clear();
    completion_windows_.clear();work_windows_.clear();
    library_.reset();contexts_.clear();device_identities_.clear();
}

void TensorStateLibraryTool::record_completion(
    std::size_t device,std::uint64_t lease_ns,
    std::uint64_t dispatch_ns,std::uint64_t total_ns){
    std::lock_guard<std::mutex> lock(mutex_);
    if(device>=completion_windows_.size())return;
    auto& window=completion_windows_[device];
    window.lease[window.next]=lease_ns;
    window.dispatch[window.next]=dispatch_ns;
    window.total[window.next]=total_ns;
    window.next=(window.next+1)%window.total.size();
    window.count=std::min(window.count+1,window.total.size());
}

namespace {
// The line through answers that each left with `ahead` orders before it and were away `total`: `alone` is the time with
// none ahead (the trip and the work), `each` what every order ahead adds. A worker with many threads adds little, one that
// takes them one by one adds its whole time. Where the answers cannot tell the two apart (all left with the same number
// ahead), every order ahead is read as costing a whole one.
struct WaitLine {long double alone=0,each=0;};
WaitLine wait_line(const std::array<std::uint64_t,8>& aheads,const std::array<std::uint64_t,8>& totals,std::size_t count) {
    if(!count)return {};
    long double ahead=0,total=0,spread=0,together=0;
    for(std::size_t i=0;i<count;++i) {
        ahead+=static_cast<long double>(aheads[i]);
        total+=static_cast<long double>(totals[i]);
    }
    ahead/=static_cast<long double>(count);total/=static_cast<long double>(count);
    for(std::size_t i=0;i<count;++i) {
        const long double from=static_cast<long double>(aheads[i])-ahead;
        spread+=from*from;
        together+=from*(static_cast<long double>(totals[i])-total);
    }
    long double each=spread>0?together/spread:total/(ahead+1);
    each=std::min(std::max(each,static_cast<long double>(0)),total);
    return {std::max(total-each*ahead,static_cast<long double>(0)),each};
}
}
ToolCaps TensorStateLibraryTool::caps() const {
    if (resident_gl_banks_.load(std::memory_order_relaxed)) return ToolCaps::GpuWork;
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock || !library_) return ToolCaps::None;
    for (const auto& bank : library_->stats().vram)
        if (bank.resident_bytes) return ToolCaps::GpuWork;
    return ToolCaps::None;
}

std::optional<TensorStateLibraryTool::DevicePerformance>
TensorStateLibraryTool::device_performance(std::size_t device) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if(!library_||device>=completion_windows_.size())return {};
    const auto cache=library_->stats();
    const auto& window=completion_windows_[device];
    DevicePerformance result{};
    result.samples=window.count;
    result.cache_resident_bytes=cache.vram[device].resident_bytes;
    result.cache_budget_bytes=cache.vram[device].budget_bytes;
    if(window.count){
        for(std::size_t i=0;i<window.count;i++){
            result.average_lease_ns+=window.lease[i]/window.count;
            result.average_dispatch_ns+=window.dispatch[i]/window.count;
            result.average_total_ns+=window.total[i]/window.count;
        }
    }
    return result;
}

void TensorStateLibraryTool::record_work_completion(
    ExecutionApi api,std::size_t device,std::uint64_t program,
    std::uint64_t lanes,std::uint64_t lease_ns,
    std::uint64_t dispatch_ns,std::uint64_t total_ns,std::uint64_t ahead,bool fresh,std::uint64_t level){
    if(!program||!lanes)return;
    std::lock_guard<std::mutex> lock(mutex_);
    if(!library_||
       (api==ExecutionApi::Vulkan&&device>=library_->device_count()))return;
    const WorkKey key{api,device,program,lanes,level};
    if(!work_windows_.contains(key)&&work_windows_.size()>=1024){
        auto oldest=std::min_element(work_windows_.begin(),work_windows_.end(),
            [](const auto& a,const auto& b){
                return a.second.last_update_ns<b.second.last_update_ns;
            });
        work_windows_.erase(oldest);
    }
    auto& window=work_windows_[key];
    if(fresh)window={};   // what was known here is old
    window.ahead[window.next]=ahead;
    window.lease[window.next]=lease_ns;
    window.dispatch[window.next]=dispatch_ns;
    window.total[window.next]=total_ns;
    window.next=(window.next+1)%window.total.size();
    window.count=std::min(window.count+1,window.total.size());
    window.last_update_ns=static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

std::optional<TensorStateLibraryTool::WorkPerformance>
TensorStateLibraryTool::work_performance(ExecutionApi api,std::size_t device,
    std::uint64_t program,std::uint64_t lanes,std::uint64_t level) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found=work_windows_.find({api,device,program,lanes,level});
    if(found==work_windows_.end())return {};
    const auto& window=found->second;
    WorkPerformance result{};result.samples=window.count;
    const auto line=wait_line(window.ahead,window.total,window.count);
    result.alone_ns=static_cast<std::uint64_t>(line.alone);
    result.each_ns=static_cast<std::uint64_t>(line.each);
    for(std::size_t i=0;i<window.count;i++){
        result.average_lease_ns+=window.lease[i]/window.count;
        result.average_dispatch_ns+=window.dispatch[i]/window.count;
        result.average_total_ns+=window.total[i]/window.count;
    }
    return result;
}

TensorStateLibraryTool::Result TensorStateLibraryTool::handle(
    const std::array<std::uint64_t,kRequestWords>& request,std::uint64_t payload,
    std::array<std::uint64_t,kReceiptWords>& receipt) {
    if(!library_)return Result::LibraryUnavailable;
    const auto op=static_cast<Operation>(request[0]);
    const auto card_id=request[1],address=request[3];
    if(op==Operation::Card){
        if(!card_id||!request[2]||!request[4]||cards_.count(card_id))
            return Result::Invalid;
        const auto stats=library_->stats();
        std::uint64_t reserved=0;
        for(const auto& [_,card]:cards_)reserved+=card.ram_quota;
        if(request[4]>ram_budget_-reserved)return Result::Quota;
        Card card;card.process=request[2];card.ram_quota=request[4];
        card.gpu_quota.resize(stats.vram.size());
        card.gpu_leased.resize(stats.vram.size());
        card.gpu_pinned.resize(stats.vram.size());
        std::array<std::uint64_t,3> gpu_quotas{request[5],request[6],request[7]};
        if(request[8]&kCardProgramQuota) {
            if(request[8]!=kCardProgramQuota || !request[9] || !request[10] || std::ranges::any_of(gpu_quotas,[](auto q){return q!=0;}))return Result::Invalid;
            const auto allowed=program_targets_.find(request[9]);
            if(allowed==program_targets_.end() || allowed->second.size()!=1)return Result::DeviceUnavailable;
            const auto target=allowed->second.front();
            if(!target || target>gpu_quotas.size() || target>stats.vram.size())return Result::DeviceUnavailable;
            gpu_quotas[target-1]=request[10];
        }
        for(std::size_t i=0;i<3;i++){
            const auto requested=gpu_quotas[i];
            if(i>=stats.vram.size()){
                if(requested)return Result::DeviceUnavailable;
                continue;
            }
            std::uint64_t taken=0;
            for(const auto& [_,earlier]:cards_)taken+=earlier.gpu_quota[i];
            if(requested>stats.vram[i].budget_bytes-taken)return Result::Quota;
            card.gpu_quota[i]=requested;
        }
        cards_.emplace(card_id,std::move(card));
        return Result::Ok;
    }
    if(op==Operation::Status)return Result::Ok;
    const auto found=cards_.find(card_id);
    if(found==cards_.end())return Result::CardUnknown;
    if(op==Operation::ChooseResident){
        const auto device=static_cast<std::size_t>(request[5]);
        if(device>=library_->device_count() ||
           device>=found->second.gpu_quota.size())return Result::DeviceUnavailable;
        NodusTensorDesc desc{};
        if(nodus_tensor_describe(payload,&desc)!=NODUS_OK ||
           desc.dtype!=NODUS_DTYPE_U64 || desc.rank!=2 ||
           desc.shape[0]<1 || desc.shape[0]>64 || desc.shape[1]!=2)
            return Result::Invalid;
        std::vector<Candidate> candidates(desc.shape[0]);
        if(nodus_tensor_read(payload,0,candidates.data(),
               candidates.size()*sizeof(Candidate))!=
           static_cast<std::int64_t>(candidates.size()*sizeof(Candidate)))
            return Result::Invalid;
        const auto choice=choose_resident_locked(card_id,device,candidates);
        if(!choice)return Result::NoCandidate;
        receipt[2]=choice->base;
        receipt[21]=choice->index;
        receipt[22]=choice->resident_bytes;
        receipt[23]=choice->total_bytes;
        receipt[24]=choice->fields;
        receipt[25]=device;
        return Result::Ok;
    }
    if(op==Operation::Pin||op==Operation::Unpin)
        return set_gpu_pin_locked(card_id,address,
            static_cast<std::size_t>(request[5]),op==Operation::Pin);
    if(!address)return Result::Invalid;
    if(op==Operation::Allocate){
        if(address_card_.count(address))return Result::StateConflict;
        const auto bytes=request[4];
        if(!bytes || bytes>std::numeric_limits<std::size_t>::max())return Result::Invalid;
        if(bytes>found->second.ram_quota-found->second.ram_used)return Result::Quota;
        TensorStateLibrary::Spec spec;
        spec.dtype=static_cast<nodus::tensors::TensorDType>(NODUS_DTYPE_U8);
        spec.shape={bytes};
        if(!library_->add(address,std::move(spec)))return Result::Quota;
        found->second.ram_used+=bytes;
        address_card_[address]=card_id;address_bytes_[address]=bytes;
        return Result::Ok;
    }
    if(op==Operation::Put){
        if(address_card_.count(address))return Result::StateConflict;
        NodusTensorDesc desc{};
        if(nodus_tensor_describe(payload,&desc)!=NODUS_OK||!desc.rank||
           !desc.element_bytes||!desc.total_bytes||
           desc.total_bytes>std::numeric_limits<std::size_t>::max()||
           desc.dtype==NODUS_DTYPE_UNKNOWN)return Result::Invalid;
        const auto bytes=static_cast<std::size_t>(desc.total_bytes);
        if(bytes>found->second.ram_quota-found->second.ram_used)return Result::Quota;
        std::vector<std::uint8_t> values(bytes);
        if(nodus_tensor_read(payload,0,values.data(),bytes)!=static_cast<int64_t>(bytes))
            return Result::Invalid;
        TensorStateLibrary::Spec spec;
        spec.dtype=static_cast<nodus::tensors::TensorDType>(desc.dtype);
        spec.shape.assign(desc.shape,desc.shape+desc.rank);
        if(!library_->add(address,std::move(spec),values.data()))return Result::Quota;
        found->second.ram_used+=bytes;
        address_card_[address]=card_id;address_bytes_[address]=bytes;
        return Result::Ok;
    }
    if(op==Operation::Write&&!address_card_.count(address)){
        std::array<std::uint64_t,kRequestWords> put=request;
        put[0]=static_cast<std::uint64_t>(Operation::Put);
        return handle(put,payload,receipt);
    }
    if(op==Operation::Write){
        if(address_card_[address]!=card_id)return Result::CardUnknown;
        NodusTensorDesc desc{};
        if(nodus_tensor_describe(payload,&desc)!=NODUS_OK||desc.total_bytes!=address_bytes_[address])
            return Result::Invalid;
        auto lease=library_->lease_cpu(address,true);
        if(!lease||lease.bytes()!=desc.total_bytes)return Result::StateConflict;
        if(nodus_tensor_read(payload,0,lease.data(),desc.total_bytes)!=static_cast<int64_t>(desc.total_bytes))
            return Result::Invalid;
        return Result::Ok;
    }
    if(op==Operation::WriteRegion){
        const auto owner=address_card_.find(address);
        if(owner==address_card_.end() || owner->second!=card_id)return Result::CardUnknown;
        NodusTensorDesc desc{};
        const auto extent=address_bytes_.at(address);
        const auto offset=request[4];
        if(nodus_tensor_describe(payload,&desc)!=NODUS_OK || !desc.total_bytes ||
           offset>extent || desc.total_bytes>extent-offset)return Result::Invalid;
        std::vector<std::uint8_t> values(desc.total_bytes);
        if(nodus_tensor_read(payload,0,values.data(),values.size())!=static_cast<int64_t>(values.size()))
            return Result::Invalid;
        return library_->write_region(address,offset,values.data(),values.size()) ? Result::Ok : Result::StateConflict;
    }
    if(op==Operation::Scatter){
        const auto owner=address_card_.find(address);
        if(owner==address_card_.end() || owner->second!=card_id)return Result::CardUnknown;
        const auto count=request[4],width=request[5],extent=address_bytes_.at(address);
        NodusTensorDesc desc{};
        if(!count || !width || width>extent || count>SIZE_MAX/sizeof(std::uint64_t) ||
           count>SIZE_MAX/width || nodus_tensor_describe(payload,&desc)!=NODUS_OK)return Result::Invalid;
        const auto index_bytes=count*sizeof(std::uint64_t),value_bytes=count*width;
        if(index_bytes>desc.total_bytes || value_bytes!=desc.total_bytes-index_bytes)return Result::Invalid;
        std::vector<std::uint64_t> indices(count);
        std::vector<std::uint8_t> values(value_bytes);
        if(nodus_tensor_read(payload,0,indices.data(),index_bytes)!=static_cast<int64_t>(index_bytes) ||
           nodus_tensor_read(payload,index_bytes,values.data(),value_bytes)!=static_cast<int64_t>(value_bytes) ||
           std::any_of(indices.begin(),indices.end(),[&](auto index){return index>=extent/width;}))return Result::Invalid;
        return library_->scatter(address,indices.data(),indices.size(),values.data(),width) ? Result::Ok : Result::StateConflict;
    }
    if(op==Operation::Remove){
        if(!address_card_.count(address)||address_card_[address]!=card_id)
            return Result::CardUnknown;
        if(!library_->remove(address))return Result::StateConflict;
        for(auto it=pins_.begin();it!=pins_.end();){
            if(it->first.first==address){
                found->second.gpu_pinned[it->first.second]-=address_bytes_[address];
                it=pins_.erase(it);
            }else ++it;
        }
        found->second.ram_used-=address_bytes_[address];
        address_bytes_.erase(address);address_card_.erase(address);
        return Result::Ok;
    }
    return Result::Invalid;
}

TensorStateLibraryTool::Result TensorStateLibraryTool::set_gpu_pin_locked(
    std::uint64_t card,std::uint64_t address,std::size_t device,bool pinned){
    const auto owner=address_card_.find(address);
    auto client=cards_.find(card);
    if(!library_||client==cards_.end()||owner==address_card_.end()||
       owner->second!=card)return Result::CardUnknown;
    if(device>=client->second.gpu_quota.size())return Result::DeviceUnavailable;
    const auto key=std::make_pair(address,device);
    const auto existing=pins_.find(key);
    if(pinned){
        if(existing!=pins_.end())return Result::Ok;
        const auto bytes=address_bytes_.at(address);
        if(bytes>client->second.gpu_quota[device]-
                 client->second.gpu_pinned[device]-
                 client->second.gpu_leased[device])return Result::Quota;
        if(!library_->set_gpu_pin(address,device,true))return Result::StateConflict;
        client->second.gpu_pinned[device]+=bytes;
        pins_.emplace(key,card);
        return Result::Ok;
    }
    if(existing==pins_.end())return Result::Invalid;
    if(!library_->set_gpu_pin(address,device,false))return Result::StateConflict;
    client->second.gpu_pinned[device]-=address_bytes_.at(address);
    pins_.erase(existing);
    return Result::Ok;
}

bool TensorStateLibraryTool::pin_gpu(std::uint64_t card,std::uint64_t address,
                                     std::size_t device,bool pinned){
    std::lock_guard<std::mutex> lock(mutex_);
    return set_gpu_pin_locked(card,address,device,pinned)==Result::Ok;
}

// ---- The volunteer cycle (case a11b5c9b1be74c9b9fb684790f7fd5a3) -------------------------------------------------
// Slot kinds and layout: include/gpu_work_row_tool.h (VolunteerSlots). A target is device + 1; 0 = choose.
namespace {
constexpr std::size_t kSlotWords=VolunteerSlots::kWords;
constexpr std::uint64_t kSlotNull=VolunteerSlots::kNull,kSlotWork=VolunteerSlots::kWork,kSlotReceipt=VolunteerSlots::kReceipt;
}

TensorStateLibraryTool::CycleCounts TensorStateLibraryTool::cycle_counts() const {
    std::lock_guard<std::mutex> lock(cycle_mutex_);
    return {work_queue_.size(),outstanding_.size(),completed_,retried_,batches_.size(),completed_by_device_,
            completed_by_cpu_, failed_};
}

void TensorStateLibraryTool::configure_worker_ports(std::vector<std::uint64_t> targets) {
    worker_targets_=std::move(targets);
    worker_ports_.clear();
    for(const auto target:worker_targets_)
        worker_ports_.push_back(target==kCpuTarget ? "cpu_0_work" :
            law_target(target) ? "law_"+std::to_string(target-kLawTargetBase)+"_work" : remote_target(target)?
            "remote_"+std::to_string(target-kRemoteTargetBase)+"_work" : "gpu_"+std::to_string(target-1)+"_work");
    ready_remote_workers_.clear();
    next_worker_=0;
}

bool TensorStateLibraryTool::set_remote_worker_ready(std::uint64_t target,bool ready) {
    std::lock_guard lock(cycle_mutex_);
    if(!remote_target(target) || std::find(worker_targets_.begin(),worker_targets_.end(),target)==worker_targets_.end())return false;
    if(ready)ready_remote_workers_.insert(target);
    else ready_remote_workers_.erase(target);
    return true;
}

void TensorStateLibraryTool::configure_order_ports(std::vector<std::string> names) {
    order_ports_=std::move(names);
}

bool TensorStateLibraryTool::configure_order_replies(std::map<std::size_t,std::string> replies) {
    std::lock_guard<std::mutex> lock(cycle_mutex_);
    if(replies==order_replies_)return true;
    if(!work_reply_order_.empty() || std::ranges::any_of(order_settled_,[](const auto& entry){return !entry.second.empty();}))return false;
    std::set<std::string> names;
    for(const auto& [order,name]:replies)
        if(order>=order_ports_.size() || name.empty() || name.size()>256 ||
           !names.insert(name).second ||
           std::find(order_ports_.begin(),order_ports_.end(),name)!=order_ports_.end())return false;
    order_replies_=std::move(replies);
    order_settled_.clear();
    work_reply_order_.clear();
    return true;
}
void TensorStateLibraryTool::configure_program_targets(std::map<std::uint64_t,std::vector<std::uint64_t>> targets) {
    program_targets_=std::move(targets);
}
bool TensorStateLibraryTool::restrict_program_targets(std::uint64_t program,std::vector<std::uint64_t> targets) {
    std::lock_guard lock(cycle_mutex_);
    const auto found=program_targets_.find(program);
    if(found==program_targets_.end() || std::ranges::any_of(targets,[&](auto target){
           return std::find(found->second.begin(),found->second.end(),target)==found->second.end();
       }) || std::ranges::any_of(work_queue_,[&](const auto& work){return work[6]==program;}) ||
       std::ranges::any_of(outstanding_,[&](const auto& work){return work.second[6]==program;}))return false;
    found->second=std::move(targets);return true;
}

bool TensorStateLibraryTool::eligible_target(std::uint64_t program,std::uint64_t target) const {
    const auto allowed=program_targets_.find(program);
    return allowed==program_targets_.end() ||
        std::find(allowed->second.begin(),allowed->second.end(),target)!=allowed->second.end();
}

bool TensorStateLibraryTool::configure_laws(std::vector<Law> laws,std::uint32_t at_once,std::uint32_t patience_ms) {
    std::map<std::uint64_t,Law> named;
    if(!at_once || !patience_ms)return false;
    for(auto& law:laws) {
        const auto program=law.program;
        if(law.levels.size()>work::LawLevel::kMost || std::ranges::any_of(law.levels,[&](const auto& level){
               return !level.fits(law.inputs.size(),law.outputs.size());}))return false;
        if(!program || law.outputs.empty() || !named.emplace(program,std::move(law)).second)return false;
    }
    std::lock_guard lock(cycle_mutex_);
    laws_=std::move(named);law_at_once_=at_once;law_patience_ms_=patience_ms;
    law_timings_.clear();whole_only_.clear();cut_since_.clear();passed_.clear();ran_at_.clear();again_.clear();
    std::erase_if(level_now_,[&](const auto& entry){return entry.first && !has_levels_locked(entry.first);});
    std::erase_if(budget_ns_,[&](const auto& entry){return entry.first && !has_levels_locked(entry.first);});
    return true;
}
bool TensorStateLibraryTool::configure_program_levels(std::map<std::uint64_t,std::uint64_t> levels) {
    std::lock_guard lock(cycle_mutex_);
    if(std::ranges::any_of(levels,[&](const auto& entry){return !entry.first || !entry.second || entry.second>work::LawLevel::kMost ||
           laws_.contains(entry.first);}))return false;   // a law's levels are its record's
    batch_levels_=std::move(levels);
    std::erase_if(level_now_,[&](const auto& entry){return entry.first && !has_levels_locked(entry.first);});
    std::erase_if(budget_ns_,[&](const auto& entry){return entry.first && !has_levels_locked(entry.first);});
    return true;
}
bool TensorStateLibraryTool::law_only(std::uint64_t program) const {
    const auto allowed=program_targets_.find(program);
    return laws_.contains(program) && allowed!=program_targets_.end() && std::ranges::all_of(allowed->second,law_target);
}

// ---- Levels and routing numbers ------------------------------------------------------------------------------------
bool TensorStateLibraryTool::set_level_locked(std::uint64_t program,std::uint64_t level) {
    if((program && !has_levels_locked(program)) || level>work::LawLevel::kMost)return false;
    if(level)level_now_[program]=level;
    else level_now_.erase(program);
    return true;
}
bool TensorStateLibraryTool::set_level(std::uint64_t program,std::uint64_t level) {
    std::lock_guard lock(cycle_mutex_);
    return set_level_locked(program,level);
}
std::uint64_t TensorStateLibraryTool::level_now(std::uint64_t program) const {
    std::lock_guard lock(cycle_mutex_);
    auto now=level_now_.find(program);
    if(now==level_now_.end())now=level_now_.find(0);
    return now==level_now_.end()?0:now->second;
}
bool TensorStateLibraryTool::set_route_locked(std::uint64_t target,std::uint64_t which,std::uint64_t value) {
    switch(static_cast<RouteNumber>(which)) {
    case RouteNumber::Trial:
        if(target || !value || value>65536)return false;
        law_trial_=std::uint32_t(value);return true;
    case RouteNumber::AtOnce:
        if(target || !value || value>65536)return false;
        law_at_once_=std::uint32_t(value);return true;
    case RouteNumber::PatienceMs:
        if(target || !value || value>3600000)return false;
        law_patience_ms_=std::uint32_t(value);return true;
    case RouteNumber::Lean:
        if(!value || value>1000000 ||
           std::find(worker_targets_.begin(),worker_targets_.end(),target)==worker_targets_.end())return false;
        if(value==1000)lean_.erase(target);
        else lean_[target]=std::uint32_t(value);
        return true;
    case RouteNumber::LookAgain:
        if(target || value>65536)return false;
        look_again_=std::uint32_t(value);return true;
    }
    return false;
}
bool TensorStateLibraryTool::set_route(std::uint64_t target,RouteNumber which,std::uint64_t value) {
    std::lock_guard lock(cycle_mutex_);
    return set_route_locked(target,static_cast<std::uint64_t>(which),value);
}
// The furthest an order can be stripped: what its own work packet allows, and what the law's record lists or the program
// was declared to have.
std::uint64_t TensorStateLibraryTool::deepest_level_locked(const WorkPacket& packet) const {
    const auto requested=packet[7]&~kFixedWorkLevel;
    if(!requested)return 0;
    if(const auto law=laws_.find(packet[6]);law!=laws_.end())return std::min(requested,std::uint64_t(law->second.levels.size()));
    const auto batch=batch_levels_.find(packet[6]);
    return batch==batch_levels_.end()?0:std::min(requested,batch->second);
}
// The level an order leaves at: as far as its program is stripped now (the program's own number, else the one for every
// program), no further than it can be.
std::uint64_t TensorStateLibraryTool::order_level_locked(const WorkPacket& packet) const {
    const auto deepest=deepest_level_locked(packet);
    if(!deepest || (packet[7]&kFixedWorkLevel))return deepest;
    auto now=level_now_.find(packet[6]);
    if(now==level_now_.end())now=level_now_.find(0);
    return std::min(std::max(now==level_now_.end()?0:now->second,table_level_),deepest);   // or as its table is set, if that is further
}
bool TensorStateLibraryTool::set_budget_locked(std::uint64_t program,std::uint64_t ns) {
    if((program && !has_levels_locked(program)) || ns>kLongestBudgetNs)return false;
    if(ns)budget_ns_[program]=ns;
    else budget_ns_.erase(program);
    return true;
}
bool TensorStateLibraryTool::set_budget(std::uint64_t program,std::uint64_t ns) {
    std::lock_guard lock(cycle_mutex_);
    return set_budget_locked(program,ns);
}
std::uint64_t TensorStateLibraryTool::budget_now(std::uint64_t program) const {
    std::lock_guard lock(cycle_mutex_);
    auto budget=budget_ns_.find(program);
    if(budget==budget_ns_.end())budget=budget_ns_.find(0);
    return budget==budget_ns_.end()?0:budget->second;
}
// Under a budget an order leaves at the least stripped level its worker is expected to give it back in time. `level`
// and `target` come in as the Level number and the choice of worker at that level leave them. While that worker's own
// answers at the level say one more order would be back later than the budget, the order is cut one level further, as
// far as deepest_level_locked says, and the worker is chosen again for that level. A level the worker
// has not yet answered is where this stops: it is tried before anything is cut further, so nothing is cut on no
// knowledge. A worker that runs this program whole only is left as it is. The next order is weighed afresh, so orders
// cut because many were out leave whole again as those come back. Orders cut because the worker itself was slow leave no
// new answers at the level they were cut from: look_again_locked is what finds out that it is quick again.
void TensorStateLibraryTool::budget_level_locked(const WorkPacket& packet,std::uint64_t& level,std::uint64_t& target) {
    const auto deepest=deepest_level_locked(packet);
    auto budget=budget_ns_.find(packet[6]);
    if(budget==budget_ns_.end())budget=budget_ns_.find(0);
    auto within=budget==budget_ns_.end()?0:budget->second;             // and the table's own, if that is shorter
    if(table_budget_ns_&&(!within||table_budget_ns_<within))within=table_budget_ns_;
    if(!deepest || !within || (packet[7]&kFixedWorkLevel))return;
    while(level<deepest && target && law_target(target)==laws_.contains(packet[6])) {
        const std::pair<std::uint64_t,std::uint64_t> whole_key{target,packet[6]};
        if(whole_only_.contains(whole_key))return;
        if(law_target(target)) {
            const LawKey key{target,packet[6],level};
            const auto own=law_timings_.find(key);
            if(own==law_timings_.end() || !own->second.count)return;
        } else if(!work_performance(ExecutionApi::Volunteer,target==kCpuTarget?kCpuTarget:target-1,packet[6],packet[2],level))return;
        const auto at=target;
        const auto out=static_cast<std::uint64_t>(std::count_if(sent_at_.begin(),sent_at_.end(),
            [at](const auto& work){return work.second.target==at;}));
        if(law_wait_locked(target,packet[6],level,out,packet[2]).ns<=within)return;
        ++level;
        if(!packet[5])target=choose_target_locked(packet[6],packet[2],level);
    }
}
// What is measured only by sending work grows old where no work goes. Once `look_again_` orders in a row have passed over
// a worker, the next one goes to it; once as many in a row have been cut for the budget at a worker, the next one leaves
// it one level less cut. The answer replaces what was known there, so one look is enough to
// change the choice, and a worker that is still slow costs one order in so many. Where the first run at a level says
// nothing of it (fill_and_settle_locked), the look goes on until a run that does has come back. `least` is the level the Level number
// alone gives: a look never undoes that. 0 never looks.
bool TensorStateLibraryTool::look_again_locked(const WorkPacket& packet,std::uint64_t least,std::uint64_t& level,std::uint64_t& target) const {
    if(!look_again_ || !target)return false;
    if(const auto other=passed_over_locked(packet,target)) {
        target=other;
        return true;
    }
    const std::pair<std::uint64_t,std::uint64_t> key{target,packet[6]};
    const auto cut=cut_since_.find(key);
    if(level<=least || !(again_.contains(key) || (cut!=cut_since_.end() && cut->second>=look_again_)))return false;
    --level;
    return true;
}
// The worker an order is to go to in place of `target` because so many orders in a row passed it over, or 0. Law workers
// are weighed against law workers, and the workers a batch goes to against each other.
std::uint64_t TensorStateLibraryTool::passed_over_locked(const WorkPacket& packet,std::uint64_t target) const {
    const auto allowed=program_targets_.find(packet[6]);
    if(!look_again_ || !target || packet[5] || allowed==program_targets_.end())return 0;
    for(const auto other:allowed->second) {
        const std::pair<std::uint64_t,std::uint64_t> key{other,packet[6]};
        const auto passed=passed_.find(key);
        if(other==target || law_target(other)!=law_target(target) || passed==passed_.end() || passed->second<look_again_ ||
           law_full_.contains(other) || (remote_target(other) && !ready_remote_workers_.contains(other)) ||
           (other!=kCpuTarget && !remote_target(other) && !law_target(other) && other>device_count()) ||
           std::find(worker_targets_.begin(),worker_targets_.end(),other)==worker_targets_.end() ||
           std::ranges::any_of(sent_at_,[other](const auto& work){return work.second.target==other;}))continue;
        if(const auto silent=law_silent_.find(other);silent!=law_silent_.end() && std::chrono::steady_clock::now()<silent->second)continue;
        return other;
    }
    return 0;
}
// An order the library chose a worker for has gone to `target`: the others it could have gone to were passed over.
void TensorStateLibraryTool::pass_over_locked(const WorkPacket& packet,std::uint64_t target) {
    if(const auto allowed=program_targets_.find(packet[6]);!packet[5] && allowed!=program_targets_.end())
        for(const auto other:allowed->second)
            if(other!=target && law_target(other)==law_target(target))++passed_[{other,packet[6]}];
    passed_.erase({target,packet[6]});
}
// What the answers of one worker say of one more order sent to it now (wait_line). A level not yet answered is read
// as the nearest level stripped less that has been: stripping does not make work slower.
TensorStateLibraryTool::LawWait TensorStateLibraryTool::law_wait_locked(
        std::uint64_t target,std::uint64_t program,std::uint64_t level,std::uint64_t out,std::uint64_t lanes) const {
    LawWait wait;
    if(!law_target(target)) {   // the receipts of a worker that takes batches are kept per lane count
        const auto device=target==kCpuTarget?kCpuTarget:target-1;
        for(std::uint64_t at=level+1;at--;) {
            const auto work=work_performance(ExecutionApi::Volunteer,device,program,lanes,at);
            if(!work || !work->samples)continue;
            wait.samples=work->samples;wait.alone_ns=work->alone_ns;wait.each_ns=work->each_ns;
            wait.work_ns=work->average_dispatch_ns;
            wait.ns=static_cast<std::uint64_t>(static_cast<long double>(work->alone_ns)+
                static_cast<long double>(work->each_ns)*static_cast<long double>(out));
            break;
        }
        return wait;
    }
    auto found=law_timings_.end();
    for(std::uint64_t at=level+1;at-- && found==law_timings_.end();) {
        const LawKey key{target,program,at};
        if(const auto timing=law_timings_.find(key);timing!=law_timings_.end() && timing->second.count)found=timing;
    }
    if(found==law_timings_.end())return wait;
    const auto& timing=found->second;
    long double work=0;
    for(std::size_t i=0;i<timing.count;++i)work+=static_cast<long double>(timing.work[i]);
    work/=static_cast<long double>(timing.count);
    const auto [alone,each]=wait_line(timing.ahead,timing.total,timing.count);
    wait.samples=timing.count;
    wait.alone_ns=static_cast<std::uint64_t>(alone);
    wait.each_ns=static_cast<std::uint64_t>(each);
    wait.work_ns=static_cast<std::uint64_t>(work);
    wait.ns=static_cast<std::uint64_t>(alone+each*static_cast<long double>(out));
    return wait;
}
void TensorStateLibraryTool::tell_locked(std::uint64_t target,std::uint64_t program,std::uint64_t level,std::uint64_t lanes) {
    WorkerState state;
    state.target=target;state.program=program;state.level=level;
    state.out=static_cast<std::uint64_t>(std::count_if(sent_at_.begin(),sent_at_.end(),
        [target](const auto& work){return work.second.target==target;}));
    const auto wait=law_wait_locked(target,program,level,state.out,lanes);
    state.samples=wait.samples;state.alone_ns=wait.alone_ns;state.each_ns=wait.each_ns;
    state.work_ns=wait.work_ns;state.wait_ns=wait.ns;
    auto now=level_now_.find(program);
    if(now==level_now_.end())now=level_now_.find(0);
    state.level_now=now==level_now_.end()?0:now->second;
    auto budget=budget_ns_.find(program);
    if(budget==budget_ns_.end())budget=budget_ns_.find(0);
    state.budget_ns=budget==budget_ns_.end()?0:budget->second;
    if(const auto lean=lean_.find(target);lean!=lean_.end())state.lean=lean->second;
    if(const auto silent=law_silent_.find(target);silent!=law_silent_.end() && std::chrono::steady_clock::now()<silent->second)
        state.silent=1;
    if(told_.size()>=256)told_.pop_front();   // nobody is listening
    told_.push_back(state);
}

// Law orders leave one by one with their tensors in them, each to the worker the library's metrics choose.
void TensorStateLibraryTool::send_laws_locked(ToolStackContext& context) {
    if(laws_.empty() || !context.row_ports || !context.row_ports->publish)return;
    const auto& ports=*context.row_ports;
    const auto now=std::chrono::steady_clock::now();
    const auto patience=std::chrono::milliseconds(law_patience_ms_);
    for(auto at=outstanding_.begin();at!=outstanding_.end();) {
        const auto sent=sent_at_.find(at->first);
        if(sent==sent_at_.end() || !law_target(sent->second.target) || now-sent->second.when<patience){++at;continue;}
        law_silent_[sent->second.target]=now+patience;
        law_again_.insert(at->first);
        ++retried_;
        work_queue_.push_front(at->second);
        sent_at_.erase(sent);
        at=outstanding_.erase(at);
    }
    law_full_.clear();
    for(auto at=work_queue_.begin();at!=work_queue_.end();) {
        const WorkPacket packet=*at;
        const auto law=laws_.find(packet[6]);
        std::uint64_t stripped=order_level_locked(packet);
        std::uint64_t target=law==laws_.end()?0:packet[5]?packet[5]:choose_target_locked(packet[6],packet[2],stripped);
        const auto least=stripped;
        budget_level_locked(packet,stripped,target);   // further, where a time budget asks it
        const bool look=look_again_locked(packet,least,stripped,target);
        const auto port=std::find(worker_targets_.begin(),worker_targets_.end(),target);
        if(!law_target(target) || port==worker_targets_.end() || law_full_.contains(target)){++at;continue;}
        // The level it leaves at, and with it which of the law's inputs go and which of its outputs come back.
        const std::pair<std::uint64_t,std::uint64_t> whole_key{target,packet[6]};
        const auto level=whole_only_.contains(whole_key)?0:stripped;
        const work::LawLevel* cut=level?&law->second.levels[std::size_t(level)-1]:nullptr;
        const std::size_t ins=cut?cut->inputs.size():law->second.inputs.size();
        const std::size_t outs=cut?cut->outputs.size():law->second.outputs.size();
        link::WorkItem item;
        item.id=packet[3];item.definition=packet[6];item.card=packet[0];item.level=level;
        bool whole=true;
        for(std::size_t i=0;i<ins && whole;++i) {
            const std::size_t place=cut?cut->inputs[i]:i;
            const auto& wanted=law->second.inputs[place];
            const auto held=borrow_cpu_region(packet[0],packet[1]+place,0,0,false);
            std::uint64_t bytes=nodus_tensor_dtype_size(wanted.dtype);
            for(const auto extent:wanted.shape)bytes*=extent;
            whole=held && held.bytes()==bytes;
            if(!whole)break;
            const auto* from=static_cast<const std::uint8_t*>(held.data());
            item.inputs.push_back({wanted.dtype,wanted.shape,{from,from+bytes}});
        }
        for(std::size_t i=0;i<outs;++i)
            item.outputs.push_back(packet[1]+law->second.inputs.size()+(cut?cut->outputs[i]:i));
        if(!whole) {   // an input is missing, another card's, or not the size the law reads
            const auto origin=work_reply_order_.find(packet[3]);
            settle_locked({packet[0],packet[1],packet[3],kTerminalWorkFailure},origin==work_reply_order_.end()?-1:origin->second);
            if(origin!=work_reply_order_.end())work_reply_order_.erase(origin);
            ++failed_;
            at=work_queue_.erase(at);
            continue;
        }
        const auto token=link::handle_of(link::tensor1(NODUS_DTYPE_U8,link::encode_work(item)));
        if(!token || !ports.publish(ports.host,std::int32_t(port-worker_targets_.begin())+2,&token,sizeof(token))) {
            if(token)nodus_tensor_destroy(token);
            law_full_.insert(target);   // no room on that cable: this work may go to another worker
            continue;
        }
        outstanding_[packet[3]]=packet;
        const auto ahead=static_cast<std::uint64_t>(std::count_if(sent_at_.begin(),sent_at_.end(),
            [target](const auto& work){return work.second.target==target;}));
        sent_at_[packet[3]]={now,target,level,ahead,look};
        if(look)cut_since_[whole_key]=0;
        else if(stripped>least)++cut_since_[whole_key];
        else cut_since_.erase(whole_key);
        pass_over_locked(packet,target);
        at=work_queue_.erase(at);
    }
}

void TensorStateLibraryTool::take_law_answer_locked(std::uint64_t token) {
    link::WorkOutputs answer;
    const bool read=link::decode_outputs(link::tensor_of(token).bytes,answer);
    nodus_tensor_destroy(token);
    const auto found=read?outstanding_.find(answer.id):outstanding_.end();
    if(found==outstanding_.end())return;   // not ours, or the second answer of work that was sent twice
    const auto sent=sent_at_.find(answer.id);
    const auto packet=found->second;
    const auto law=laws_.find(packet[6]);
    if(sent==sent_at_.end() || !law_target(sent->second.target) || law==laws_.end())return;
    const auto target=sent->second.target,level=sent->second.level;
    // A worker that has not the level the order was cut to says so (law_worker.cpp: 5 no such level; 3 the inputs are
    // not the program's, as a worker built before levels reads them). The order goes again, whole, and that worker is
    // sent this program whole from now on.
    if(level && (answer.status==3 || answer.status==5)) {
        whole_only_.insert({target,packet[6]});
        ++retried_;
        work_queue_.push_front(packet);
        sent_at_.erase(sent);
        outstanding_.erase(found);
        return;
    }
    // No whole order is answered 5: this is the late answer of an earlier, cut sending of work that is out again whole.
    if(!level && answer.status==5)return;
    const work::LawLevel* cut=level && level<=law->second.levels.size()?&law->second.levels[std::size_t(level)-1]:nullptr;
    bool done=answer.status==0 && answer.state.size()==(cut?cut->outputs.size():law->second.outputs.size());
    const auto first=packet[1]+law->second.inputs.size();
    for(std::size_t i=0;i<answer.state.size() && done;++i) {
        const auto& [address,bytes]=answer.state[i];
        const std::size_t place=cut?cut->outputs[i]:i;
        std::uint64_t size=nodus_tensor_dtype_size(law->second.outputs[place].dtype);
        for(const auto extent:law->second.outputs[place].shape)size*=extent;
        done=address==first+place && bytes.size()==size;
    }
    for(std::size_t i=0;i<answer.state.size() && done;++i) {
        const auto payload=link::handle_of(link::tensor1(NODUS_DTYPE_U8,answer.state[i].second));
        const std::array<std::uint64_t,kRequestWords> request{std::uint64_t(Operation::Write),packet[0],0,answer.state[i].first};
        std::array<std::uint64_t,kReceiptWords> receipt{};
        std::lock_guard lock(mutex_);
        done=payload && handle(request,payload,receipt)==Result::Ok;
        if(payload)nodus_tensor_destroy(payload);
    }
    bool measured=false;
    if(done) {
        ++completed_;
        law_silent_.erase(target);
        const auto total=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now()-sent->second.when).count());
        if(!law_again_.contains(answer.id)) {
            record_work_completion(ExecutionApi::Volunteer,target-1,packet[6],packet[2],0,std::uint64_t(answer.ms*1e6),total);
            const LawKey key{target,packet[6],level};
            auto& timing=law_timings_[key];
            if(sent->second.look)timing={};   // sent to look again: what was known here is old
            timing.ahead[timing.next]=sent->second.ahead;
            timing.total[timing.next]=total;
            timing.work[timing.next]=std::uint64_t(answer.ms*1e6);
            timing.next=(timing.next+1)%timing.total.size();
            timing.count=std::min(timing.count+1,timing.total.size());
            measured=true;
        }
    } else ++failed_;
    const auto origin=work_reply_order_.find(answer.id);
    settle_locked({packet[0],packet[1],packet[3],done?0:kTerminalWorkFailure},origin==work_reply_order_.end()?-1:origin->second);
    if(origin!=work_reply_order_.end())work_reply_order_.erase(origin);
    law_again_.erase(answer.id);said_late_.erase(answer.id);
    sent_at_.erase(sent);
    outstanding_.erase(answer.id);
    if(measured)tell_locked(target,packet[6],level,packet[2]);
}

std::string TensorStateLibraryTool::device_name(std::size_t device) const {
    std::lock_guard<std::mutex> lock(mutex_);
    kernels::VulkanBackendStatus status;
    std::string error;
    if(device>=contexts_.size()||!kernels::query_vulkan_backend_status(contexts_[device].get(),&status,&error))return {};
    return status.device.name;
}

// Rule 1, by the library's metrics: every worker is weighed by when one more order sent to it now is expected back, in ns,
// and the order goes where it is done soonest, so a worker a long trip away gets work only once those nearer are deep
// enough in their own. For a law worker that is law_wait_locked; for a device, the CPU or a remote lane its completions of
// this program at this lane count (work_performance: its receipts, else what the job rows record, else the device's own).
// One that has not yet answered this work is tried first, with `law_trial_` orders: until it answers, nothing says it is
// not the slowest, so beyond those it is taken only when no measured worker can take the order. `lean_` scales what is
// expected of a worker. `level` is the level the order would leave at. Returns the target, or 0 with none.
std::uint64_t TensorStateLibraryTool::choose_target_locked(std::uint64_t program,std::uint64_t lanes,std::uint64_t level) {
    const std::size_t devices=device_count();
    if(inflight_by_device_.size()<devices)inflight_by_device_.resize(devices,0);
    std::vector<std::uint64_t> candidates=worker_targets_;
    if(candidates.empty())
        for(std::size_t d=0;d<devices;++d)candidates.push_back(d+1);
    std::uint64_t best=0;
    long double best_score=std::numeric_limits<long double>::infinity();
    for(const auto target:candidates){
        if(!target || !eligible_target(program,target))continue;
        const bool cpu=target==kCpuTarget,remote=remote_target(target),law=law_target(target);
        if((cpu || remote || law) && !program_targets_.contains(program))continue;
        if(law && (!laws_.contains(program) || law_full_.contains(target)))continue;
        if(remote && !ready_remote_workers_.contains(target))continue;
        if(!cpu && !remote && !law && target>devices)continue;
        const auto device=cpu?kCpuTarget:target-1;
        const std::uint64_t queued=(cpu||remote||law)?
            std::count_if(sent_at_.begin(),sent_at_.end(),[target](const auto& work){return work.second.target==target;}):
            inflight_by_device_[device];
        // A transport lane offers one native loan at a time.
        if(remote && queued)continue;
        if(law && queued>=law_at_once_)continue;
        std::optional<long double> expected;   // ns until one more order is back, where anything is known of it
        const auto line=[&](std::uint64_t alone,std::uint64_t each) {
            expected=static_cast<long double>(alone)+static_cast<long double>(each)*static_cast<long double>(queued);
        };
        if(law) {
            const std::pair<std::uint64_t,std::uint64_t> whole_key{target,program};
            const auto wait=law_wait_locked(target,program,whole_only_.contains(whole_key)?0:level,queued,lanes);
            if(wait.samples)expected=static_cast<long double>(wait.ns);
        } else {
            if(const auto wait=program?law_wait_locked(target,program,level,queued,lanes):LawWait{};
               wait.samples)expected=static_cast<long double>(wait.ns);
            else if(!cpu && !remote){
                if(const auto work=program?work_performance(ExecutionApi::Vulkan,device,program,lanes):std::nullopt;
                   work&&work->samples)line(work->alone_ns,work->each_ns);
                else if(const auto perf=device_performance(device);perf&&perf->samples)line(perf->average_total_ns,perf->average_total_ns);
            }
        }
        long double score=0;
        if(expected) {
            const auto lean=lean_.find(target);
            score=*expected*(lean==lean_.end()?1000:lean->second)/1000+1;
        } else if(queued<law_trial_)score=static_cast<long double>(queued)+1;
        else score=1e15L+static_cast<long double>(queued);   // its trial is out: after every measured worker
        // A worker that let work go unanswered is the last choice until its silence is over or it answers.
        if(const auto silent=law_silent_.find(target);silent!=law_silent_.end() && std::chrono::steady_clock::now()<silent->second)
            score=(score+1)*1e12L;
        if(score<best_score){best_score=score;best=target;}
    }
    return best;
}

void TensorStateLibraryTool::settle_locked(Settled result,int32_t order) {
    if(order>=0 && order_replies_.contains(std::size_t(order)))
        order_settled_[std::size_t(order)].push_back(result);
    else settled_.push_back(result);
}
// One batch: receipts finish (rule 2: success completes it; failure re-queues it, first), then null slots take work.
void TensorStateLibraryTool::fill_and_settle_locked(std::vector<std::uint64_t>& words) {
    const std::size_t slots=words.size()/kSlotWords;
    for(std::size_t s=0;s<slots;++s){
        std::uint64_t* slot=&words[s*kSlotWords];
        if(slot[0]!=kSlotReceipt)continue;
        const std::uint64_t* receipt=slot+1;  // the job row's U64[9]: status, device, ..., work id at 4, ok at 8; then the level
        const auto found=outstanding_.find(receipt[4]);
        if(found!=outstanding_.end()){
            const auto sent=sent_at_.find(receipt[4]);
            const auto target=sent!=sent_at_.end()?sent->second.target:found->second[5];
            const auto device=target==kCpuTarget?kCpuTarget:target-1;
            // Its time is kept under the level it ran at, which is the worker's to say, not under the one it left at.
            const auto ran=std::min(receipt[9],sent==sent_at_.end()?0:sent->second.level);
            const auto packet=found->second;
            bool measured=false;
            if(remote_target(target) && (receipt[1]!=device || receipt[2]!=found->second[2] || receipt[5]!=found->second[1])) {
                std::fill(slot,slot+kSlotWords,0);continue;
            }
            if(device<inflight_by_device_.size()&&inflight_by_device_[device])--inflight_by_device_[device];
            const bool completed=target==kCpuTarget ? receipt[8]>0 : receipt[8]==1;
            if(receipt[0]==0&&completed){
                ++completed_;
                if(target==kCpuTarget)++completed_by_cpu_;
                else {
                    if(device<completed_by_device_.size())++completed_by_device_[device];
                }
                const auto observed=sent==sent_at_.end()?receipt[3]:
                    static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now()-sent->second.when).count());
                // The first run at another level also pays for the change to it (another shader, a picture of another
                // size), which no later run does: it says nothing of the level, so the next order goes there too.
                const bool levels=batch_levels_.contains(packet[6]);
                const std::pair<std::uint64_t,std::uint64_t> pair{target,packet[6]};
                const auto before=ran_at_.find(pair);
                const bool look=sent!=sent_at_.end() && sent->second.look;
                if(levels && before!=ran_at_.end() && before->second!=ran) {
                    if(look)again_.insert(pair);
                } else {
                    record_work_completion(ExecutionApi::Volunteer,device,found->second[6],found->second[2],
                                           receipt[6],receipt[7],remote_target(target)?observed:std::max(receipt[3],observed),
                                           sent==sent_at_.end()?0:sent->second.ahead,look,ran);
                    measured=levels;
                    if(look)again_.erase(pair);
                }
                if(levels)ran_at_[pair]=ran;
            }
            else if (receipt[0] == kTerminalWorkFailure) ++failed_;
            else{++retried_;work_queue_.push_front(found->second);}
            nodus::video_profile::mark("library_ack",found->second[3],found->second[0]);
            if((receipt[0]==0&&completed) || receipt[0]==kTerminalWorkFailure) {
                const auto origin=work_reply_order_.find(receipt[4]);
                settle_locked({found->second[0],found->second[1],found->second[3],receipt[0]==0?0:kTerminalWorkFailure},
                    origin==work_reply_order_.end()?-1:origin->second);
                if(origin!=work_reply_order_.end())work_reply_order_.erase(origin);
            }
            if(said_late_.erase(receipt[4]))
                std::fprintf(stderr,"[tensor library] late work %llu came back: status %llu\n",
                             static_cast<unsigned long long>(receipt[4]),static_cast<unsigned long long>(receipt[0]));
            sent_at_.erase(receipt[4]);
            outstanding_.erase(found);
            if(measured)tell_locked(target,packet[6],ran,packet[2]);
        }
        std::fill(slot,slot+kSlotWords,0);
    }
    for(std::size_t s=0;s<slots&&!work_queue_.empty();++s){
        std::uint64_t* slot=&words[s*kSlotWords];
        if(slot[0]!=kSlotNull)continue;
        auto selected=work_queue_.begin();
        std::uint64_t target{},level=0,least=0;
        bool look=false;
        for(;selected!=work_queue_.end();++selected) {
            const auto& candidate=*selected;
            if(law_only(candidate[6]) || law_target(candidate[5]))continue;   // these leave with their tensors, not in a batch
            // Preserve FIFO within each program. An independent remote-only
            // program whose lane has departed or is busy must not block an
            // unrelated locally executable program behind its pending work.
            if(std::find_if(work_queue_.begin(),selected,[&](const auto& earlier){return earlier[6]==candidate[6];})!=selected)continue;
            // The level it is to run at: as law orders are cut (send_laws_locked), for a program that has levels here.
            const bool cuts=batch_levels_.contains(candidate[6]);
            level=least=cuts?order_level_locked(candidate):0;
            target=candidate[5]?candidate[5]:choose_target_locked(candidate[6],candidate[2],level);
            if(law_target(target)){target=0;continue;}
            if(cuts)budget_level_locked(candidate,level,target);
            look=look_again_locked(candidate,least,level,target);
            if(target && (!remote_target(target) || (ready_remote_workers_.contains(target) &&
               std::none_of(sent_at_.begin(),sent_at_.end(),[target](const auto& work){return work.second.target==target;}))))break;
            target=0;
            const auto allowed=program_targets_.find(candidate[6]);
            if(allowed==program_targets_.end() || allowed->second.empty() ||
               !std::ranges::all_of(allowed->second,[](auto worker){return remote_target(worker);}))break;
        }
        if(!target || selected==work_queue_.end())break;
        const WorkPacket packet=*selected;
        slot[0]=kSlotWork;
        std::copy(packet.begin(),packet.begin()+5,slot+1);
        slot[6]=target;
        slot[7]=packet[6];  // the program
        // The selected compacted context supplies the actual physical adapter.
        std::fill(slot+VolunteerSlots::kLevel,slot+kSlotWords,0);
        slot[VolunteerSlots::kLevel]=level;
        if(target!=kCpuTarget && target<=device_identities_.size() && device_identities_[target-1]) {
            const auto& identity=*device_identities_[target-1];
            std::memcpy(&slot[VolunteerSlots::kAdapter],identity.adapter.data(),identity.adapter.size());
            slot[VolunteerSlots::kAdapter+1]=identity.node_mask;
        }
        outstanding_[packet[3]]=packet;
        const auto ahead=static_cast<std::uint64_t>(std::count_if(sent_at_.begin(),sent_at_.end(),
            [target](const auto& work){return work.second.target==target;}));
        sent_at_[packet[3]]={std::chrono::steady_clock::now(),target,level,ahead,look};
        if(const std::pair<std::uint64_t,std::uint64_t> key{target,packet[6]};batch_levels_.contains(packet[6])) {
            if(look)cut_since_[key]=0;
            else if(level>least)++cut_since_[key];
            else cut_since_.erase(key);
        }
        pass_over_locked(packet,target);
        if(target!=kCpuTarget && !remote_target(target)){
            if(inflight_by_device_.size()<target)inflight_by_device_.resize(target,0);
            ++inflight_by_device_[target-1];
        }
        work_queue_.erase(selected);
    }
}

bool TensorStateLibraryTool::cycle_step(ToolStackContext& context) {
    auto& stack=*context.stack.raw;
    const ValueTypeId tensor_type=ValueTypeRegistry::global().builtin(VT_ABSTRACT_TENSOR);
    // 0 nothing on the stack, 1 work packet, 2 batch, 3 anything else (an ordinary library request), 4 the 0 an
    // Input row pushes for an empty edge (its pad: nothing arrived there; the mint reads a 0 the same way),
    // 5 a request packet (U8[96+n]: the request, then its payload), 6 a law worker's answer.
    const auto law_answer=[&](std::uint64_t handle,const NodusTensorDesc& d) {
        std::uint32_t magic=0;
        return !laws_.empty() && d.dtype==NODUS_DTYPE_U8 && d.rank==1 && d.shape[0]>=sizeof(magic) &&
            nodus_tensor_read(handle,0,&magic,sizeof(magic))==sizeof(magic) && magic==link::kWorkOutputsMagic;
    };
    auto top=[&](std::uint64_t& id)->int{
        ValueTypeId tid=kInvalidValueTypeId;
        if(!raw_stack_peek_type(stack,tid))return 0;
        if(tid!=tensor_type){
            const ValueType* vt=ValueTypeRegistry::global().get(tid);
            if(vt&&vt->size==sizeof(double)){
                double v=1.0;
                if(raw_stack_peek_known_type(stack,&v,tid,sizeof(v))&&v==0.0)return 4;
            }else if(vt&&vt->size==sizeof(float)){
                float v=1.0f;
                if(raw_stack_peek_known_type(stack,&v,tid,sizeof(v))&&v==0.0f)return 4;
            }
            return 3;
        }
        nodus::tensors::AbstractTensorHandle h{};
        NodusTensorDesc d{};
        if(!raw_stack_peek_abstract_tensor(stack,h))return 3;
        if(!h.id)return 4;  // in a tensor table the Input row's pad for an empty edge is the null handle
        if(nodus_tensor_describe(h.id,&d)==NODUS_OK&&law_answer(h.id,d)){id=h.id;return 6;}
        if(nodus_tensor_describe(h.id,&d)==NODUS_OK&&d.dtype==NODUS_DTYPE_U8&&d.rank==1&&
           d.shape[0]>=kRequestWords*sizeof(std::uint64_t)){id=h.id;return 5;}
        if(nodus_tensor_describe(h.id,&d)!=NODUS_OK||d.dtype!=NODUS_DTYPE_U64)return 3;
        id=h.id;
        if(d.rank==1&&d.shape[0]>=6&&d.shape[0]<=8)return 1;  // U64[6]: no program word (program 0); U64[7]: no level word (level 0)
        if(d.rank==2&&d.shape[1]==kSlotWords&&d.shape[0])return 2;
        return 3;
    };
    // What a handle carries: 1 work packet, 2 batch, 5 request packet, 6 a law worker's answer, 3 anything else.
    auto kind_of=[&](std::uint64_t handle)->int{
        NodusTensorDesc d{};
        if(!handle||nodus_tensor_describe(handle,&d)!=NODUS_OK)return 3;
        if(law_answer(handle,d))return 6;
        if(d.dtype==NODUS_DTYPE_U8&&d.rank==1&&d.shape[0]>=kRequestWords*sizeof(std::uint64_t))return 5;
        if(d.dtype!=NODUS_DTYPE_U64)return 3;
        if(d.rank==1&&d.shape[0]>=6&&d.shape[0]<=8)return 1;
        if(d.rank==2&&d.shape[1]==kSlotWords&&d.shape[0])return 2;
        return 3;
    };
    std::uint64_t id=0;
    int kind=top(id);
    std::lock_guard<std::mutex> lock(cycle_mutex_);
    // The order ports, in port order, before the stack: what arrives on them is taken as from the Input row.
    std::deque<std::tuple<int,std::uint64_t,int32_t>> ordered;
    {   // what the table is set to counts beside the numbers the requests set: the deeper level, the shorter budget
        std::int32_t level=0,budget_us=0;
        if(context.row_ports&&context.row_ports->stress)context.row_ports->stress(context.row_ports->host,&level,&budget_us);
        table_level_=std::uint64_t(level);table_budget_ns_=std::uint64_t(budget_us)*1000;
    }
    if(context.row_ports&&context.row_ports->consume)
        for(std::size_t i=0;i<order_ports_.size();++i){
            const auto port=static_cast<int32_t>(settled_pin()+1+i);
            for(std::uint64_t handle=0;;handle=0){
                std::size_t written=0;
                if(!context.row_ports->consume(context.row_ports->host,port,&handle,sizeof(handle),&written)||
                   written!=sizeof(handle))break;
                const int k=kind_of(handle);
                if(k==3){if(handle)nodus_tensor_destroy(handle);continue;}  // a port carries packets and batches only
                ordered.emplace_back(k,handle,order_replies_.contains(i)?int32_t(i):-1);
            }
        }
    if(kind==3&&ordered.empty())return false;
    if(kind==0&&ordered.empty()&&work_queue_.empty()&&batches_.empty()&&outstanding_.empty()&&settled_.empty() &&
       std::ranges::all_of(order_settled_,[](const auto& value){return value.second.empty();}))
        return false;
    auto absorb_locked=[&](int k,std::uint64_t token,int32_t reply){
        if(k==6)return take_law_answer_locked(token);
        if(k==5){
            NodusTensorDesc pd{};
            std::array<std::uint64_t,kRequestWords> request{};
            std::vector<std::uint8_t> bytes;
            if(nodus_tensor_describe(token,&pd)==NODUS_OK){
                bytes.resize(static_cast<std::size_t>(pd.shape[0]));
                if(nodus_tensor_read(token,0,bytes.data(),bytes.size())!=static_cast<std::int64_t>(bytes.size()))
                    bytes.clear();
            }
            nodus_tensor_destroy(token);
            Result result=Result::Invalid;
            if(!bytes.empty()){
                std::memcpy(request.data(),bytes.data(),sizeof(request));
                const auto asked=static_cast<Operation>(request[0]);
                if(asked==Operation::Level)   // the numbers law orders are cut and routed by: this cycle's own state
                    result=set_level_locked(request[3],request[4])?Result::Ok:Result::Invalid;
                else if(asked==Operation::Route)
                    result=set_route_locked(request[3],request[4],request[5])?Result::Ok:Result::Invalid;
                else if(asked==Operation::Budget)
                    result=set_budget_locked(request[3],request[4])?Result::Ok:Result::Invalid;
                else {
                    const std::uint64_t n=bytes.size()-sizeof(request);
                    const std::uint64_t shape[1]={n?n:1};
                    const auto payload=nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
                    if(payload&&(!n||nodus_tensor_write(payload,0,bytes.data()+sizeof(request),n)==static_cast<std::int64_t>(n))){
                        std::array<std::uint64_t,kReceiptWords> receipt{};
                        std::lock_guard<std::mutex> lock(mutex_);
                        result=handle(request,payload,receipt);
                    }
                    if(payload)nodus_tensor_destroy(payload);
                }
            }
            settle_locked({request[1],request[3],0,static_cast<std::uint64_t>(result)},reply);
            return;
        }
        if(k==1){
            WorkPacket packet{};  // a U64[6] packet leaves the program word 0
            NodusTensorDesc pd{};
            const auto bytes=nodus_tensor_describe(token,&pd)==NODUS_OK?
                static_cast<std::int64_t>(pd.shape[0]*sizeof(std::uint64_t)):0;
            const bool identified=bytes&&nodus_tensor_read(token,0,packet.data(),bytes)==bytes&&
               packet[0]&&packet[2]&&packet[3];
            if(identified&&
               (packet[5]==kCpuTarget ? packet[4]==0 : law_target(packet[5])?laws_.contains(packet[6]):remote_target(packet[5])?
                    program_targets_.contains(packet[6]):packet[5]<=device_count())&&
               (!packet[5]||eligible_target(packet[6],packet[5]))&&
               (!packet[5]||worker_targets_.empty()||
                std::find(worker_targets_.begin(),worker_targets_.end(),packet[5])!=worker_targets_.end()))
            {
                nodus::video_profile::mark("library_order",packet[3],packet[0]);
                work_queue_.push_back(packet);
                if(reply>=0)work_reply_order_[packet[3]]=reply;
            } else if(identified && reply>=0)
                settle_locked({packet[0],packet[1],packet[3],kTerminalWorkFailure},reply);
            nodus_tensor_destroy(token);  // the packet is read into the queue; the library keeps nothing else of it
        }else batches_.push_back(token);
    };
    // Ported orders first, then the stack's.
    while(!ordered.empty()) {
        const auto [kind,token,reply]=ordered.front();
        ordered.pop_front();
        absorb_locked(kind,token,reply);
    }
    if(kind==3)kind=0;  // an ordinary request waits on the stack for execute_stack
    while(kind==1||kind==2||kind==4||kind==5||kind==6){
        if(kind==4){
            ValueTypeId tid=kInvalidValueTypeId;
            const ValueType* vt=raw_stack_peek_type(stack,tid)?ValueTypeRegistry::global().get(tid):nullptr;
            std::uint64_t scratch=0;
            if(!vt||!raw_stack_pop_known_type(stack,&scratch,tid,vt->size,true))break;
            kind=top(id);
            continue;
        }
        nodus::tensors::AbstractTensorHandle h{};
        if(!raw_stack_pop_abstract_tensor(stack,h))break;
        absorb_locked(kind,h.id,-1);
        kind=top(id);
    }
    send_laws_locked(context);
    // What travels in batches: everything but law orders.
    const bool batched=std::ranges::any_of(work_queue_,[&](const auto& work){return !law_only(work[6]) && !law_target(work[5]);});
    const bool batch_out=std::ranges::any_of(sent_at_,[](const auto& work){return !law_target(work.second.target);});
    // Work waits and no batch is in hand: borrow an empty one from the mint.
    if(batches_.empty()&&batched&&context.row_ports&&context.row_ports->consume){
        std::uint64_t blank=0;
        std::size_t written=0;
        if(context.row_ports->consume(context.row_ports->host,0,&blank,sizeof(blank),&written)&&
           written==sizeof(blank)&&blank){
            NodusTensorDesc d{};
            if(nodus_tensor_describe(blank,&d)==NODUS_OK&&d.dtype==NODUS_DTYPE_U64&&d.rank==2&&
               d.shape[1]==kSlotWords&&d.shape[0])batches_.push_back(blank);
            else nodus_tensor_destroy(blank);
        }
    }
    std::vector<std::uint64_t> carrying;  // per batch in hand: whether any slot is filled
    for(const auto batch:batches_){
        NodusTensorDesc d{};
        bool filled=false;
        if(nodus_tensor_describe(batch,&d)==NODUS_OK){
            std::vector<std::uint64_t> words(static_cast<std::size_t>(d.shape[0])*kSlotWords);
            const auto bytes=static_cast<std::int64_t>(words.size()*sizeof(std::uint64_t));
            if(nodus_tensor_read(batch,0,words.data(),bytes)==bytes){
                fill_and_settle_locked(words);
                nodus_tensor_write(batch,0,words.data(),bytes);
                for(std::size_t s=0;s<words.size();s+=kSlotWords)filled=filled||words[s]!=kSlotNull;
            }
        }
        carrying.push_back(filled?1:0);
    }
    // One batch leaves on the Output row: the first that carries work, else (while work is out) an empty one to
    // bring the receipts back. Empty batches beyond that go back to the mint.
    std::size_t leave=batches_.size();
    for(std::size_t i=0;i<batches_.size()&&leave==batches_.size();++i)if(carrying[i])leave=i;
    if(leave==batches_.size()&&!batches_.empty()&&(batch_out||batched))leave=0;
    std::deque<std::uint64_t> kept;
    for(std::size_t i=0;i<batches_.size();++i){
        const auto batch=batches_[i];
        if(i==leave){
            bool sent=false;
            if(worker_targets_.empty())sent=raw_stack_push_abstract_tensor(stack,{batch});
            else if(context.row_ports&&context.row_ports->publish){
                const auto& ports=*context.row_ports;
                NodusTensorDesc desc{};
                if(nodus_tensor_describe(batch,&desc)==NODUS_OK){
                    std::vector<std::uint64_t> words(desc.shape[0]*kSlotWords);
                    const auto bytes=words.size()*sizeof(words[0]);
                    if(nodus_tensor_read(batch,0,words.data(),bytes)==bytes){
                        for(std::size_t offset=0;offset<worker_targets_.size()&&!sent;++offset){
                            const auto route=(next_worker_+offset)%worker_targets_.size();
                            const auto target=worker_targets_[route];
                            if(law_target(target))continue;
                            bool needed=target==kCpuTarget || remote_target(target)
                                ? std::any_of(sent_at_.begin(),sent_at_.end(),[target](const auto& job){return job.second.target==target;})
                                : target<=inflight_by_device_.size()&&inflight_by_device_[target-1];
                            for(std::size_t s=0;s<words.size()&&!needed;s+=kSlotWords)
                                needed=words[s]==kSlotWork&&words[s+6]==target;
                            if(needed&&ports.publish(ports.host,static_cast<int32_t>(route+2),&batch,sizeof(batch))){
                                sent=true;
                                if (nodus::video_profile::enabled())
                                    for(std::size_t s=0;s<words.size();s+=kSlotWords)
                                        if(words[s]==kSlotWork && words[s+6]==target)
                                            nodus::video_profile::mark("dispatch",words[s+4],words[s+1]);
                                next_worker_=(route+1)%worker_targets_.size();
                            }
                        }
                    }
                }
            }
            if(!sent)kept.push_back(batch);
            continue;
        }
        if(!carrying[i]&&context.row_ports&&context.row_ports->publish&&
           context.row_ports->publish(context.row_ports->host,1,&batch,sizeof(batch)))continue;
        kept.push_back(batch);
    }
    batches_=std::move(kept);
    // Work out for 5 s with no receipt is said once (its id, target, program, and the batches this row holds), so a
    // stalled worker shows where it stalls.
    for(const auto& [id,packet]:outstanding_){
        const auto at=sent_at_.find(id);
        if(at==sent_at_.end()||std::chrono::steady_clock::now()-at->second.when<std::chrono::seconds(5)||
           !said_late_.insert(id).second)continue;
        std::fprintf(stderr,"[tensor library] work %llu (card %llu, target %llu, program %llu) out 5 s with no receipt; "
                     "%zu batches held, %zu queued, %zu outstanding\n",static_cast<unsigned long long>(id),
                     static_cast<unsigned long long>(packet[0]),static_cast<unsigned long long>(at->second.target),
                     static_cast<unsigned long long>(packet[6]),batches_.size(),work_queue_.size(),outstanding_.size());
    }
    if(context.row_ports&&context.row_ports->publish)
        while(!settled_.empty()&&context.row_ports->publish(context.row_ports->host,settled_pin(),
                                                            settled_.front().data(),sizeof(Settled)))
            settled_.pop_front();
    if(context.row_ports && context.row_ports->publish) {
        int32_t pin=settled_pin()+1+static_cast<int32_t>(order_ports_.size());
        for(const auto& [order,name]:order_replies_) {
            auto& waiting=order_settled_[order];
            while(!waiting.empty() && context.row_ports->publish(context.row_ports->host,pin,waiting.front().data(),sizeof(Settled)))
                waiting.pop_front();
            ++pin;
        }
    }    if(settled_.size()>4096)settled_.erase(settled_.begin(),settled_.end()-4096);  // nobody is listening
    // What the answers of this run changed in the library's knowledge of its workers, for whoever reads it.
    if(context.row_ports && context.row_ports->publish && workers_pin()>=0)
        while(!told_.empty() && context.row_ports->publish(context.row_ports->host,workers_pin(),&told_.front(),sizeof(WorkerState)))
            told_.pop_front();
    context.succeeded=true;
    return true;
}

void TensorStateLibraryTool::execute_stack(ToolStackContext& context) {
    context.succeeded=false;
    if(!context.stack.raw)return;
    if(cycle_step(context))return;
    auto& stack=*context.stack.raw;
    nodus::tensors::AbstractTensorHandle payload{},control{};
    if(!raw_stack_pop_abstract_tensor(stack,payload))return;
    if(!raw_stack_pop_abstract_tensor(stack,control)){
        raw_stack_push_abstract_tensor(stack,payload);return;
    }
    std::array<std::uint64_t,kRequestWords> request{};
    NodusTensorDesc desc{};
    Result result=Result::Invalid;
    std::array<std::uint64_t,kReceiptWords> receipt{};
    if(nodus_tensor_describe(control.id,&desc)==NODUS_OK&&
       desc.dtype==NODUS_DTYPE_U64&&desc.rank==1&&
       desc.shape[0]==kRequestWords&&
       nodus_tensor_read(control.id,0,request.data(),sizeof(request))==sizeof(request)){
        receipt[2]=request[3];
        std::lock_guard<std::mutex> lock(mutex_);
        result=handle(request,payload.id,receipt);
    }
    receipt[0]=static_cast<std::uint64_t>(result);
    receipt[1]=request[1];
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if(library_){
            const auto stats=library_->stats();
            receipt[3]=stats.ram_bytes;receipt[4]=stats.ram_budget_bytes;
            receipt[5]=stats.vram.size();
            for(std::size_t i=0;i<stats.vram.size()&&i<3;i++){
                receipt[6+i*5]=stats.vram[i].budget_bytes;
                receipt[7+i*5]=stats.vram[i].resident_bytes;
                receipt[8+i*5]=stats.vram[i].evicted;
                receipt[9+i*5]=stats.vram[i].reused;
                receipt[10+i*5]=stats.vram[i].saved;
                receipt[26+i]=stats.vram[i].restored;
                receipt[29+i]=stats.vram[i].pinned_bytes;
            }
        }
    }
    const std::uint64_t shape[1]={kReceiptWords};
    const auto output=nodus_tensor_create(NODUS_DTYPE_U64,1,shape);
    if(!output||nodus_tensor_write(output,0,receipt.data(),sizeof(receipt))!=sizeof(receipt)||
       !raw_stack_push_abstract_tensor(stack,{output})){
        if(output)nodus_tensor_destroy(output);
        raw_stack_push_abstract_tensor(stack,control);
        raw_stack_push_abstract_tensor(stack,payload);
        return;
    }
    context.succeeded=true;
}

TensorStateLibraryTool::GpuLoan TensorStateLibraryTool::borrow_gpu(
    std::uint64_t card,std::uint64_t address,std::size_t device,bool writable){
    return borrow_gpu_region(card,address,device,0,0,writable);
}
TensorStateLibraryTool::GpuLoan TensorStateLibraryTool::borrow_gpu_region(
    std::uint64_t card,std::uint64_t address,std::size_t device,std::size_t offset,std::size_t span,bool writable,
    std::size_t resident_first,std::size_t resident_bytes){
    std::uint64_t bytes=0,charge=0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto client=cards_.find(card);
        auto owner=address_card_.find(address);
        if(!library_||client==cards_.end()||owner==address_card_.end()||
           owner->second!=card||device>=client->second.gpu_quota.size())return {};
        bytes=address_bytes_[address];
        if(!span && !offset)span=bytes;
        if(!span || offset>bytes || span>bytes-offset)return {};
        const auto available=client->second.gpu_quota[device]-
            client->second.gpu_pinned[device]-client->second.gpu_leased[device];
        const bool pinned=pins_.contains({address,device});
        if(!resident_bytes){
            const auto resident=library_->resident_range(address,device);
            if(resident.first<=offset && resident.second>=offset+span && resident.second>resident.first){
                resident_first=resident.first;resident_bytes=resident.second-resident.first;
            }else{
                resident_first=pinned || bytes<=available?0:offset;
                resident_bytes=pinned || bytes<=available?bytes:span;
            }
        }
        if(resident_first>offset || resident_first>bytes || resident_bytes>bytes-resident_first ||
           offset-resident_first>resident_bytes || span>resident_bytes-(offset-resident_first))return {};
        charge=pinned?0:resident_bytes;
        if(charge>available)return {};
        client->second.gpu_leased[device]+=charge;
        ++inflight_gpu_loans_;
    }
    auto lease=library_->lease_gpu_region(address,device,offset,span,writable,resident_first,resident_bytes);
    if(!lease){
        std::lock_guard<std::mutex> lock(mutex_);
        cards_.at(card).gpu_leased[device]-=charge;
        --inflight_gpu_loans_;
        return {};
    }
    return GpuLoan(this,card,device,charge,std::move(lease));
}
TensorStateLibraryTool::CpuLoan TensorStateLibraryTool::borrow_cpu(
    std::uint64_t card,std::uint64_t address,bool writable){
    return borrow_cpu_region(card,address,0,0,writable,false);
}
TensorStateLibraryTool::CpuLoan TensorStateLibraryTool::borrow_cpu_region(
    std::uint64_t card,std::uint64_t address,std::size_t offset,std::size_t bytes,bool writable,bool preserve_resident){
    return borrow_cpu_region(card,address,offset,bytes,writable,preserve_resident,false);
}
TensorStateLibraryTool::CpuLoan TensorStateLibraryTool::borrow_cpu_region(
    std::uint64_t card,std::uint64_t address,std::size_t offset,std::size_t bytes,bool writable,bool preserve_resident,
        bool require_host_current){
    std::lock_guard<std::mutex> lock(mutex_);
    const auto owner=address_card_.find(address);
    if(!library_||!cards_.count(card)||owner==address_card_.end()||
       owner->second!=card)return {};
    return CpuLoan(library_->lease_cpu_region(address,offset,bytes,writable,preserve_resident,{},require_host_current));
}
TensorStateLibraryTool::OpenGLBank::OpenGLBank(TensorStateLibraryTool& library,std::uint64_t card,std::size_t device,
        const gp_gl_compute_context& context,const gp_mem_backend_opengl_limits& limits)
    :library_(library),card_(card),device_(device),reserved_(limits.max_total_bytes),
     owner_(gp_mem_backend_create_opengl(&context,&limits),gp_mem_backend_release){
    if(!owner_)throw std::runtime_error(gp_mem_backend_opengl_last_error());
    std::lock_guard lock(library_.mutex_);
    const auto account=library_.cards_.find(card_);
    if(account==library_.cards_.end()||device_>=account->second.gpu_quota.size())
        throw std::runtime_error("OpenGL worker is absent from the Tensor State Library card");
    auto& entry=account->second;
    if(reserved_>entry.gpu_quota[device_]-entry.gpu_pinned[device_]-entry.gpu_leased[device_])
        throw std::runtime_error("OpenGL worker exceeds its Tensor State Library GPU reservation");
    entry.gpu_pinned[device_]+=reserved_;
}
TensorStateLibraryTool::OpenGLBank::~OpenGLBank(){
    buffers_.clear();
    if(reported_resident_) library_.resident_gl_banks_.fetch_sub(1, std::memory_order_relaxed);
    owner_.reset();
    std::lock_guard lock(library_.mutex_);
    library_.cards_.at(card_).gpu_pinned[device_]-=reserved_;
}
gp_gl_storage_binding TensorStateLibraryTool::OpenGLBank::view(std::uint64_t address){
    return view(address,0,0);
}
gp_gl_storage_binding TensorStateLibraryTool::OpenGLBank::view(
        std::uint64_t address,std::size_t offset,std::size_t bytes){
    return view(address,offset,bytes,0,0);
}
gp_gl_storage_binding TensorStateLibraryTool::OpenGLBank::view(
        std::uint64_t address,std::size_t offset,std::size_t bytes,
        std::size_t resident_first,std::size_t resident_bytes){
    const bool specified=resident_bytes!=0;
    if(const auto found=buffers_.find(address);found!=buffers_.end() && found->second.buffer){
        const auto& resident=found->second;
        if(!bytes && !offset)bytes=resident.state_bytes;
        if((!resident_bytes || (resident_first==resident.first && resident_bytes==resident.bytes)) &&
           offset>=resident.first && offset-resident.first<=resident.bytes &&
           bytes && bytes<=resident.bytes-(offset-resident.first)){
            gp_gl_storage_binding result{};
            if(!gp_mem_backend_opengl_storage_view(resident.buffer.get(),0,offset-resident.first,bytes,&result))
                throw std::runtime_error(gp_mem_backend_opengl_last_error());
            return result;
        }
    }
    const auto spec=library_.describe_state(card_,address);
    if(!spec)throw std::runtime_error("Cannot describe OpenGL input from the Tensor State Library");
    std::size_t state_bytes=nodus::tensors::tensor_dtype_size_bytes(spec->dtype);
    for(const auto dimension:spec->shape) {
        if(!dimension || state_bytes>SIZE_MAX/dimension)throw std::runtime_error("Invalid OpenGL input extent");
        state_bytes*=dimension;
    }
    if(!bytes && !offset)bytes=state_bytes;
    if(!bytes || offset>state_bytes || bytes>state_bytes-offset)
        throw std::runtime_error("OpenGL input slice exceeds the held state");
    if(!resident_bytes){
        resident_first=state_bytes<=reserved_?0:offset;
        resident_bytes=state_bytes<=reserved_?state_bytes:bytes;
    }
    if(resident_first>offset || resident_first>state_bytes ||
       resident_bytes>state_bytes-resident_first ||
       offset-resident_first>resident_bytes || bytes>resident_bytes-(offset-resident_first))
        throw std::runtime_error("OpenGL resident allocation does not contain the requested slice");
    auto& resident=buffers_[address];
    if(!resident.buffer || (specified && (resident_first!=resident.first || resident_bytes!=resident.bytes)) || offset<resident.first ||
       offset-resident.first>resident.bytes || bytes>resident.bytes-(offset-resident.first)){
        const auto source=library_.borrow_cpu_region(card_,address,resident_first,resident_bytes,false,true,true);
        if(!source)throw std::runtime_error("OpenGL source range requires CPU-authoritative producer data");
        resident.buffer.reset();
        const auto* backend=gp_mem_backend_get_vtable(owner_.get());
        resident.buffer=Buffer(backend->alloc(owner_.get(),resident_bytes,0),gp_mem_backend_release);
        if(!resident.buffer || !backend->copy_to_backend(resident.buffer.get(),0,
                source.data(),resident_bytes))
            throw std::runtime_error(gp_mem_backend_opengl_last_error());
        resident.first=resident_first;
        resident.bytes=resident_bytes;
        resident.state_bytes=state_bytes;
        if(!reported_resident_){
            reported_resident_ = true;
            library_.resident_gl_banks_.fetch_add(1, std::memory_order_relaxed);
        }
    }
    gp_gl_storage_binding result{};
    if(!gp_mem_backend_opengl_storage_view(resident.buffer.get(),0,offset-resident.first,bytes,&result))
        throw std::runtime_error(gp_mem_backend_opengl_last_error());
    return result;
}
void TensorStateLibraryTool::OpenGLBank::copy_slice(
        std::uint64_t address,std::span<const VulkanStateBank::Range> ranges){
    const auto found=buffers_.find(address);
    if(found==buffers_.end() || !found->second.buffer)return;
    auto& resident=found->second;
    const auto* backend=gp_mem_backend_get_vtable(resident.buffer.get());
    for(const auto& range:ranges){
        if(range.first>=range.second || range.second>resident.state_bytes)
            throw std::runtime_error("OpenGL slice exceeds the held state");
        const auto first=std::max(range.first,resident.first);
        const auto last=std::min(range.second,resident.first+resident.bytes);
        if(first>=last)continue;
        const auto source=library_.borrow_cpu_region(card_,address,first,last-first,false,true,true);
        if(!source)throw std::runtime_error("OpenGL patch requires CPU-authoritative producer data");
        if(!backend->copy_to_backend(resident.buffer.get(),first-resident.first,source.data(),last-first))
            throw std::runtime_error(gp_mem_backend_opengl_last_error());
    }
}
void TensorStateLibraryTool::OpenGLBank::update(std::uint64_t address,std::size_t offset,
                                               std::span<const std::byte> changed){
    if(changed.empty())return;
    {
        auto region=library_.borrow_cpu_region(card_,address,offset,changed.size(),true,true,true);
        if(!region)throw std::runtime_error("OpenGL state update exceeds its resident input");
        std::memcpy(region.data(),changed.data(),changed.size());
    }
    const VulkanStateBank::Range range{offset,offset+changed.size()};
    copy_slice(address,std::span(&range,1));
}
std::optional<TensorStateLibrary::Spec> TensorStateLibraryTool::describe_state(
    std::uint64_t card,std::uint64_t address) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto owner=address_card_.find(address);
    if(!library_||!cards_.count(card)||owner==address_card_.end()||
       owner->second!=card)return {};
    return library_->describe(address);
}
std::uint64_t TensorStateLibraryTool::resident_bytes(
    std::uint64_t card,std::uint64_t address,std::size_t device) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto owner=address_card_.find(address);
    if(!library_||!cards_.count(card)||owner==address_card_.end()||
       owner->second!=card)return 0;
    return library_->resident_bytes(address,device);
}
void TensorStateLibraryTool::release_gpu_loan(
    std::uint64_t card,std::size_t device,std::uint64_t bytes,
    TensorStateLibrary::GpuLease& lease) noexcept {
    lease.reset();
    std::lock_guard<std::mutex> lock(mutex_);
    auto it=cards_.find(card);
    if(it!=cards_.end()&&device<it->second.gpu_leased.size())
        it->second.gpu_leased[device]-=bytes;
    --inflight_gpu_loans_;
}
void TensorStateLibraryTool::GpuLoan::reset() noexcept {
    if(owner_)owner_->release_gpu_loan(card_,device_,bytes_,lease_);
    owner_=nullptr;
}
std::optional<OpenGLDeviceIdentity> TensorStateLibraryTool::device_identity(std::uint64_t target) const {
    std::lock_guard lock(mutex_);
    if(!target || target>device_identities_.size())return {};
    return device_identities_[std::size_t(target-1)];
}
std::size_t TensorStateLibraryTool::device_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return library_?library_->device_count():0;
}

} // namespace nodus::gpu

extern "C" NODUS_PLUGIN_EXPORT ITool* NODUS_PLUGIN_FACTORY_NAME() { return new nodus::gpu::TensorStateLibraryTool(); }
extern "C" NODUS_PLUGIN_EXPORT void NODUS_PLUGIN_DESTROY_NAME(ITool* tool) { delete tool; }
extern "C" NODUS_PLUGIN_EXPORT const char* NODUS_PLUGIN_SOURCE_NAME() { return __FILE__; }

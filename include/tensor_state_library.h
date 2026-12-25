#pragma once
// Addressed tensor state shared by CPU rows and a device-local Vulkan bank.
// A row leases at a job boundary; no lock is taken in its numerical loop.
#include "vulkan_state_bank.h"
#include "common/tensors/abstraction/tensor_types.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nodus::gpu {

class TensorStateLibrary {
public:
    using Buffer = std::unique_ptr<void, decltype(&gp_mem_backend_release)>;
    struct Spec {
        std::vector<std::uint64_t> shape;
        nodus::tensors::TensorDType dtype = nodus::tensors::TensorDType::Unknown;
    };
    struct Stats {
        std::uint64_t ram_bytes = 0, ram_budget_bytes = 0;
        std::vector<VulkanStateBank::Stats> vram;
    };

    class CpuLease {
    public:
        CpuLease() = default;
        CpuLease(TensorStateLibrary* owner, std::uint64_t address, void* data,
                 std::size_t bytes, bool writable, std::size_t offset,
                 bool preserve_resident,std::vector<VulkanStateBank::Range> write_ranges) noexcept
            : owner_(owner), address_(address), data_(data), bytes_(bytes),
              writable_(writable),offset_(offset),preserve_resident_(preserve_resident),write_ranges_(std::move(write_ranges)) {}
        CpuLease(const CpuLease&) = delete;
        CpuLease& operator=(const CpuLease&) = delete;
        CpuLease(CpuLease&& other) noexcept { *this = std::move(other); }
        CpuLease& operator=(CpuLease&& other) noexcept {
            if (this != &other) {
                reset();
                owner_ = std::exchange(other.owner_, nullptr);
                address_ = other.address_;
                data_ = std::exchange(other.data_, nullptr);
                bytes_ = other.bytes_;
                writable_ = other.writable_;
                offset_=other.offset_;
                preserve_resident_=other.preserve_resident_;
                write_ranges_=std::move(other.write_ranges_);
            }
            return *this;
        }
        ~CpuLease() { reset(); }
        void* data() const noexcept { return data_; }
        std::size_t bytes() const noexcept { return bytes_; }
        explicit operator bool() const noexcept { return data_ != nullptr; }
        void reset() noexcept {
            commit();
        }
        bool commit() noexcept {
            const bool result=!owner_ || owner_->release_cpu(address_, writable_,offset_,bytes_,preserve_resident_,write_ranges_);
            owner_ = nullptr;
            data_ = nullptr;
            return result;
        }
    private:
        TensorStateLibrary* owner_ = nullptr;
        std::uint64_t address_ = 0;
        void* data_ = nullptr;
        std::size_t bytes_ = 0;
        bool writable_ = false;
        std::size_t offset_=0;
        bool preserve_resident_=false;
        std::vector<VulkanStateBank::Range> write_ranges_;
    };

    class GpuLease {
    public:
        GpuLease() = default;
        GpuLease(TensorStateLibrary* owner, std::uint64_t address,
                 std::size_t device,
                 VulkanStateBank::Lease lease) noexcept
            : owner_(owner), address_(address), device_(device),
              lease_(std::move(lease)) {}
        GpuLease(const GpuLease&) = delete;
        GpuLease& operator=(const GpuLease&) = delete;
        GpuLease(GpuLease&& other) noexcept { *this = std::move(other); }
        GpuLease& operator=(GpuLease&& other) noexcept {
            if (this != &other) {
                reset();
                owner_ = std::exchange(other.owner_, nullptr);
                address_ = other.address_;
                device_ = other.device_;
                lease_ = std::move(other.lease_);
            }
            return *this;
        }
        ~GpuLease() { reset(); }
        void* handle() const noexcept { return lease_.handle(); }
        std::size_t bytes() const noexcept { return lease_.bytes(); }
        std::size_t offset() const noexcept {return lease_.offset();}
        std::size_t resident_origin() const noexcept {return lease_.resident_origin();}
        explicit operator bool() const noexcept { return static_cast<bool>(lease_); }
        void reset() noexcept {
            if (owner_) owner_->release_gpu(address_, device_, lease_);
            owner_ = nullptr;
        }
    private:
        TensorStateLibrary* owner_ = nullptr;
        std::uint64_t address_ = 0;
        std::size_t device_ = 0;
        VulkanStateBank::Lease lease_;
    };

    struct Device {
        gp_mem_backend_handle_t context = nullptr;
        std::uint64_t budget_bytes = 0;
    };
    TensorStateLibrary(std::vector<Device> devices,
                       std::uint64_t ram_budget_bytes)
        : ram_budget_bytes_(ram_budget_bytes) {
        for (const auto& device : devices) {
            banks_.push_back(std::make_unique<VulkanStateBank>(
                device.context, device.budget_bytes));
            bank_mutexes_.push_back(std::make_unique<std::mutex>());
        }
    }
    TensorStateLibrary(gp_mem_backend_handle_t vulkan_context,
                       std::uint64_t ram_budget_bytes,
                       std::uint64_t vram_budget_bytes)
        : TensorStateLibrary({Device{vulkan_context, vram_budget_bytes}},
                             ram_budget_bytes) {}
    TensorStateLibrary(const TensorStateLibrary&) = delete;
    TensorStateLibrary& operator=(const TensorStateLibrary&) = delete;

    bool add(std::uint64_t address, Spec spec, const void* initial = nullptr) {
        const auto element_bytes = nodus::tensors::tensor_dtype_size_bytes(spec.dtype);
        if (!address || !element_bytes || spec.shape.empty()) return false;
        std::size_t count = 1;
        for (const auto extent : spec.shape) {
            if (!extent || extent > std::numeric_limits<std::size_t>::max() / count)
                return false;
            count *= static_cast<std::size_t>(extent);
        }
        if (count > std::numeric_limits<std::size_t>::max() /
                         element_bytes) return false;
        const std::size_t bytes = count * element_bytes;
        std::lock_guard<std::mutex> lock(mutex_);
        if (entries_.count(address) || bytes > ram_budget_bytes_ - ram_bytes_)
            return false;
        Buffer host(gp_mem_backend_create_host(bytes), &gp_mem_backend_release);
        if (!host) return false;
        if (initial) {
            const auto* vt = gp_mem_backend_get_vtable(host.get());
            if (!vt || !vt->copy_to_backend ||
                !vt->copy_to_backend(host.get(), 0, initial, bytes)) return false;
        }
        std::size_t added = 0;
        for (std::size_t i = 0; i < banks_.size(); ++i) {
            std::lock_guard<std::mutex> bank_lock(*bank_mutexes_[i]);
            if (!banks_[i]->add(address, bytes, host.get())) {
                for (std::size_t undo = 0; undo < added; ++undo) {
                    std::lock_guard<std::mutex> undo_lock(*bank_mutexes_[undo]);
                    banks_[undo]->remove(address);
                }
                return false;
            }
            ++added;
        }
        entries_.emplace(address, Entry{std::move(spec), bytes, std::move(host)});
        ram_bytes_ += bytes;
        return true;
    }

    CpuLease lease_cpu(std::uint64_t address, bool writable = false) {
        return lease_cpu_region(address,0,0,writable,false);
    }
    CpuLease lease_cpu_region(std::uint64_t address,std::size_t offset,std::size_t bytes,bool writable=false,
                              bool preserve_resident=true,std::vector<VulkanStateBank::Range> write_ranges={},
                              bool require_host_current=false) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = entries_.find(address);
        if (it == entries_.end() || it->second.leased) return {};
        auto& entry=it->second;
        // Producer-owned source ranges may be read without a GPU readback.
        // Existing generic loans retain their established flush semantics.
        if(require_host_current && entry.latest_gpu>=0)return {};
        if (!bytes && !offset)bytes=entry.bytes;
        if (!bytes || offset>entry.bytes || bytes>entry.bytes-offset)return {};
        for(const auto& range:write_ranges)
            if(range.first<offset || range.first>=range.second || range.second>offset+bytes)return {};
        if(std::any_of(entry.readers.begin(),entry.readers.end(),[&](const auto& reader){
            if(write_ranges.empty())return reader.first<offset+bytes && offset<reader.last;
            return std::any_of(write_ranges.begin(),write_ranges.end(),[&](const auto& range){
                return reader.first<range.second && range.first<reader.last;
            });
        }) || !flush_latest(address,entry))return {};
        void* data = gp_mem_backend_map(it->second.host.get());
        if (!data) return {};
        it->second.leased = true;
        return CpuLease(this,address,static_cast<std::byte*>(data)+offset,bytes,writable,offset,
                        preserve_resident,std::move(write_ranges));
    }

    GpuLease lease_gpu(std::uint64_t address, std::size_t device,
                       bool writable = false) {
        return lease_gpu_region(address, device, 0, 0, writable);
    }

    // A read-only view of the resident allocation. The handle retains its
    // original extent and the caller binds offset/bytes for its work order.
    GpuLease lease_gpu_region(std::uint64_t address, std::size_t device,
                              std::size_t offset, std::size_t bytes,
                              bool writable = false,std::size_t resident_first=0,std::size_t resident_bytes=0) {
        std::unique_lock<std::mutex> lock(mutex_);
        auto it = entries_.find(address);
        if (it == entries_.end() || it->second.leased || device >= banks_.size() ||
            (writable && !it->second.readers.empty())) return {};
        if (!bytes && !offset) bytes = it->second.bytes;
        if (!bytes || offset > it->second.bytes || bytes > it->second.bytes - offset ||
            (writable && (offset || bytes != it->second.bytes))) return {};
        if (it->second.latest_gpu >= 0 &&
            it->second.latest_gpu != static_cast<std::int64_t>(device)) {
            if (!flush_latest(address, it->second)) return {};
        }
        if (writable) it->second.leased = true;
        else it->second.readers.push_back({device,offset,offset+bytes});
        lock.unlock();
        VulkanStateBank::Lease lease;
        {
            std::lock_guard<std::mutex> bank_lock(*bank_mutexes_[device]);
            lease = banks_[device]->lease_region(address,offset,bytes,writable,resident_first,resident_bytes);
        }
        lock.lock();
        it = entries_.find(address);
        if (it == entries_.end()) return {};
        if (!lease) {
            if (writable) it->second.leased = false;
            else {
                const auto found=std::find_if(it->second.readers.begin(),it->second.readers.end(),[&](const auto& reader){
                    return reader.device==device && reader.first==offset && reader.last==offset+bytes;
                });
                if(found!=it->second.readers.end())it->second.readers.erase(found);
            }
            return {};
        }
        it->second.gpu_writable = writable;
        return GpuLease(this, address, device, std::move(lease));
    }

    // Writes originating from a producer update the held extent in place.
    // The existing bank allocations receive only the changed slice.
    bool write_region(std::uint64_t address, std::size_t offset,
                      const void* data, std::size_t bytes) {
        if (!data || !bytes) return false;
        auto region=lease_cpu_region(address,offset,bytes,true);
        if (!region) return false;
        std::memcpy(region.data(),data,bytes);
        return region.commit();
    }

    // Scatter the filter's packed values by their original global linear
    // indices. One value may be an entire vertex/placement row. Adjacent
    // destinations are coalesced for both copying and residency invalidation.
    bool scatter(std::uint64_t address,const std::uint64_t* indices,std::size_t count,
                 const void* values,std::size_t value_bytes) {
        if(!indices || !values || !count || !value_bytes ||
           count>std::numeric_limits<std::size_t>::max()/value_bytes)return false;
        std::vector<std::pair<std::size_t,std::size_t>> order;
        order.reserve(count);
        for(std::size_t i=0;i<count;++i){
            if(indices[i]>(std::numeric_limits<std::size_t>::max()-value_bytes)/value_bytes)return false;
            order.emplace_back(static_cast<std::size_t>(indices[i])*value_bytes,i*value_bytes);
        }
        std::stable_sort(order.begin(),order.end(),[](const auto& a,const auto& b){return a.first<b.first;});
        std::vector<std::pair<std::size_t,std::size_t>> unique;
        unique.reserve(order.size());
        for(const auto& item:order){
            if(!unique.empty() && unique.back().first==item.first)unique.back()=item;
            else unique.push_back(item);
        }
        std::vector<VulkanStateBank::Range> ranges;
        for(const auto& item:unique){
            if(!ranges.empty() && ranges.back().second==item.first)ranges.back().second+=value_bytes;
            else ranges.emplace_back(item.first,item.first+value_bytes);
        }
        auto loan=lease_cpu_region(address,0,0,true,true,std::move(ranges));
        if(!loan)return false;
        const auto* source=static_cast<const std::byte*>(values);
        auto* destination=static_cast<std::byte*>(loan.data());
        for(std::size_t i=0;i<unique.size();){
            const auto [target,from]=unique[i++];
            std::size_t bytes=value_bytes;
            while(i<unique.size() && unique[i].first==target+bytes && unique[i].second==from+bytes){
                bytes+=value_bytes;
                ++i;
            }
            std::memcpy(destination+target,source+from,bytes);
        }
        return loan.commit();
    }
    bool set_gpu_pin(std::uint64_t address, std::size_t device, bool pinned) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = entries_.find(address);
        if (it == entries_.end() || it->second.leased || !it->second.readers.empty() || device >= banks_.size())
            return false;
        if (pinned && it->second.latest_gpu >= 0 &&
            it->second.latest_gpu != static_cast<std::int64_t>(device) &&
            !flush_latest(address, it->second)) return false;
        std::lock_guard<std::mutex> bank_lock(*bank_mutexes_[device]);
        return banks_[device]->set_pin(address, pinned);
    }
    bool remove(std::uint64_t address) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = entries_.find(address);
        if (it == entries_.end() || it->second.leased || !it->second.readers.empty() ||
            !flush_latest(address, it->second)) return false;
        for (std::size_t i = 0; i < banks_.size(); ++i) {
            std::lock_guard<std::mutex> bank_lock(*bank_mutexes_[i]);
            if (!banks_[i]->remove(address)) return false;
        }
        ram_bytes_ -= it->second.bytes;
        entries_.erase(it);
        return true;
    }

    bool flush_all() {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& [address, entry] : entries_)
            if (entry.leased || !entry.readers.empty() || !flush_latest(address, entry)) return false;
        return true;
    }

    std::size_t device_count() const noexcept { return banks_.size(); }

    std::size_t resident_bytes(std::uint64_t address,std::size_t device) const {
        const auto range=resident_range(address,device);
        return range.second-range.first;
    }
    VulkanStateBank::Range resident_range(std::uint64_t address,std::size_t device) const {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found=entries_.find(address);
        if(device>=banks_.size() || found==entries_.end() ||
           (found->second.latest_gpu>=0 &&
            found->second.latest_gpu!=static_cast<std::int64_t>(device)))
            return {}; // a newer writer on another device requires a transfer
        std::lock_guard<std::mutex> bank_lock(*bank_mutexes_[device]);
        return banks_[device]->resident_range(address);
    }

    Stats stats() const {
        std::lock_guard<std::mutex> lock(mutex_);
        Stats result{ram_bytes_, ram_budget_bytes_, {}};
        for (std::size_t i = 0; i < banks_.size(); ++i) {
            std::lock_guard<std::mutex> bank_lock(*bank_mutexes_[i]);
            result.vram.push_back(banks_[i]->stats());
        }
        return result;
    }

    std::optional<Spec> describe(std::uint64_t address) const {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found=entries_.find(address);
        if(found==entries_.end())return {};
        return found->second.spec;
    }

private:
    struct Entry {
        Spec spec;
        std::size_t bytes;
        Buffer host{nullptr, &gp_mem_backend_release};
        bool leased = false;
        bool gpu_writable = false;
        std::int64_t latest_gpu = -1;
        struct Reader { std::size_t device,first,last; };
        std::vector<Reader> readers;
        Entry(Spec value, std::size_t size, Buffer home)
            : spec(std::move(value)), bytes(size), host(std::move(home)) {}
    };
    bool release_cpu(std::uint64_t address, bool writable,std::size_t offset,std::size_t bytes,bool preserve_resident,
                     const std::vector<VulkanStateBank::Range>& write_ranges) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = entries_.find(address);
        if (it == entries_.end()) return false;
        gp_mem_backend_unmap(it->second.host.get());
        bool success=true;
        if (writable) {
            const VulkanStateBank::Range range{offset,offset+bytes};
            const auto* ranges=write_ranges.empty()?&range:write_ranges.data();
            const auto count=write_ranges.empty()?std::size_t{1}:write_ranges.size();
            for (std::size_t i = 0; i < banks_.size(); ++i) {
                std::lock_guard<std::mutex> bank_lock(*bank_mutexes_[i]);
                if(!preserve_resident && !offset && bytes==it->second.bytes)success&=banks_[i]->invalidate(address);
                else if(!banks_[i]->update_ranges(address,ranges,count)){
                    banks_[i]->invalidate(address);
                    success=false;
                }
            }
            it->second.latest_gpu = -1;
        }
        it->second.leased = false;
        return success;
    }
    void release_gpu(std::uint64_t address, std::size_t device,
                     VulkanStateBank::Lease& lease) noexcept {
        std::lock_guard<std::mutex> lock(mutex_);
        {
            std::lock_guard<std::mutex> bank_lock(*bank_mutexes_[device]);
            lease.reset();
        }
        auto it = entries_.find(address);
        if (it != entries_.end()) {
            if (it->second.gpu_writable) {
                it->second.latest_gpu = static_cast<std::int64_t>(device);
                for (std::size_t i = 0; i < banks_.size(); ++i)
                    if (i != device) {
                        std::lock_guard<std::mutex> bank_lock(*bank_mutexes_[i]);
                        banks_[i]->invalidate(address);
                    }
                it->second.leased = false;
                it->second.gpu_writable = false;
            } else {
                const auto found=std::find_if(it->second.readers.begin(),it->second.readers.end(),[&](const auto& reader){
                    return reader.device==device;
                });
                if(found!=it->second.readers.end())it->second.readers.erase(found);
            }
        }
    }

    bool flush_latest(std::uint64_t address, Entry& entry) {
        if (entry.latest_gpu < 0) return true;
        const auto device=static_cast<std::size_t>(entry.latest_gpu);
        std::lock_guard<std::mutex> bank_lock(*bank_mutexes_[device]);
        if (!banks_[device]->flush(address))
            return false;
        entry.latest_gpu = -1;
        return true;
    }

    mutable std::mutex mutex_;
    std::vector<std::unique_ptr<VulkanStateBank>> banks_;
    std::vector<std::unique_ptr<std::mutex>> bank_mutexes_;
    std::uint64_t ram_budget_bytes_, ram_bytes_ = 0;
    std::unordered_map<std::uint64_t, Entry> entries_;
};

} // namespace nodus::gpu

#pragma once
#include "pather_signals.h"
#include "walk_world.h"
#include "common/tensors/abstraction/tensor_abi.h"

namespace studio::navigation {
struct FpsRouteLeg {
    JourneyHeader plan;
    std::vector<Vec> spline;
};

// A route arrives whole or as one blocked leg. The wire owns the tensor.
inline std::uint64_t pack_fps_route(const std::vector<FpsRouteLeg>& legs, const PlayerJourneySeat* seat=nullptr) {
    const std::uint64_t count=legs.size();
    std::uint64_t size=sizeof(count);
    if (seat) size+=sizeof(*seat);
    for (const auto& leg:legs) size+=sizeof(JourneyHeader)+leg.spline.size()*sizeof(Vec);
    const auto handle=nodus_tensor_create(NODUS_DTYPE_U8,1,&size);
    if (!handle) return 0;
    std::uint64_t offset=0;
    const auto write=[&](const void* data,std::uint64_t bytes) {
        const auto sent=nodus_tensor_write(handle,offset,data,bytes);
        offset+=bytes;
        return sent==static_cast<std::int64_t>(bytes);
    };
    bool ok=(!seat || write(seat,sizeof(*seat))) && write(&count,sizeof(count));
    for (const auto& [plan,spline]:legs) {
        auto header=plan;
        header.count=spline.size();
        ok=ok && write(&header,sizeof(header)) && (spline.empty() || write(spline.data(),spline.size()*sizeof(Vec)));
    }
    if (ok) return handle;
    nodus_tensor_destroy(handle);
    return 0;
}

inline std::vector<FpsRouteLeg> take_fps_route(std::uint64_t handle,std::size_t bytes, PlayerJourneySeat* seat=nullptr) {
    NodusTensorDesc desc{};
    std::uint64_t offset=0,count{};
    const auto read=[&](void* data,std::uint64_t size) {
        if (size>desc.shape[0]-offset) return false;
        const auto got=nodus_tensor_read(handle,offset,data,size);
        offset+=size;
        return got==static_cast<std::int64_t>(size);
    };
    std::vector<FpsRouteLeg> legs;
    bool ok=bytes==sizeof(handle) && handle && nodus_tensor_describe(handle,&desc)==NODUS_OK &&
        desc.dtype==NODUS_DTYPE_U8 && desc.rank==1 && (!seat || read(seat,sizeof(*seat))) && read(&count,sizeof(count)) &&
        count>0 && count<=(desc.shape[0]-offset)/sizeof(JourneyHeader);
    for (std::uint64_t i=0;ok && i<count;++i) {
        FpsRouteLeg leg;
        ok=read(&leg.plan,sizeof(leg.plan)) && leg.plan.count<=(desc.shape[0]-offset)/sizeof(Vec);
        if (!ok) break;
        leg.spline.resize(static_cast<std::size_t>(leg.plan.count));
        ok=leg.spline.empty() || read(leg.spline.data(),leg.spline.size()*sizeof(Vec));
        if (ok) legs.push_back(std::move(leg));
    }
    if (handle) nodus_tensor_destroy(handle);
    if (!ok || offset!=desc.shape[0]) legs.clear();
    return legs;
}
}

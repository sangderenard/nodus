#pragma once
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

// Diagnostic only. The monotonic clock is common to the row DLLs and the host.
// Job keys are card/generation. Frame keys are existing tensor handles, whose
// lifetimes end at consumption. Never retain a tensor or add a graph message.
namespace nodus::video_profile {
inline bool enabled() {
    static const bool on=std::getenv("NODUS_VIDEO_PROFILE")!=nullptr;
    return on;
}
inline void mark(const char* event,std::uint64_t key,std::uint64_t value=0) {
    if (!enabled()) return;
    const auto us=std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    std::fprintf(stderr,"[video path] %lld %s %llu %llu\n",static_cast<long long>(us),event,
                 static_cast<unsigned long long>(key),static_cast<unsigned long long>(value));
}
}

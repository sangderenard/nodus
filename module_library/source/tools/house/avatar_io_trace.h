#pragma once

#include "tool_api.h"
#include "walk_world.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace studio {

// A bounded startup trace for one avatar. Tick numbers are local to each canvas;
// the monotonic timestamp orders the transfer and unfuse records within a host.
class AvatarIoTrace {
public:
    bool first(std::string_view actor, const ToolRowPortAccess& ports) {
        static const char* selected = std::getenv("NODUS_AVATAR_IO_TRACE");
        if (!selected || actor != selected) return false;
        // Rows handed back from a fused unit use the original table's dispatcher again.
        const auto publish = ports.publish;
        const auto consume = ports.consume;
        if (publish != publish_ || consume != consume_) {
            publish_ = publish;
            consume_ = consume;
            count_ = 0;
        }
        if (count_ >= 64) return false;
        ++count_;
        return true;
    }

    static long long stamp() {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    static void map(const char* direction, const char* actor, uint64_t tick, double revision,
                    int64_t flags, int64_t room, bool accepted) {
        std::fprintf(stderr,
            "[avatar io] ns=%lld tick=%llu actor=%s %s map revision=%.0f flags=%lld room=%lld accepted=%d\n",
            stamp(), static_cast<unsigned long long>(tick), actor, direction, revision,
            static_cast<long long>(flags), static_cast<long long>(room), int(accepted));
    }

    static void pose(const char* direction, const char* actor, uint64_t tick,
                     const ActorWalkObservation& value, bool accepted) {
        std::fprintf(stderr,
            "[avatar io] ns=%lld tick=%llu actor=%s %s pose ticket=%lld room=%lld eye=%.6f,%.6f,%.6f accepted=%d\n",
            stamp(), static_cast<unsigned long long>(tick), actor, direction,
            static_cast<long long>(value.receipt.ticket), static_cast<long long>(value.room),
            value.eye[0], value.eye[1], value.eye[2], int(accepted));
    }

private:
    decltype(ToolRowPortAccess::publish) publish_{};
    decltype(ToolRowPortAccess::consume) consume_{};
    unsigned count_{};
};

}  // namespace studio

#pragma once
// The authored avatar game reward law's existing native CPU-row buffer ABI.
#include "projectile_batch.h"

namespace studio::machines {
struct AvatarRewardRequest {
    std::uint64_t ticket{};
    double alive{},confirmed_hits{},discount{},future_value{},hit_penalty{},hit_reward{},received_hits{},seconds{},survival_rate{};
    bool operator==(const AvatarRewardRequest&) const=default;
};
struct AvatarRewardResponse {
    AvatarRewardRequest request{};
    double step_reward{},training_target{};
};

// Reuse the existing FIFO/table column adapters and the law gate's
// batch_computed receipt. No reward arithmetic is performed in the adapter.
struct AvatarGameReward {
    using Order=AvatarRewardRequest;
    using Result=AvatarRewardResponse;
    static constexpr const char* input_id="avatar_reward_in";
    static constexpr const char* output_id="avatar_reward_out";
    static constexpr const char* input_pin="transition";
    static constexpr const char* output_pin="reward";
    static constexpr std::array<const char*,9> inputs{"alive","confirmed_hits","discount","future_value","hit_penalty",
        "hit_reward","received_hits","seconds","survival_rate"};
    static constexpr std::array<const char*,2> outputs{"step_reward","training_target"};
    static void fill(const projectile_batch::Fields& f,std::uint64_t width,std::uint64_t lane,const Order& o) {
        const std::array<double,9> values{o.alive,o.confirmed_hits,o.discount,o.future_value,o.hit_penalty,o.hit_reward,
            o.received_hits,o.seconds,o.survival_rate};
        for(std::size_t i=0;i<values.size();++i)f.value(inputs[i],width,lane)=values[i];
    }
    static Result read(const projectile_batch::Fields& f,std::uint64_t width,std::uint64_t lane,const Order& o) {
        return {o,f.value(outputs[0],width,lane),f.value(outputs[1],width,lane)};
    }
};
}

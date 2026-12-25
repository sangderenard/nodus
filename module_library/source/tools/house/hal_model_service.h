#pragma once
#include "row_settings.h"
#include <array>
#include <cstdint>

namespace studio::machines {
enum class HalModelOperation : std::uint32_t { load=1, unload=2 };
enum class HalModelState : std::uint32_t { stopped, loading, ready, unloading, failed };
struct HalModelOrder {
    std::uint64_t ticket{};
    HalModelOperation operation{};
    std::uint32_t reserved{};
    std::array<char,192> model{}; // filename relative to the HAL machine's model storage
};
struct HalModelStatus {
    std::uint64_t ticket{};
    HalModelState state{};
    std::int32_t exit_code{};
};
static_assert(sizeof(HalModelOrder)==208 && sizeof(HalModelStatus)==16);
struct HalModelSettings {
    std::string python, runner, llama, model_directory, state_directory, hermes_home, account, device;
    std::uint32_t port{11437}, context{8192};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w,house::magic("HMLS"),1) &&
            w(python)(runner)(llama)(model_directory)(state_directory)(hermes_home)(account)(device)(port)(context).ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        return house::open_settings(r,house::magic("HMLS"),1) &&
            r(python)(runner)(llama)(model_directory)(state_directory)(hermes_home)(account)(device)(port)(context).ok &&
            !python.empty() && !runner.empty() && !llama.empty() && !model_directory.empty() &&
            !state_directory.empty() && !hermes_home.empty() && !account.empty() && !device.empty() &&
            port>1024 && port<=65535 && context>0;
    }
};
ITool* make_hal_model_service();
}

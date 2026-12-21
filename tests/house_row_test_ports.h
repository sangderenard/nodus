#pragma once
#include "tool_api.h"
#include <array>
#include <cassert>
#include <cstring>
#include <deque>
#include <vector>

namespace house_test {
struct Ports {
    std::array<std::deque<std::vector<std::uint8_t>>,24> inputs, outputs;
    std::array<bool,24> available{};
    ToolRowPortAccess access{
        this,
        [](void* host,int port,const void* data,std::size_t size) -> int32_t {
            auto& p=*static_cast<Ports*>(host);
            if (!p.available[port]) return 0;
            const auto* start=static_cast<const std::uint8_t*>(data);
            p.outputs[port].emplace_back(start,start+size);
            return 1;
        },
        [](void* host,int port,void* data,std::size_t size,std::size_t* used) -> int32_t {
            auto& q=static_cast<Ports*>(host)->inputs[port];
            if (q.empty() || q.front().size()>size) return 0;
            *used=q.front().size();
            std::memcpy(data,q.front().data(),*used);
            q.pop_front();
            return 1;
        },
        [](void* host,int port,int) -> int32_t { return static_cast<Ports*>(host)->available[port]; },
        [](void*,int) -> int32_t { return 1; }
    };
    template<class T> void send(int pin, const T& value) {
        const auto* start=reinterpret_cast<const std::uint8_t*>(&value);
        inputs[pin].emplace_back(start,start+sizeof(T));
    }
    template<class T> T take(int pin) {
        auto& q=outputs[pin];
        assert(!q.empty() && q.front().size()==sizeof(T));
        T value{};
        std::memcpy(&value,q.front().data(),sizeof(T));
        q.pop_front();
        return value;
    }
    void run(ITool& row, const ToolTableObject* object = nullptr) {
        ToolStackContext context{};
        context.row_ports=&access;
        context.object=object;
        row.execute_stack(context);
        assert(context.succeeded);
    }
};

} // namespace house_test

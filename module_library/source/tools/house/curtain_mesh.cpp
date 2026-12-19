// A cloth curtain's mesh (house/curtain_mesh.h): the old Scene::move_doors' live cloth. Machine code.
#include "curtain_mesh.h"

#include "row_settings.h"
#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <array>
#include <cmath>
#include <cstring>
#include <deque>

namespace studio::machines {
namespace {
using V3 = std::array<double,3>;
V3 minus(const V3& a, const V3& b) { return {a[0]-b[0],a[1]-b[1],a[2]-b[2]}; }
V3 cross(const V3& a, const V3& b) { return {a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]}; }
V3 unit(V3 v) {
    const double n = std::sqrt(v[0]*v[0]+v[1]*v[1]+v[2]*v[2]);
    return n > 1e-12 ? V3{v[0]/n,v[1]/n,v[2]/n} : V3{0.,0.,0.};
}

class CurtainMesh final : public ITool {
public:
    ~CurtainMesh() override { for (const auto handle : pending_) nodus_tensor_destroy(handle); }
    const char* id_cstr() const noexcept override { return "curtain_mesh"; }
    const char* name_cstr() const noexcept override { return "Curtain mesh"; }
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        CurtainMeshSettings next;
        if (!next.deserialize(in)) return false;
        s_ = std::move(next);
        return true;
    }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument,0.f,.5f,"cloth",8};
        if (pin == 1) return {ToolPortKind::Return,1.f,.5f,"mesh update",8};
        return {};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& port = *context.row_ports;
        std::size_t bytes{};
        for (std::uint64_t handle{}; port.consume(port.host,0,&handle,sizeof(handle),&bytes);) {
            if (bytes != sizeof(handle) || !handle) continue;
            NodusTensorDesc desc{};
            if (nodus_tensor_describe(handle,&desc) == NODUS_OK && desc.dtype == NODUS_DTYPE_F64 && desc.rank == 1 && desc.shape[0] > 2) {
                std::vector<double> record(std::size_t(desc.shape[0]));
                if (nodus_tensor_read(handle,0,record.data(),std::int64_t(record.size()*sizeof(double))) ==
                    std::int64_t(record.size()*sizeof(double)))
                    build(record);
            }
            nodus_tensor_destroy(handle);
        }
        while (!pending_.empty() && port.can_publish(port.host,1,1)) {
            auto handle = pending_.front();
            if (!port.publish(port.host,1,&handle,sizeof(handle))) break;
            pending_.pop_front();
        }
    }
private:
    void build(const std::vector<double>& record) {
        for (const auto& c : s_.curtains) {
            if (double(c.curtain) != record[0]) continue;
            const auto nodes = std::size_t(c.nodes_per_leaf)*2;
            if (record.size() < 2+((nodes-1)/c.nodes_per_leaf*256+(nodes-1)%c.nodes_per_leaf+1)*3) return;
            std::vector<V3> points(nodes), normals(nodes);
            for (std::size_t v = 0; v < nodes; ++v) {
                const auto index = 2+(v/c.nodes_per_leaf*256+v%c.nodes_per_leaf)*3;
                points[v] = {record[index],record[index+1],record[index+2]};
            }
            for (std::size_t f = 0; f < c.faces.size(); f += 3) {
                const auto a = c.faces[f], b = c.faces[f+1], d = c.faces[f+2];
                const auto n = cross(minus(points[b],points[a]),minus(points[d],points[a]));
                for (const auto v : {a,b,d}) for (int k = 0; k < 3; ++k) normals[v][std::size_t(k)] += n[std::size_t(k)];
            }
            for (auto& n : normals) n = unit(n);
            std::vector<float> data;
            data.reserve(std::size_t(c.capacity)*6);
            const auto append = [&](std::uint32_t v, double face) {
                for (int k = 0; k < 3; ++k) data.push_back(float(points[v][std::size_t(k)]+normals[v][std::size_t(k)]*face*.0004));
                for (int k = 0; k < 3; ++k) data.push_back(float(normals[v][std::size_t(k)]*face));
            };
            for (const auto v : c.faces) append(v,1.);
            for (std::size_t f = 0; f < c.faces.size(); f += 3) for (const int j : {2,1,0}) append(c.faces[f+std::size_t(j)],-1.);
            const std::uint64_t revision = (std::uint64_t{1}<<63)|(std::uint64_t(record[1])+1);
            std::vector<std::uint8_t> out(16+data.size()*sizeof(float));
            const std::uint64_t shape[1]{out.size()};
            std::memcpy(out.data(),&c.first,4);
            std::memcpy(out.data()+4,&c.capacity,4);
            std::memcpy(out.data()+8,&revision,8);
            std::memcpy(out.data()+16,data.data(),data.size()*sizeof(float));
            const auto tensor = nodus_tensor_create(NODUS_DTYPE_U8,1,shape);
            if (tensor && nodus_tensor_write(tensor,0,out.data(),std::int64_t(out.size())) == std::int64_t(out.size())) {
                // Only the newest cloth of each curtain waits for the wire.
                if (pending_.size() >= 4) { nodus_tensor_destroy(pending_.front()); pending_.pop_front(); }
                pending_.push_back(tensor);
            } else if (tensor) nodus_tensor_destroy(tensor);
            return;
        }
    }
    CurtainMeshSettings s_;
    std::deque<std::uint64_t> pending_;
};
} // namespace
ITool* make_curtain_mesh() { return new CurtainMesh; }
} // namespace studio::machines

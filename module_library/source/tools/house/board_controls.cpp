// A board's controls and the house's control desk. Machine code: compiled with STUDIO_MACHINE_ROW.
#include "board_controls.h"
#include "inventory.h"
#include "walk_signals.h"

#include "row_settings.h"
#include "tool_api.h"
#include "nodus_shell_contract.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace studio::machines {
namespace {

class BoardControls final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "board_controls"; }
    const char* name_cstr() const noexcept override { return "Board controls"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // No settings (magic 'HBCT', version 1).
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HBCT"), 1);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        return house::open_settings(r, house::magic("HBCT"), 1);
    }
    int32_t row_port_count() const override { return 1; }
    ToolRowPort row_port(int32_t) const override {
        return {ToolPortKind::Argument, 0.f, .5f, "controls", sizeof(BoardControl)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        context.flow_taken = false;   // the controls never hold the chip
        if (!context.row_ports || !context.object) return;
        const auto& ports = *context.row_ports;
        const auto& table = *context.object;
        const auto field = [&](const char* name) -> std::span<double> {
            std::uint64_t count{};
            const char* storage{};
            auto* values = static_cast<double*>(table.field(table.host, name, &count, &storage));
            return values && storage && std::string_view(storage) == "float64" ?
                std::span<double>(values, std::size_t(count)) : std::span<double>{};
        };
        // Firmware momentary inputs can be scalar floats or one byte per logical pin.
        const auto pulse = [&](const char* name,std::size_t index,double value) {
            if (auto f=field(name); index<f.size()) { f[index]=value; return true; }
            std::uint64_t count{};
            const char* storage{};
            auto* bytes=static_cast<std::uint8_t*>(table.field(table.host,name,&count,&storage));
            if (!bytes || !storage || std::string_view(storage)!="uint8" || index>=count) return false;
            bytes[index]=value!=0.;
            return true;
        };
        // Last turn's pulses end.
        for (const auto& [name,index] : pulsed_) pulse(name.c_str(),index,0.);
        pulsed_.clear();
        std::size_t used{};
        for (BoardControl c{}; ports.consume(ports.host, 0, &c, sizeof(c), &used);) {
            if (used != sizeof(c)) continue;
            c.field.back() = 0;
            if (c.op == BoardControl::pulse) {
                if (c.index >= 0 && std::isfinite(c.value) && pulse(c.field.data(),std::size_t(c.index),c.value))
                    pulsed_.emplace_back(c.field.data(),std::size_t(c.index));
                continue;
            }
            auto f = field(c.field.data());
            if (f.empty() || !std::isfinite(c.value)) continue;
            if (c.op == BoardControl::fill) { std::ranges::fill(f, c.value); continue; }
            if (c.index < 0 || std::size_t(c.index) >= f.size()) continue;
            auto& v = f[std::size_t(c.index)];
            switch (c.op) {
            case BoardControl::set: v = c.value; break;
            case BoardControl::add: v = std::clamp(v + c.value, c.lo, c.hi); break;
            case BoardControl::cycle: v = c.hi > 0. ? std::fmod(v + c.value + c.hi, c.hi) : v; break;
            default: break;
            }
        }
    }

private:
    std::vector<std::pair<std::string, std::size_t>> pulsed_;
};

class ControlDesk final : public ITool {
public:
    ControlDesk() : waiting_(std::size_t(boards_)) {}
    const char* id_cstr() const noexcept override { return "control_desk"; }
    const char* name_cstr() const noexcept override { return "Control desk"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings: the number of boards (HCDK v1) plus the optional placed face controls (v2).
    bool serialize(OutputArchive& out) const override {
        return ControlDeskSettings{boards_,faces_,native_outputs_,local_actor_}.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        int boards{};
        std::uint32_t magic{}, version{};
        if (!r(magic)(version)(boards).ok || magic != house::magic("HCDK") || (version < 1 || version > 6) ||
            boards < 1 || boards > 256) return false;
        std::vector<ControlFace> faces;
        std::vector<int> native_outputs;
        std::uint64_t local_actor{};
        if (version >= 2) {
            std::uint64_t count{};
            if (!r(count).ok || count > house::Reader::kMaxCount) return false;
            faces.resize(std::size_t(count));
            for (auto& face : faces) {
                r(face.board)(face.field)(face.center)(face.right)(face.up)(face.normal)(face.half);
                if (version>=3) r(face.native_output)(face.native_packet);
                if (version>=4) r(face.actor_offset);
                if (version>=5) r(face.pose);
                if (version>=6) {
                    std::uint8_t allowed{};
                    if(!r(allowed).ok||allowed>1)return false;
                    face.guest_allowed=allowed!=0;
                }
            }
            if (version>=3) r(native_outputs);
            if (version>=4) r(local_actor);
            if (!r.ok || native_outputs.size()>256) return false;
            for (auto size:native_outputs) if (!size || size>256 || size<-1) return false;
            for (const auto& face : faces) {
                if (face.field.empty() || face.field.size()>=BoardControl{}.field.size() || face.half[0]<=0. || face.half[1]<=0.) return false;
                if (face.native_output<0) {
                    if (face.board<0 || face.board>=boards || face.actor_offset>=0) return false;
                } else {
                    if (std::size_t(face.native_output)>=native_outputs.size()) return false;
                    const int size=native_outputs[face.native_output];
                    if (size>0 && face.native_packet.size()!=std::size_t(size)) return false;
                    if (size<0 && (face.native_packet.empty() || face.native_packet.size()>256 || face.native_packet.size()%sizeof(double))) return false;
                    if (face.actor_offset>=0 && (size<=0 || std::size_t(face.actor_offset)+sizeof(std::uint64_t)>face.native_packet.size())) return false;
                }
            }
        }
        boards_ = boards;
        local_actor_=local_actor;
        faces_=std::move(faces);
        placed_=faces_;
        waiting_.assign(std::size_t(boards_), {});
        unmatched_.clear();
        actor_unmatched_.clear();
        native_outputs_=std::move(native_outputs);
        native_waiting_.assign(native_outputs_.size(),{});
        pointer_pending_.reset();
        pointer_sent_.reset();
        return true;
    }
    int32_t aim_pin() const { return boards_+3+int(native_outputs_.size()); }
    int32_t row_port_count() const override { return faces_.empty()?1+boards_:aim_pin()+5; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument, 0.f, .1f, "orders", sizeof(BoardControlOrder)};
        if (!faces_.empty() && pin==boards_+1) return {ToolPortKind::Argument,0.f,.45f,"aimed controls",sizeof(InventoryPickupRay)};
        if (!faces_.empty() && pin==boards_+2) return {ToolPortKind::Return,1.f,.45f,"pickup ray",sizeof(InventoryPickupRay)};
        if (!faces_.empty() && pin==aim_pin()) return {ToolPortKind::Argument,0.f,.9f,"control aim",sizeof(InventoryPickupRay)};
        if (!faces_.empty() && pin==aim_pin()+1) return {ToolPortKind::Return,1.f,.9f,"display pointer",sizeof(NodusShellPointer)};
        if(!faces_.empty()&&pin==aim_pin()+2)return {ToolPortKind::Argument,0.f,.95f,"actor controls",sizeof(ActorUseRay)};
        if(!faces_.empty()&&pin==aim_pin()+3)return {ToolPortKind::Return,1.f,.95f,"actor pickup ray",sizeof(ActorUseRay)};
        if(!faces_.empty()&&pin==aim_pin()+4)return {ToolPortKind::Argument,0.f,.97f,"moved parts",sizeof(WalkEdit)};
        if (pin>=boards_+3 && std::size_t(pin-boards_-3)<native_outputs_.size()) {
            const auto size=native_outputs_[pin-boards_-3];
            return {ToolPortKind::Return,1.f,.8f,"native control",std::uint32_t(size<0?8:size)};
        }
        return {ToolPortKind::Return, 1.f, .1f + .01f * float(pin), "board", sizeof(BoardControl)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};
        for (BoardControlOrder o{}; ports.consume(ports.host, 0, &o, sizeof(o), &used);)
            if (used == sizeof(o) && o.board >= 0 && o.board < boards_) waiting_[std::size_t(o.board)].push_back(o.control);
        if (!faces_.empty()) {
            for (WalkEdit moved{}; ports.consume(ports.host,aim_pin()+4,&moved,sizeof(moved),&used);)
                if (used==sizeof(moved) && moved.kind==WalkEdit::pose && moved.index>0 && std::ranges::all_of(moved.values,[](double v){return std::isfinite(v);}))
                    for (std::size_t i=0;i<faces_.size();++i) if (faces_[i].pose==moved.index) placed_[i]=placed(faces_[i],moved.values);
            // A hover ray is observation only. It uses precisely the same face selector as a press.
            for (InventoryPickupRay ray{}; ports.consume(ports.host,aim_pin(),&ray,sizeof(ray),&used);) {
                if (used!=sizeof(ray)) continue;
                pointer_pending_=aimed(ray)!=nullptr;
            }
            if (pointer_pending_ && pointer_pending_!=pointer_sent_ && ports.can_publish(ports.host,aim_pin()+1,1)) {
                const NodusShellPointer pointer=*pointer_pending_?NodusShellPointer{{40,145,255,255}}:NodusShellPointer{{245,245,245,255}};
                if (ports.publish(ports.host,aim_pin()+1,&pointer,sizeof(pointer))) pointer_sent_=pointer_pending_;
            }
            for (InventoryPickupRay ray{}; ports.consume(ports.host,boards_+1,&ray,sizeof(ray),&used);) {
                if (used!=sizeof(ray)) continue;
                if (!dispatch(ray,local_actor_) && (!ports.connected || ports.connected(ports.host,boards_+2))) {
                    unmatched_.push_back(ray);
                }
            }
            while (!unmatched_.empty() && ports.can_publish(ports.host,boards_+2,1) &&
                   ports.publish(ports.host,boards_+2,&unmatched_.front(),sizeof(InventoryPickupRay)))
                unmatched_.pop_front();
            while(!actor_unmatched_.empty() && ports.can_publish(ports.host,aim_pin()+3,1) &&
                  ports.publish(ports.host,aim_pin()+3,&actor_unmatched_.front(),sizeof(ActorUseRay)))actor_unmatched_.pop_front();
            for(ActorUseRay request{};actor_unmatched_.empty() &&
                ports.consume(ports.host,aim_pin()+2,&request,sizeof(request),&used);) {
                if(used!=sizeof(request)||!request.actor.valid()||dispatch(request.ray,request.actor.slot,request.actor.guest))continue;
                if(!ports.can_publish(ports.host,aim_pin()+3,1)||
                   !ports.publish(ports.host,aim_pin()+3,&request,sizeof(request)))actor_unmatched_.push_back(request);
            }
        }
        for (int b = 0; b < boards_; ++b)
            for (auto& q = waiting_[std::size_t(b)]; !q.empty() && ports.can_publish(ports.host, 1 + b, 1) &&
                 ports.publish(ports.host, 1 + b, &q.front(), sizeof(BoardControl));) q.pop_front();
        for (std::size_t wire=0;wire<native_waiting_.size();++wire) {
            auto& queue=native_waiting_[wire];
            const int pin=boards_+3+int(wire);
            while (!queue.empty() && ports.can_publish(ports.host,pin,1)) {
                const auto& packet=queue.front();
                if (native_outputs_[wire]>0) {
                    if (!ports.publish(ports.host,pin,packet.data(),packet.size())) break;
                } else {
                    const std::uint64_t shape=packet.size()/sizeof(double);
                    const auto tensor=nodus_tensor_create(NODUS_DTYPE_F64,1,&shape);
                    if (!tensor) break;
                    if (nodus_tensor_write(tensor,0,packet.data(),packet.size())!=std::int64_t(packet.size()) ||
                        !ports.publish(ports.host,pin,&tensor,sizeof(tensor))) {
                        nodus_tensor_destroy(tensor);
                        break;
                    }
                }
                queue.pop_front();
            }
        }
    }

private:
    bool dispatch(const InventoryPickupRay& ray,std::uint64_t actor,bool guest=false) {
        const auto* face=aimed(ray);
        if(!face)return false;
        if(guest&&!face->guest_allowed)return true;
        if (face->native_output>=0) {
            auto packet=face->native_packet;
            if(face->actor_offset>=0)std::memcpy(packet.data()+face->actor_offset,&actor,sizeof(actor));
            native_waiting_[face->native_output].push_back(std::move(packet));
        }
        else {
            BoardControl pulse{};
            std::strncpy(pulse.field.data(),face->field.c_str(),pulse.field.size()-1);
            pulse.op=BoardControl::pulse;
            pulse.value=1.;
            waiting_[std::size_t(face->board)].push_back(pulse);
        }
        return true;
    }
    static ControlFace placed(ControlFace face,const std::array<double,16>& m) {
        const auto turned=[&](const std::array<double,3>& v,double w) {
            std::array<double,3> out{};
            for (int i=0;i<3;++i) out[i]=m[i]*v[0]+m[4+i]*v[1]+m[8+i]*v[2]+m[12+i]*w;
            return out;
        };
        face.center=turned(face.center,1.);
        for (auto* axis : {&face.right,&face.up,&face.normal}) *axis=turned(*axis,0.);
        return face;
    }
    const ControlFace* aimed(const InventoryPickupRay& ray) const {
        const auto dot=[](const auto& a,const auto& b) { return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; };
        if (!std::isfinite(ray.reach) || ray.reach<0. ||
            !std::isfinite(dot(ray.direction,ray.direction)) || std::abs(dot(ray.direction,ray.direction)-1.)>1e-5)
            return nullptr;
        double nearest=std::min(1.65,ray.reach+.006);
        const ControlFace* selected=nullptr;
        for (const auto& face : placed_) {
            const auto toward=dot(ray.direction,face.normal);
            if (toward>=-.07) continue;
            const std::array<double,3> from{face.center[0]-ray.eye[0],face.center[1]-ray.eye[1],face.center[2]-ray.eye[2]};
            const auto hit=dot(from,face.normal)/toward;
            if (!std::isfinite(hit) || hit<.02 || hit>=nearest) continue;
            const std::array<double,3> offset{ray.direction[0]*hit-from[0],ray.direction[1]*hit-from[1],ray.direction[2]*hit-from[2]};
            if (std::abs(dot(offset,face.right))>face.half[0] || std::abs(dot(offset,face.up))>face.half[1]) continue;
            nearest=hit;
            selected=&face;
        }
        return selected;
    }
    int boards_{1};
    std::uint64_t local_actor_{};
    std::vector<std::deque<BoardControl>> waiting_;
    std::vector<ControlFace> faces_,placed_;   // as built, and where each is now
    std::deque<InventoryPickupRay> unmatched_;
    std::deque<ActorUseRay> actor_unmatched_;
    std::vector<int> native_outputs_;
    std::vector<std::deque<std::vector<std::uint8_t>>> native_waiting_;
    std::optional<bool> pointer_pending_,pointer_sent_;
};

} // namespace

ITool* make_board_controls() { return new BoardControls(); }
ITool* make_control_desk() { return new ControlDesk(); }

namespace {
class WorkGate final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "work_gate"; }
    const char* name_cstr() const noexcept override { return "Work request"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    // No settings (magic 'HWGT', version 1).
    bool serialize(OutputArchive& out) const override {
        house::Writer w{out};
        return house::open_settings(w, house::magic("HWGT"), 1);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        return house::open_settings(r, house::magic("HWGT"), 1);
    }
    ToolFlow flow_role() const override { return ToolFlow::Break; }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t pin) const override {
        return pin == 0 ? ToolRowPort{ToolPortKind::Argument, 0.f, .5f, "request", sizeof(std::int32_t)}
                        : ToolRowPort{ToolPortKind::Return, 1.f, .5f, "evaluations", sizeof(std::uint64_t)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        bool requested = false;
        if (context.row_ports) {
            const auto& ports = *context.row_ports;
            std::size_t used{};
            for (std::int32_t r{}; ports.consume(ports.host, 0, &r, sizeof(r), &used);) requested |= used == sizeof(r);
            if (requested) {
                ++evaluations_;
                ports.publish(ports.host, 1, &evaluations_, sizeof(evaluations_));
            }
        }
        context.flow_taken = !requested;
    }
private:
    std::uint64_t evaluations_{};
};
} // namespace

ITool* make_work_gate() { return new WorkGate(); }

} // namespace studio::machines

// A board's controls and the house's control desk. Machine code: compiled with STUDIO_MACHINE_ROW.
#include "board_controls.h"
#include "inventory.h"
#include "machine_signals.h"
#include "walk_signals.h"

#include "row_settings.h"
#include "tool_api.h"
#include "nodus_shell_contract.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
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
    bool serialize(OutputArchive& out) const override { return photo_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        if (!photo_.deserialize(in)) return false;
        last_keys_.assign(photo_.states.size(),-1);
        return true;
    }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin==1) return {ToolPortKind::Return, 1.f, .5f, "equipment pose", sizeof(PhotoVisualState)};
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
            if (c.op == BoardControl::turn) {
                if (c.index < 0 || std::size_t(c.index) >= f.size() || std::trunc(c.value) != c.value) continue;
                // Several mouse events can arrive in one board period. Present their
                // signed sum once, then clear the input just like a momentary contact.
                const auto index = std::size_t(c.index);
                auto& turns = f[index];
                turns += c.value;
                pulsed_.emplace_back(c.field.data(), index);
                continue;
            }
            if (c.op == BoardControl::fill) { std::ranges::fill(f, c.value); continue; }
            if (c.index < 0 || std::size_t(c.index) >= f.size()) continue;
            auto& v = f[std::size_t(c.index)];
            const double before=v;
            switch (c.op) {
            case BoardControl::set: v = c.value; break;
            case BoardControl::add: v = std::clamp(v + c.value, c.lo, c.hi); break;
            case BoardControl::cycle: v = c.hi > 0. ? std::fmod(v + c.value + c.hi, c.hi) : v; break;
            case BoardControl::detent_add:
            case BoardControl::detent_scale: {
                const auto steps = c.value == 0. ? 1. : std::clamp(c.value, -128., 128.);
                // Undo a scale using the same divisor as the forward turn.
                // Multiplying by a rounded reciprocal moves the focus stop.
                const auto adjusted = c.op == BoardControl::detent_add ? v + steps * c.lo :
                                      steps < 0 ? v / std::pow(c.lo,-steps) : v * std::pow(c.lo,steps);
                if (std::isfinite(adjusted) && (c.op != BoardControl::detent_scale || adjusted > 0.)) v = adjusted;
                break;
            }
            case BoardControl::detent_cycle: {
                const auto steps = c.value == 0. ? 1. : c.value;
                if (c.hi >= 2.) v = std::fmod(std::fmod(v + steps, c.hi) + c.hi, c.hi);
                break;
            }
            case BoardControl::detent_sign:
                if (c.value == 0. || std::fmod(std::abs(c.value), 2.) == 1.) v = -v;
                break;
            default: break;
            }
            if (v!=before && (c.op==BoardControl::detent_add || c.op==BoardControl::detent_scale)) {
                const auto kind=c.op==BoardControl::detent_add?BoardPhotoState::add:BoardPhotoState::scale;
                const int steps=int(c.value==0.?1.:std::clamp(c.value,-128.,128.));
                for (auto& state : photo_.states) {
                    if (state.kind!=kind || state.step!=c.lo || state.keys<2 || state.field!=c.field) continue;
                    const auto turns=state.keys-1;
                    state.visual.key=((state.visual.key+steps)%turns+turns)%turns;
                }
            }
        }
        if (photo_.states.empty() || !ports.can_publish(ports.host,1,1)) return;
        const auto send = [&](std::size_t i,bool refresh) {
            const auto& state=photo_.states[i];
            const auto values=field(state.field.data());
            double value{};
            if (state.kind==BoardPhotoState::position) {
                const auto channel=std::size_t(state.visual.key);
                if (channel>=values.size()) return false;
                value=values[channel];
                if (!photo_.ranges.empty()) {
                    const auto scale = photo_.ranges[i];
                    value = (value - scale.low) / (scale.high - scale.low);
                }
            } else if (!values.empty()) value = values.front();
            else {
                std::uint64_t count{};
                const char* storage{};
                const auto* setting = static_cast<const std::int64_t*>(
                    table.field(table.host, state.field.data(), &count, &storage));
                if (!setting || count != 1 || !storage || std::string_view(storage) != "int64") return false;
                value = double(*setting);
            }
            if (!std::isfinite(value)) return false;
            auto sample=state.visual;
            sample.key=photo_key(state,value);
            if (!refresh && last_keys_[i]==sample.key) return false;
            if (ports.publish(ports.host,1,&sample,sizeof(sample))) {
                if (last_keys_[i]!=sample.key && std::getenv("NODUS_HOUSE_PHOTO_TRACE"))
                    std::fprintf(stderr,"[V board] %s field %.17g key %d\n", sample.layer.data(), value, sample.key);
                last_keys_[i]=sample.key;
            }
            return true;
        };
        for (std::size_t i=0;i<photo_.states.size();++i) if (send(i,false)) return;
        // A newly connected head can recover every current key from the ordinary state wire.
        send(next_photo_++%photo_.states.size(),true);
    }

private:
    static int photo_key(const BoardPhotoState& state,double value) {
        switch (state.kind) {
        case BoardPhotoState::position: return int(std::lround(std::clamp(value,0.,1.)*(state.keys-1)));
        case BoardPhotoState::selector: return int(std::clamp(value,0.,double(state.keys-1)));
        case BoardPhotoState::sign: return value>=0.;
        case BoardPhotoState::kilo: return value>=1000. && value<=99999.99;
        case BoardPhotoState::digit: {
            if (value<0. || value>99999.99 || state.visual.key<0 || state.visual.key>=7) return 10;
            char digits[16]{};
            std::snprintf(digits,sizeof(digits),"%08.2f",value>=1000.?value/1000.:value);
            const char digit=digits[state.visual.key+(state.visual.key>=5)];
            return digit>='0' && digit<='9'?digit-'0':10;
        }
        default: return state.visual.key;
        }
    }
    std::vector<std::pair<std::string, std::size_t>> pulsed_;
    BoardPhotoSettings photo_;
    std::vector<int> last_keys_;
    std::size_t next_photo_{};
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
        return ControlDeskSettings{boards_,faces_,native_outputs_,local_actor_,local_hand_,photo_input_}.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        int boards{};
        std::uint32_t magic{}, version{};
        if (!r(magic)(version)(boards).ok || magic != house::magic("HCDK") || (version < 1 || (version > 6 && version != 8 && version != 9)) ||
            boards < 0 || (boards == 0 && version < 2) || boards > 256) return false;
        std::vector<ControlFace> faces;
        std::vector<int> native_outputs;
        std::uint64_t local_actor{};
        std::uint8_t local_hand{}, photo_input{};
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
                if (version>=8) {
                    std::uint8_t steps{};
                    r(steps)(face.steps_offset);
                    if (steps > std::uint8_t(ControlSteps::integer64)) return false;
                    face.steps=ControlSteps(steps);
                }
                if (version>=8) r(face.identity);
            }
            if (version>=3) r(native_outputs);
            if (version>=4) r(local_actor);
            if (version>=8) r(local_hand);
            if (version>=9) r(photo_input);
            if (!r.ok || local_hand>1 || photo_input>1 || native_outputs.size()>256) return false;
            for (auto size:native_outputs) if (!size || size>256 || size<-1) return false;
            for (const auto& face : faces) {
                if (face.field.empty() || face.field.size()>=BoardControl{}.field.size() || face.half[0]<=0. || face.half[1]<=0.) return false;
                if (face.native_output<0) {
                    if (face.board<0 || face.board>=boards || face.actor_offset>=0) return false;
                    if (face.native_packet.empty()) {
                        if (face.steps!=ControlSteps::none) return false;
                    } else if (face.native_packet.size()!=sizeof(BoardControl) ||
                               (face.steps!=ControlSteps::none &&
                                (face.steps!=ControlSteps::real || face.steps_offset!=offsetof(BoardControl, value)))) return false;
                } else {
                    if (std::size_t(face.native_output)>=native_outputs.size()) return false;
                    const int size=native_outputs[face.native_output];
                    if (size>0 && face.native_packet.size()!=std::size_t(size)) return false;
                    if (size<0 && (face.native_packet.empty() || face.native_packet.size()>256 || face.native_packet.size()%sizeof(double))) return false;
                    if (face.actor_offset>=0 && (size<=0 || std::size_t(face.actor_offset)+sizeof(std::uint64_t)>face.native_packet.size())) return false;
                    const auto width=face.steps==ControlSteps::integer ? sizeof(std::int32_t) : sizeof(std::int64_t);
                    if (face.steps!=ControlSteps::none &&
                        ((size<0?face.steps!=ControlSteps::real:face.steps==ControlSteps::real) ||
                         face.steps_offset+width>face.native_packet.size())) return false;
                }
            }
        }
        boards_ = boards;
        local_actor_=local_actor;
        local_hand_=local_hand!=0;
        photo_input_=photo_input!=0;
        faces_=std::move(faces);
        placed_=faces_;
        waiting_.assign(std::size_t(boards_), {});
        unmatched_.clear();
        actor_unmatched_.clear();
        native_outputs_=std::move(native_outputs);
        native_waiting_.assign(native_outputs_.size(),{});
        pointer_pending_.reset();
        pointer_sent_.reset();
        local_aim_.reset();
        grip_.reset();
        previous_use_=false;
        claimed_use_=false;
        wheel_face_=nullptr;
        wheel_steps_=0.;
        return true;
    }
    int32_t aim_pin() const { return boards_+3+int(native_outputs_.size()); }
    bool has_aim() const { return local_hand_ || !faces_.empty(); }
    int32_t row_port_count() const override { return has_aim() ? aim_pin()+(local_hand_?10:photo_input_?6:5) : 1+boards_; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin == 0) return {ToolPortKind::Argument, 0.f, .1f, "orders", sizeof(BoardControlOrder)};
        if (has_aim() && pin==boards_+1) return {ToolPortKind::Argument,0.f,.45f,"aimed controls",sizeof(InventoryPickupRay)};
        if (has_aim() && pin==boards_+2) return {ToolPortKind::Return,1.f,.45f,"pickup ray",sizeof(InventoryPickupRay)};
        if (has_aim() && pin==aim_pin()) return {ToolPortKind::Argument,0.f,.9f,"control aim",sizeof(InventoryPickupRay)};
        if (has_aim() && pin==aim_pin()+1) return {ToolPortKind::Return,1.f,.9f,"display pointer",sizeof(NodusShellPointer)};
        if(has_aim()&&pin==aim_pin()+2)return {ToolPortKind::Argument,0.f,.95f,"actor controls",sizeof(ActorUseRay)};
        if(has_aim()&&pin==aim_pin()+3)return {ToolPortKind::Return,1.f,.95f,"actor pickup ray",sizeof(ActorUseRay)};
        if(has_aim()&&pin==aim_pin()+4)return {ToolPortKind::Argument,0.f,.97f,"moved parts",sizeof(WalkEdit)};
        if(local_hand_&&pin==aim_pin()+5)return {ToolPortKind::Argument,0.f,.1f,"device input",sizeof(NodusShellInputV2)};
        if(local_hand_&&pin==aim_pin()+6)return {ToolPortKind::Return,1.f,.1f,"player input",sizeof(NodusShellInputV2)};
        if(local_hand_&&pin==aim_pin()+7)return {ToolPortKind::Argument,0.f,.2f,"device wheel",sizeof(double)};
        if(local_hand_&&pin==aim_pin()+8)return {ToolPortKind::Return,1.f,.2f,"player wheel",sizeof(double)};
        if((local_hand_||photo_input_)&&pin==aim_pin()+(local_hand_?9:5))return {ToolPortKind::Argument,0.f,.3f,"photo controls",sizeof(PhotoControlUse)};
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
        if (has_aim()) {
            for (WalkEdit moved{}; ports.consume(ports.host,aim_pin()+4,&moved,sizeof(moved),&used);)
                if (used==sizeof(moved) && moved.kind==WalkEdit::pose && moved.index>0 && std::ranges::all_of(moved.values,[](double v){return std::isfinite(v);}))
                    for (std::size_t i=0;i<faces_.size();++i) if (faces_[i].pose==moved.index) placed_[i]=placed(faces_[i],moved.values);
            for (InventoryPickupRay ray{}; ports.consume(ports.host,aim_pin(),&ray,sizeof(ray),&used);) {
                if (used!=sizeof(ray)) continue;
                local_aim_=ray;
            }
            const auto* face=local_aim_?aimed(*local_aim_):nullptr;
            if (local_aim_) pointer_pending_=grip_.has_value() || face!=nullptr;
            if (local_hand_ || photo_input_) {
                const int input = aim_pin() + (local_hand_ ? 9 : 5);
                for (PhotoControlUse command{}; ports.consume(ports.host,input,&command,sizeof(command),&used);)
                    if (used == sizeof(command)) photo_control(command);
            }
            if (local_hand_) {
                const int out=aim_pin()+6, wheel_out=aim_pin()+8;
                for (NodusShellInputV2 sample{}; ports.can_publish(ports.host,out,1) &&
                     ports.consume(ports.host,aim_pin()+5,&sample,sizeof(sample),&used);) {
                    if (used!=sizeof(sample)) continue;
                    local_input(sample,face);
                    ports.publish(ports.host,out,&sample,sizeof(sample));
                }
                for (double steps{}; ports.can_publish(ports.host,wheel_out,1) &&
                     ports.consume(ports.host,aim_pin()+7,&steps,sizeof(steps),&used);) {
                    if (used!=sizeof(steps) || !std::isfinite(steps)) continue;
                    const auto* dial=grip_?grip_->face:face;
                    if (dial && dial->steps!=ControlSteps::none) {
                        if (dial!=wheel_face_) { wheel_face_=dial; wheel_steps_=0.; }
                        if (turn(*dial,wheel_steps_,steps,1.) && grip_) grip_->turned=true;
                    } else {
                        wheel_face_=nullptr;
                        ports.publish(ports.host,wheel_out,&steps,sizeof(steps));
                    }
                }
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
    struct Grip {
        const ControlFace* face;
        bool primary, turned{};
        double motion{};
    };

    bool turn(const ControlFace& face,double& remainder,double delta,double counts_per_step) {
        if (!std::isfinite(delta)) return false;
        remainder=std::clamp(remainder+delta,-128.*counts_per_step,128.*counts_per_step);
        const auto steps=std::int32_t(remainder/counts_per_step);
        if (!steps) return false;
        remainder-=steps*counts_per_step;
        send(face,local_actor_,steps);
        return true;
    }

    void local_input(NodusShellInputV2& sample,const ControlFace* face) {
        constexpr auto use_mask=std::uint64_t(1)<<signals::key_e;
        auto& devices=sample.devices;
        const bool use=(devices.keys[0]&use_mask)!=0;
        const bool primary=devices.mouse_captured==nodus::shell::captured_with_primary;
        const bool captured=devices.mouse_captured!=0.;
        const bool use_pressed=use && !previous_use_;
        const bool click=sample.mouse_presses[0]!=0;
        previous_use_=use;
        if (!use) claimed_use_=false;
        if (!captured) {
            grip_.reset();
            if (claimed_use_) devices.keys[0]&=~use_mask;
            return;
        }
        if (!grip_ && face && (use_pressed || click)) {
            claimed_use_=claimed_use_ || use_pressed;
            if (face->steps!=ControlSteps::none && (use || primary)) {
                grip_=Grip{face,click && primary};
            } else {
                send(*face,local_actor_);
                if (click) sample.mouse_presses[0]=0;
            }
        }
        if (grip_) {
            auto& hand=*grip_;
            claimed_use_=claimed_use_ || use;
            const bool held=hand.primary?primary:use;
            const auto dx=devices.mouse_dx, dy=devices.mouse_dy;
            hand.turned=turn(*hand.face,hand.motion,std::abs(dy)>=std::abs(dx)?-dy:dx,6.) || hand.turned;
            if (!held) {
                if (!hand.turned) send(*hand.face,local_actor_);
                grip_.reset();
            }
            sample={};
            sample.devices.mouse_captured=1.;
        }
        if (claimed_use_) devices.keys[0]&=~use_mask;
    }

    bool dispatch(const InventoryPickupRay& ray,std::uint64_t actor,bool guest=false) {
        const auto* face=aimed(ray);
        if(!face)return false;
        if(guest&&!face->guest_allowed)return true;
        send(*face,actor);
        return true;
    }

    void photo_control(PhotoControlUse command) {
        if (!local_aim_ || !command.identity.front() || command.steps < -128 || command.steps > 128) return;
        command.identity.back() = 0;
        const auto control = std::ranges::find(placed_, std::string_view(command.identity.data()), &ControlFace::identity);
        if (control == placed_.end() || (command.steps && control->steps == ControlSteps::none)) return;
        double separation = 0., side = 0.;
        for (int i = 0; i < 3; ++i) {
            const auto d = local_aim_->eye[i] - control->center[i];
            separation += d*d;
            side += d*control->normal[i];
        }
        if (side > .02 && separation <= 2.5*2.5) {
            if (std::getenv("NODUS_HOUSE_PHOTO_TRACE"))
                std::fprintf(stderr, "[V control] %s steps %d\n", command.identity.data(), int(command.steps));
            send(*control, local_actor_, command.steps);
        }
    }

    void send(const ControlFace& face,std::uint64_t actor,std::int32_t steps=0) {
        if (face.native_output>=0) {
            auto packet=face.native_packet;
            if(face.actor_offset>=0)std::memcpy(packet.data()+face.actor_offset,&actor,sizeof(actor));
            if (face.steps==ControlSteps::integer)
                std::memcpy(packet.data()+face.steps_offset,&steps,sizeof(steps));
            if (face.steps==ControlSteps::integer64 && steps) {
                const std::int64_t value=steps;
                std::memcpy(packet.data()+face.steps_offset,&value,sizeof(value));
            }
            if (face.steps==ControlSteps::real) {
                const double value=steps;
                std::memcpy(packet.data()+face.steps_offset,&value,sizeof(value));
            }
            native_waiting_[face.native_output].push_back(std::move(packet));
        }
        else {
            BoardControl pulse{};
            if (face.native_packet.size()==sizeof(pulse)) {
                std::memcpy(&pulse,face.native_packet.data(),sizeof(pulse));
                if (face.steps==ControlSteps::real && (steps || pulse.op!=BoardControl::turn)) pulse.value=steps;
            } else {
                std::strncpy(pulse.field.data(),face.field.c_str(),pulse.field.size()-1);
                pulse.op=BoardControl::pulse;
                pulse.value=1.;
            }
            waiting_[std::size_t(face.board)].push_back(pulse);
        }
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
    bool local_hand_{},photo_input_{},previous_use_{},claimed_use_{};
    std::optional<InventoryPickupRay> local_aim_;
    std::optional<Grip> grip_;
    const ControlFace* wheel_face_{};
    double wheel_steps_{};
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

// The SDL Input node, the Joystick Reader and the Game I/O controller chip. Machine code: compiled with
// STUDIO_MACHINE_ROW, so no shell header opens here, and no machine reads SDL. Each reads only its pins and its table.
#include "nodus_shell_contract.h"
#include "game_io_rows.h"
#include "row_settings.h"
#include "machine_signals.h"
#include "pixel_frame.h"

#include "tool_api.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>
#include <vector>

namespace studio::machines {
namespace {
constexpr double stick_dead_zone=.12, stick_look_rate=2.4;   // look rate in radians a second at full stick

// The SDL Input node: its one input is the SDL dump on the house's boundary; it takes each dump apart onto its four
// wires. Keys and pads are state, so the newest wins; mouse motion adds up until its wire takes it.
class SdlInputTool final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "sdl_input"; }
    // No settings (magic 'HSDI', version 1): the row is its ports.
    bool serialize(OutputArchive& out) const override { house::Writer w{out}; return house::open_settings(w,house::magic("HSDI"),1); }
    bool deserialize(InputArchive& in) override { house::Reader r{in}; return house::open_settings(r,house::magic("HSDI"),1); }
    const char* name_cstr() const noexcept override { return "Antenna receiver"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 5; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin==0) return {ToolPortKind::Argument,0.f,.5f,"shell input",sizeof(NodusShellInput)};
        if (pin==1) return {ToolPortKind::Return,1.f,.2f,"keyboard",sizeof(signals::KeySet)};
        if (pin==2) return {ToolPortKind::Return,1.f,.4f,"mouse",sizeof(signals::MouseHand)};
        return {ToolPortKind::Return,1.f,pin==3?.6f:.8f,pin==3?"pad 1":"pad 2",sizeof(signals::PadState)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if (!context.row_ports) return;
        const auto& ports=*context.row_ports;
        std::size_t used{};
        // The shell's input record (nodus_shell_contract.h), taken apart onto this node's wires.
        for (NodusShellInput input{}; ports.consume(ports.host,0,&input,sizeof(input),&used);) {
            if (used!=sizeof(input)) throw std::runtime_error("Invalid shell input record");
            std::copy(std::begin(input.keys),std::end(input.keys),keys_.begin());
            for (std::size_t i=0;i<pads_.size();++i) {
                const auto& pad=input.pads[i];
                pads_[i]={pad.present,pad.left_x,pad.left_y,pad.right_x,pad.right_y,pad.left_trigger,pad.right_trigger,
                          pad.buttons};
            }
            mouse_[0]+=input.mouse_dx;
            mouse_[1]+=input.mouse_dy;
            mouse_[2]=input.mouse_captured;
            fresh_=true;
        }
        if (!fresh_) return;
        const auto send=[&](int pin,const void* data,std::size_t bytes) {
            return ports.can_publish(ports.host,pin,1) && ports.publish(ports.host,pin,data,bytes);
        };
        send(1,&keys_,sizeof(keys_));
        if (send(2,&mouse_,sizeof(mouse_))) mouse_[0]=mouse_[1]=0.;
        send(3,&pads_[0],sizeof(pads_[0]));
        send(4,&pads_[1],sizeof(pads_[1]));
        fresh_=false;
    }
private:
    signals::KeySet keys_{};
    signals::MouseHand mouse_{};
    std::array<signals::PadState,2> pads_{};
    bool fresh_{};
};

// The Antenna Driver's transmitter: the video mixer's window wire in, the newest frame out on the wire to SDL. A frame is
// pixels, the 8-byte handle of a U8 [h,w,4] RGBA tensor (pixel_frame.h). The transmitter owns each handle it takes in;
// the one it holds is replaced (and destroyed) by a newer frame, and a handle it publishes belongs to the shell, which
// destroys it once presented.
class SdlTransmitterTool final : public ITool {
public:
    ~SdlTransmitterTool() override { if (pending_) nodus_tensor_destroy(pending_); }
    const char* id_cstr() const noexcept override { return "sdl_transmitter"; }
    const char* name_cstr() const noexcept override { return "Antenna transmitter"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    // Settings (magic 'HSDX', version 1): the old frame size in bytes, read and ignored: a frame carries its own size.
    bool serialize(OutputArchive& out) const override { return SdlTransmitterSettings{}.serialize(out); }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        std::uint32_t bytes{};
        return house::open_settings(r,house::magic("HSDX"),1) && r(bytes).ok;
    }
    int32_t row_port_count() const override { return 2; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin==0) return {ToolPortKind::Argument,0.f,.5f,"video",8};
        return {ToolPortKind::Return,1.f,.5f,"sdl video",8};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if (!context.row_ports) return;
        const auto& ports=*context.row_ports;
        std::size_t used{};
        for (std::uint64_t frame{}; ports.consume(ports.host,0,&frame,sizeof(frame),&used);) {
            if (used!=sizeof(frame) || !pixel_frame_valid(frame)) {
                if (used==sizeof(frame) && frame) nodus_tensor_destroy(frame);
                throw std::runtime_error("Invalid window video frame");
            }
            if (pending_) nodus_tensor_destroy(pending_);
            pending_=frame;
        }
        if (pending_ && ports.can_publish(ports.host,1,1) && ports.publish(ports.host,1,&pending_,sizeof(pending_)))
            pending_=0;
    }
private:
    std::uint64_t pending_{};
};

// The Joystick Reader's chip: pads 1 and 2 arrive on its two inputs; its PAD selector picks which one it passes on.
class JoystickReaderTool final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "joystick_reader"; }
    // No settings (magic 'HJOY', version 1): the row is its ports.
    bool serialize(OutputArchive& out) const override { house::Writer w{out}; return house::open_settings(w,house::magic("HJOY"),1); }
    bool deserialize(InputArchive& in) override { house::Reader r{in}; return house::open_settings(r,house::magic("HJOY"),1); }
    const char* name_cstr() const noexcept override { return "Joystick Reader"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 3; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin<2) return {ToolPortKind::Argument,0.f,pin==0?.3f:.7f,pin==0?"pad 1":"pad 2",sizeof(signals::PadState)};
        return {ToolPortKind::Return,1.f,.5f,"control",sizeof(signals::PlayerControl)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if (!context.row_ports || !context.object) return;
        const auto& ports=*context.row_ports;
        std::size_t used{};
        for (int pin=0;pin<2;++pin)
            for (signals::PadState state{}; ports.consume(ports.host,pin,&state,sizeof(state),&used);) {
                if (used!=sizeof(state)) throw std::runtime_error("Invalid gamepad signal");
                pads_[std::size_t(pin)]=state;
            }
        const auto& object=*context.object;
        uint64_t count{};
        const char* storage{};
        const auto* select=static_cast<const int64_t*>(object.field(object.host,"select",&count,&storage));
        const auto slot=select?*select:0;
        const auto* pad=slot==1||slot==2?&pads_[std::size_t(slot-1)]:nullptr;
        const auto buttons=pad?int64_t((*pad)[7]):0;
        const auto button=[buttons](int index) { return ((buttons>>index)&1)!=0; };
        const bool south=pad && (*pad)[0]!=0. && button(signals::pad_button_south);
        const bool jump=south && !south_;
        south_=south;
        if (!pad || (*pad)[0]==0.) return;
        const auto axis=[pad](int index) {
            const double value=(*pad)[std::size_t(index)];
            return std::abs(value)<stick_dead_zone?0.:value;
        };
        const double turn=std::max(context.dt,0.)*stick_look_rate;
        const auto flags=(button(signals::pad_button_left_stick)?signals::player_sprint:0)|(jump?signals::player_jump:0);
        const signals::PlayerControl control{-axis(signals::pad_left_y),axis(signals::pad_left_x),0.,0.,
                                             axis(signals::pad_right_x)*turn,axis(signals::pad_right_y)*turn,
                                             double(flags),1.};
        if (ports.can_publish(ports.host,2,1)) ports.publish(ports.host,2,&control,sizeof(control));
    }
private:
    std::array<signals::PadState,2> pads_{};
    bool south_{};
};

// The Game I/O controller chip: input A is the keyboard and the mouse, input B the Joystick Reader. It adds them
// into one control frame a tick.
class GameControllerTool final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "game_controller"; }
    // No settings (magic 'HGCT', version 1): the row is its ports.
    bool serialize(OutputArchive& out) const override { house::Writer w{out}; return house::open_settings(w,house::magic("HGCT"),1); }
    bool deserialize(InputArchive& in) override { house::Reader r{in}; return house::open_settings(r,house::magic("HGCT"),1); }
    const char* name_cstr() const noexcept override { return "Game I/O controllers"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 4; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin==0) return {ToolPortKind::Argument,0.f,.2f,"input A keyboard",sizeof(signals::KeySet)};
        if (pin==1) return {ToolPortKind::Argument,0.f,.45f,"input A mouse",sizeof(signals::MouseHand)};
        if (pin==2) return {ToolPortKind::Argument,0.f,.75f,"input B",sizeof(signals::PlayerControl)};
        return {ToolPortKind::Return,1.f,.5f,"control",sizeof(signals::PlayerControl)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if (!context.row_ports) return;
        const auto& ports=*context.row_ports;
        std::size_t used{};
        for (signals::KeySet keys{}; ports.consume(ports.host,0,&keys,sizeof(keys),&used);) {
            if (used!=sizeof(keys)) throw std::runtime_error("Invalid Game I/O keyboard input");
            keys_=keys;
        }
        double dx{}, dy{};
        for (signals::MouseHand hand{}; ports.consume(ports.host,1,&hand,sizeof(hand),&used);) {
            if (used!=sizeof(hand)) throw std::runtime_error("Invalid Game I/O mouse input");
            dx+=hand[0];
            dy+=hand[1];
            play_=hand[2]!=0.;
        }
        signals::PlayerControl pad{};
        for (signals::PlayerControl frame{}; ports.consume(ports.host,2,&frame,sizeof(frame),&used);) {
            if (used!=sizeof(frame)) throw std::runtime_error("Invalid Joystick Reader input");
            pad=signals::merge_control(pad,frame);
        }
        const auto key=[this](int code) { return signals::key_held(keys_,code)?1.:0.; };
        const bool space=key(signals::key_space)!=0.;
        const bool jump=space && !space_;
        space_=space;
        if (!play_) return;
        auto flags=int64_t(pad[6]);
        if (key(signals::key_lshift) || key(signals::key_rshift)) flags|=signals::player_sprint;
        if (jump) flags|=signals::player_jump;
        if (key(signals::key_lctrl) || key(signals::key_rctrl)) flags|=signals::player_crouch;
        else if (key(signals::key_c)) flags|=signals::player_bend;
        const signals::PlayerControl control{std::clamp(key(signals::key_w)-key(signals::key_s)+pad[0],-1.,1.),
                                             std::clamp(key(signals::key_d)-key(signals::key_a)+pad[1],-1.,1.),
                                             dx,dy,pad[4],pad[5],double(flags),1.};
        if (ports.can_publish(ports.host,3,1)) ports.publish(ports.host,3,&control,sizeof(control));
    }
private:
    signals::KeySet keys_{};
    bool play_{}, space_{};
};
}

ITool* make_sdl_input() { return new SdlInputTool; }
ITool* make_sdl_transmitter() { return new SdlTransmitterTool; }
ITool* make_joystick_reader() { return new JoystickReaderTool; }
ITool* make_game_controller() { return new GameControllerTool; }
}

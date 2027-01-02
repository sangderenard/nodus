// The SDL Input node, the Joystick Reader and the Game I/O controller chip. Machine code: compiled with
// STUDIO_MACHINE_ROW, so no shell header opens here, and no machine reads SDL. Each reads only its pins and its table.
#include "house/video_profile.h"
#include "nodus_shell_contract.h"
#include "game_io_rows.h"
#include "inventory.h"
#include "row_settings.h"
#include "machine_signals.h"
#include "photo_desk.h"
#include "pixel_frame.h"

#include "tool_api.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <stdexcept>
#include <utility>
#include <vector>

namespace studio::machines {
namespace {
constexpr double stick_dead_zone=.12, stick_look_rate=2.4;   // look rate in radians a second at full stick

// Preserve every transition of the use, camera and hotbar keys.
constexpr std::uint64_t press_keys=std::uint64_t(1)<<signals::key_e|std::uint64_t(1)<<signals::key_n|std::uint64_t(1)<<signals::key_p|
                                   std::uint64_t(1)<<signals::key_slash|std::uint64_t(1)<<signals::key_minus|std::uint64_t(1)<<signals::key_equals|
                                   std::uint64_t(1023)<<signals::key_1;

// The SDL Input node: its one input is the SDL dump on the house's boundary; it takes each dump apart onto its four
// wires. Keys and pads keep the latest state and every use-button transition. Mouse motion adds up until its wire takes it.
class SdlInputTool final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "sdl_input"; }
    // No settings (magic 'HSDI', version 1): the row is its ports.
    bool serialize(OutputArchive& out) const override { house::Writer w{out}; return house::open_settings(w,house::magic("HSDI"),1); }
    bool deserialize(InputArchive& in) override { house::Reader r{in}; return house::open_settings(r,house::magic("HSDI"),1); }
    const char* name_cstr() const noexcept override { return "SDL input decoder"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 7; }
    ToolRowPort row_port(int32_t pin) const override {
        if(pin==5)return {ToolPortKind::Argument,0.f,.8f,"shell input v2",sizeof(NodusShellInputV2)};
        if(pin==6)return {ToolPortKind::Return,1.f,.9f,"mouse sample",sizeof(signals::MouseSample)};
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
        const auto accept=[&](const NodusShellInput& input) {
            const auto previous=keys_[0];
            const bool shutter=signals::key_held(keys_,signals::key_f7);
            std::copy(std::begin(input.keys),std::end(input.keys),keys_.begin());
            if (((previous^keys_[0])&press_keys) || shutter!=signals::key_held(keys_,signals::key_f7))
                key_edges_.push_back(keys_);
            for (std::size_t i=0;i<pads_.size();++i) {
                const auto& pad=input.pads[i];
                const bool previous=west(pads_[i]);
                const bool previous_fire=fire(pads_[i]);
                pads_[i]={pad.present,pad.left_x,pad.left_y,pad.right_x,pad.right_y,pad.left_trigger,pad.right_trigger,
                          pad.buttons};
                if (previous!=west(pads_[i])||previous_fire!=fire(pads_[i])) pad_edges_[i].push_back(pads_[i]);
            }
            mouse_[0]+=input.mouse_dx;
            mouse_[1]+=input.mouse_dy;
            mouse_[2]=input.mouse_captured;
            fresh_.fill(true);
        };
        for(NodusShellInput input{};ports.consume(ports.host,0,&input,sizeof(input),&used);) {
            if(used!=sizeof(input))throw std::runtime_error("Invalid shell input record");
            accept(input);
        }
        // Every sample that waits is taken, whatever is still unsent: motion and presses add up, a key or a trigger that
        // changed keeps its edge, and all else is what it is now. A sample left waiting would be play that arrives late.
        for(NodusShellInputV2 sample{};ports.consume(ports.host,5,&sample,sizeof(sample),&used);) {
            if(used!=sizeof(sample))throw std::runtime_error("Invalid shell input sample");
            accept(sample.devices);
            sampled_input_=true;
            for(std::size_t i=0;i<presses_.size();++i)presses_[i]+=sample.mouse_presses[i];
        }
        const auto send=[&](int pin,const void* data,std::size_t bytes) {
            return ports.can_publish(ports.host,pin,1) && ports.publish(ports.host,pin,data,bytes);
        };
        const auto state=[&](int pin,auto& edges,const auto& latest) {
            auto& dirty=fresh_[pin-1];
            if (ports.connected && !ports.connected(ports.host,pin)) { edges.clear(); dirty=false; return; }
            while (!edges.empty() && send(pin,&edges.front(),sizeof(latest))) {
                if (edges.size()==1 && edges.front()==latest) dirty=false;
                edges.pop_front();
            }
            if (edges.empty() && dirty && send(pin,&latest,sizeof(latest))) dirty=false;
        };
        state(1,key_edges_,keys_);
        if(fresh_[1]) {
            const signals::MouseSample mouse_sample{mouse_,presses_};
            if(sampled_input_?send(6,&mouse_sample,sizeof(mouse_sample)):send(2,&mouse_,sizeof(mouse_))) {
                mouse_[0]=mouse_[1]=0.;presses_.fill(0);fresh_[1]=false;
            }
        }
        state(3,pad_edges_[0],pads_[0]);
        state(4,pad_edges_[1],pads_[1]);
    }
private:
    static bool west(const signals::PadState& pad) {
        return pad[0]!=0. && ((int64_t(pad[7])>>signals::pad_button_west)&1)!=0;
    }
    static bool fire(const signals::PadState& pad) {return pad[0]!=0.&&pad[6]>.5;}
    signals::KeySet keys_{};
    signals::MouseHand mouse_{};
    std::array<std::uint64_t,5> presses_{};
    bool sampled_input_{};
    std::array<signals::PadState,2> pads_{};
    std::deque<signals::KeySet> key_edges_;
    std::array<std::deque<signals::PadState>,2> pad_edges_;
    std::array<bool,4> fresh_{};
};

// The Antenna Driver's transmitter: the video mixer's window wire in, the newest frame out on the wire to SDL. A frame is
// pixels, the 8-byte handle of a U8 [h,w,4] RGBA tensor (pixel_frame.h). The transmitter owns each handle it takes in;
// the one it holds is replaced (and destroyed) by a newer frame, and a handle it publishes belongs to the shell, which
// destroys it once presented.
class SdlTransmitterTool final : public ITool {
public:
    ~SdlTransmitterTool() override { if (pending_) nodus_tensor_destroy(pending_); }
    const char* id_cstr() const noexcept override { return "sdl_transmitter"; }
    const char* name_cstr() const noexcept override { return "A/V dish transmitter"; }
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
        if (std::uint64_t frame{}; !pending_ && ports.can_publish(ports.host,1,1) && ports.consume(ports.host,0,&frame,sizeof(frame),&used)) {
            if (used!=sizeof(frame) || !pixel_frame_valid(frame)) {
                if (used==sizeof(frame) && frame) nodus_tensor_destroy(frame);
                throw std::runtime_error("Invalid window video frame");
            }
            nodus::video_profile::mark("antenna_in",frame);
            pending_=frame;
        }
        if (pending_ && ports.can_publish(ports.host,1,1) && ports.publish(ports.host,1,&pending_,sizeof(pending_))) {
            nodus::video_profile::mark("antenna_out",pending_);
            pending_=0;
        }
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
    int32_t row_port_count() const override { return joystick_selector_port+1; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin==joystick_selector_port)
            return {ToolPortKind::Argument,0.f,.94f,"pad selector",sizeof(std::int32_t)};
        if (pin<2) return {ToolPortKind::Argument,0.f,pin==0?.3f:.7f,pin==0?"pad 1":"pad 2",sizeof(signals::PadState)};
        return {ToolPortKind::Return,1.f,.5f,"control",sizeof(signals::PlayerControl)};
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if (!context.row_ports || !context.object) return;
        const auto& ports=*context.row_ports;
        const auto& object=*context.object;
        uint64_t count{};
        const char* storage{};
        auto* select=static_cast<std::int64_t*>(object.field(object.host,"select",&count,&storage));
        if (!storage || std::string_view(storage)!="int64" || count!=1) select=nullptr;
        std::size_t used{};
        for (std::int32_t steps{}; ports.consume(ports.host,joystick_selector_port,&steps,sizeof(steps),&used);) {
            if (used!=sizeof(steps)) throw std::runtime_error("Invalid PAD selector detent");
            if (select) {
                const auto old_slot=(*select>=0 && *select<=2)?*select:0;
                const auto next=(old_slot+(steps?std::int64_t(steps):1))%3;
                *select=(next+3)%3;
            }
        }
        const auto slot=select?*select:0;
        const auto capture_use=[&](const signals::PadState& state) {
            const bool west=state[0]!=0. && ((int64_t(state[7])>>signals::pad_button_west)&1)!=0;
            if (west && !west_) pending_collect_=true;
            west_=west;
            const bool trigger=state[0]!=0.&&state[6]>.5;
            if(trigger&&!trigger_)++pending_fire_;
            trigger_=trigger;
            const bool finder=state[0]!=0. && ((int64_t(state[7])>>signals::pad_button_right_stick)&1)!=0;
            if(finder&&!finder_)pending_finder_=true;
            finder_=finder;
        };
        for (int pin=0;pin<2;++pin)
            for (signals::PadState state{}; ports.consume(ports.host,pin,&state,sizeof(state),&used);) {
                if (used!=sizeof(state)) throw std::runtime_error("Invalid gamepad signal");
                pads_[std::size_t(pin)]=state;
                if (slot==pin+1) capture_use(state);
            }
        const auto* pad=slot==1||slot==2?&pads_[std::size_t(slot-1)]:nullptr;
        const auto buttons=pad?int64_t((*pad)[7]):0;
        const auto button=[buttons](int index) { return ((buttons>>index)&1)!=0; };
        const bool south=pad && (*pad)[0]!=0. && button(signals::pad_button_south);
        const bool jump=south && !south_;
        south_=south;
        if (pad) capture_use(*pad);
        else west_=trigger_=finder_=false;
        if (!pad || (*pad)[0]==0.) {
            pending_collect_=pending_finder_=false;
            const signals::PlayerControl released{0.,0.,0.,0.,0.,0.,double(signals::player_fire),1.};
            if(pending_fire_&&ports.can_publish(ports.host,2,1)&&ports.publish(ports.host,2,&released,sizeof(released)))--pending_fire_;
            return;
        }
        const auto axis=[pad](int index) {
            const double value=(*pad)[std::size_t(index)];
            return std::abs(value)<stick_dead_zone?0.:value;
        };
        const double turn=std::max(context.dt,0.)*stick_look_rate;
        const auto flags=(button(signals::pad_button_left_stick)?signals::player_sprint:0)|(jump?signals::player_jump:0)|
                         (pending_collect_?signals::player_pickup:0)|(pending_fire_?signals::player_fire:0)|
                         (pending_finder_?signals::player_finder:0);
        const signals::PlayerControl control{-axis(signals::pad_left_y),axis(signals::pad_left_x),0.,0.,
                                             axis(signals::pad_right_x)*turn,axis(signals::pad_right_y)*turn,
                                             double(flags),1.};
        if (ports.can_publish(ports.host,2,1) && ports.publish(ports.host,2,&control,sizeof(control))) {
            pending_collect_=pending_finder_=false;
            if(pending_fire_)--pending_fire_;
        }
    }
private:
    std::array<signals::PadState,2> pads_{};
    bool south_{}, west_{}, pending_collect_{};
    bool trigger_{}, finder_{}, pending_finder_{};
    std::uint64_t pending_fire_{};
};

// The Game I/O controller chip: input A is the keyboard and the mouse, input B the Joystick Reader. It adds them
// into one control frame a tick. The number row chooses a slot of the player's hotbar: an order to the inventory.
class GameControllerTool final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "game_controller"; }
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override { return settings_.deserialize(in); }
    const char* name_cstr() const noexcept override { return "Game I/O controllers"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 10; }
    ToolRowPort row_port(int32_t pin) const override {
        if (pin==9) return {ToolPortKind::Return,1.f,.98f,"camera controls",sizeof(PhotoCommand)};
        if(pin==8)return {ToolPortKind::Return,1.f,.95f,"inventory order",sizeof(InventoryOrder)};
        if(pin==7)return {ToolPortKind::Argument,0.f,.95f,"mouse sample",sizeof(signals::MouseSample)};
        if(pin==5)return {ToolPortKind::Argument,0.f,.85f,"wheel",sizeof(double)};
        if(pin==6)return {ToolPortKind::Return,1.f,.85f,"player lens",sizeof(signals::LensAdjustment)};
        if (pin==4) return {ToolPortKind::Return,1.f,.8f,"show signs",1};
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
            if (signals::key_held(keys,signals::key_n) && !signals::key_held(keys_,signals::key_n)) {
                signs_=!signs_;
                signs_changed_=true;
            }
            const auto pressed=[&](int code) { return signals::key_held(keys,code) && !signals::key_held(keys_,code)?1.:0.; };
            const auto camera_control = [&](int key, const char* command) {
                if (pressed(key) && ports.connected && ports.connected(ports.host,9)) {
                    PhotoCommand photo;
                    std::copy_n(command, std::char_traits<char>::length(command), photo.text.begin());
                    camera_pending_.push_back(photo);
                }
            };
            camera_control(signals::key_f7, "camera-menu");
            camera_control(signals::key_slash, "camera-renderer");
            camera_control(signals::key_minus, "camera-standard");
            camera_control(signals::key_equals, "camera-detail");
            const signals::LensAdjustment hand{0.,pressed(signals::key_p),
                pressed(signals::key_rightbracket)-pressed(signals::key_leftbracket),
                pressed(signals::key_period)-pressed(signals::key_comma),pressed(signals::key_v)};
            lens_.projection_steps+=hand.projection_steps;
            lens_.focus_steps+=hand.focus_steps;
            lens_.iris_steps+=hand.iris_steps;
            lens_.finder_presses+=hand.finder_presses;
            if(hand.projection_steps||hand.focus_steps||hand.iris_steps||hand.finder_presses)lens_pending_=true;
            for(int slot=0;slot<10;++slot)if(pressed(signals::key_1+slot)!=0.)slot_=slot;
            keys_=keys;
            const bool collect=signals::key_held(keys_,signals::key_e);
            if (collect && !collect_) pending_collect_=true;
            collect_=collect;
        }
        if (signs_changed_ && ports.can_publish(ports.host,4,1) && ports.publish(ports.host,4,&signs_,1))
            signs_changed_=false;
        while (!camera_pending_.empty() && ports.can_publish(ports.host,9,1) &&
               ports.publish(ports.host,9,&camera_pending_.front(),sizeof(PhotoCommand)))
            camera_pending_.pop_front();
        for(double wheel{};ports.consume(ports.host,5,&wheel,sizeof(wheel),&used);)
            if(used==sizeof(wheel)&&std::isfinite(wheel)) {lens_.focal_steps+=wheel;lens_pending_=true;}
        double dx{}, dy{};
        for (signals::MouseHand hand{}; ports.consume(ports.host,1,&hand,sizeof(hand),&used);) {
            if (used!=sizeof(hand)) throw std::runtime_error("Invalid Game I/O mouse input");
            dx+=hand[0];
            dy+=hand[1];
            play_=hand[2]!=0.;
        }
        if(!pending_fire_&&ports.can_publish(ports.host,3,1)) {
            signals::MouseSample sample{};
            if(ports.consume(ports.host,7,&sample,sizeof(sample),&used)) {
                if(used!=sizeof(sample))throw std::runtime_error("Invalid Game I/O mouse sample");
                dx+=sample.motion[0];dy+=sample.motion[1];play_=sample.motion[2]!=0.;
                pending_fire_+=sample.presses[0]; // left mouse, by ordinary device numbering
            }
        }
        signals::PlayerControl pad{};
        for (signals::PlayerControl frame{}; ports.consume(ports.host,2,&frame,sizeof(frame),&used);) {
            if (used!=sizeof(frame)) throw std::runtime_error("Invalid Joystick Reader input");
            if(int64_t(frame[6])&signals::player_finder) {lens_.finder_presses+=1.;lens_pending_=true;}
            if(int64_t(frame[6])&signals::player_fire)++pending_fire_;
            pad=signals::merge_control(pad,frame);
        }
        if(lens_pending_ && ports.connected && ports.connected(ports.host,6) && ports.can_publish(ports.host,6,1) &&
            ports.publish(ports.host,6,&lens_,sizeof(lens_))) {lens_={};lens_pending_=false;}
        if(!play_)slot_=-1;
        if(slot_>=0 && ports.can_publish(ports.host,8,1)) {
            const InventoryOrder choose{++ticket_,std::int64_t(settings_.player),2,slot_};
            if(ports.publish(ports.host,8,&choose,sizeof(choose)))slot_=-1;
        }
        pending_dx_+=dx;pending_dy_+=dy;pending_pad_x_+=pad[4];pending_pad_y_+=pad[5];
        const auto key=[this](int code) { return signals::key_held(keys_,code)?1.:0.; };
        const bool space=key(signals::key_space)!=0.;
        const bool jump=space && !space_;
        space_=space;
        if (!play_) {
            // Input still clocks the walker's doors and initial pose when
            // uncaptured. A neutral packet carries no movement or use command.
            pending_collect_=false;
            if(!pending_fire_)pending_dx_=pending_dy_=pending_pad_x_=pending_pad_y_=0.;
            const signals::PlayerControl idle{0.,0.,pending_dx_,pending_dy_,pending_pad_x_,pending_pad_y_,
                                               pending_fire_?double(signals::player_fire):0.,pending_fire_?1.:0.};
            if (ports.can_publish(ports.host,3,1)&&ports.publish(ports.host,3,&idle,sizeof(idle))) {
                if(pending_fire_)--pending_fire_;
                pending_dx_=pending_dy_=pending_pad_x_=pending_pad_y_=0.;
            }
            return;
        }
        auto flags=int64_t(pad[6])&~(signals::player_fire|signals::player_finder);
        if (flags & signals::player_pickup) pending_collect_=true;
        if (key(signals::key_lshift) || key(signals::key_rshift)) flags|=signals::player_sprint;
        if (jump) flags|=signals::player_jump;
        if (pending_collect_) flags|=signals::player_pickup;
        if(pending_fire_)flags|=signals::player_fire;
        if (key(signals::key_lctrl) || key(signals::key_rctrl)) flags|=signals::player_crouch;
        else if (key(signals::key_c)) flags|=signals::player_bend;
        const signals::PlayerControl control{std::clamp(key(signals::key_w)-key(signals::key_s)+pad[0],-1.,1.),
                                             std::clamp(key(signals::key_d)-key(signals::key_a)+pad[1],-1.,1.),
                                             pending_dx_,pending_dy_,pending_pad_x_,pending_pad_y_,double(flags),1.};
        if (ports.can_publish(ports.host,3,1) && ports.publish(ports.host,3,&control,sizeof(control))) {
            pending_collect_=false;
            if(pending_fire_)--pending_fire_;
            pending_dx_=pending_dy_=pending_pad_x_=pending_pad_y_=0.;
        }
    }
private:
    signals::KeySet keys_{};
    bool play_{}, space_{}, collect_{}, pending_collect_{}, signs_changed_{};
    signals::LensAdjustment lens_{};
    bool lens_pending_=true;
    std::deque<PhotoCommand> camera_pending_;
    std::uint64_t pending_fire_{};
    double pending_dx_{},pending_dy_{},pending_pad_x_{},pending_pad_y_{};
    GameControllerSettings settings_;
    std::int64_t slot_=-1, ticket_{};
    std::uint8_t signs_=0;
};
}

ITool* make_sdl_input() { return new SdlInputTool; }
ITool* make_sdl_transmitter() { return new SdlTransmitterTool; }
ITool* make_joystick_reader() { return new JoystickReaderTool; }
ITool* make_game_controller() { return new GameControllerTool; }
}

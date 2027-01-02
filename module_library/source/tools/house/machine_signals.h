#pragma once
// The signal formats that travel on the house's wires: what a machine's pin carries. Machines and the shell's
// canvas ports both speak these; nothing here holds state or reaches any object.
#include <array>
#include <cstddef>
#include <cstdint>

namespace studio::signals {
// A player control frame: forward, strafe, look x/y in mouse counts, look x/y in radians, action flags, present.
using PlayerControl = std::array<double,8>;
// Mouse motion x/y since the last dump, and whether the game holds the cursor.
using MouseHand = std::array<double,3>;
struct MouseSample {MouseHand motion{};std::array<std::uint64_t,5> presses{};};
// Keys held: one bit per SDL scancode, 0..511.
using KeySet = std::array<uint64_t,8>;
// One gamepad: present, left x, left y, right x, right y, left trigger, right trigger, buttons held (one bit each).
using PadState = std::array<double,8>;
// The input devices reach the house as the shell's input record (nodus_shell_contract.h, port shell.input); the
// SDL Input node takes it apart onto these wires. No machine reads SDL.
inline bool key_held(const KeySet& keys, int code) {
    return code>=0 && code<512 && ((keys[std::size_t(code>>6)]>>(code&63))&1u);
}
// The scancode and gamepad numbering the shell's input record carries (USB HID scancodes, SDL's pad order).
inline constexpr int key_a=4, key_c=6, key_d=7, key_e=8, key_n=17, key_s=22, key_w=26, key_space=44,
                     key_lctrl=224, key_lshift=225, key_rctrl=228, key_rshift=229;
// The camera's keys, as the old desktop window had them: V the finder, [ ] its focus, comma and period its iris.
inline constexpr int key_1=30, key_0=39;   // the number row in order: 1 to 9, then 0
inline constexpr int key_p=19, key_v=25, key_leftbracket=47, key_rightbracket=48, key_comma=54, key_period=55;
inline constexpr int key_f7=64;
inline constexpr int key_minus=45, key_equals=46, key_slash=56;
// What the player's hand did to the camera since the last packet: the wheel, P, the focus and iris keys, and how often
// the finder was pressed. With the finder open the steps turn the Player Camera's own dials.
struct LensAdjustment {double focal_steps{},projection_steps{},focus_steps{},iris_steps{},finder_presses{};};
inline constexpr int pad_left_x=1, pad_left_y=2, pad_right_x=3, pad_right_y=4;   // index in PadState
inline constexpr int pad_button_south=0, pad_button_west=2, pad_button_left_stick=7, pad_button_right_stick=8;
// Action flags; sprint and jump as Walk / Collide's walk reads them, crouch and bend as its posture codes.
inline constexpr int64_t player_sprint=1, player_jump=2, player_crouch=4, player_bend=8, player_pickup=16, player_fire=32,
                         player_finder=64;   // goes no further than the Game I/O chip
// A browser player's choice of a slot, 1 to 10, above the action flags (0 none). It goes no further than the House Map,
// which orders it of the inventory.
inline constexpr int player_slot_shift=7;
inline constexpr int64_t player_slots=10;
// Or of something they carry, to have in the hand: the item, from 0, above this.
inline constexpr int64_t player_first_item=16, player_items=int64_t{1}<<20;
inline constexpr bool player_choice(int64_t c) {
    return (c>=0&&c<=player_slots)||(c>=player_first_item&&c<player_first_item+player_items);
}

// Two control frames on one input become one: the newest stick position, look summed, flags combined.
inline PlayerControl merge_control(PlayerControl into, const PlayerControl& next) {
    into[0]=next[0];
    into[1]=next[1];
    for (int i=2;i<6;++i) into[i]+=next[i];
    into[6]=double(int64_t(into[6])|int64_t(next[6]));
    into[7]=1.;
    return into;
}
}

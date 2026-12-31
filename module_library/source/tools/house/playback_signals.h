#pragma once
#include "walk_signals.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <limits>

namespace studio::machines {
// Presented playback frame. The presentation client supplies only the authenticated identity,
// actual displayed frame and direction. The scene position is resolved from the native VCR archive.
struct PlaybackPresented {
    std::uint64_t take_ticket{}, frame_ordinal{}; // zero-based ordinal in the recorded movie
    std::array<double,3> direction{};
    std::array<char,64> identity{};
};
inline constexpr std::uint64_t playback_panorama_frame=std::numeric_limits<std::uint64_t>::max();
struct ArchiveNodeReference {
    std::uint64_t take_ticket{}, frame_ordinal{playback_panorama_frame};
};
static_assert(sizeof(ArchiveNodeReference)==16);
static_assert(sizeof(PlaybackPresented)==104 && std::is_trivially_copyable_v<PlaybackPresented>);
// A reliable click on a presented frame. `frame.direction` is the actual world ray
// through the clicked pixel, which need not be the camera's central direction.
struct PlaybackTrigger {
    PlaybackPresented frame{};
    std::array<char,32> calibre{};
};
static_assert(sizeof(PlaybackTrigger)==136 && std::is_trivially_copyable_v<PlaybackTrigger>);
// One ordered input FIFO for the displayed frame and subsequent click events.
// The legacy individual presentation and shot wires remain available on saved houses.
struct PlaybackEvent {
    enum Kind : std::uint32_t { present, use, trigger, live_enter, live_control, live_leave };
    Kind kind{present};
    std::uint32_t reserved{};
    PlaybackPresented frame{};
    std::array<char,32> calibre{};
};
static_assert(sizeof(PlaybackEvent)==144 && std::is_trivially_copyable_v<PlaybackEvent>);
// Live actors use the same ordered device envelope. Each operation has its
// native typed payload; existing presentation and click layouts are unchanged.
inline PlaybackEvent playback_control_event(const KeyedActorControl& control,std::uint64_t session=0) {
    PlaybackEvent event{};event.kind=PlaybackEvent::live_control;
    static_assert(sizeof(KeyedActorControl)+sizeof(session)<=sizeof(PlaybackEvent)-offsetof(PlaybackEvent,frame));
    auto* payload=reinterpret_cast<std::byte*>(&event)+offsetof(PlaybackEvent,frame);
    std::memcpy(payload,&control,sizeof(control));std::memcpy(payload+sizeof(control),&session,sizeof(session));return event;
}
inline KeyedActorControl playback_control(const PlaybackEvent& event) {
    KeyedActorControl control{};
    std::memcpy(&control,reinterpret_cast<const std::byte*>(&event)+offsetof(PlaybackEvent,frame),sizeof(control));return control;
}
inline std::uint64_t playback_session(const PlaybackEvent& event) {
    std::uint64_t session{};
    if(event.kind==PlaybackEvent::live_control)std::memcpy(&session,reinterpret_cast<const std::byte*>(&event)+offsetof(PlaybackEvent,frame)+sizeof(KeyedActorControl),sizeof(session));
    else std::memcpy(&session,event.calibre.data(),sizeof(session));
    return session;
}
inline std::uint64_t playback_seat_kind(const PlaybackEvent& event) {
    std::uint64_t seat_kind{};
    if (event.kind == PlaybackEvent::live_enter)
        std::memcpy(&seat_kind, event.calibre.data() + sizeof(std::uint64_t), sizeof(seat_kind));
    return seat_kind;
}
inline PlaybackEvent playback_mode_event(PlaybackEvent::Kind kind,const PlaybackPresented& view,std::uint64_t session) {
    PlaybackEvent event{kind,0,view,{}};std::memcpy(event.calibre.data(),&session,sizeof(session));return event;
}
} // namespace studio::machines

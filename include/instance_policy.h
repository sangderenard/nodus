#pragma once
// How an instance fuses and encapsidates itself, read and changed as text (canvas_hook.h InstancePolicy). An order is
// lines; the whole vocabulary is here, and none of it names a file or a program: the checkout and the row builder are the
// instance's own (--fuse-itself, --fuse-tools), so an order that came over a link can start nothing new.
//
//   say                              nothing but the answer
//   fusing on | off                  the table that fuses this graph runs, or stands still; what is fused stays
//   fusing set NAME NUMBER           one of kNumbers (fuse_keeper.cpp says what each is)
//   fusing apart [CANVAS TABLE]      that fused table, or all of them, as the tables they were made of again
//   capsules on [at CANVAS TABLE]    that table, or every fused one, goes on as a console program of its own (row_capsule.h),
//                                    off the tick, asleep once it is idle and started by input; a table of several rows is
//                                    fused first
//   capsules off [at CANVAS TABLE]   it, or every one made so, runs here again from where it was
//   capsules auto | awake | rest     every encapsidated table sleeps by itself when nothing comes, or stays awake, or sleeps now
//   capsules again                   one that failed may start again
//   capsules set fast|slow|idle MS   its periods, and how long nothing has to come before it sleeps; for all of them, also
//                                    for those made later
//     each may end in "at CANVAS TABLE" for that one only
//   stop                             by itself: the program that runs this graph ends as it does by its own Stop, a moment after it
//                                    has answered, and saves what it would save then
//
//   at NAME                          first line: the lines after it are for the linked instance this one calls NAME, and the answer
//                                    is "asked N"; "at NAME", "answer N" asks how that stands: "answered N 1|0" and what it said
//
// The answer, lines too, a canvas and a table as a TimingSnapshot numbers them:
//   fusing on|off|none      none: this graph never had that table
//   able 0|1                whether it can be switched on: it knows a checkout and a builder
//   now TEXT                what the table that fuses is at
//   number NAME N
//   fused CANVAS TABLE TABLES LABEL
//   periods FAST SLOW IDLE  what the next table to be encapsidated gets
//   capsule CANVAS TABLE STATE awake|auto FAST SLOW IDLE LABEL
//   made CANVAS TABLE TEXT  one that was made by "capsules on" and can be undone; TEXT: why it failed or will not sleep
//   could CANVAS TABLE LABEL   one that could be encapsidated
#include <cstddef>
#include <cstdint>

namespace nodus::instance_policy {

inline constexpr size_t kMostOrder = 4096;
inline constexpr const char* kNumbers[] = {"quiet", "look", "patience", "rest", "shift", "gain", "slack", "least", "own", "faster"};

// An encapsidated table's own setting, as its row saves and takes it (exec_row.cpp). `changed` 0: as the host declared it.
struct CapsulePolicy {
    enum State : uint32_t { dormant, waking, running, failed };
    enum Now : uint32_t { nothing, rest, again };
    static constexpr uint32_t kMagic = 0x3150434Eu;       // "NCP1"
    uint32_t magic = kMagic, changed = 0, awake = 0;
    uint32_t fast_ms = 0, slow_ms = 0, idle_ms = 0;
    uint32_t now = nothing;                               // done once, when it is taken; never saved
    uint32_t state = dormant;                             // for whoever reads it
    bool ok() const {
        return magic == kMagic && changed <= 1 && awake <= 1 && now <= again && fast_ms && fast_ms <= slow_ms && slow_ms <= 3600000 &&
               slow_ms <= idle_ms && idle_ms <= 86400000;
    }
};
static_assert(sizeof(CapsulePolicy) == 32);

}  // namespace nodus::instance_policy

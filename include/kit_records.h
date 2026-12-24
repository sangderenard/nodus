#pragma once
// Kits: a group of tables, compiled as one row (fuse_source.h), that another instance lays and runs as a table of its
// own. Owner, 2026-12-23: a kit is "an assembled plan for someone else to take over a cloned subgraph"; it works there
// by itself, or takes what it needs and gives what it makes through its roots, and each root is a cable of its own
// between the two instances (nodus_headless_cross_cable), introduced over their hub.
//
// The instance that makes a kit keeps it in a planter row (module_library/source/tools/kit_plant.cpp) beside the link
// its orders go over, to the other side's row worker (row_worker.cpp). The row's settings are the kit's whole record, so
// a saved canvas brings its kits back, and the worker is asked again until it has them:
//   kBuildRow   as for any row that travels: the kit's source, built there for that processor
//   kLayKit     inputs: the kit's key (U64[1]), then its KitPlan (U8). The worker asks its own canvas (hook LayKit) for a
//               table of that one row, set as the plan says, with one cable for each port. Asking again is harmless: the
//               answer is how the kit stands there. status kRowMissing: the row is not built there yet.
//   kLiftKit    inputs: the key. The kit's table is stopped there; a later kLayKit starts it again.
// A kit whose place is this instance (`local`) is never sent: its table is laid in the group's own canvas when it is
// planted, so the planter has nothing to ask and holds it as laid (or lifted). Its plan's ports only say which port is which.
#include "row_program.h"

namespace nodus::work {

constexpr uint64_t kLayKit = 0x5F54494B5F59414Cull, kLiftKit = 0x54494B5F5446494Cull;

// One port of the kit's row, in the row's order. `link` is the name its cable's link is offered under over the hub; two
// ports may share one link, one each way.
struct KitPort { bool output = false; std::string link; uint32_t slots = 64; };
struct KitPlan {
    uint64_t key = 0;                    // the kit's parcel's
    std::vector<uint8_t> state;          // what the row is set to
    std::vector<KitPort> ports;
    int32_t mode = -1, clock = 0, skip = 0;   // how the group's tables ran: the kit's table runs so there
    std::vector<uint8_t> encode() const {
        Writer w; w.u(0x3154494B, 4); w.u(key); w.blob(state); w.u(ports.size());
        for (const auto& p : ports) { w.u(p.output, 1); w.str(p.link); w.u(p.slots, 4); }
        w.u(uint32_t(mode), 4); w.u(uint32_t(clock), 4); w.u(uint32_t(skip), 4);
        return w.b;
    }
    bool decode(const std::vector<uint8_t>& b) {
        Reader r(b); KitPlan k;
        if (r.u(4) != 0x3154494B) return false;
        k.key = r.u(); k.state = r.blob();
        for (uint64_t i = 0, n = r.u(); i < n && r.ok && n <= 256; ++i) { KitPort p; p.output = r.u(1) != 0; p.link = r.str(); p.slots = uint32_t(r.u(4)); k.ports.push_back(std::move(p)); }
        k.mode = int32_t(r.u(4)); k.clock = int32_t(r.u(4)); k.skip = int32_t(r.u(4));
        if (!r.ok || r.at != b.size() || !k.key) return false;
        for (const auto& p : k.ports) if (p.link.empty() || p.link.size() > 56 || !p.slots || p.slots > 65536) return false;
        *this = std::move(k); return true;
    }
};

// How far a kit has really got. Each step is a thing that exists: the planter says so only once the worker has.
enum KitStage : uint32_t {
    kKitPlanned = 0,     // compiled here and held by the planter; nothing has been heard from the other side
    kKitAsked = 1,       // the worker has been asked whether it holds the row
    kKitSent = 2,        // its source is on the way, or being built there
    kKitBuilt = 3,       // built there, for that processor
    kKitLaid = 4,        // its table and cables are laid there
    kKitRefused = 5,     // the other side will not have it; `said` holds why
    kKitLifted = 6,      // taken back: its table there is stopped
};

// How far a copy of a whole instance has really got (nodus_headless_copy_instance). Each step is a thing that exists.
enum CopyStage : int32_t {
    kCopyBuilding = 1,   // its rows are being built again from their source, one library after another
    kCopyWritten = 2,    // its canvas and what starts it are written; an independent copy waits here to be started
    kCopyStarted = 3,    // a child: its process is running
    kCopyLinked = 4,     // it has dialled in here over its own link
    kCopySeen = 5,       // its graph has been seen here: it runs as an instance of its own
    kCopyRefused = 6,    // it could not be made; `said` holds why
    kCopyEnded = 7,      // a child: its process has ended
};

// A cable end of the group that the kit's port stands for: table and contact in the group's canvas.
struct KitEnd { int32_t module = -1, contact = -1; bool output = false; };
// One kit as its planter keeps it.
struct Kit {
    uint64_t key = 0;
    std::string place;                   // the group's canvas, as nodus_headless_find_place reads it ("" the top one)
    std::vector<int32_t> tables;         // the group, in that canvas
    std::vector<KitEnd> ends;            // one for each port
    std::vector<uint8_t> parcel;         // its source, as RowParcel::encode writes it: what the worker builds
    KitPlan plan;
    bool handed = false;                 // the group's cables are on the roots and its tables stopped: the other side runs it
    bool local = false;                  // its place is this instance: the kit's table is laid in the group's own canvas, with no roots
    bool lifted = false;                 // asked to be taken back
    // not saved: where it stands
    uint32_t stage = kKitPlanned;
    std::string said;
};
struct KitPlantSettings {
    static constexpr uint32_t kMagic = 0x31544C50u;
    std::vector<Kit> kits;
    // `stages`: also where each stands, for a reader. A planter set from these bytes keeps what it has heard itself.
    std::vector<uint8_t> encode(bool stages) const {
        Writer w; w.u(kMagic, 4); w.u(stages, 4); w.u(kits.size());
        for (const auto& k : kits) {
            w.u(k.key); w.str(k.place); w.u(k.tables.size());
            for (const auto t : k.tables) w.u(uint32_t(t), 4);
            w.u(k.ends.size());
            for (const auto& e : k.ends) { w.u(uint32_t(e.module), 4); w.u(uint32_t(e.contact), 4); w.u(e.output, 1); }
            w.blob(k.parcel); w.blob(k.plan.encode()); w.u(uint32_t(k.handed) | uint32_t(k.local) << 1, 1); w.u(k.lifted, 1);
            if (stages) { w.u(k.stage, 4); w.str(k.said); }
        }
        return w.b;
    }
    bool decode(const std::vector<uint8_t>& b) {
        Reader r(b); KitPlantSettings s;
        if (r.u(4) != kMagic) return false;
        const bool stages = r.u(4) != 0;
        for (uint64_t i = 0, n = r.u(); i < n && r.ok && n <= 4096; ++i) {
            Kit k;
            k.key = r.u(); k.place = r.str();
            for (uint64_t t = 0, c = r.u(); t < c && r.ok && c <= 4096; ++t) k.tables.push_back(int32_t(r.u(4)));
            for (uint64_t e = 0, c = r.u(); e < c && r.ok && c <= 256; ++e) { KitEnd x; x.module = int32_t(r.u(4)); x.contact = int32_t(r.u(4)); x.output = r.u(1) != 0; k.ends.push_back(x); }
            k.parcel = r.blob();
            if (k.parcel.empty() || !k.plan.decode(r.blob())) return false;
            { const uint64_t f = r.u(1); k.handed = (f & 1) != 0; k.local = (f & 2) != 0; }
            k.lifted = r.u(1) != 0;
            if (stages) { k.stage = uint32_t(r.u(4)); k.said = r.str(); }
            if (k.key != k.plan.key || k.ends.size() != k.plan.ports.size()) return false;
            s.kits.push_back(std::move(k));
        }
        if (!r.ok || r.at != b.size()) return false;
        *this = std::move(s); return true;
    }
    bool serialize(OutputArchive& out, bool stages) const {
        const auto b = encode(stages);
        const uint64_t n = b.size();
        return out.write(&n, sizeof(n)) && out.write(b.data(), b.size());
    }
    bool deserialize(InputArchive& in) {
        uint64_t n = 0;
        if (!in.read(&n, sizeof(n)) || n < 16 || n > (uint64_t(256) << 20)) return false;
        std::vector<uint8_t> b(static_cast<size_t>(n));
        return in.read(b.data(), b.size()) && decode(b);
    }
};

inline std::string kit_name(uint64_t key) { char b[20]; std::snprintf(b, sizeof(b), "%016llx", static_cast<unsigned long long>(key)); return b; }

}  // namespace nodus::work

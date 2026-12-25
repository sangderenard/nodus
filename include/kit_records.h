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
//               A third input (U64[1]) asks only whether it stands: the plan is then its head (KitPlan::head), nothing
//               is laid from it, and kRowMissing says the kit's table is not there.
//   kLiftKit    inputs: the key. The kit's table is stopped there; a later kLayKit starts it again.
//               With a second input it is cleared (owner, 2026-12-24: "the common connection gets the signal from the
//               home canvas to clear its canvas"): its table and its roots' tables are taken out of that canvas, and a
//               later kLayKit lays it from nothing.
//   kDutyKit    inputs: the key, then a KitDuty (U8). For a kit carried whole that is laid and not handed over
//               (docs/TWIN_DUTY.md): which of its tables run there. The worker asks its own canvas (hook StandKit), and
//               every other table under the kit's that holds no canvas is stopped. Nothing is changed when a table it
//               names is not there or cannot run there; the answer says why. kRowMissing: the kit does not stand there.
// A kit carried whole (owner, 2026-12-23: "nodus can fuse canvases, all the problems we have can be shifted to the right
// ports ... not all ports are the same") is a table as it stands, with the canvas its canvas row holds: nothing is compiled
// together, and nothing inside it changes when it runs. Its plan names the table's rows and each row library the canvas
// uses (`needs`), which the worker builds one after another before it lays the table. A wire that came straight to a
// table inside the canvas from the tree's top (nodus_headless_join, _connect_across) is a root already: at home its own
// FIFO is the root's from the hand-over on, and there the root is joined to the same table and contact.
// Capacity (owner, 2026-12-24: "capacity based contracts that become compensated parts or dead portions of the graph"):
// the other side answers for each row library whether it can build it. One it cannot is not the kit's end: the plan
// names it (`absent`, with the row it would have made), the kit is laid without it, and every table there that holds
// such a row is laid stopped, a dead portion that the laying's answer counts. What runs it instead is this side's to
// arrange: the tables here are untouched until the kit is handed over.
// A kit whose place is this instance (`local`) is never sent: its table is laid in the group's own canvas when it is
// planted, so the planter has nothing to ask and holds it as laid (or lifted). Its plan's ports only say which port is which.
#include "row_program.h"

namespace nodus::work {

constexpr uint64_t kLayKit = 0x5F54494B5F59414Cull, kLiftKit = 0x54494B5F5446494Cull, kDutyKit = 0x54494B5F59545544ull;

// One port of the kit's row, in the row's order. `link` is the name its cable's link is offered under over the hub; two
// ports may share one link, one each way.
// A carried kit's port also says where its cable goes there: `contact` of the kit's own table, or, with `inner`, of the
// table at that place under the kit's table (the labels down to it, '|' between), which a wire reached directly.
// `bytes`: the cable's tokens are that many bytes each, not tensors (0: tensors).
struct KitPort { bool output = false; std::string link; uint32_t slots = 64; int32_t contact = -1; std::string inner; uint32_t bytes = 0; };
// One row of a carried kit's table, as gp_canvas_get_module_row gives it; `id` without its version, `state` a Tool row's.
struct KitRow { int32_t kind = 1, tool = 0, attachments = 0, origin = 1; std::string id; std::vector<uint8_t> state; };
// A wire between two tables inside a carried kit's canvases, by their places under the kit's table; laid again there.
struct KitWire { std::string from, to; int32_t from_contact = 0, to_contact = 0; bool joined = true; std::string contract; };
struct KitPlan {
    uint64_t key = 0;                    // the kit's parcel's; a carried kit's is of its place and what it needs
    std::vector<uint8_t> state;          // what the row is set to
    std::vector<KitPort> ports;
    int32_t mode = -1, clock = 0, skip = 0;   // how the group's tables ran: the kit's table runs so there
    // A carried kit only: its table's rows, the key of each row library its canvases use, the wires inside it.
    std::vector<KitRow> rows;
    std::vector<uint64_t> needs;
    std::vector<KitWire> wires;
    // Row libraries the other side said it cannot build, each with the row it makes: laid without, their tables stopped.
    std::vector<std::pair<uint64_t, std::string>> absent;
    bool is_absent(uint64_t need) const { for (const auto& a : absent) if (a.first == need) return true; return false; }
    bool carried() const { return !rows.empty(); }
    // The plan without what only a first laying needs (a canvas's whole state may be a hundred megabytes): enough to
    // find the kit's table there and open its roots again. Asked with "only if it stands", it is never laid from.
    KitPlan head() const {
        KitPlan h; h.key = key; h.ports = ports; h.mode = mode; h.clock = clock; h.skip = skip; h.needs = needs; h.absent = absent;
        for (const auto& r : rows) { KitRow x = r; x.state.clear(); h.rows.push_back(std::move(x)); }
        return h;
    }
    std::vector<uint8_t> encode() const {
        Writer w; w.u(!carried() ? 0x3154494B : absent.empty() ? 0x3254494B : 0x3354494B, 4); w.u(key); w.blob(state); w.u(ports.size());
        for (const auto& p : ports) {
            w.u(p.output, 1); w.str(p.link); w.u(p.slots, 4);
            if (carried()) { w.u(uint32_t(p.contact), 4); w.str(p.inner); w.u(p.bytes, 4); }
        }
        w.u(uint32_t(mode), 4); w.u(uint32_t(clock), 4); w.u(uint32_t(skip), 4);
        if (!carried()) return w.b;
        w.u(rows.size());
        for (const auto& r : rows) { w.u(uint32_t(r.kind), 4); w.u(uint32_t(r.tool), 4); w.u(uint32_t(r.attachments), 4); w.u(uint32_t(r.origin), 4); w.str(r.id); w.blob(r.state); }
        w.u(needs.size());
        for (const auto n : needs) w.u(n);
        w.u(wires.size());
        for (const auto& x : wires) { w.str(x.from); w.u(uint32_t(x.from_contact), 4); w.str(x.to); w.u(uint32_t(x.to_contact), 4); w.u(x.joined, 1); w.str(x.contract); }
        if (!absent.empty()) { w.u(absent.size()); for (const auto& a : absent) { w.u(a.first); w.str(a.second); } }
        return w.b;
    }
    bool decode(const std::vector<uint8_t>& b) {
        Reader r(b); KitPlan k;
        const uint64_t magic = r.u(4);
        const bool lacking = magic == 0x3354494B, whole = magic == 0x3254494B || lacking;
        if (magic != 0x3154494B && !whole) return false;
        k.key = r.u(); k.state = r.blob();
        for (uint64_t i = 0, n = r.u(); i < n && r.ok && n <= 256; ++i) {
            KitPort p; p.output = r.u(1) != 0; p.link = r.str(); p.slots = uint32_t(r.u(4));
            if (whole) { p.contact = int32_t(r.u(4)); p.inner = r.str(); p.bytes = uint32_t(r.u(4)); }
            k.ports.push_back(std::move(p));
        }
        k.mode = int32_t(r.u(4)); k.clock = int32_t(r.u(4)); k.skip = int32_t(r.u(4));
        if (whole) {
            for (uint64_t i = 0, n = r.u(); i < n && r.ok && n <= 4096; ++i) {
                KitRow x; x.kind = int32_t(r.u(4)); x.tool = int32_t(r.u(4)); x.attachments = int32_t(r.u(4)); x.origin = int32_t(r.u(4)); x.id = r.str(); x.state = r.blob();
                k.rows.push_back(std::move(x));
            }
            for (uint64_t i = 0, n = r.u(); i < n && r.ok && n <= 4096; ++i) k.needs.push_back(r.u());
            for (uint64_t i = 0, n = r.u(); i < n && r.ok && n <= 65536; ++i) {
                KitWire x; x.from = r.str(); x.from_contact = int32_t(r.u(4)); x.to = r.str(); x.to_contact = int32_t(r.u(4)); x.joined = r.u(1) != 0; x.contract = r.str();
                k.wires.push_back(std::move(x));
            }
            if (lacking) for (uint64_t i = 0, n = r.u(); i < n && r.ok && n <= 4096; ++i) { const uint64_t need = r.u(); k.absent.push_back({need, r.str()}); }
            if (k.rows.empty()) return false;
        }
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
// A carried kit's end may be a wire instead: the one between `outer` (a table's place in this tree, and its contact)
// and `inner` (the same for the table inside the kit), whose FIFO the root takes.
// A row library a carried kit still needs packed: the version its history names (40 hex), and a row it makes.
struct KitWant { std::string version, row; };
struct KitEnd { int32_t module = -1, contact = -1; bool output = false; std::string outer, inner; int32_t outer_contact = 0, inner_contact = 0; };
// Which tables of a kit carried whole run on the other instance (docs/TWIN_DUTY.md): each a place under the kit's own
// table, as its plan names the tables inside it. None: the whole kit stands stopped there.
struct KitDuty {
    static constexpr uint32_t kMagic = 0x59545544u;
    std::vector<std::string> run;
    std::vector<uint8_t> encode() const { Writer w; w.u(kMagic, 4); w.u(run.size()); for (const auto& p : run) w.str(p); return w.b; }
    bool decode(const std::vector<uint8_t>& b) {
        Reader r(b); KitDuty d;
        if (r.u(4) != kMagic) return false;
        for (uint64_t i = 0, n = r.u(); i < n && r.ok && n <= 65536; ++i) d.run.push_back(r.str());
        if (!r.ok || r.at != b.size()) return false;
        *this = std::move(d); return true;
    }
};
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
    bool wipe = false;                   // lifted, and to be cleared from the other instance's canvas; false again once it is
    bool stays = false;                  // handed over, it stays so when a root loses its link; otherwise it comes home at once
    bool carried = false;                // a table carried whole with its canvas; `parcel` and `more` are its row libraries' sources
    std::vector<std::vector<uint8_t>> more;
    // A carried kit is packed after it is planted, a library at a time, by the packer row beside its planter
    // (kit_pack.cpp): `wants` is what is still to come, read from the checkout `repo`. Each one packed joins `parcel`
    // and `more`, and its key joins the plan's `needs`, in the same order.
    std::string repo;
    std::vector<KitWant> wants;
    std::vector<std::string> made;       // the row each packed source makes, in their order (none for a kit from before)
    // Duty (docs/TWIN_DUTY.md), for a kit carried whole that is laid and not handed over. `duty`: what the other side is
    // to run, each change of it counted in `duty_asked`. `away`: what stands stopped here because the other side runs it.
    // `duty_held` is the change the other side has answered and `duty_said` what it said: the planter's own, like `stage`.
    bool dutied = false;
    KitDuty duty;
    uint32_t duty_asked = 0, duty_held = 0;
    std::vector<std::string> away;
    std::string duty_said;
    // not saved: where it stands. `built`: how many of its sources the other side has built.
    uint32_t stage = kKitPlanned, built = 0;
    std::string said;
    size_t packed() const { return carried ? plan.needs.size() : 1; }
    const std::vector<uint8_t>& part(size_t i) const { return i ? more[i - 1] : parcel; }
    uint64_t part_key(size_t i) const { return carried ? plan.needs[i] : key; }
};
struct KitPlantSettings {
    static constexpr uint32_t kMagic = 0x31544C50u;
    std::vector<Kit> kits;
    // `stages`: also where each stands, for a reader. A planter set from these bytes keeps what it has heard itself.
    std::vector<uint8_t> encode(bool stages) const {
        Writer w; w.u(kMagic, 4); w.u(stages ? 2 : 0, 4); w.u(kits.size());
        for (const auto& k : kits) {
            w.u(k.key); w.str(k.place); w.u(k.tables.size());
            for (const auto t : k.tables) w.u(uint32_t(t), 4);
            w.u(k.ends.size());
            for (const auto& e : k.ends) { w.u(uint32_t(e.module), 4); w.u(uint32_t(e.contact), 4); w.u(e.output, 1); }
            const bool wired = std::any_of(k.ends.begin(), k.ends.end(), [](const KitEnd& e) { return !e.inner.empty(); });
            w.blob(k.parcel); w.blob(k.plan.encode()); w.u(uint32_t(k.handed) | uint32_t(k.local) << 1 | uint32_t(k.carried) << 2 | uint32_t(wired) << 3 | uint32_t(k.stays) << 4 | uint32_t(!k.wants.empty()) << 5 | uint32_t(!k.made.empty()) << 6 | uint32_t(k.wipe) << 7, 1); w.u(uint32_t(k.lifted) | uint32_t(k.dutied) << 1, 1);
            if (k.carried) {
                w.u(k.more.size());
                for (const auto& p : k.more) w.blob(p);
            }
            if (wired) for (const auto& e : k.ends) { w.str(e.outer); w.u(uint32_t(e.outer_contact), 4); w.str(e.inner); w.u(uint32_t(e.inner_contact), 4); }
            if (!k.wants.empty()) {
                w.str(k.repo); w.u(k.wants.size());
                for (const auto& x : k.wants) { w.str(x.version); w.str(x.row); }
            }
            if (!k.made.empty()) { w.u(k.made.size()); for (const auto& x : k.made) w.str(x); }
            if (k.dutied) { w.blob(k.duty.encode()); w.u(k.duty_asked, 4); w.u(k.duty_held, 4); w.str(k.duty_said); w.u(k.away.size()); for (const auto& x : k.away) w.str(x); }
            if (stages) { w.u(k.stage, 4); w.str(k.said); w.u(k.built, 4); }
        }
        return w.b;
    }
    bool decode(const std::vector<uint8_t>& b) {
        Reader r(b); KitPlantSettings s;
        if (r.u(4) != kMagic) return false;
        const uint64_t stages = r.u(4);      // 1: each kit's stage and what was said; 2: also how many sources are built there
        for (uint64_t i = 0, n = r.u(); i < n && r.ok && n <= 4096; ++i) {
            Kit k;
            k.key = r.u(); k.place = r.str();
            for (uint64_t t = 0, c = r.u(); t < c && r.ok && c <= 4096; ++t) k.tables.push_back(int32_t(r.u(4)));
            for (uint64_t e = 0, c = r.u(); e < c && r.ok && c <= 256; ++e) { KitEnd x; x.module = int32_t(r.u(4)); x.contact = int32_t(r.u(4)); x.output = r.u(1) != 0; k.ends.push_back(x); }
            k.parcel = r.blob();
            if (!k.plan.decode(r.blob())) return false;
            bool wired = false, packing = false, named = false;
            { const uint64_t f = r.u(1); k.handed = (f & 1) != 0; k.local = (f & 2) != 0; k.carried = (f & 4) != 0; wired = (f & 8) != 0; k.stays = (f & 16) != 0; packing = (f & 32) != 0; named = (f & 64) != 0; k.wipe = (f & 128) != 0; }
            if (k.parcel.empty() && !packing) return false;
            { const uint64_t f = r.u(1); k.lifted = (f & 1) != 0; k.dutied = (f & 2) != 0; }
            if (k.carried) for (uint64_t p = 0, c = r.u(); p < c && r.ok && c <= 4096; ++p) k.more.push_back(r.blob());
            if (wired) for (auto& e : k.ends) { e.outer = r.str(); e.outer_contact = int32_t(r.u(4)); e.inner = r.str(); e.inner_contact = int32_t(r.u(4)); }
            if (packing) {
                k.repo = r.str();
                for (uint64_t x = 0, c = r.u(); x < c && r.ok && c <= 4096; ++x) { KitWant want; want.version = r.str(); want.row = r.str(); k.wants.push_back(std::move(want)); }
                if (!k.carried || k.wants.empty()) return false;
            }
            if (named) for (uint64_t x = 0, c = r.u(); x < c && r.ok && c <= 4096; ++x) k.made.push_back(r.str());
            if (k.dutied) {
                if (!k.duty.decode(r.blob())) return false;
                k.duty_asked = uint32_t(r.u(4)); k.duty_held = uint32_t(r.u(4)); k.duty_said = r.str();
                for (uint64_t x = 0, c = r.u(); x < c && r.ok && c <= 65536; ++x) k.away.push_back(r.str());
            }
            if (stages) { k.stage = uint32_t(r.u(4)); k.said = r.str(); if (stages >= 2) k.built = uint32_t(r.u(4)); }
            if (k.carried && k.plan.needs.size() != (k.parcel.empty() ? 0 : 1 + k.more.size())) return false;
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

// What a planter asks its packer for (kit_pack.cpp), and what comes back: one row library's source as a RowParcel, read
// from the history the library's version names. `index`: which of the kit's sources this is, so an order asked twice is
// answered twice harmlessly. A part with no parcel says why there is none.
struct PackOrder {
    uint64_t kit = 0; uint32_t index = 0; std::string repo, version, row;
    std::vector<uint8_t> encode() const { Writer w; w.u(0x314F4B50, 4); w.u(kit); w.u(index, 4); w.str(repo); w.str(version); w.str(row); return w.b; }
    bool decode(const std::vector<uint8_t>& b) {
        Reader r(b); if (r.u(4) != 0x314F4B50) return false;
        kit = r.u(); index = uint32_t(r.u(4)); repo = r.str(); version = r.str(); row = r.str();
        return r.ok && r.at == b.size() && kit;
    }
};
struct PackPart {
    uint64_t kit = 0; uint32_t index = 0; std::string why; std::vector<uint8_t> parcel;
    std::vector<uint8_t> encode() const { Writer w; w.u(0x31504B50, 4); w.u(kit); w.u(index, 4); w.str(why); w.blob(parcel); return w.b; }
    bool decode(const std::vector<uint8_t>& b) {
        Reader r(b); if (r.u(4) != 0x31504B50) return false;
        kit = r.u(); index = uint32_t(r.u(4)); why = r.str(); parcel = r.blob();
        return r.ok && r.at == b.size() && kit;
    }
};

inline std::string kit_name(uint64_t key) { char b[20]; std::snprintf(b, sizeof(b), "%016llx", static_cast<unsigned long long>(key)); return b; }

}  // namespace nodus::work

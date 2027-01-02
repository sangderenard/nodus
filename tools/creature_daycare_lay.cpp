// creature_daycare_lay: the Creature Day Care, a level that is one machine. Its face is drawn in the window's own canvas
// (creature_boxes, creature_overlay), which is told what there is to draw (creature_news); behind it, out of view, stand the boards: one for each network card, the carousel they are seated in, the
// worker that runs their tries, the front panel and the supply with its power switch. The canvas holds the machine and nothing else.
//
//   creature_daycare_lay lay <rows> <trainer> <adams> <trained weights> <level> <window's port> <nodus root>
//       rows      a folder of the built row libraries, <id>.dll, in the level: a canvas names each by its path. What is made of the optimizer products goes beside it, in library
//       trainer   creature_try.dll, creature_bodies.bin, board.txt, board.bin and net_<card>.txt, where the level is to find them
//       adams     the compiled optimizer products, <adam...>/nodus-row-tool-product.receipt
//       trained   the file the trainer's window keeps, for the herd's own network
//       level     the folder it is laid in: creature-day-care.canvas, creature-day-care.head.canvas, and cards/<card>.fields, what each board keeps. Those
//                 that are there already stay as they are
//   creature_daycare_lay free <canvas>...       sets every board of a level that is there to run free, and the pictures a second. It is not laid again
//   creature_daycare_lay check <canvas>...      loads what was laid and says what is in it. Nothing is stepped or started by either.
#include "house_build/policy_port.h"
#include "house/board_fields.h"
#include "house/card_carousel.h"
#include "house/creature_cards.h"
#include "house/creature_controls.h"
#include "house/creature_trainer_start.h"
#include "law_worker.h"
#include "nodus_headless_abi.h"
#include "nodus_shell_contract.h"
#include "platform_library.h"
#include "port_empty.h"
#include "port_split.h"
#include "tcp_byte_stream_tool.h"

#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>

namespace {
namespace fs = std::filesystem;
using namespace studio::machines;
using Canvas = NodusHeadlessGraph;
using Numbers = std::vector<double>;

constexpr std::uint64_t most_news = 64ull * 1024 * 1024;
constexpr double mains_volts = 120.;
constexpr double pictures = 60.;                                                     // a second: one for every tick
constexpr int each_tick = 1, hands = 1000;      // clocks: 1 is the canvas's own, the other is microseconds

[[noreturn]] void refuse(const std::string& why) { throw std::runtime_error(why); }
void need(bool ok, const std::string& why) { if (!ok) refuse(why); }
template<class S> std::vector<std::uint8_t> bytes_of(const S& settings, const std::string& what) {
    MemoryOutputArchive out;
    need(settings.serialize(out), "The settings of " + what + " are not sound");
    return {out.bytes.begin(), out.bytes.end()};
}
int pin(int row, int port) { return GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE + port; }
NodusHeadlessFifoConfig records(int bytes, int slots, bool latest = false) { return {bytes, slots, latest ? slots : 0, -1, 2, 0, 0}; }
NodusHeadlessFifoConfig tensors(int slots) { return {8, slots, 0, nodus_headless_abstract_tensor_type_id(), 2, 16, 0}; }

struct End { int table{}, row{}, port{}; };

// Every board runs Free, on a worker of its own, so none waits for another. Most run once for each of the canvas's ticks; what the mouse and the news go
// through comes every millisecond.
void set_free(Canvas* g) {
    static const std::map<std::string, int> clocks{{"Window", hands}, {"Device", hands}, {"Device news", hands}, {"Overlay", hands}, {house_build::graph_view_table_name, hands}};
    for (int t = 0; t < nodus_headless_get_module_count(g); ++t) {
        const int rows = nodus_headless_get_module_row_count(g, t);
        char text[256]{};
        nodus_headless_module_identity(g, t, text, sizeof(text));
        bool holds{};                                                               // a canvas of its own inside: what is in there is free, and its clock is this one's
        for (int r = 0; r < rows; ++r) if (auto* inside = nodus_headless_row_canvas(g, t, r)) { set_free(inside); holds = true; }
        if (!rows || holds) continue;
        const auto own = clocks.find(text);
        const int clock = own == clocks.end() ? each_tick : own->second;
        need(nodus_headless_set_module_exec_mode(g, t, 3) && nodus_headless_set_module_free_clock(g, t, clock), std::string("Cannot let run free: ") + text);
    }
}

struct Lay {
    Canvas* canvas{};
    fs::path rows;
    std::map<std::string, std::string> ids;

    int table(const std::string& name) const {
        GP_CanvasModuleDesc d{};
        const int at = nodus_headless_get_module_count(canvas);
        d.x = 28 + 450 * (at % 4); d.y = 112 + 460 * (at / 4); d.w = 420; d.h = 430;
        std::snprintf(d.label, sizeof(d.label), "%s", name.c_str());
        const int t = nodus_headless_add_module(canvas, &d);
        need(t >= 0 && nodus_headless_claim_module_identity(canvas, t, name.c_str(), nullptr, 0) && nodus_headless_set_module_stack_contract(canvas, t, 1) &&
             nodus_headless_set_module_empty_input(canvas, t, 1), "Cannot lay the table " + name);
        return t;
    }
    std::string id(const std::string& name) {
        auto& known = ids[name];
        if (known.empty()) {
            char given[512]{};
            const auto file = (rows / (name + ".dll")).string();
            need(nodus_headless_load_row_library(file.c_str(), given, sizeof(given)), "Cannot load " + file);
            known = given;
        }
        return known;
    }
    int bind(int t, const std::string& tool) const {
        const int r = nodus_headless_bind_plugin_tool(canvas, t, tool.c_str());
        need(r >= 0, "Cannot seat the row " + tool);
        return r;
    }
    int row(int t, const std::string& name, const std::vector<std::uint8_t>& state = {}) {
        const int r = bind(t, id(name));
        need(state.empty() || nodus_headless_set_row_state(canvas, t, r, state.data(), state.size()), "The row " + name + " refused its settings");
        return r;
    }
    int flow(int t, const std::string& kind, const std::string& condition = {}, std::uint32_t expect = 1) {          // flow_row.h's settings
        std::vector<std::uint8_t> b;
        const auto put = [&](const void* p, std::size_t n) { const auto* c = static_cast<const std::uint8_t*>(p); b.insert(b.end(), c, c + n); };
        const std::uint32_t head[3] = {0x574C464Eu, 1, std::uint32_t(condition.size())}, none[3]{};
        const double which{};
        put(head, sizeof(head)); put(condition.data(), condition.size()); put(&expect, 4); put(&which, 8); put(none, sizeof(none));
        return row(t, kind, b);
    }
    void has(int t, const std::string& name, const std::vector<std::pair<std::string, std::uint64_t>>& fields) const {
        std::string text = "nodus.table-class.v1\nclass " + name + "\nfield powered int64 1\nfield boot int64 1\n";
        for (const auto& [field, many] : fields) text += "field " + field + " float64 " + std::to_string(many) + "\n";
        need(nodus_headless_set_module_class(canvas, t, text.c_str()), "The table " + name + " refused its class");
    }
    // A board's power: its latch, dark below it while it is off, and what it does once as it comes on. Returns the latch's row.
    int power(int t, bool from_mains, const std::function<void()>& on_boot = {}) {
        std::vector<std::uint8_t> b;
        const auto put = [&](const auto& v) { const auto* c = reinterpret_cast<const std::uint8_t*>(&v); b.insert(b.end(), c, c + sizeof(v)); };
        put(0x4C57504Eu); put(1u); put(from_mains ? 0u : 3u); put(from_mains ? 85. : 1.); put(from_mains ? 60. : 0.); put(from_mains ? 2u : 1u); put(0u); put(0u); put(0u); put(0.);
        const int latch = row(t, "power_latch", b);
        flow(t, "flow_break", "powered", 0);
        if (on_boot) { flow(t, "flow_if", "boot"); on_boot(); flow(t, "flow_end"); }
        return latch;
    }
    // `back`: a cable that goes against the order the tables run in.
    void cable(End a, End b, const NodusHeadlessFifoConfig& fifo, bool back = false) const {
        const GP_CanvasEdgeDesc ends{a.table, pin(a.row, a.port), b.table, pin(b.row, b.port)};
        const int e = nodus_headless_add_edge(canvas, &ends, 0);
        const auto what = std::to_string(a.table) + "." + std::to_string(a.row) + ":" + std::to_string(a.port) + " > " + std::to_string(b.table) + "." + std::to_string(b.row) + ":" + std::to_string(b.port);
        need(e >= 0 && nodus_headless_configure_edge_fifo(canvas, e, &fifo), "Cannot lay the cable " + what);
        need(!back || nodus_headless_set_edge_delay(canvas, e, 1), "Cannot delay the cable " + what);
        need(nodus_headless_set_port_empty(canvas, b.table, ends.b_contact_idx, nodus::kPortEmptySkip), "Cannot let a row go on without " + what);
    }
    void shell(const char* name, End at, bool out, const NodusHeadlessFifoConfig& fifo) const {
        const int socket = nodus_headless_declare_canvas_port(canvas, name, out ? GP_CANVAS_PORT_OUT : GP_CANVAS_PORT_IN, 1), root = nodus_headless_canvas_root_module(canvas);
        const GP_CanvasEdgeDesc ends = out ? GP_CanvasEdgeDesc{at.table, pin(at.row, at.port), root, socket} : GP_CanvasEdgeDesc{root, socket, at.table, pin(at.row, at.port)};
        const int e = socket < 0 ? -1 : nodus_headless_add_edge(canvas, &ends, 0);
        need(e >= 0 && nodus_headless_configure_edge_fifo(canvas, e, &fifo) && (out || nodus_headless_set_port_empty(canvas, at.table, ends.b_contact_idx, nodus::kPortEmptySkip)), std::string("Cannot wire ") + name);
    }
    End stream(const std::string& name, int port, int send, int receive, bool dial, std::uint32_t waiting, int service) {
        nodus::net::TcpByteStreamConfig s;
        s.id = "tcp_byte_stream"; s.port = std::uint16_t(port); s.dial = dial; s.reconnectable = true; s.zero_on_disconnect = !dial && receive > 0;
        s.send_bytes = send; s.receive_bytes = receive; s.pending_frames = waiting;
        s.maximum_frame_bytes = send < 0 || receive < 0 ? most_news : std::uint64_t(std::max(send, receive));
        if (dial) s.service_port = std::uint16_t(service);
        const int t = table(name);
        has(t, "DevicePeerStream", {});
        power(t, false);
        return {t, row(t, "tcp_byte_stream", bytes_of(s, name)), 0};
    }
};
End port(End e, int p) { e.port = p; return e; }

struct Graph {
    std::unique_ptr<Canvas, decltype(&nodus_headless_destroy)> top{nodus_headless_create(), nodus_headless_destroy};
    Graph() { need(bool(top), "Cannot create a canvas"); }
    Canvas* operator()() const { return top.get(); }
};

// The machine, a canvas of its own in a row of the only table there is.
Canvas* machine(Canvas* top, const std::string& name, const fs::path& rows) {
    Lay lay{top, rows, {}};
    const int t = lay.table(name), r = lay.row(t, "canvas_row");
    const std::string empty = "CANVAS V4\n1280 720 48\nOFFSET 0 0\n";
    MemoryOutputArchive state;
    const std::uint32_t head[] = {0x3152434E, 1};
    const std::uint64_t many = empty.size();
    need(state.write(head, sizeof(head)) && state.write(&many, sizeof(many)) && state.write(empty.data(), empty.size()) &&
         nodus_headless_set_row_state(top, t, r, state.bytes.data(), state.bytes.size()), "Cannot make the machine's canvas");
    auto* inside = nodus_headless_row_canvas(top, t, r);
    need(inside, "The machine has no canvas");
    return inside;
}

// A board's fields: what it starts with, and whether that is kept.
struct Board {
    struct Field { std::string name; Numbers start; int kept{}; };                 // in its first file, its second, or not at all
    std::vector<Field> fields;
    void work(std::initializer_list<const char*> names, std::uint64_t many) { for (const auto* n : names) fields.push_back({n, Numbers(std::size_t(many), 0.), 0}); }
    void keep(const std::string& name, Numbers start, int file = 1) { fields.push_back({name, std::move(start), file}); }
    std::vector<std::pair<std::string, std::uint64_t>> shape() const { std::vector<std::pair<std::string, std::uint64_t>> s; for (const auto& f : fields) s.emplace_back(f.name, f.start.size()); return s; }
    BoardFieldsSettings kept(const fs::path& file, const std::string& when, int which = 1, double every = 1.) const {
        BoardFieldsSettings s;
        s.file = file.generic_string(); s.when = when; s.every = every;
        std::vector<std::pair<std::string, std::span<const double>>> all;
        for (const auto& f : fields) if (f.kept == which) { s.fields.push_back(f.name); all.emplace_back(f.name, f.start); }
        if (fs::exists(file)) {                                                     // a level laid again goes on from what its boards have learned
            const auto has = BoardFieldsFile::read(file);
            need(std::ranges::equal(has.fields, all, [](const auto& a, const auto& b) { return a.first == b.first && a.second.size() == b.second.size(); }),
                 file.string() + " is another board's: move it away to begin afresh");
            std::printf("kept %s\n", file.filename().string().c_str());
        } else BoardFieldsFile::write(file, all);
        return s;
    }
};

FieldsInSettings knobs(std::initializer_list<FieldsInSettings::Put> puts) { FieldsInSettings s; s.numbers = creature_knob::numbers; s.puts = puts; return s; }

void lay_level(char** arg) {
    const fs::path rows = arg[0], trainer = fs::absolute(arg[1]), adams = fs::absolute(arg[2]), trained = arg[3], level = fs::absolute(arg[4]);
    const int window_port = std::stoi(arg[5]);
    const std::string root = arg[6];
    const auto canvas_file = level / "creature-day-care.canvas", head_file = level / "creature-day-care.head.canvas";
    for (const auto& f : {canvas_file, head_file}) need(!fs::exists(f) && !fs::exists(f.string() + ".modules"), f.string() + " is there already");
    fs::create_directories(level / "cards");

    Graph top;
    Lay lay{machine(top(), "Creature Day Care", rows), rows, {}};
    const auto cards = CreatureCard::all(trainer);
    const int many = int(cards.size());
    const auto library = trainer / "creature_try.dll";
    auto* law = platform_library_open(library.string().c_str());
    need(law, "Cannot open " + library.string());

    // The supply: the mains behind the switch. What passes it goes to every board.
    const int supply = lay.table("Supply");
    lay.has(supply, "DayCareSupply", {});
    struct { std::uint32_t magic = 0x5753504E, version = 1, closed = 1; } contact;
    std::vector<std::uint8_t> rocker(sizeof(contact) + sizeof(double));
    std::memcpy(rocker.data(), &contact, sizeof(contact));
    std::memcpy(rocker.data() + sizeof(contact), &mains_volts, sizeof(double));
    const End power_switch{supply, lay.row(supply, "power_switch", rocker), 0};

    CreatureScreenSettings screen;
    screen.bodies = (trainer / "creature_bodies.bin").generic_string();
    screen.rate = pictures; screen.height = 948; screen.foot = 48; screen.frames = 240; screen.cards.resize(CardCarouselSettings::kSeats);

    nodus::work::LawWorkerSettings worker;
    worker.threads = 12; worker.pending = 16;
    const auto f64 = [](std::initializer_list<std::uint64_t> d) { return nodus::work::LawBuffer{NODUS_DTYPE_F64, d}; };
    CardCarouselSettings ring;
    ring.lanes = {{"film", -1}, {"told", 0}};

    struct Seated { End latch, knobs, in, out; int first_out{}; };
    std::vector<Seated> seated;
    std::uint64_t wide{};
    for (int c = 0; c < many; ++c) {
        const auto& card = cards[std::size_t(c)];
        std::uint64_t z[4]{};                                                      // weights, state, a frame, animals
        const auto sizes = reinterpret_cast<int (*)(std::uint64_t*)>(platform_library_symbol(law, (card.entry() + "_sizes").c_str()));
        need(sizes && sizes(z) && z[0] == card.w.size(), "creature_try.dll does not know the card " + card.title);
        need(!wide || wide == z[2], "The cards' films differ"); wide = z[2];
        CreatureTrainerSettings tries;
        tries.program = 0xC701 + std::uint64_t(c); tries.weights = z[0]; tries.state = z[1]; tries.frames = screen.frames; tries.wide = z[2]; tries.animals = z[3];
        nodus::work::LawProgram p;
        p.id = tries.program; p.library = library.generic_string(); p.entry = card.entry(); p.concurrent = true;
        p.inputs = {f64({z[0]}), f64({6}), f64({z[1]})}; p.outputs = {f64({z[0]}), f64({32}), f64({z[1]}), f64({screen.frames, z[2]})};
        worker.programs.push_back(p);
        const auto seat = std::uint32_t(c + 1);
        ring.cards.push_back({seat, card.title}); screen.cards[std::size_t(c)] = card.title;
        if (!card.learns) screen.breeds.push_back(seat);

        Board b;
        b.work({"trainer_told"}, 32); b.work({"trainer_was"}, 3); b.work({"trainer_film"}, screen.frames * z[2]); b.work({"g"}, z[0]);
        b.work({"trainer_step", "trainer_news", "trainer_refused"}, 1);
        b.keep("w", card.w);
        for (const auto& [name, start] : std::initializer_list<std::pair<const char*, double>>{{"trainer_steps", 0.}, {"trainer_dealt", 0.}, {"trainer_answers", 0.}, {"hands", 6.}, {"only", 0.}, {"training", 1.}, {"seed", 5.}}) b.keep(name, {start});
        b.keep("trainer_bed_count", Numbers(std::size_t(z[3]), 0.), 2);                // the falls to get up from: many numbers, and no harm in losing the last few
        b.keep("trainer_beds", Numbers(std::size_t(z[3] * tries.beds * z[1]), 0.), 2);
        CreatureBreederSettings breeder;
        if (card.learns) {
            b.work({"w_after", "m_after", "v_after"}, z[0]); b.work({"one", "two", "size"}, 1);
            b.keep("m", Numbers(card.w.size(), 0.)); b.keep("v", Numbers(card.w.size(), 0.)); b.keep("rate", {3e-4}); b.keep("most", {1.});
            if (card.name.empty()) {                                                // what the window has learned so far
                const auto s = CreatureTrainerStart::read(trained, z[0]);
                for (auto& f : b.fields) {
                    if (f.name == "w") f.start = s.w; else if (f.name == "m") f.start = s.m; else if (f.name == "v") f.start = s.v;
                    else if (f.name == "trainer_steps") f.start = {s.steps}; else if (f.name == "trainer_dealt" || f.name == "trainer_answers") f.start = {s.tries};
                }
                if (!fs::exists(level / "cards" / "herd.fields")) std::printf("the herd network goes on from %.0f changes and %.0f tries\n", s.steps, s.tries);
            }
        } else {
            breeder.tries = tries; breeder.genes = card.genes;
            need(breeder.valid(), "The card " + card.title + " cannot be bred");
            const auto places = std::size_t(breeder.heats * breeder.heat);
            b.keep("herd_weights", Numbers(std::size_t(breeder.herd * z[0]), 0.)); b.keep("herd_score", Numbers(breeder.herd, 0.)); b.keep("herd_founded", {0.}); b.keep("change", {.3});
            b.keep("heat_number", Numbers(breeder.heats, 0.)); for (const auto* n : {"heat_at", "heat_who", "heat_lacked"}) b.keep(n, Numbers(places, 0.));
            b.keep("heat_beds", Numbers(std::size_t(breeder.heats * z[1]), 0.)); b.keep("heat_lesson", Numbers(std::size_t(breeder.heats) * 4, 0.));
        }
        const std::string name = card.name.empty() ? "herd" : card.name;
        const auto kept = b.kept(level / "cards" / (name + ".fields"), "trainer_steps"), falls = b.kept(level / "cards" / (name + ".falls.fields"), "trainer_answers", 2, 24.);
        const int t = lay.table("Network card " + std::to_string(seat) + ", " + card.title);
        lay.has(t, card.learns ? "NetworkCard" : "BredNetworkCard", b.shape());
        Seated s;
        s.latch = {t, lay.power(t, true, [&] { for (const auto& f : {kept, falls}) lay.row(t, "fields_load", bytes_of(f, "the card's file")); }), 0};
        auto line = knobs({{creature_knob::training, "training"}, {creature_knob::hands, "hands"}, {creature_knob::only, "only"}});
        if (card.learns) line.puts.push_back({creature_knob::rate, "rate"});
        s.knobs = {t, lay.row(t, "fields_in", bytes_of(line, "the card's knobs")), 0};
        if (card.learns) {
            s.in = {t, lay.row(t, "creature_trainer_in", bytes_of(tries, card.title)), 0};
            lay.flow(t, "flow_if", "trainer_step");
            const auto library = rows.parent_path() / "library", built = library / "bin" / ("creature_" + card.adam() + "_llvm.dll");      // a level laid again has them already
            const auto receipt = (adams / card.adam() / "nodus-row-tool-product.receipt").string();
            char tool[512]{}, source[4096]{};
            GP_TuringProductAdoptionReport report{};
            need(fs::exists(built) ? nodus_headless_load_row_library(built.string().c_str(), tool, sizeof(tool)) :
                 gp_turing_product_adopt_and_load(receipt.c_str(), root.c_str(), library.string().c_str(), &report, tool, sizeof(tool), source, sizeof(source)), "Cannot adopt " + receipt);
            lay.bind(t, tool);
            lay.flow(t, "flow_end");
            s.out = {t, lay.row(t, "creature_trainer_out", bytes_of(tries, card.title)), 0};
        } else {
            s.in = {t, lay.row(t, "creature_breeder", bytes_of(breeder, card.title)), 0};
            s.out = s.in; s.first_out = 1;
        }
        for (const auto& f : {kept, falls}) lay.row(t, "fields_save", bytes_of(f, "the card's file"));
        seated.push_back(s);
        std::printf("seat %u: %s, %zu numbers\n", seat, card.title.c_str(), card.w.size());
    }
    screen.wide = wide;
    need(ring.valid() && screen.valid(), "The carousel or the screen is not sound");

    const int carousel = lay.table("Card carousel");
    lay.has(carousel, "CardCarousel", {{"carousel_seat", 1}, {"carousel_orders", CardCarouselSettings::kSeats}, {"carousel_answers", CardCarouselSettings::kSeats}});
    const End carousel_latch{carousel, lay.power(carousel, true), 0};
    const End carousel_knobs{carousel, lay.row(carousel, "fields_in", bytes_of(knobs({{creature_knob::seat, "carousel_seat"}}), "the carousel's knob")), 0};
    const End deck{carousel, lay.row(carousel, "card_carousel", bytes_of(ring, "the carousel")), 0};

    const int hall = lay.table("Practice worker");
    lay.has(hall, "PracticeWorker", {});
    const End hall_latch{hall, lay.power(hall, true), 0}, runs{hall, lay.row(hall, "law_worker", bytes_of(worker, "the worker")), 0};

    // The front panel and the picture are on the standby circuit: the switch has to be found with the power off.
    Board front;
    for (const auto& [name, start] : std::initializer_list<std::pair<const char*, double>>{{"panel_training", 1.}, {"panel_hands", 6.}, {"panel_rate", 3e-4}, {"panel_only", 0.}, {"panel_seat", 1.}, {"panel_changes", 0.}}) front.keep(name, {start});
    const auto front_kept = front.kept(level / "cards" / "front-panel.fields", "panel_changes");
    const int panel_table = lay.table("Front panel");
    lay.has(panel_table, "DayCarePanel", front.shape());
    lay.power(panel_table, false, [&] { lay.row(panel_table, "fields_load", bytes_of(front_kept, "the panel's file")); });
    const End panel{panel_table, lay.row(panel_table, "creature_panel", bytes_of(screen, "the panel")), 0};
    lay.row(panel_table, "fields_save", bytes_of(front_kept, "the panel's file"));

    const int patch = lay.table("Patch board");
    lay.has(patch, "PatchBoard", {});
    lay.power(patch, false);
    const auto split = [&](std::uint32_t outputs, bool tensor, bool newest) { PortSplitSettings s; s.outputs = outputs; s.tensors = tensor; s.newest = newest; return End{patch, lay.row(patch, "port_split", bytes_of(s, "a split")), 0}; };
    const End volts = split(std::uint32_t(many + 3), false, true), knob_line = split(std::uint32_t(many + 2), true, true);

    // What the window is told: tries, cards and knobs, never a picture. It draws them itself.
    const int news_table = lay.table("News");
    lay.has(news_table, "DayCareNews", {});
    lay.power(news_table, false);
    const End news{news_table, lay.row(news_table, "creature_news", bytes_of(screen, "the news")), 0};
    const End window = lay.stream("Window", window_port, -1, sizeof(NodusShellInputV2), false, 16, 0);

    // Power.
    lay.cable(port(power_switch, 2), volts, records(8, 4));
    lay.cable(port(volts, 1), port(panel, 1), records(8, 4));
    lay.cable(port(volts, 2), carousel_latch, records(8, 4));
    lay.cable(port(volts, 3), hall_latch, records(8, 4));
    for (int c = 0; c < many; ++c) lay.cable(port(volts, 4 + c), seated[std::size_t(c)].latch, records(8, 4));
    lay.cable(port(panel, 2), port(power_switch, 1), records(4, 4), true);
    // Knobs.
    lay.cable(port(panel, 3), knob_line, tensors(4));
    lay.cable(port(knob_line, 1), port(news, 3), tensors(4));
    lay.cable(port(knob_line, 2), carousel_knobs, tensors(4));
    for (int c = 0; c < many; ++c) lay.cable(port(knob_line, 3 + c), seated[std::size_t(c)].knobs, tensors(4));
    // Tries: from the card that is turned to, through the worker, and home.
    for (int c = 0; c < many; ++c) {
        const auto& s = seated[std::size_t(c)];
        lay.cable(port(s.out, s.first_out), port(deck, ring.orders_in(c)), tensors(8));
        lay.cable(port(deck, ring.answers_out(c)), s.in, tensors(8), true);
        for (int l = 0; l < 2; ++l) lay.cable(port(s.out, s.first_out + 2 + l), port(deck, ring.lane_in(l, c)), tensors(2));
    }
    lay.cable(port(deck, ring.orders_out()), runs, tensors(8));
    lay.cable(port(runs, 1), port(deck, ring.answers_in()), tensors(8), true);
    // The window.
    lay.cable(port(deck, ring.lane_out(0)), news, tensors(4));
    lay.cable(port(deck, ring.lane_out(1)), port(news, 1), tensors(4));
    lay.cable(port(deck, ring.turned_out()), port(news, 2), tensors(2));
    lay.cable(port(news, 5), window, tensors(4));
    lay.cable(port(window, 2), port(news, 4), records(4, 4), true);
    lay.cable(port(window, 1), panel, records(sizeof(NodusShellInputV2), 16), true);
    // The window's F9 looks at this level's own graph, through the same port as in every level (house_build/policy_port.h).
    auto graph_link = house_build::head_policy;
    graph_link.port = std::uint16_t(window_port + 1);
    const auto stream_row = lay.id("tcp_byte_stream");
    const auto [asked, asked_row] = house_build::lay_policy_stream(top(), graph_link, stream_row.c_str(), false);
    house_build::connect_policy_port(top(), asked, asked_row, graph_link);
    set_free(top());
    need(nodus_headless_save_file(top(), canvas_file.string().c_str()), "Cannot save " + canvas_file.string());

    // The head, which the window runs. It draws: the window's own mouse goes straight into the overlay, and the picture straight out to the window.
    Graph head;
    Lay seat{head(), rows, lay.ids};
    const End device = seat.stream("Device", window_port, sizeof(NodusShellInputV2), -1, true, 16, window_port);
    const auto board = [&](const std::string& name, const std::string& of, const std::string& row, const std::vector<std::uint8_t>& settings) {
        const int t = seat.table(name);
        seat.has(t, of, {});
        seat.power(t, false);
        return End{t, seat.row(t, row, settings), 0};
    };
    PortSplitSettings both; both.outputs = 2; both.tensors = true;
    const End heard = board("Device news", "DeviceNews", "port_split", bytes_of(both, "a split"));
    const End boxes = board("Treadmill boxes", "TreadmillBoxes", "creature_boxes", bytes_of(screen, "the boxes"));
    const End overlay = board("Overlay", "DayCareOverlay", "creature_overlay", bytes_of(screen, "the overlay"));
    seat.cable(port(device, 1), heard, tensors(8));
    seat.cable(port(heard, 1), boxes, tensors(8));
    seat.cable(port(heard, 2), port(overlay, 2), tensors(8));
    seat.cable(port(boxes, 1), overlay, tensors(2));
    seat.cable(port(boxes, 2), port(overlay, 1), tensors(2));
    seat.cable(port(overlay, 5), device, records(sizeof(NodusShellInputV2), 16), true);
    seat.shell(nodus_shell_input_v2, port(overlay, 4), false, records(sizeof(NodusShellInputV2), 4));
    seat.shell(nodus_shell_display, port(overlay, 3), true, tensors(2));
    // F9: the graph view stands between the shell and the overlay, as lay_graph_view has it. This window has no pointer of the shell's, and only the graph takes the wheel.
    const auto [view, view_row] = house_build::lay_row(head(), house_build::graph_view_table_name, seat.id("graph_view").c_str(), {});
    const auto [asks, asks_row] = house_build::lay_policy_stream(head(), graph_link, stream_row.c_str(), true);
    const End graph{view, view_row, 0}, house{asks, asks_row, 0};
    house_build::lay_between(head(), view, view_row, {{nodus_shell_input_v2, 0, 6, true}, {nodus_shell_display, 3, 9, false}});
    seat.shell(nodus_shell_display_info, port(graph, 1), false, records(sizeof(NodusShellDisplayInfo), 2));
    seat.cable(port(graph, 7), port(overlay, 6), records(sizeof(NodusShellDisplayInfo), 2));
    seat.shell(nodus_shell_wheel, port(graph, 2), false, records(sizeof(double), 1, true));
    seat.cable(port(graph, 11), house, tensors(4));
    seat.cable(port(house, 1), port(graph, 5), tensors(4), true);
    for (const int p : {0, 3}) need(nodus_headless_set_port_empty(head(), view, pin(view_row, p), nodus::kPortEmptySkip), "Cannot let the graph view go on");
    need(nodus_headless_set_module_empty_input(head(), view, 1) && nodus_headless_set_module_empty_input(head(), asks, 1) &&
         nodus_headless_set_port_empty(head(), overlay.table, pin(overlay.row, 4), nodus::kPortEmptySkip), "Cannot let the graph view go on");
    set_free(head());
    need(nodus_headless_save_file(head(), head_file.string().c_str()), "Cannot save " + head_file.string());
    std::printf("laid %s\nlaid %s\n", canvas_file.string().c_str(), head_file.string().c_str());
}

// What a row keeps or sets is a field of its table, of that length, and its file is whole.
std::string fits(Canvas* g, int t, int r, const std::string& id) {
    const bool keeps = id.starts_with("fields_load") || id.starts_with("fields_save"), sets = id.starts_with("fields_in");
    if (!keeps && !sets) return {};
    int many{};
    nodus_headless_get_module_class(g, t, nullptr, 0, &many);
    std::string text(std::size_t(many) + 1, '\0');
    need(nodus_headless_get_module_class(g, t, text.data(), int(text.size()), &many), "a table's class cannot be read");
    std::map<std::string, std::uint64_t> has;
    std::istringstream lines(text.c_str());
    for (std::string line; std::getline(lines, line);) { std::istringstream words(line); std::string w, name, kind; std::uint64_t n{}; if (words >> w >> name >> kind >> n && w == "field" && kind == "float64") has[name] = n; }
    std::vector<std::uint8_t> state(1 << 16);
    std::size_t size{};
    need(nodus_headless_get_row_state(g, t, r, state.data(), state.size(), &size), "a row's settings cannot be read");
    state.resize(size);
    MemoryInputArchive in(state);
    if (sets) {
        FieldsInSettings s;
        need(s.deserialize(in), "the knobs of a board cannot be read");
        for (const auto& p : s.puts) need(has[p.field] == 1, "no field " + p.field + " for a knob");
        return std::to_string(s.puts.size()) + " knobs";
    }
    BoardFieldsSettings s;
    need(s.deserialize(in), "what a board keeps cannot be read");
    const auto file = BoardFieldsFile::read(s.path());
    need(file.fields.size() == s.fields.size() && has[s.when] == 1, s.file + " is not what its board keeps");
    std::uint64_t numbers{};
    for (std::size_t k = 0; k < s.fields.size(); ++k) { need(file.fields[k].first == s.fields[k] && has[s.fields[k]] == file.fields[k].second.size(), s.file + " does not fit the field " + s.fields[k]); numbers += file.fields[k].second.size(); }
    return s.path().filename().string() + " fits, " + std::to_string(numbers) + " numbers";
}

void tell(Canvas* g, const std::string& in, int& tables, int& rows, int& cables) {
    const int edges = nodus_headless_get_edge_count(g);
    cables += edges;
    for (int t = 0; t < nodus_headless_get_module_count(g); ++t) {
        if (t == nodus_headless_canvas_root_module(g)) continue;
        char name[256]{};
        nodus_headless_module_identity(g, t, name, sizeof(name));
        int mode{}, clock{}, skip{};
        nodus_headless_get_module_exec_mode(g, t, &mode); nodus_headless_get_module_free_clock(g, t, &clock); nodus_headless_get_module_empty_input(g, t, &skip);
        std::string line;
        ++tables;
        for (int r = 0; r < nodus_headless_get_module_row_count(g, t); ++r, ++rows) {
            GP_CanvasModuleRowInfo info{}; char id[256]{};
            need(nodus_headless_get_module_row(g, t, r, &info, id, sizeof(id)) >= 0, "a row cannot be read");
            need(id[0], std::string(name) + " has an empty seat");
            line += (r ? " | " : "") + std::string(id);
            if (const auto f = fits(g, t, r, id); !f.empty()) line += " (" + f + ")";
        }
        std::printf("%s%s%s%s\n%s    %s\n", in.c_str(), name, mode == 3 ? ", free" : "", skip ? "" : ", WAITS FOR EVERY INPUT", in.c_str(), line.c_str());
        for (int r = 0; r < nodus_headless_get_module_row_count(g, t); ++r) if (auto* inside = nodus_headless_row_canvas(g, t, r)) tell(inside, in + "  ", tables, rows, cables);
    }
}
// A level that is there: its boards' clocks and the pictures a second are set as above, and nothing else in it is touched.
int set_pictures(Canvas* g) {
    int found{};
    for (int t = 0; t < nodus_headless_get_module_count(g); ++t) for (int r = 0; r < nodus_headless_get_module_row_count(g, t); ++r) {
        if (auto* inside = nodus_headless_row_canvas(g, t, r)) found += set_pictures(inside);
        GP_CanvasModuleRowInfo info{}; char id[256]{};
        nodus_headless_get_module_row(g, t, r, &info, id, sizeof(id));
        if (!std::string(id).starts_with("creature_boxes")) continue;
        std::vector<std::uint8_t> state(1 << 16);
        std::size_t size{};
        need(nodus_headless_get_row_state(g, t, r, state.data(), state.size(), &size), "the boxes' settings cannot be read");
        state.resize(size);
        MemoryInputArchive in(state);
        CreatureScreenSettings s;
        need(s.deserialize(in), "the boxes' settings are not sound");
        s.rate = pictures;
        const auto b = bytes_of(s, "the boxes");
        need(nodus_headless_set_row_state(g, t, r, b.data(), b.size()), "the boxes refused their settings");
        ++found;
    }
    return found;
}
void set_level(const char* file) {
    Graph g;
    need(nodus_headless_load_file(g(), file) > 0, std::string("Cannot load ") + file);
    set_free(g());
    const int boxes = set_pictures(g());
    need(nodus_headless_save_file(g(), file), std::string("Cannot save ") + file);
    std::printf("set free: %s%s\n", file, boxes ? ", a picture every tick" : "");
}
void check(const char* file) {
    Graph g;
    need(nodus_headless_load_file(g(), file) > 0, std::string("Cannot load ") + file);
    int tables{}, rows{}, cables{};
    std::printf("%s\n", file);
    tell(g(), "  ", tables, rows, cables);
    std::printf("  %d tables, %d rows, %d cables\n", tables, rows, cables);
}
}  // namespace

int main(int n, char** arg) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        if (n == 9 && !std::strcmp(arg[1], "lay")) lay_level(arg + 2);
        else if (n >= 3 && !std::strcmp(arg[1], "free")) for (int i = 2; i < n; ++i) set_level(arg[i]);
        else if (n >= 3 && !std::strcmp(arg[1], "check")) for (int i = 2; i < n; ++i) check(arg[i]);
        else { std::printf("creature_daycare_lay lay <rows> <trainer> <adams> <trained weights> <level> <window's port> <nodus root>\ncreature_daycare_lay free <canvas>...\ncreature_daycare_lay check <canvas>...\n"); return 2; }
    } catch (const std::exception& e) { std::fprintf(stderr, "%s\n", e.what()); return 1; }
    return 0;
}

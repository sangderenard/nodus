// records_cabinet_test: the house's records cabinet (module_library/source/tools/house/records_cabinet.h), built from its
// catalogue rows in a table, run on a headless graph, over generated records (parametric: several sizes and seeds):
//   * the BIOS loads the house's starting records (units and stock with mill certificates) at first power-on;
//   * N more units and stock arrivals come in on the cabinet's ports and every one is receipted as stored;
//   * every key is queried (serial, lot/heat, batch, make, model, made_by, time range, kind and make filters) and the
//     answers are exactly the records a brute-force pass over the generated ones names;
//   * a duplicate serial, a heat recorded twice, a malformed unit and an unknown material are refused;
//   * the table saved to a file and loaded into a new graph answers every query the same, and still refuses a duplicate;
//   * a heat's certificate is deterministic, differs between heats and its composition sums to one.
// Usage: records_cabinet_test <work folder>
#include "headless_rows.h"
#include "nodus_headless_abi.h"
#include "module_library/source/tools/house/records_cabinet.h"
#include "module_library/source/tools/house/field_mail.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

using namespace studio::machines;

namespace {
int failures = 0;
#define CHECK(cond, what)                                                                                              \
    do {                                                                                                               \
        if (!(cond)) { std::printf("FAILED %s (line %d)\n", what, __LINE__); ++failures; return false; }                \
    } while (0)

constexpr int board_port(int row, int pin) { return GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE + pin; }

const char* const kRows[] = {"cabinet_file", "cabinet_format", "cabinet_recover", "cabinet_load", "cabinet_intake", "cabinet_mill_cert",
                             "cabinet_encode", "cabinet_journal", "cabinet_insert", "cabinet_index", "cabinet_query",
                             "cabinet_receipt"};
enum Row { file, format, recover, load, intake, mill_cert, encode, journal, insert, index, query, receipt };

MillTable make_mill() {
    MillTable mill;
    MillMaterial steel;
    steel.key = "a36"; steel.form = "sheet"; steel.supplier = "Mill-A"; steel.descr = "structural steel";
    steel.family = std::uint32_t(StockFamily::metal);
    steel.composition = {{"Fe", 0}, {"C", 0.0026}, {"Mn", 0.009}, {"Si", 0.002}, {"P", 0.0004}, {"S", 0.0005}, {"Cu", 0.002}};
    steel.prop = {250, 400, 23, 119, 18, 7850, 200, 0};
    steel.spread = {.06, .05, .08, .05, .2, .002, .01, 0};
    MillMaterial pine;
    pine.key = "pine"; pine.form = "stud"; pine.supplier = "Mill-B"; pine.descr = "pine";
    pine.family = std::uint32_t(StockFamily::wood);
    pine.composition = {{"C", 0.5}, {"O", 0.06}, {"H", 0.06}};
    pine.prop = {12, 450, 9, 9.5, 0, 0, 0, 0};
    pine.spread = {.1, .08, .2, .1, 0, 0, 0, 0};
    mill.materials = {steel, pine};
    MillForm angle;
    angle.material = "a36"; angle.form = "angle";
    cabinet_put(angle.details.form_key, "a36-angle-1.5x1.5x0.125");
    cabinet_put(angle.details.unit, "20 ft stick"); cabinet_put(angle.details.grade, "ASTM A36");
    cabinet_put(angle.details.marking, "paint stencil");
    angle.details.dimensions[std::size_t(StockDimension::thickness)] = .00318;
    angle.details.dimensions[std::size_t(StockDimension::leg_a)] = .0381;
    angle.details.dimensions[std::size_t(StockDimension::leg_b)] = .0381;
    angle.details.dimensions[std::size_t(StockDimension::length)] = 6.096;
    MillForm sheet = angle;
    sheet.form = "sheet"; sheet.details.dimensions.fill(0.);
    cabinet_put(sheet.details.form_key, "a36-blank-1.2x600");
    cabinet_put(sheet.details.unit, "blank");
    sheet.details.dimensions[std::size_t(StockDimension::thickness)] = .0012;
    sheet.details.dimensions[std::size_t(StockDimension::width)] = .6;
    sheet.details.dimensions[std::size_t(StockDimension::length)] = .6;
    mill.forms = {angle, sheet};
    return mill;
}

struct Rig {
    NodusHeadlessGraph* g{};
    int table{};
    std::map<std::int64_t, CabinetReceipt> receipts;
    std::int64_t next_ticket = 1;

    static bool build_rows(const std::filesystem::path& library, std::vector<std::string>& ids) {
        ids.clear();
        for (const char* row : kRows) {
            ids.push_back(headless_rows::build_named(row, library));
            for (int again = 0; again < 3 && ids.back().empty(); ++again) ids.back() = headless_rows::build_named(row, library);   // a busy machine
            if (ids.back().empty()) { std::printf("FAILED row %s did not build\n", row); ++failures; return false; }
        }
        return true;
    }
    static void wire(NodusHeadlessGraph* g, const char* name, bool in, int table, int row, int pin, int bytes, int slots) {
        const auto port = nodus_headless_declare_canvas_port(g, name, in ? 1 : 0, 1);
        const auto boundary = nodus_headless_canvas_root_module(g);
        const GP_CanvasEdgeDesc ends = in ? GP_CanvasEdgeDesc{boundary, port, table, board_port(row, pin)}
                                          : GP_CanvasEdgeDesc{table, board_port(row, pin), boundary, port};
        const auto edge = nodus_headless_add_edge(g, &ends, 0);
        const NodusHeadlessFifoConfig fifo{bytes, slots, 0, -1, 2, 0, 0};
        nodus_headless_configure_edge_fifo(g, edge, &fifo);
    }
    bool make(const std::vector<std::string>& ids, const CabinetShape& shape, const CabinetLoadSettings& start, const MillTable& mill) {
        g = nodus_headless_create();
        if (!g || !nodus_headless_set_scheduler_mode(g, 1)) return false;
        GP_CanvasModuleDesc desc{};
        desc.w = 420; desc.h = 320;
        std::snprintf(desc.label, sizeof(desc.label), "cabinet");
        table = nodus_headless_add_module(g, &desc);
        std::vector<GP_CanvasModuleRowDesc> rows;
        for (const auto& id : ids) rows.push_back({1, 0, 0, 1, id.c_str()});
        if (table < 0 || !nodus_headless_set_module_rows(g, table, rows.data(), int(rows.size())) ||
            !nodus_headless_set_module_stack_contract(g, table, 1) ||
            !nodus_headless_set_module_class(g, table, cabinet_class_text(shape).c_str()))
            return false;
        auto state = [&](int row, auto&& settings) {
            MemoryOutputArchive out;
            return settings.serialize(out) && nodus_headless_set_row_state(g, table, row, out.bytes.data(), out.bytes.size());
        };
        if (!state(load, start) || !state(mill_cert, mill) ||
            !state(query, CabinetNoSettings{house::magic("CQRY"), 2})) return false;
        wire(g, "units_in", true, table, intake, 0, int(sizeof(CabinetRecordV1)), 64);
        wire(g, "stock_in", true, table, mill_cert, 0, int(sizeof(StockArrival)), 16);
        wire(g, "office_stock_in", true, table, mill_cert, 1, int(sizeof(FieldReport)), 16);
        wire(g, "query", true, table, query, 0, int(sizeof(CabinetQuery)), 16);
        wire(g, "answer", false, table, query, 1, int(sizeof(CabinetAnswer)), 64);
        wire(g, "receipts", false, table, receipt, 0, int(sizeof(CabinetReceipt)), 64);
        std::printf("rig: edges %d, canvas ports %d\n", nodus_headless_get_edge_count(g), nodus_headless_canvas_port_count(g));
        return true;
    }
    void collect() {
        CabinetReceipt r;
        size_t n = 0;
        while (nodus_headless_canvas_port_consume(g, "receipts", &r, sizeof(r), &n) > 0 && n == sizeof(r)) receipts[r.ticket] = r;
    }
    void step() { nodus_headless_step(g, 1.0 / 60.0); collect(); }
    template <class T> void send(const char* port, const T& packet) {
        for (int tries = 0; nodus_headless_canvas_port_publish(g, port, &packet, sizeof(T)) <= 0; ++tries) {
            step();
            if (tries > 2000) { std::printf("FAILED a port took nothing\n"); ++failures; return; }
        }
    }
    void send(const char* port, const CabinetRecord& record) {
        send(port, static_cast<const CabinetRecordV1&>(record));
    }
    bool settle(std::int64_t last_ticket) {
        for (int k = 0; k < 4000; ++k) {
            step();
            if (receipts.count(last_ticket)) { step(); return true; }
        }
        return false;
    }
    // One query to its end: every answer record, in order.
    bool ask(CabinetQuery q, std::vector<CabinetRecord>& out, std::int64_t* end_result = nullptr) {
        q.ticket = next_ticket++;
        out.clear();
        send("query", q);
        for (int k = 0; k < 4000; ++k) {
            step();
            CabinetAnswer a;
            size_t n = 0;
            while (nodus_headless_canvas_port_consume(g, "answer", &a, sizeof(a), &n) > 0 && n == sizeof(a)) {
                if (a.ticket != q.ticket) continue;
                if (a.result == 0) out.push_back(a.record);
                else { if (end_result) *end_result = a.result; return a.result == 1 ? a.index == out.size() : true; }
            }
        }
        return false;
    }
    Drawers drawers() {
        static ToolTableObject object;
        struct Host { Rig* rig; };
        static Host host;
        host.rig = this;
        object.host = &host;
        object.field = [](void* h, const char* name, std::uint64_t* count, const char** storage) -> void* {
            return nodus_headless_module_object_field(static_cast<Host*>(h)->rig->g, static_cast<Host*>(h)->rig->table, name, count, storage);
        };
        Drawers d;
        d.open(&object);
        return d;
    }
    ~Rig() { if (g) nodus_headless_destroy(g); }
};

std::string tok(const char* prefix, unsigned n) { return std::string(prefix) + std::to_string(n); }

CabinetRecord unit(std::uint64_t serial, unsigned lots, unsigned batches, unsigned makes, unsigned models, unsigned makers, double made) {
    CabinetRecord r;
    r.kind = cabinet_unit;
    r.serial = serial;
    r.made = made;
    cabinet_put(r.make, tok("make", unsigned(serial) % makes));
    cabinet_put(r.model, tok("model", unsigned(serial * 7) % models));
    cabinet_put(r.version, std::to_string(1 + serial % 3));
    cabinet_put(r.lot, tok("heat", unsigned(serial * 13) % lots));
    cabinet_put(r.batch, tok("job", unsigned(serial * 5) % batches));
    cabinet_put(r.made_by, "office/machine" + std::to_string(serial % makers));
    cabinet_put(r.order, tok("order", unsigned(serial % 11)));
    cabinet_put(r.object, "room" + std::to_string(serial % 17) + "/thing" + std::to_string(serial) + "@" + r.make + ":" + r.model +
                              ":" + r.version + ":L" + r.lot + ":B" + r.batch + ":SN" + std::to_string(serial));
    return r;
}

std::vector<std::string> keys_of(const CabinetRecord& r) {
    return {cabinet_text(r.lot), cabinet_text(r.batch), cabinet_text(r.make), cabinet_text(r.model), cabinet_text(r.made_by)};
}
bool same(const CabinetRecord& a, const CabinetRecord& b) {
    CabinetRecord x = a, y = b;
    x.ticket = y.ticket = 0;
    return std::memcmp(&x, &y, sizeof(x)) == 0;
}
std::string fingerprint(const std::vector<CabinetRecord>& v) {
    std::vector<std::string> ids;
    for (const auto& r : v) ids.push_back(cabinet_text(r.lot) + "/" + std::to_string(r.serial) + "/" + cabinet_text(r.model));
    std::sort(ids.begin(), ids.end());
    std::string s;
    for (const auto& i : ids) s += i + ";";
    return s;
}

// Every query form against the brute-force model; the same set after a reload.
bool check_queries(Rig& rig, const std::vector<CabinetRecord>& model, const char* when) {
    std::vector<CabinetRecord> got;
    // by serial: every unit
    for (const auto& r : model) {
        if (r.kind != cabinet_unit) continue;
        CabinetQuery q{};
        q.by = std::uint32_t(QueryBy::serial);
        q.serial = r.serial;
        CHECK(rig.ask(q, got) && got.size() == 1 && same(got[0], r), when);
    }
    // by each text key
    const QueryBy kinds[] = {QueryBy::lot, QueryBy::batch, QueryBy::make, QueryBy::model, QueryBy::made_by};
    for (std::size_t k = 0; k < 5; ++k) {
        std::set<std::string> seen;
        for (const auto& r : model) seen.insert(keys_of(r)[k]);
        for (const auto& key : seen) {
            if (key.empty()) continue;                      // stock has no maker: nothing to ask by
            std::vector<CabinetRecord> want;
            for (const auto& r : model) if (keys_of(r)[k] == key) want.push_back(r);
            CabinetQuery q{};
            q.by = std::uint32_t(kinds[k]);
            q.limit = 4096;
            cabinet_put(q.key, key);
            const bool asked = rig.ask(q, got);
            if (!asked || fingerprint(got) != fingerprint(want))
                std::printf("  key kind %zu '%s': asked %d, %zu answered, %zu expected\n", k, key.c_str(), int(asked), got.size(), want.size());
            CHECK(asked && fingerprint(got) == fingerprint(want), when);
            for (const auto& g : got) {
                const auto it = std::find_if(want.begin(), want.end(), [&](const CabinetRecord& w) { return same(w, g); });
                CHECK(it != want.end(), "an answer is a record that was filed");
            }
        }
    }
    // a unit filter and a make filter on a lot
    {
        CabinetQuery q{};
        q.by = std::uint32_t(QueryBy::lot);
        q.limit = 4096;
        cabinet_put(q.key, "heat1");
        q.kind = cabinet_unit;
        cabinet_put(q.make, "make1");
        std::size_t want = 0;
        for (const auto& r : model)
            if (r.kind == cabinet_unit && cabinet_text(r.lot) == "heat1" && cabinet_text(r.make) == "make1") ++want;
        CHECK(rig.ask(q, got) && got.size() == want, when);
    }
    // a time range
    {
        CabinetQuery q{};
        q.by = std::uint32_t(QueryBy::made);
        q.from = 10; q.to = 30; q.limit = 4096;
        std::size_t want = 0;
        for (const auto& r : model) if (r.made >= 10 && r.made <= 30) ++want;
        CHECK(rig.ask(q, got) && got.size() == want, when);
        for (const auto& r : got) CHECK(r.made >= 10 && r.made <= 30, "a time answer is in range");
    }
    // a limit, an unknown key, a refused query
    {
        CabinetQuery q{};
        q.by = std::uint32_t(QueryBy::make);
        cabinet_put(q.key, "make0");
        q.limit = 3;
        CHECK(rig.ask(q, got) && got.size() <= 3, when);
        cabinet_put(q.key, "nosuchmake");
        CHECK(rig.ask(q, got) && got.empty(), when);
        std::int64_t end = 0;
        q.by = std::uint32_t(QueryBy::serial);
        q.serial = 0;
        CHECK(rig.ask(q, got, &end) && end == 2, "a serial of 0 is a refused query");
        q.by = 99;
        CHECK(rig.ask(q, got, &end) && end == 2, "an unknown key is a refused query");
    }
    return true;
}

bool run(const std::vector<std::string>& ids, unsigned count, unsigned seed, const std::filesystem::path& work) {
    std::mt19937 rng(seed);
    const unsigned lots = 5, batches = 9, makes = 3, models = 6, makers = 4;
    const MillTable mill = make_mill();
    // the serials: unique, shuffled, never contiguous
    std::vector<std::uint64_t> serials;
    for (unsigned i = 0; i < count; ++i) serials.push_back(1 + 3 * i + rng() % 3);
    std::shuffle(serials.begin(), serials.end(), rng);
    std::vector<CabinetRecord> model;
    CabinetLoadSettings start;
    const unsigned starting = count / 3;
    for (unsigned i = 0; i < starting; ++i) {
        auto r = unit(serials[i], lots, batches, makes, models, makers, double(rng() % 400) / 8.0);
        start.records.push_back(r);
        model.push_back(r);
    }
    for (unsigned i = 0; i < 2; ++i) {                           // stock the house starts with
        StockArrival a;
        cabinet_put(a.material, i ? "pine" : "a36"); cabinet_put(a.heat, tok("heat", i)); cabinet_put(a.batch, "delivery0");
        if (!i) cabinet_put(a.form_key, "a36-angle-1.5x1.5x0.125");
        a.quantity = 10 + i; a.received = 0;
        CabinetRecord r;
        CHECK(mill_certificate(mill, a, r), "the mill certifies the starting stock");
        start.records.push_back(r);
        model.push_back(r);
    }
    CabinetShape shape;
    shape.index_capacity = count + 64;
    shape.data_pages = std::uint32_t(count * 330 / 1016 + 16);
    Rig rig;
    CHECK(rig.make(ids, shape, start, mill), "the rig is made");
    for (int k = 0; k < 3; ++k) rig.step();                      // the BIOS runs; the starting records are filed
    {
        auto d = rig.drawers();
        CHECK(d.formatted() && d.h(h_records) == std::int64_t(start.records.size()) && d.h(h_loaded) == 1, "the BIOS loaded the starting records");
    }
    // the rest arrive on the ports
    std::int64_t last = 0;
    for (unsigned i = starting; i < count; ++i) {
        auto r = unit(serials[i], lots, batches, makes, models, makers, double(rng() % 400) / 8.0);
        r.ticket = rig.next_ticket++;
        last = r.ticket;
        rig.send("units_in", r);
        model.push_back(r);
    }
    for (unsigned i = 2; i < 4; ++i) {                           // more heats arrive as stock
        StockArrival a;
        a.ticket = rig.next_ticket++;
        cabinet_put(a.material, i % 2 ? "pine" : "a36"); cabinet_put(a.heat, tok("heat", i)); cabinet_put(a.batch, "delivery1");
        if (i == 2) {
            cabinet_put(a.form_key, "a36-blank-1.2x600");
            cabinet_put(a.object, "mail/deliveries/1/a36-blank-1.2x600");
        }
        a.quantity = 3; a.received = 5.5 * i;
        CabinetRecord r;
        CHECK(mill_certificate(mill, a, r), "the mill certifies");
        r.ticket = a.ticket;
        last = a.ticket;
        if (i == 2) {
            FieldReport report{};
            std::strcpy(report.field.data(), "stock_arrivals");
            const auto payload = std::to_string(a.ticket) +
                " \"a36\" \"heat2\" \"delivery1\" 3 11 \"a36-blank-1.2x600\" \"mail/deliveries/1/a36-blank-1.2x600\"";
            std::memcpy(report.text.data(), payload.data(), payload.size());
            report.length = std::uint32_t(payload.size());
            rig.send("office_stock_in", report);
        } else rig.send("stock_in", a);
        model.push_back(r);
    }
    CHECK(rig.settle(last), "every record is receipted");
    for (const auto& [ticket, r] : rig.receipts) CHECK(r.result == 0, "every filed record is receipted as stored");
    CHECK(rig.receipts.size() == count - starting + 2, "one receipt per record sent");

    // refusals: a duplicate serial (loaded one, ported one, twice in one burst), a heat twice, a malformed unit, an unknown material
    {
        const auto before = rig.receipts.size();
        std::vector<std::int64_t> tickets;
        auto dup = [&](std::uint64_t serial) {
            auto r = unit(serial, lots, batches, makes, models, makers, 1.0);
            r.ticket = rig.next_ticket++;
            tickets.push_back(r.ticket);
            rig.send("units_in", r);
        };
        dup(serials[0]); dup(serials[count - 1]);
        const std::uint64_t fresh = 1 + 3 * count + 100;
        dup(fresh); dup(fresh);                                   // the same new serial twice in one burst
        auto bad = unit(fresh + 1, lots, batches, makes, models, makers, 1.0);
        bad.ticket = rig.next_ticket++;
        tickets.push_back(bad.ticket);
        std::memset(bad.lot, 0, sizeof(bad.lot));                // a unit with no lot
        rig.send("units_in", bad);
        StockArrival a;
        a.ticket = rig.next_ticket++; tickets.push_back(a.ticket);
        cabinet_put(a.material, "a36"); cabinet_put(a.heat, "heat0"); cabinet_put(a.batch, "again"); a.quantity = 1;
        rig.send("stock_in", a);                                  // heat0 is on the shelf already
        StockArrival u;
        u.ticket = rig.next_ticket++; tickets.push_back(u.ticket);
        cabinet_put(u.material, "unobtainium"); cabinet_put(u.heat, "heat77"); cabinet_put(u.batch, "d"); u.quantity = 1;
        rig.send("stock_in", u);
        CHECK(rig.settle(tickets.back()), "the refusals are receipted");
        for (int k = 0; k < 5; ++k) rig.step();
        CHECK(rig.receipts.size() == before + tickets.size(), "a receipt for every refusal");
        CHECK(rig.receipts[tickets[0]].result == 1 && rig.receipts[tickets[1]].result == 1, "a duplicate serial is refused");
        CHECK(rig.receipts[tickets[2]].result == 0 && rig.receipts[tickets[3]].result == 1, "the same serial twice in a burst: once");
        CHECK(rig.receipts[tickets[4]].result == 2, "a malformed unit is refused");
        CHECK(rig.receipts[tickets[5]].result == 1, "a heat recorded twice is refused");
        CHECK(rig.receipts[tickets[6]].result == 2, "an unknown material is refused");
        model.push_back(unit(fresh, lots, batches, makes, models, makers, 1.0));
    }
    CHECK(check_queries(rig, model, "queries on the live cabinet"), "queries on the live cabinet");

    // the certificate: deterministic, different per heat, composition sums to one, values near the material's nominals
    {
        std::vector<CabinetRecord> a, b;
        CabinetQuery q{};
        q.by = std::uint32_t(QueryBy::lot); q.limit = 10; q.kind = cabinet_stock;
        cabinet_put(q.key, "heat0"); CHECK(rig.ask(q, a) && !a.empty(), "heat0 is filed");
        cabinet_put(q.key, "heat2"); CHECK(rig.ask(q, b) && !b.empty(), "heat2 is filed");
        const CabinetRecord* s0 = nullptr; const CabinetRecord* s2 = nullptr;
        for (const auto& r : a) if (r.kind == cabinet_stock) s0 = &r;
        for (const auto& r : b) if (r.kind == cabinet_stock) s2 = &r;
        CHECK(s0 && s2, "the stock is in the answers");
        CHECK(cabinet_text(s0->version) == "angle" && cabinet_text(s0->stock.form_key) == "a36-angle-1.5x1.5x0.125" &&
              cabinet_text(s0->stock.unit) == "20 ft stick", "the exact angle form and sales unit are retained");
        CHECK(cabinet_text(s2->version) == "sheet" && cabinet_text(s2->stock.unit) == "blank" &&
              s2->stock.dimensions[std::size_t(StockDimension::thickness)] == .0012 &&
              cabinet_text(s2->object) == "mail/deliveries/1/a36-blank-1.2x600", "the office arrival retained its exact stock identity");
        double total = 0;
        for (double f : s0->fraction) total += f;
        CHECK(std::fabs(total - 1.0) < 1e-12, "a composition sums to one");
        CHECK(std::strcmp(s0->element[0], "Fe") == 0 && s0->prop[0] >= 250 && s0->prop[0] < 300 &&
              s0->prop[1] >= 400, "the A36 strength certificate meets the declared minima");
        CHECK(std::strcmp(cabinet_property_name(s0->family, 0), "yield_mpa") == 0, "property names by family");
        StockArrival again;
        cabinet_put(again.material, "a36"); cabinet_put(again.heat, "heat0"); cabinet_put(again.batch, "delivery0");
        cabinet_put(again.form_key, "a36-angle-1.5x1.5x0.125");
        again.quantity = 10; again.received = 0;
        CabinetRecord once, twice;
        CHECK(mill_certificate(mill, again, once) && mill_certificate(mill, again, twice) && same(once, twice) && same(once, *s0),
              "the same heat gives the same certificate");
        again.material[0] = 'a';
        cabinet_put(again.heat, "heat9");
        CabinetRecord other;
        CHECK(mill_certificate(mill, again, other) && other.prop[0] != once.prop[0] && other.prop[1] != once.prop[1],
              "another heat gives another fingerprint");
        cabinet_put(again.form_key, "unknown");
        CHECK(!mill_certificate(mill, again, other), "the mill refuses an unrecognized purchase form");
        // A legacy record can still be decoded, with the dimensions unknown.
        once.stock = {};
        std::uint8_t old_bytes[cabinet_max_encoded];
        const auto old_size = cabinet_encode(once, old_bytes, sizeof(old_bytes));
        CHECK(cabinet_decode(old_bytes, old_size, twice) && !twice.stock.form_key[0] && twice.stock.dimensions[0] == 0.,
              "legacy stock records decode without invented dimensions");
    }

    // the table saved is the database file: load it into a new graph
    const auto file = (work / ("cabinet_" + std::to_string(count) + "_" + std::to_string(seed) + ".canvas")).string();
    CHECK(nodus_headless_save_file(rig.g, file.c_str()) != 0, "the canvas saves");
    Rig again;
    again.g = nodus_headless_create();
    again.table = rig.table;
    CHECK(again.g && nodus_headless_load_file(again.g, file.c_str()) != 0, "the canvas loads");
    again.next_ticket = rig.next_ticket;
    for (int k = 0; k < 3; ++k) again.step();                    // it comes on: BIOS runs, finds the database and keeps it
    {
        auto d = again.drawers();
        std::printf("  reloaded: formatted %d records %lld (want %zu) loaded %lld duplicates %lld\n", int(d.formatted()), (long long)d.h(h_records), model.size(), (long long)d.h(h_loaded), (long long)d.h(h_duplicates));
        CHECK(d.formatted() && d.h(h_records) == std::int64_t(model.size()), "the reloaded drawers hold every record");
    }
    CHECK(check_queries(again, model, "queries after reload"), "queries after reload");
    {   // a duplicate is still refused, and a new unit still goes in after the reload
        auto r = unit(serials[1], lots, batches, makes, models, makers, 1.0);
        r.ticket = again.next_ticket++;
        again.send("units_in", r);
        auto n = unit(1 + 3 * count + 500, lots, batches, makes, models, makers, 2.0);
        n.ticket = again.next_ticket++;
        again.send("units_in", n);
        CHECK(again.settle(n.ticket), "receipts after reload");
        CHECK(again.receipts[r.ticket].result == 1 && again.receipts[n.ticket].result == 0, "after reload: duplicate refused, new filed");
        model.push_back(n);
        CHECK(check_queries(again, model, "queries after reload and insert"), "queries after reload and insert");
    }
    std::printf("records_cabinet_test: %u units, seed %u: ok (%zu records)\n", count, seed, model.size());
    return true;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: records_cabinet_test <work folder>\n"); return 2; }
    const std::filesystem::path work = argv[1];
    std::filesystem::create_directories(work);
    std::vector<std::string> ids;
    if (!Rig::build_rows(work / "rows", ids)) return 1;
    // the encoding alone: a round trip of generated records, and a refusal of malformed bytes
    for (unsigned s = 1; s < 200; ++s) {
        auto r = unit(s, 5, 9, 3, 6, 4, s * 1.25);
        std::uint8_t bytes[cabinet_max_encoded];
        const auto n = cabinet_encode(r, bytes, sizeof(bytes));
        CabinetRecord back;
        if (!n || !cabinet_decode(bytes, n, back) || !same(r, back) || cabinet_decode(bytes, n - 1, back)) {
            std::printf("FAILED the record encoding does not round-trip (%u)\n", s);
            return 1;
        }
    }
    const struct { unsigned count, seed; } cases[] = {{30, 1}, {200, 7}, {700, 42}};
    for (const auto& c : cases) if (!run(ids, c.count, c.seed, work)) return 1;
    std::printf("records_cabinet_test: %s\n", failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}

// build_records: see house_build.h. The house's RECORDS CABINET (module_library/source/tools/house/records_cabinet.h): a
// filing cabinet in the office that is a small database kept in its machine table's fields, built from catalogue rows
// of one duty each. It keeps a record of every unit (the export's map_unit lines, loaded by its BIOS at first power-on,
// and every unit the unit register issues after) and of every lot of stock, with its mill certificate.
//
// Declarations read (written by the export from engine_toy/records_cabinet.py and house_stock.py):
//   map_records_cabinet "<machine name>" "<the cabinet's part identity>"
//   map_stock_material "<key>" "<form>" "<supplier>" "<descr>" <family> <composition spread> <n> ("<element>" <fraction>)xn
//                      then eight pairs: <nominal> <spread> for each property of the family
//   map_stock "<material key>" "<heat>" "<batch>" <quantity> <received>      the stock the house holds at the start
//   map_unit ...                                                            (build_objects reads these too)
//
//   Records cabinet (machine, in the House)
//     Records cabinet drawers: power_latch | flow_break | flow_if(boot) | cabinet_file | cabinet_format | cabinet_recover |
//       cabinet_load | flow_end | cabinet_intake | cabinet_mill_cert | cabinet_encode | cabinet_journal | cabinet_insert |
//       cabinet_index | cabinet_query | cabinet_receipt
//   BIOS rows: cabinet_format, cabinet_recover, cabinet_load (the starting records are its settings).
//   Canvas ports of the machine (the cabinet's face): "units_in", "stock_in", "query", "answer", "receipts".
//   Cables: the unit register's "units issued" pin to "units_in", laid with a visible cable between the two machines.
#include "house_build.h"

#include "house/records_cabinet.h"
#include "house/brake_wear.h"
#include "house/unit_register.h"
#include "house/field_mail.h"

#include <cstring>
#include <iomanip>
#include <sstream>

namespace house_build {
namespace {
using namespace studio::machines;

constexpr int board_port(int row, int pin = 0) { return GP_CANVAS_ROW_PORT_CONTACT_BASE + row * GP_CANVAS_ROW_PORT_STRIDE + pin; }
NodusHeadlessFifoConfig packets(std::int32_t bytes, std::int32_t slots) { return {bytes, slots, 0, -1, 2, 0, 0}; }

void expose(NodusHeadlessGraph* canvas, const char* name, bool input, int table, int row, int pin,
            const NodusHeadlessFifoConfig& fifo) {
    const auto port = nodus_headless_declare_canvas_port(canvas, name, input ? 1 : 0, 1);
    const auto boundary = nodus_headless_canvas_root_module(canvas);
    if (port < 0 || boundary < 0) throw std::runtime_error(std::string("Cannot expose the cabinet's port ") + name);
    const GP_CanvasEdgeDesc ends = input ? GP_CanvasEdgeDesc{boundary, port, table, board_port(row, pin)}
                                         : GP_CanvasEdgeDesc{table, board_port(row, pin), boundary, port};
    const auto edge = nodus_headless_add_edge(canvas, &ends, 0);
    if (edge < 0 || !nodus_headless_configure_edge_fifo(canvas, edge, &fifo))
        throw std::runtime_error(std::string("Cannot wire the cabinet's port ") + name);
}

struct Found { NodusHeadlessGraph* graph{}; int table{}, row{}; };
int canvas_contact(NodusHeadlessGraph* canvas, const std::string& name) {
    for (int k = 0, ports = nodus_headless_canvas_port_count(canvas); k < ports; ++k) {
        char port[64]{};
        int direction{}, c{}, up{};
        if (nodus_headless_canvas_port_at(canvas, k, port, sizeof(port), &direction, &c, &up) >= 0 && name == port)
            return c;
    }
    return -1;
}
void find_rows(NodusHeadlessGraph* graph, const std::string& tool, std::vector<Found>& out) {
    const int tables = nodus_headless_get_module_count(graph);
    for (int module = 0; module < tables; ++module) {
        const int rows = nodus_headless_get_module_row_count(graph, module);
        for (int row = 0; row < rows; ++row) {
            GP_CanvasModuleRowInfo info{};
            char id[512]{};
            if (nodus_headless_get_module_row(graph, module, row, &info, id, sizeof(id)) && same_tool(tool, id)) out.push_back({graph, module, row});
            if (auto* nested = nodus_headless_row_canvas(graph, module, row)) find_rows(nested, tool, out);
        }
    }
}

MillTable read_mill(HouseBuild& h) {
    MillTable mill;
    for (auto& row : h.lines_of("map_stock_material")) {
        MillMaterial m;
        std::size_t n{};
        row >> std::quoted(m.key) >> std::quoted(m.form) >> std::quoted(m.supplier) >> std::quoted(m.descr) >> m.family >>
            m.composition_spread >> n;
        if (!row || n < 1 || n > cabinet_elements) throw std::runtime_error("Invalid stock material " + m.key);
        for (std::size_t i = 0; i < n; ++i) {
            std::string symbol;
            double fraction{};
            row >> std::quoted(symbol) >> fraction;
            m.composition.emplace_back(symbol, fraction);
        }
        for (std::size_t i = 0; i < cabinet_props; ++i) row >> m.prop[i] >> m.spread[i];
        if (!row || m.family >= std::uint32_t(StockFamily::count) || mill.find(m.key))
            throw std::runtime_error("Invalid stock material " + m.key);
        mill.materials.push_back(std::move(m));
    }
    for (auto& row : h.lines_of("map_stock_form")) {
        MillForm f;
        std::string key, unit, grade, marking;
        row >> std::quoted(key) >> std::quoted(f.material) >> std::quoted(f.form) >> std::quoted(unit) >>
            std::quoted(grade) >> std::quoted(marking);
        for (auto& d : f.details.dimensions) row >> d;
        if (!row || !cabinet_put(f.details.form_key, key) || !cabinet_put(f.details.unit, unit) ||
            !cabinet_put(f.details.grade, grade) || !cabinet_put(f.details.marking, marking) ||
            !mill.find(f.material) || !cabinet_token(f.form) || f.form.size() >= 16 ||
            !cabinet_stock_details_valid(f.details) || mill.find_form(key))
            throw std::runtime_error("Invalid purchase form " + key);
        mill.forms.push_back(std::move(f));
    }
    return mill;
}

// The records the house starts with: its units (map_unit), then its stock with the certificates the mill makes of it.
std::vector<CabinetRecord> starting_records(HouseBuild& h, const MillTable& mill) {
    std::vector<CabinetRecord> records;
    for (auto& row : h.lines_of("map_unit")) {
        std::string object, make, model, version, lot, batch, made_by, order;
        std::uint64_t serial{};
        double made{};
        row >> std::quoted(object) >> std::quoted(make) >> std::quoted(model) >> std::quoted(version) >> std::quoted(lot) >>
            std::quoted(batch) >> serial >> made >> std::quoted(made_by) >> std::quoted(order);
        if (!row) throw std::runtime_error("Invalid map unit for the records cabinet");
        CabinetRecord r;
        r.kind = cabinet_unit;
        r.serial = serial;
        r.made = made;
        if (!cabinet_put(r.object, object) || !cabinet_put(r.make, make) || !cabinet_put(r.model, model) ||
            !cabinet_put(r.version, version) || !cabinet_put(r.lot, lot) || !cabinet_put(r.batch, batch) ||
            !cabinet_put(r.made_by, made_by) || !cabinet_put(r.order, order) || !cabinet_valid(r))
            throw std::runtime_error("A unit does not fit the records cabinet: " + object);
        records.push_back(r);
    }
    for (auto& row : h.lines_of("map_stock")) {
        std::string material, heat, batch, form, object;
        StockArrival a;
        row >> std::quoted(material) >> std::quoted(heat) >> std::quoted(batch) >> a.quantity >> a.received;
        if (!row || !cabinet_put(a.material, material) || !cabinet_put(a.heat, heat) || !cabinet_put(a.batch, batch))
            throw std::runtime_error("Invalid starting stock " + heat);
        if (row >> std::ws && !row.eof()) {
            row >> std::quoted(form) >> std::quoted(object);
            if (!row || !cabinet_put(a.form_key, form) || !cabinet_put(a.object, object))
                throw std::runtime_error("Invalid form or stock identity for " + heat);
        } else if (!mill.forms.empty()) throw std::runtime_error("Starting stock requires a form: " + heat);
        CabinetRecord r;
        if (!mill_certificate(mill, a, r) || !cabinet_valid(r))
            throw std::runtime_error("The mill cannot certify the starting stock " + heat + " of " + material);
        records.push_back(r);
    }
    return records;
}

}  // namespace

studio::machines::BrakeStockProfile prepared_brake_stock(HouseBuild& h,const std::string& lot) {
    const auto mill=read_mill(h);
    for (auto& row:h.lines_of("map_stock")) {
        std::string material,heat,batch,form,object;
        double quantity{},received{};
        row>>std::quoted(material)>>std::quoted(heat)>>std::quoted(batch)>>quantity>>received>>std::quoted(form)>>std::quoted(object);
        if (heat!=lot) continue;
        const auto* type=mill.find(material);
        const auto* purchase=mill.find_form(form);
        if (!row||!type||!purchase||purchase->material!=material||purchase->form!="sheet"||
            type->family!=std::uint32_t(StockFamily::metal))break;
        const auto& dimensions=purchase->details.dimensions;
        return {material,form,cabinet_text(purchase->details.grade),
            dimensions[std::size_t(StockDimension::thickness)],dimensions[std::size_t(StockDimension::width)],
            dimensions[std::size_t(StockDimension::length)],type->prop[0]};
    }
    throw std::runtime_error("No prepared stock form for sheet brake heat "+lot);
}

void build_records(HouseBuild& h) {
    if (!h.has("map_records_cabinet")) return;
    std::string name, part;
    {
        auto lines = h.lines_of("map_records_cabinet");
        if (lines.size() != 1 || !(lines.front() >> std::quoted(name) >> std::quoted(part)) || name.empty())
            throw std::runtime_error("Invalid records cabinet declaration");
    }
    const MillTable mill = read_mill(h);
    const auto records = starting_records(h, mill);

    // The drawers, sized to what they start with and as much again.
    std::size_t encoded = 0;
    for (const auto& r : records) {
        std::uint8_t enc[cabinet_max_encoded];
        encoded += cabinet_encode(r, enc, sizeof(enc)) + 2;
    }
    CabinetShape shape;
    shape.index_capacity = std::uint32_t(std::max<std::size_t>(1024, records.size() * 2 + 1024));
    const std::size_t average = records.empty() ? 256 : encoded / records.size() + 1;
    shape.data_pages = std::uint32_t(average * shape.index_capacity / (cabinet_page_bytes - 8) + 8);
    if (shape.data_pages >= 65535) throw std::runtime_error("The records cabinet's drawers would not be addressable");

    auto* cabinet = h.machine(h.place_parent(part), name);
    const int table = h.table(cabinet, name + " drawers");
    h.table_class(cabinet, table, cabinet_class_text(shape));
    // The database file is the first BIOS row: a canvas save keeps no field values, so its settings are the drawers, put
    // back on the turn the cabinet comes on, before format looks at them.
    CabinetLoadSettings load;
    load.records = records;
    const auto stage = h.power_board(cabinet, table, latch_settings(3, 1.0, 0.0, 1),
                                     {{"cabinet_file", saved(CabinetFileSettings{})},
                                      {"cabinet_format", saved(CabinetNoSettings{house::magic("CFMT")})},
                                      {"cabinet_recover", saved(CabinetNoSettings{house::magic("CRCV")})},
                                      {"cabinet_load", saved(load)}});
    (void)stage;
    const int intake = h.row(cabinet, table, "cabinet_intake", saved(CabinetNoSettings{house::magic("CINT")}));
    const int mill_row = h.row(cabinet, table, "cabinet_mill_cert", saved(mill));
    for (auto [row, tag] : {std::pair<const char*, const char*>{"cabinet_encode", "CENC"}, {"cabinet_journal", "CJNL"},
                            {"cabinet_insert", "CINS"}, {"cabinet_index", "CIDX"}}) {
        std::uint32_t magic = 0;
        std::memcpy(&magic, tag, 4);
        h.row(cabinet, table, row, saved(CabinetNoSettings{magic}));
    }
    const int query = h.row(cabinet, table, "cabinet_query", saved(CabinetNoSettings{house::magic("CQRY"), 2}));
    const int receipt = h.row(cabinet, table, "cabinet_receipt", saved(CabinetNoSettings{house::magic("CRCT")}));

    // The cabinet's face: what other machines (the scanner, the office terminal) cable to.
    expose(cabinet, "units_in", true, table, intake, 0, packets(int(sizeof(CabinetRecordV1)), 64));
    expose(cabinet, "stock_in", true, table, mill_row, 0, packets(int(sizeof(StockArrival)), 16));
    expose(cabinet, "office_stock_in", true, table, mill_row, 1, packets(int(sizeof(FieldReport)), 16));
    expose(cabinet, "query", true, table, query, 0, packets(int(sizeof(CabinetQuery)), 16));
    expose(cabinet, "answer", false, table, query, 1, packets(int(sizeof(CabinetAnswer)), 64));
    expose(cabinet, "receipts", false, table, receipt, 0, packets(int(sizeof(CabinetReceipt)), 64));

    char error[256]{};
    NodusHeadlessGraph* holder = nullptr;
    const int cabinet_table = nodus_headless_find_place(h.top, ("@" + name).c_str(), &holder);
    if (cabinet_table < 0 || !holder) throw std::runtime_error("The records cabinet is not in the house");
    const auto connect = [&](NodusHeadlessGraph* from, int source, int out, NodusHeadlessGraph* to, int target, int in,
                             const char* wire, int bytes, int slots) {
        if (out < 0 || in < 0) throw std::runtime_error(std::string("Missing a port on ") + wire);
        const auto fifo = packets(bytes, slots);
        if (nodus_headless_connect_across(from, source, out, to, target, in, wire, &fifo, error, sizeof(error)) < 0)
            throw std::runtime_error(std::string("Cannot cable ") + wire + ": " + error);
    };

    // A purchase on the Fabricator Server's powered order card reaches the mill over its own mail cable.
    for (auto& line : h.lines_of("map_panel_order")) {
        std::string board;
        line >> std::quoted(board);
        if (!line || board.find('/') == std::string::npos) throw std::runtime_error("Invalid order-card identity");
        NodusHeadlessGraph* server_holder{};
        const auto owner = board.substr(0, board.rfind('/'));
        const int server = nodus_headless_find_place(h.top, ("@" + owner).c_str(), &server_holder);
        if (server < 0 || !server_holder) throw std::runtime_error("Cannot find the Fabricator Server");
        auto* server_canvas = nodus_headless_row_canvas(server_holder, server, 0);
        if (!server_canvas) throw std::runtime_error("The Fabricator Server is not a canvas");
        const int arrivals = canvas_contact(server_canvas, "stock_arrivals");
        if (arrivals >= 0)
            connect(server_holder, server, arrivals, holder, cabinet_table, canvas_contact(cabinet, "office_stock_in"),
                    "office_stock_arrivals_to_records_cabinet", int(sizeof(FieldReport)), 16);
    }

    // The brake requests the certificate of the heat it is bending. The reply comes on the graph's own ticks.
    if (h.has("map_brake_ductility")) {
        bool folded_case = false;
        for (auto& line : h.lines_of("map_product")) {
            std::string identity, product;
            if (line >> std::quoted(identity) >> std::quoted(product); product == "sheet/folded-case") folded_case = true;
        }
        if (folded_case) {
            std::vector<Found> brakes;
            const auto wear = h.tool_id("brake_wear");
            if (wear.empty()) throw std::runtime_error("The row brake_wear did not build");
            find_rows(h.top, wear, brakes);
            if (brakes.empty()) throw std::runtime_error("The declared brake has no wear row");
            for (const auto& brake : brakes) {
                connect(brake.graph, brake.table, board_port(brake.row, 2), holder, cabinet_table,
                        canvas_contact(cabinet, "query"), "brake_certificate_request", int(sizeof(CabinetQuery)), 16);
                connect(holder, cabinet_table, canvas_contact(cabinet, "answer"), brake.graph, brake.table,
                        board_port(brake.row, 3), "brake_certificate_reply", int(sizeof(CabinetAnswer)), 64);
            }
        }
    }

    // The unit register's "units issued" pin (the pin after its lanes) to the cabinet's "units_in": a visible cable.
    const auto unit_register = h.tool_id("unit_register");
    if (unit_register.empty()) throw std::runtime_error("The row unit_register did not build");
    std::vector<Found> registers;
    find_rows(h.top, unit_register, registers);
    if (registers.empty()) return;   // a house with no unit register has no units to file
    if (registers.size() != 1) throw std::runtime_error("The records cabinet needs the one unit register");
    const auto& reg = registers.front();
    // The register's state carries its whole book of issued units: its size is asked first.
    std::size_t size{};
    std::uint32_t lanes{};
    (void)nodus_headless_get_row_state(reg.graph, reg.table, reg.row, nullptr, 0, &size);
    std::vector<std::uint8_t> state(size);
    if (size < 12 || !nodus_headless_get_row_state(reg.graph, reg.table, reg.row, state.data(), state.size(), &size))
        throw std::runtime_error("Cannot read the unit register's lanes");
    std::memcpy(&lanes, state.data() + 8, 4);   // 'UNIT', version 2, lanes
    if (lanes < 1 || lanes > unit_register_max_lanes) throw std::runtime_error("The unit register has no lanes");
    connect(reg.graph, reg.table, board_port(reg.row, int(2 * lanes)), holder, cabinet_table,
            canvas_contact(cabinet, "units_in"), "units_issued_to_records_cabinet", int(sizeof(CabinetRecordV1)), 64);
}

}  // namespace house_build

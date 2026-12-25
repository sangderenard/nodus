#pragma once
// The house's RECORDS CABINET: a filing cabinet that is an actual small database, kept in its machine table's fields and
// built from catalogue rows of one duty each. The save of the table object is the database file.
//
// What it keeps (the house is the whole map, every indoor and outdoor room):
//   * a UNIT record for every manufactured or purchased part (engine_toy/manufacture.py: make, model, version, lot,
//     batch, serial, made, made_by, order, and the object it is), as soon as the part exists: the as-installed units
//     are loaded by the cabinet's BIOS at first power-on, and every unit the unit_register issues arrives on pin 0 of
//     cabinet_intake;
//   * a STOCK record for every heat/lot of stock (sheet, angle, bar, spool, wire, wafer, laminate, lumber), with a mill
//     test certificate's fingerprint of floats (composition fractions, then the material's own properties), made by
//     cabinet_mill_cert from a StockArrival and the material's declared nominals, varied deterministically by the heat
//     number so every lot has its own fingerprint. The units made from a lot carry the lot's number in `lot`, so a
//     query by lot answers the stock and every unit made from it.
//
// The rows (the machine's table, in this order; format, recover and load are BIOS rows, run on the turn the machine comes on):
//   BIOS  cabinet_file     the database file, the first BIOS row. A canvas save keeps a table's layout, not its fields'
//                          values, so this row's saved settings are the drawers' bytes (written from the live table
//                          object, put back on the turn the cabinet comes on, before format)
//         cabinet_format   writes an empty database into the drawers when they hold none
//         cabinet_recover  replays journal entries that were written ahead and not applied (a crash between turns)
//         cabinet_load     first power-on only: loads the house's as-installed records (its settings) in bulk
//   work  cabinet_intake   pin 0 records in (CabinetRecord): admits units to the cabinet's slots while there is room
//         cabinet_mill_cert pin 0 stock arrivals in (StockArrival): makes the stock record with its certificate
//         cabinet_encode   record -> bytes (the cabinet's own record encoding, below)
//         cabinet_journal  appends each encoded record to the append-only journal (write-ahead; checkpoints when applied)
//         cabinet_insert   page store: refuses a duplicate serial (or a heat already recorded), puts the record in a page
//         cabinet_index    sorted indexes: serial, lot/heat, batch, make, model, made_by, made (time)
//         cabinet_query    pin 0 queries in (CabinetQuery), pin 1 answers out (CabinetAnswer)
//         cabinet_receipt  pin 0 receipts out (CabinetReceipt), one per record admitted or refused
// A record travels slot by slot (sequence numbers in `stage`): admitted -> encoded -> journaled -> applied -> indexed;
// its slot is free once indexed. A query on a turn after the record's insert always finds it (index runs before query).
//
// THE QUERY AND ANSWER RECORDS (the formats other machines use; both are plain structs below):
//   CabinetQuery{ticket, by, kind, serial, from, to, limit, key[64], make[24]}
//     by: 0 serial (`serial`), 1 lot or heat (`key`), 2 batch (`key`), 3 make (`key`), 4 model (`key`; a stock's model is
//         its material), 5 made_by (`key`, a machine's path as it is in the house), 6 time range (`from` <= made <= `to`, game seconds).
//     kind: 0 any, 1 units only, 2 stock only. make: when not empty, only records of that make (so make+model works).
//     limit: most answers (0: 64; at most 4096).
//   CabinetAnswer{ticket, result, index, total, record}: one answer per matching record (result 0, `index` its place in
//     the run, `record` the whole record), then one closing answer (result 1, `index` the number of records answered). A
//     refused query (a bad `by`, a key that is not text, a serial of 0) answers once with result 2.
//   CabinetReceipt{ticket, result, serial, rowid}: result 0 stored, 1 refused as a duplicate (serial issued twice, heat
//     already recorded), 2 refused (the record is malformed, or its material unknown to the mill), 3 the drawers are full.
//
// THE RECORD ENCODING (cabinet_encode; a record is bytes before it is anything else): kind u8, family u8, serial u64,
// made f64, quantity f64, then nine strings (object, make, model, version, lot, batch, made_by, order, descr), each a u8
// length and its bytes; for stock then the element count u8, each element its four-byte symbol and its fraction f64,
// the property count u8 and its f64s. Little-endian, no padding.
//
// THE DRAWERS (the table class's fields, cabinet_class_text): header, stage, receipts, slots, journal, data, indexes,
// active. `data` is fixed-size pages (cabinet_page_bytes): a page is used u16, count u16, then records, each a u16 length
// and its bytes; a record never spans pages; its row id is page << 16 | offset. `indexes` is seven sorted arrays of
// {key u64, rowid u32, kind u32}, ordered by key then row id (binary search; a B-tree is not needed at this size).
#include "row_settings.h"
#include "tool_api.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace studio::machines {

inline constexpr std::uint32_t cabinet_unit = 1, cabinet_stock = 2;
inline constexpr std::size_t cabinet_elements = 8, cabinet_props = 8;
inline constexpr std::uint32_t cabinet_page_bytes = 1024;
inline constexpr std::size_t cabinet_index_count = 7, cabinet_max_encoded = 768, cabinet_receipt_slots = 256;

// What a stock's floats are, by family.
enum class StockFamily : std::uint32_t { metal, wood, wafer, filament, wire, laminate, count };
inline const char* cabinet_property_name(std::uint32_t family, std::size_t slot) {
    static const char* const names[std::size_t(StockFamily::count)][cabinet_props] = {
        {"yield_mpa", "tensile_mpa", "elongation_pct", "hardness_hb", "grain_size_um", "density_kg_m3", "youngs_gpa", "conductivity_w_m_k"},
        {"moisture_pct", "density_kg_m3", "rings_per_25mm", "youngs_long_gpa", "youngs_radial_gpa", "youngs_tangential_gpa", "shear_rt_gpa", "cutting_energy_j_m3"},
        {"resistivity_ohm_cm", "thickness_um", "diameter_mm", "orientation_miller", "bow_um", "", "", ""},
        {"diameter_mm", "density_kg_m3", "tensile_mpa", "melt_c", "moisture_ppm", "bulk_youngs_gpa", "bulk_elongation_pct", "conductivity_w_m_k"},
        {"conductor_diameter_mm", "resistance_ohm_per_m", "tensile_mpa", "elongation_pct", "conductivity_pct_iacs", "copper_bulk_density_kg_m3", "copper_bulk_youngs_gpa", ""},
        {"thickness_mm", "dielectric_constant", "loss_tangent", "glass_transition_c", "copper_oz", "density_kg_m3", "youngs_gpa", "conductivity_w_m_k"}};
    return family < std::uint32_t(StockFamily::count) && slot < cabinet_props ? names[family][slot] : "";
}

// A unit or a stock item, as a record. This prefix is the original unit register wire and cabinet file layout.
// A stock record: make the mill or supplier, model the material key, version its form (sheet, spool...), lot its heat,
// batch the delivery, serial 0, made the game time it arrived, quantity how much; `descr` names species, polymer, ...
struct CabinetRecordV1 {
    std::int64_t ticket{};
    std::uint32_t kind{};               // 1 unit, 2 stock
    std::uint32_t family{};             // stock: StockFamily
    std::uint64_t serial{};             // units: the serial (the id); stock: 0
    double made{};                      // unit: game time made; stock: game time received
    double quantity{};                  // stock: sheets, spools, wafers, metres ...
    char object[256]{};                 // a unit: the object's path with its unit segment; stock: where it is held
    char make[24]{}, model[64]{}, version[16]{}, lot[24]{}, batch[24]{};
    char made_by[64]{}, order[32]{}, descr[32]{};
    char element[cabinet_elements][4]{};
    double fraction[cabinet_elements]{};
    double prop[cabinet_props]{};
};
enum class StockDimension : std::size_t { thickness, width, length, leg_a, leg_b, side, wall, diameter, mass_kg, count };
inline constexpr std::size_t stock_dimensions = std::size_t(StockDimension::count);
// Dimensions in metres, except mass_kg. Zero means the dimension is inapplicable or unknown.
struct StockDetails {
    char form_key[40]{}, unit[24]{}, grade[32]{}, marking[32]{};
    std::array<double, stock_dimensions> dimensions{};
};
struct CabinetRecord : CabinetRecordV1 {
    StockDetails stock{};
};
struct StockArrivalV1 {
    std::int64_t ticket{};
    double received{};                  // game time
    double quantity{};
    char material[32]{}, heat[24]{}, batch[24]{};
};
struct StockArrival : StockArrivalV1 {
    char form_key[40]{}, object[256]{};
};
struct CabinetQuery {
    std::int64_t ticket{};
    std::uint32_t by{}, kind{};
    std::uint64_t serial{};
    double from{}, to{};
    std::uint32_t limit{};
    std::uint32_t reserved{};
    char key[64]{}, make[24]{};
};
enum class QueryBy : std::uint32_t { serial, lot, batch, make, model, made_by, made, count };
struct CabinetAnswer {
    std::int64_t ticket{}, result{};    // 0 a record, 1 the run ends, 2 the query is refused
    std::uint32_t index{}, total{};
    CabinetRecord record{};
};
struct CabinetAnswerV1 {
    std::int64_t ticket{}, result{};
    std::uint32_t index{}, total{};
    CabinetRecordV1 record{};
};
struct CabinetReceipt {
    std::int64_t ticket{}, result{};
    std::uint64_t serial{}, rowid{};
};

// ---- text and keys ------------------------------------------------------------------------------------------------
template <std::size_t N> std::string cabinet_text(const char (&text)[N]) {
    std::size_t n = 0;
    while (n < N && text[n]) ++n;
    return std::string(text, n);
}
template <std::size_t N> bool cabinet_put(char (&text)[N], const std::string& value) {
    std::memset(text, 0, N);
    if (value.size() >= N) return false;
    std::memcpy(text, value.data(), value.size());
    return true;
}
inline bool cabinet_token(const std::string& s) {
    if (s.empty()) return false;
    return std::all_of(s.begin(), s.end(), [](unsigned char c) {
        return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '+' || c == '-';
    });
}
inline bool cabinet_stock_key(const std::string& s) {
    // A catalogue key can contain decimal measurements, for example a36-blank-1.2x600.
    return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) {
        return c == '.' || cabinet_token(std::string(1, char(c)));
    });
}
inline bool cabinet_stock_details_valid(const StockDetails& stock) {
    if (!cabinet_stock_key(cabinet_text(stock.form_key)) ||
        cabinet_text(stock.form_key).size() == sizeof(stock.form_key) ||
        cabinet_text(stock.unit).empty() || cabinet_text(stock.unit).size() == sizeof(stock.unit) ||
        cabinet_text(stock.grade).empty() || cabinet_text(stock.grade).size() == sizeof(stock.grade) ||
        cabinet_text(stock.marking).empty() || cabinet_text(stock.marking).size() == sizeof(stock.marking))
        return false;
    return std::all_of(stock.dimensions.begin(), stock.dimensions.end(),
                       [](double d) { return std::isfinite(d) && d >= 0.; }) &&
           std::any_of(stock.dimensions.begin(), stock.dimensions.end(), [](double d) { return d > 0.; });
}
inline std::uint64_t cabinet_hash(const std::string& s) {      // FNV-1a, 64 bits
    std::uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) { h ^= c; h *= 1099511628211ull; }
    return h;
}
inline std::uint64_t cabinet_time_key(double t) {               // doubles in the order of their values
    std::uint64_t b;
    std::memcpy(&b, &t, 8);
    return (b >> 63) ? ~b : (b | (1ull << 63));
}
enum Index : std::size_t { by_serial, by_lot, by_batch, by_make, by_model, by_made_by, by_made };
inline std::array<std::uint64_t, cabinet_index_count> cabinet_keys(const CabinetRecord& r) {
    return {r.serial, cabinet_hash(cabinet_text(r.lot)), cabinet_hash(cabinet_text(r.batch)), cabinet_hash(cabinet_text(r.make)),
            cabinet_hash(cabinet_text(r.model)), cabinet_hash(cabinet_text(r.made_by)), cabinet_time_key(r.made)};
}
// Whether a record may be filed: the fields a unit or a stock item must have, as tokens where the grammar says so.
inline bool cabinet_valid(const CabinetRecord& r) {
    if (r.kind != cabinet_unit && r.kind != cabinet_stock) return false;
    if (!cabinet_token(cabinet_text(r.make)) || !cabinet_token(cabinet_text(r.model)) || !cabinet_token(cabinet_text(r.version)) ||
        !cabinet_token(cabinet_text(r.lot)) || !cabinet_token(cabinet_text(r.batch)) || !std::isfinite(r.made))
        return false;
    if (r.kind == cabinet_unit) return r.serial >= 1 && !cabinet_text(r.object).empty();
    return r.serial == 0 && r.family < std::uint32_t(StockFamily::count) && std::isfinite(r.quantity) && r.quantity >= 0. &&
           (cabinet_text(r.stock.form_key).empty() || cabinet_stock_details_valid(r.stock));
}

// ---- the record encoding ------------------------------------------------------------------------------------------
inline std::size_t cabinet_encode(const CabinetRecord& r, std::uint8_t* out, std::size_t cap) {
    std::size_t at = 0;
    auto put = [&](const void* p, std::size_t n) { if (at + n > cap) { at = cap + 1; return; } std::memcpy(out + at, p, n); at += n; };
    const std::uint8_t kind = std::uint8_t(r.kind), family = std::uint8_t(r.family);
    put(&kind, 1); put(&family, 1); put(&r.serial, 8); put(&r.made, 8); put(&r.quantity, 8);
    const std::string fields[] = {cabinet_text(r.object), cabinet_text(r.make), cabinet_text(r.model), cabinet_text(r.version),
                                  cabinet_text(r.lot), cabinet_text(r.batch), cabinet_text(r.made_by), cabinet_text(r.order),
                                  cabinet_text(r.descr)};
    for (const auto& f : fields) {
        const std::uint8_t n = std::uint8_t(f.size());
        put(&n, 1); put(f.data(), f.size());
    }
    if (r.kind == cabinet_stock) {
        const std::uint8_t el = cabinet_elements, pr = cabinet_props;
        put(&el, 1);
        for (std::size_t i = 0; i < cabinet_elements; ++i) { put(r.element[i], 4); put(&r.fraction[i], 8); }
        put(&pr, 1);
        for (std::size_t i = 0; i < cabinet_props; ++i) put(&r.prop[i], 8);
        // Stock-form extension, version 1. Older records end after the family properties.
        if (r.stock.form_key[0]) {
            const std::uint8_t version = 1;
            put(&version, 1);
            for (const auto& f : {cabinet_text(r.stock.form_key), cabinet_text(r.stock.unit),
                                  cabinet_text(r.stock.grade), cabinet_text(r.stock.marking)}) {
                const auto n = std::uint8_t(f.size());
                put(&n, 1); put(f.data(), f.size());
            }
            std::uint16_t present{};
            for (std::size_t i = 0; i < stock_dimensions; ++i)
                if (r.stock.dimensions[i] > 0.) present |= std::uint16_t(1u << i);
            put(&present, sizeof(present));
            for (std::size_t i = 0; i < stock_dimensions; ++i)
                if (present & (1u << i)) put(&r.stock.dimensions[i], sizeof(double));
        }
    }
    return at > cap ? 0 : at;
}
inline bool cabinet_decode(const std::uint8_t* in, std::size_t len, CabinetRecord& r) {
    std::size_t at = 0;
    auto get = [&](void* p, std::size_t n) { if (at + n > len) { at = len + 1; return; } std::memcpy(p, in + at, n); at += n; };
    r = CabinetRecord{};
    std::uint8_t kind{}, family{};
    get(&kind, 1); get(&family, 1); get(&r.serial, 8); get(&r.made, 8); get(&r.quantity, 8);
    r.kind = kind; r.family = family;
    char* const fields[] = {r.object, r.make, r.model, r.version, r.lot, r.batch, r.made_by, r.order, r.descr};
    const std::size_t sizes[] = {sizeof(r.object), sizeof(r.make), sizeof(r.model), sizeof(r.version), sizeof(r.lot),
                                 sizeof(r.batch), sizeof(r.made_by), sizeof(r.order), sizeof(r.descr)};
    for (int i = 0; i < 9; ++i) {
        std::uint8_t n{};
        get(&n, 1);
        if (at > len || n >= sizes[i] || at + n > len) return false;
        std::memcpy(fields[i], in + at, n);
        at += n;
    }
    if (kind == cabinet_stock) {
        std::uint8_t el{}, pr{};
        get(&el, 1);
        if (el != cabinet_elements) return false;
        for (std::size_t i = 0; i < cabinet_elements; ++i) { get(r.element[i], 4); get(&r.fraction[i], 8); }
        get(&pr, 1);
        if (pr != cabinet_props) return false;
        for (std::size_t i = 0; i < cabinet_props; ++i) get(&r.prop[i], 8);
        if (at < len) {
            std::uint8_t version{};
            get(&version, 1);
            if (version != 1) return false;
            char* const detail_fields[] = {r.stock.form_key, r.stock.unit, r.stock.grade, r.stock.marking};
            const std::size_t detail_sizes[] = {sizeof(r.stock.form_key), sizeof(r.stock.unit),
                                               sizeof(r.stock.grade), sizeof(r.stock.marking)};
            for (std::size_t i = 0; i < 4; ++i) {
                std::uint8_t n{};
                get(&n, 1);
                if (at > len || n >= detail_sizes[i] || at + n > len) return false;
                get(detail_fields[i], n);
            }
            std::uint16_t present{};
            get(&present, sizeof(present));
            if (present >> stock_dimensions) return false;
            for (std::size_t i = 0; i < stock_dimensions; ++i)
                if (present & (1u << i)) get(&r.stock.dimensions[i], sizeof(double));
            if (!cabinet_stock_details_valid(r.stock)) return false;
        }
    }
    return at == len;
}

// ---- the mill: a stock arrival's certificate ----------------------------------------------------------------------
// What the mill knows of a material: its declared nominals (engine_toy/house_stock.py) and how far a heat may stray.
// composition[0] is the balance element (its fraction is what the others leave); the rest are nominal fractions.
struct MillMaterial {
    std::string key, form, supplier, descr;
    std::uint32_t family{};
    std::vector<std::pair<std::string, double>> composition;   // element symbol (up to 3 letters), nominal fraction
    double composition_spread{0.05};                            // a fraction of each minor element's nominal
    std::array<double, cabinet_props> prop{}, spread{};         // nominal, and its fractional spread
};
struct MillForm {
    std::string material, form;
    StockDetails details{};
};
struct MillTable {
    std::vector<MillMaterial> materials;
    std::vector<MillForm> forms;
    const MillMaterial* find(const std::string& key) const {
        for (const auto& m : materials) if (m.key == key) return &m;
        return nullptr;
    }
    const MillForm* find_form(const std::string& key) const {
        for (const auto& f : forms) if (cabinet_text(f.details.form_key) == key) return &f;
        return nullptr;
    }
    // The magic 'MILL', version 2: the materials and their actual purchase forms.
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("MILL"), 2)) return false;
        w(std::uint64_t(materials.size()));
        for (const auto& m : materials) {
            w(m.key)(m.form)(m.supplier)(m.descr)(m.family)(m.composition_spread);
            w(std::uint64_t(m.composition.size()));
            for (const auto& [symbol, fraction] : m.composition) w(symbol)(fraction);
            for (std::size_t i = 0; i < cabinet_props; ++i) w(m.prop[i])(m.spread[i]);
        }
        w(std::uint64_t(forms.size()));
        for (const auto& f : forms) w(f.material)(f.form)(f.details);
        return w.ok;
    }
    bool deserialize(InputArchive& in) {
        house::Reader r{in};
        std::uint64_t n{};
        std::uint32_t tag{}, version{};
        if (!r(tag)(version)(n).ok || tag != house::magic("MILL") || (version != 1 && version != 2) || n > 4096)
            return false;
        MillTable next;
        for (std::uint64_t i = 0; i < n; ++i) {
            MillMaterial m;
            std::uint64_t c{};
            if (!r(m.key)(m.form)(m.supplier)(m.descr)(m.family)(m.composition_spread)(c).ok || c < 1 || c > cabinet_elements ||
                m.family >= std::uint32_t(StockFamily::count) || !cabinet_token(m.key) || !cabinet_token(m.form) ||
                !cabinet_token(m.supplier) || m.descr.size() >= 32)
                return false;
            for (std::uint64_t k = 0; k < c; ++k) {
                std::string symbol;
                double fraction{};
                if (!r(symbol)(fraction).ok || symbol.empty() || symbol.size() > 3 || !(fraction >= 0 && fraction <= 1)) return false;
                m.composition.emplace_back(std::move(symbol), fraction);
            }
            for (std::size_t k = 0; k < cabinet_props; ++k) r(m.prop[k])(m.spread[k]);
            if (!r.ok || next.find(m.key)) return false;
            next.materials.push_back(std::move(m));
        }
        if (version == 2) {
            if (!r(n).ok || n > 4096) return false;
            for (std::uint64_t i = 0; i < n; ++i) {
                MillForm f;
                if (!r(f.material)(f.form)(f.details).ok || !next.find(f.material) || !cabinet_token(f.form) ||
                    f.form.size() >= 16 || !cabinet_stock_details_valid(f.details) ||
                    next.find_form(cabinet_text(f.details.form_key))) return false;
                next.forms.push_back(std::move(f));
            }
        }
        *this = std::move(next);
        return true;
    }
};
inline std::uint64_t cabinet_mix(std::uint64_t z) {              // splitmix64's finaliser
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
// The certificate of one heat of a material: the nominals, strayed deterministically by the heat number (and the
// material), so the same heat always reads the same and every heat reads differently. False: unknown material, or a
// heat or batch that is not a token.
inline bool mill_certificate(const MillTable& mill, const StockArrival& a, CabinetRecord& out) {
    const std::string material = cabinet_text(a.material), heat = cabinet_text(a.heat), batch = cabinet_text(a.batch);
    const auto* m = mill.find(material);
    const std::string form_key = cabinet_text(a.form_key);
    const auto* form = form_key.empty() ? nullptr : mill.find_form(form_key);
    if (!m || !cabinet_token(heat) || !cabinet_token(batch) || !(a.quantity >= 0) || !std::isfinite(a.quantity) ||
        !std::isfinite(a.received) || (!form_key.empty() && (!form || form->material != material))) return false;
    out = CabinetRecord{};
    out.ticket = a.ticket;
    out.kind = cabinet_stock;
    out.family = m->family;
    out.made = a.received;
    out.quantity = a.quantity;
    if (form) out.stock = form->details;
    const auto object = cabinet_text(a.object);
    bool ok = cabinet_put(out.make, m->supplier) && cabinet_put(out.model, m->key) &&
              cabinet_put(out.version, form ? form->form : m->form) &&
              cabinet_put(out.lot, heat) && cabinet_put(out.batch, batch) && cabinet_put(out.descr, m->descr) &&
              cabinet_put(out.object, object.empty() ? (form ? "stock/" + form_key + "/" + heat : "stock/" + material) : object);
    const std::uint64_t seed = cabinet_hash(heat) ^ (cabinet_hash(material) * 0x100000001B3ull);
    auto unit = [&](std::uint64_t k) { return double(cabinet_mix(seed + k) >> 11) / 9007199254740992.0 * 2.0 - 1.0; };
    double minors = 0;
    for (std::size_t i = 0; i < m->composition.size(); ++i) {
        ok = ok && cabinet_put(out.element[i], m->composition[i].first);
        if (i == 0) continue;
        out.fraction[i] = std::max(0.0, m->composition[i].second * (1.0 + m->composition_spread * unit(100 + i)));
        minors += out.fraction[i];
    }
    out.fraction[0] = std::max(0.0, 1.0 - minors);
    for (std::size_t i = 0; i < cabinet_props; ++i)
        out.prop[i] = std::max(0.0, m->prop[i] * (1.0 + m->spread[i] * unit(i)));
    // The structural values for A36 are the declared grade minima in milspec.py.
    // Sample their upper half, keeping the grade's minimum rather than certifying off-grade steel as A36.
    if (material == "a36") {
        for (std::size_t i : {0u, 1u})
            out.prop[i] = m->prop[i] * (1.0 + m->spread[i] * (unit(i) + 1.0) / 2.0);
    }
    // The thickness of a specified purchased wafer or FR-4 blank is known.
    if (form && out.stock.dimensions[std::size_t(StockDimension::thickness)] > 0.) {
        const double thickness = out.stock.dimensions[std::size_t(StockDimension::thickness)];
        if (m->family == std::uint32_t(StockFamily::wafer)) out.prop[1] = thickness * 1e6;
        if (m->family == std::uint32_t(StockFamily::laminate)) out.prop[0] = thickness * 1e3;
    }
    return ok;
}

// ---- the drawers ---------------------------------------------------------------------------------------------------
enum H : std::size_t {
    h_magic, h_version, h_page_bytes, h_data_pages, h_index_capacity, h_slots, h_journal_bytes, h_formatted,
    h_tail_page, h_tail_offset, h_records, h_loaded, h_journal_head, h_journal_tail, h_journal_seq, h_applied_seq,
    h_index_n,                                    // seven of them
    h_duplicates = h_index_n + cabinet_index_count, h_malformed, h_full, h_units, h_stocks, h_queries,
    h_receipts_put, h_receipts_got, h_receipts_dropped, h_words = 64
};
enum S : std::size_t { s_admitted, s_encoded, s_journaled, s_applied, s_indexed, s_words = 16 };
inline constexpr std::uint32_t cabinet_magic = 0x4E424143;   // "CABN"

struct CabinetSlot {
    CabinetRecord rec;
    std::uint32_t enc_len{}, pad{};
    std::int64_t result{};
    std::uint64_t rowid{};
    std::uint8_t enc[cabinet_max_encoded]{};
};
struct CabinetSlotV1 {
    CabinetRecordV1 rec;
    std::uint32_t enc_len{}, pad{};
    std::int64_t result{};
    std::uint64_t rowid{};
    std::uint8_t enc[cabinet_max_encoded]{};
};
struct ActiveQuery {                       // the query being answered, kept in the table: it spans turns
    std::uint32_t live{}, emitted{};
    std::uint64_t position{};
    CabinetQuery query{};
};
struct IndexEntry { std::uint64_t key; std::uint32_t rowid, kind; };
static_assert(sizeof(IndexEntry) == 16);

struct CabinetShape {
    std::uint32_t data_pages{256}, index_capacity{1024}, slots{32}, journal_bytes{1u << 16};
};
inline std::string cabinet_class_text(const CabinetShape& s) {
    return std::string("nodus.table-class.v1\nclass RecordsCabinet\n") + "field powered int64 1\nfield boot int64 1\n" +
           "field header int64 " + std::to_string(h_words) + "\nfield stage int64 " + std::to_string(s_words) +
           "\nfield receipts uint8 " + std::to_string(cabinet_receipt_slots * sizeof(CabinetReceipt)) +
           "\nfield slots uint8 " + std::to_string(std::size_t(s.slots) * sizeof(CabinetSlot)) +
           "\nfield journal uint8 " + std::to_string(s.journal_bytes) +
           "\nfield data uint8 " + std::to_string(std::size_t(s.data_pages) * cabinet_page_bytes) +
           "\nfield indexes uint8 " + std::to_string(cabinet_index_count * std::size_t(s.index_capacity) * sizeof(IndexEntry)) +
           "\nfield active uint8 " + std::to_string(sizeof(ActiveQuery)) + "\n";
}

// The cabinet's fields, resolved from a table object. Every operation of the rows is a method here.
class Drawers {
public:
    bool open(const ToolTableObject* object) {
        if (!object || !object->field) return false;
        auto get = [&](const char* name, std::uint64_t bytes_per, std::uint8_t*& at, std::uint64_t& size) {
            std::uint64_t n{};
            const char* storage{};
            at = static_cast<std::uint8_t*>(object->field(object->host, name, &n, &storage));
            size = at ? n * bytes_per : 0;
            return at != nullptr;
        };
        std::uint64_t unused{};
        std::uint8_t *hd{}, *st{};
        if (!get("header", 8, hd, unused) || unused < h_words * 8 || !get("stage", 8, st, unused) || unused < s_words * 8 ||
            !get("receipts", 1, receipts_, receipts_bytes_) || !get("slots", 1, slots_, slots_bytes_) ||
            !get("journal", 1, journal_, journal_bytes_) || !get("data", 1, data_, data_bytes_) ||
            !get("indexes", 1, indexes_, indexes_bytes_) || !get("active", 1, active_, unused) || unused < sizeof(ActiveQuery))
            return false;
        head_ = reinterpret_cast<std::int64_t*>(hd);
        stage_ = reinterpret_cast<std::int64_t*>(st);
        // Old canvases have the original table class and file, including the smaller slots.
        // Select their exact layout before checking formatted(), which must not reformat a saved database.
        legacy_slots_ = head_[h_magic] == cabinet_magic && head_[h_version] == 1
                            ? slots_bytes_ == std::uint64_t(head_[h_slots]) * sizeof(CabinetSlotV1)
                            : slots_bytes_ % sizeof(CabinetSlot) != 0 && slots_bytes_ % sizeof(CabinetSlotV1) == 0;
        const auto width = legacy_slots_ ? sizeof(CabinetSlotV1) : sizeof(CabinetSlot);
        if (slots_bytes_ % width) return false;
        slot_count_ = slots_bytes_ / width;
        data_pages_ = data_bytes_ / cabinet_page_bytes;
        index_capacity_ = indexes_bytes_ / (cabinet_index_count * sizeof(IndexEntry));
        return slot_count_ >= 1 && data_pages_ >= 1 && index_capacity_ >= 1 && journal_bytes_ >= sizeof(CabinetSlot);
    }
    std::int64_t& h(std::size_t i) { return head_[i]; }
    std::int64_t& s(std::size_t i) { return stage_[i]; }
    bool formatted() const {
        return head_[h_magic] == cabinet_magic && head_[h_formatted] == 1 && head_[h_data_pages] == std::int64_t(data_pages_) &&
               head_[h_index_capacity] == std::int64_t(index_capacity_) && head_[h_slots] == std::int64_t(slot_count_);
    }
    // An empty database over the fields as they are laid.
    void format() {
        std::memset(head_, 0, h_words * 8);
        std::memset(stage_, 0, s_words * 8);
        std::memset(receipts_, 0, receipts_bytes_);
        std::memset(journal_, 0, journal_bytes_);
        std::memset(active_, 0, sizeof(ActiveQuery));
        std::memset(data_, 0, data_bytes_);
        std::memset(slots_, 0, slots_bytes_);
        head_[h_magic] = cabinet_magic; head_[h_version] = legacy_slots_ ? 1 : 2; head_[h_page_bytes] = cabinet_page_bytes;
        head_[h_data_pages] = std::int64_t(data_pages_); head_[h_index_capacity] = std::int64_t(index_capacity_);
        head_[h_slots] = std::int64_t(slot_count_); head_[h_journal_bytes] = std::int64_t(journal_bytes_);
        head_[h_formatted] = 1;
    }
    std::size_t slot_count() const { return slot_count_; }
    std::size_t index_capacity() const { return index_capacity_; }
    std::size_t data_pages() const { return data_pages_; }
    std::size_t journal_capacity() const { return journal_bytes_; }
    bool legacy_slots() const { return legacy_slots_; }

    // -- slots
    CabinetSlot load_slot(std::int64_t n) const {
        CabinetSlot s;
        const auto at = std::size_t(n % std::int64_t(slot_count_));
        if (legacy_slots_) {
            CabinetSlotV1 old;
            std::memcpy(&old, slots_ + at * sizeof(old), sizeof(old));
            static_cast<CabinetRecordV1&>(s.rec) = old.rec;
            s.enc_len = old.enc_len; s.pad = old.pad; s.result = old.result; s.rowid = old.rowid;
            std::memcpy(s.enc, old.enc, sizeof(s.enc));
        } else std::memcpy(&s, slots_ + at * sizeof(s), sizeof(s));
        return s;
    }
    void store_slot(std::int64_t n, const CabinetSlot& s) {
        const auto at = std::size_t(n % std::int64_t(slot_count_));
        if (legacy_slots_) {
            CabinetSlotV1 old;
            old.rec = static_cast<const CabinetRecordV1&>(s.rec);
            old.enc_len = s.enc_len; old.pad = s.pad; old.result = s.result; old.rowid = s.rowid;
            std::memcpy(old.enc, s.enc, sizeof(old.enc));
            std::memcpy(slots_ + at * sizeof(old), &old, sizeof(old));
        } else std::memcpy(slots_ + at * sizeof(s), &s, sizeof(s));
    }
    std::int64_t free_slots() const { return std::int64_t(slot_count_) - (stage_[s_admitted] - stage_[s_indexed]); }

    // -- receipts (a ring of the newest cabinet_receipt_slots)
    void put_receipt(const CabinetReceipt& r) {
        if (head_[h_receipts_put] - head_[h_receipts_got] >= std::int64_t(cabinet_receipt_slots)) {
            ++head_[h_receipts_got];
            ++head_[h_receipts_dropped];
        }
        std::memcpy(receipts_ + std::size_t(head_[h_receipts_put] % std::int64_t(cabinet_receipt_slots)) * sizeof(r), &r, sizeof(r));
        ++head_[h_receipts_put];
    }
    bool peek_receipt(CabinetReceipt& r) const {
        if (head_[h_receipts_got] >= head_[h_receipts_put]) return false;
        std::memcpy(&r, receipts_ + std::size_t(head_[h_receipts_got] % std::int64_t(cabinet_receipt_slots)) * sizeof(r), sizeof(r));
        return true;
    }
    void pop_receipt() { ++head_[h_receipts_got]; }

    // -- the journal: entries {u32 length, u32 check, u64 sequence, payload padded to 8}, never wrapping; emptied when applied
    static std::uint32_t check(const std::uint8_t* p, std::size_t n) {
        std::uint32_t h = 2166136261u;
        for (std::size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 16777619u; }
        return h;
    }
    bool journal_append(const std::uint8_t* enc, std::size_t len, std::int64_t seq) {
        const std::size_t need = 16 + ((len + 7) & ~std::size_t(7));
        if (std::size_t(head_[h_journal_head]) + need > journal_bytes_) return false;
        std::uint8_t* at = journal_ + head_[h_journal_head];
        const std::uint32_t n = std::uint32_t(len), c = check(enc, len);
        const std::uint64_t q = std::uint64_t(seq);
        std::memcpy(at, &n, 4); std::memcpy(at + 4, &c, 4); std::memcpy(at + 8, &q, 8); std::memcpy(at + 16, enc, len);
        head_[h_journal_head] += std::int64_t(need);
        head_[h_journal_seq] = seq;
        return true;
    }
    // Every journal entry (sequence, bytes) from the tail, whole ones only (a torn entry fails its check and ends it).
    template <class F> void journal_each(F&& f) const {
        std::size_t at = std::size_t(head_[h_journal_tail]);
        while (at + 16 <= std::size_t(head_[h_journal_head])) {
            std::uint32_t n{}, c{};
            std::uint64_t q{};
            std::memcpy(&n, journal_ + at, 4); std::memcpy(&c, journal_ + at + 4, 4); std::memcpy(&q, journal_ + at + 8, 8);
            const std::size_t need = 16 + ((std::size_t(n) + 7) & ~std::size_t(7));
            if (n > cabinet_max_encoded || at + need > journal_bytes_ || check(journal_ + at + 16, n) != c) return;
            f(std::int64_t(q), journal_ + at + 16, std::size_t(n));
            at += need;
        }
    }
    void journal_empty() { head_[h_journal_head] = head_[h_journal_tail] = 0; }

    // -- the page store
    // 0 stored (rowid set), 2 the record does not fit a page, 3 the pages are full.
    int page_append(const std::uint8_t* enc, std::size_t len, std::uint64_t& rowid) {
        if (len + 2 + 4 > cabinet_page_bytes) return 2;
        std::int64_t page = head_[h_tail_page];
        std::uint8_t* base = data_ + std::size_t(page) * cabinet_page_bytes;
        std::uint16_t used{}, count{};
        if (std::size_t(page) < data_pages_) { std::memcpy(&used, base, 2); std::memcpy(&count, base + 2, 2); }
        if (used == 0) used = 4;
        if (std::size_t(used) + 2 + len > cabinet_page_bytes) {
            if (std::size_t(page) + 1 >= data_pages_) return 3;
            ++page;
            base = data_ + std::size_t(page) * cabinet_page_bytes;
            used = 4; count = 0;
        }
        const std::uint16_t l = std::uint16_t(len), offset = used;
        std::memcpy(base + used, &l, 2);
        std::memcpy(base + used + 2, enc, len);
        used = std::uint16_t(used + 2 + len);
        ++count;
        std::memcpy(base, &used, 2); std::memcpy(base + 2, &count, 2);
        head_[h_tail_page] = page;
        rowid = (std::uint64_t(page) << 16) | offset;
        ++head_[h_records];
        return 0;
    }
    bool page_read(std::uint64_t rowid, CabinetRecord& out) const {
        const std::size_t page = std::size_t(rowid >> 16), offset = std::size_t(rowid & 0xFFFF);
        if (page >= data_pages_ || offset < 4 || offset + 2 > cabinet_page_bytes) return false;
        const std::uint8_t* base = data_ + page * cabinet_page_bytes;
        std::uint16_t used{}, l{};
        std::memcpy(&used, base, 2);
        std::memcpy(&l, base + offset, 2);
        if (std::size_t(offset) + 2 + l > used) return false;
        return cabinet_decode(base + offset + 2, l, out);
    }

    // -- the sorted indexes
    IndexEntry* index_base(std::size_t which) const {
        return reinterpret_cast<IndexEntry*>(indexes_ + which * index_capacity_ * sizeof(IndexEntry));
    }
    std::size_t index_size(std::size_t which) const { return std::size_t(head_[h_index_n + which]); }
    IndexEntry index_at(std::size_t which, std::size_t i) const {
        IndexEntry e;
        std::memcpy(&e, reinterpret_cast<const std::uint8_t*>(index_base(which)) + i * sizeof(e), sizeof(e));
        return e;
    }
    // The first position whose key is not below `key`.
    std::size_t index_lower(std::size_t which, std::uint64_t key) const {
        std::size_t lo = 0, hi = index_size(which);
        while (lo < hi) {
            const std::size_t mid = (lo + hi) / 2;
            if (index_at(which, mid).key < key) lo = mid + 1; else hi = mid;
        }
        return lo;
    }
    bool index_insert(std::size_t which, const IndexEntry& e) {
        const std::size_t n = index_size(which);
        if (n >= index_capacity_) return false;
        std::size_t lo = 0, hi = n;                                  // by key, then row id
        while (lo < hi) {
            const std::size_t mid = (lo + hi) / 2;
            const auto m = index_at(which, mid);
            if (m.key < e.key || (m.key == e.key && m.rowid < e.rowid)) lo = mid + 1; else hi = mid;
        }
        auto* base = reinterpret_cast<std::uint8_t*>(index_base(which));
        std::memmove(base + (lo + 1) * sizeof(e), base + lo * sizeof(e), (n - lo) * sizeof(e));
        std::memcpy(base + lo * sizeof(e), &e, sizeof(e));
        ++head_[h_index_n + which];
        return true;
    }
    // Every index entry of a record. False when an index is full (nothing is added then).
    bool index_record(const CabinetRecord& r, std::uint64_t rowid) {
        for (std::size_t i = 0; i < cabinet_index_count; ++i) if (index_size(i) >= index_capacity_) return false;
        const auto keys = cabinet_keys(r);
        for (std::size_t i = 0; i < cabinet_index_count; ++i) {
            if (i == by_serial && r.kind != cabinet_unit) continue;   // stock has no serial
            index_insert(i, IndexEntry{keys[i], std::uint32_t(rowid), r.kind});
        }
        return true;
    }
    // Replaces an index with sorted entries (the bulk load's way: one sort, not a shift per record).
    void index_set(std::size_t which, std::vector<IndexEntry>& entries) {
        std::sort(entries.begin(), entries.end(), [](const IndexEntry& a, const IndexEntry& b) {
            return a.key != b.key ? a.key < b.key : a.rowid < b.rowid;
        });
        std::memcpy(index_base(which), entries.data(), entries.size() * sizeof(IndexEntry));
        head_[h_index_n + which] = std::int64_t(entries.size());
    }
    // Whether a record of this kind is already filed under its identity: a unit by serial, stock by heat.
    bool filed(const CabinetRecord& r) const {
        const bool unit = r.kind == cabinet_unit;
        const std::size_t which = unit ? by_serial : by_lot;
        const std::uint64_t key = unit ? r.serial : cabinet_hash(cabinet_text(r.lot));
        for (std::size_t i = index_lower(which, key); i < index_size(which); ++i) {
            const auto e = index_at(which, i);
            if (e.key != key) break;
            if (e.kind != r.kind) continue;
            CabinetRecord found;
            if (!page_read(e.rowid, found)) continue;
            if (unit ? found.serial == r.serial : cabinet_text(found.lot) == cabinet_text(r.lot)) return true;
        }
        return false;
    }
    // The answers' run: the position a query starts at, and whether a position still belongs to it.
    bool query_plan(const CabinetQuery& q, std::size_t& which, std::uint64_t& lo, std::uint64_t& hi) const {
        if (q.by >= std::uint32_t(QueryBy::count)) return false;
        const std::string key = cabinet_text(q.key);
        switch (QueryBy(q.by)) {
        case QueryBy::serial: if (q.serial < 1) return false; which = by_serial; lo = hi = q.serial; return true;
        case QueryBy::made:
            if (!(q.from <= q.to) || !std::isfinite(q.from) || !std::isfinite(q.to)) return false;
            which = by_made; lo = cabinet_time_key(q.from); hi = cabinet_time_key(q.to); return true;
        default: break;
        }
        if (q.by == std::uint32_t(QueryBy::made_by) ? key.empty() : !cabinet_token(key)) return false;   // made_by is a path
        const std::size_t map[] = {0, by_lot, by_batch, by_make, by_model, by_made_by};
        which = map[q.by];
        lo = hi = cabinet_hash(key);
        return true;
    }
    static bool matches(const CabinetQuery& q, const CabinetRecord& r) {
        if (q.kind && r.kind != q.kind) return false;
        if (cabinet_text(q.make).size() && cabinet_text(q.make) != cabinet_text(r.make)) return false;
        const std::string key = cabinet_text(q.key);
        switch (QueryBy(q.by)) {
        case QueryBy::serial: return r.kind == cabinet_unit && r.serial == q.serial;
        case QueryBy::lot: return cabinet_text(r.lot) == key;
        case QueryBy::batch: return cabinet_text(r.batch) == key;
        case QueryBy::make: return cabinet_text(r.make) == key;
        case QueryBy::model: return cabinet_text(r.model) == key;
        case QueryBy::made_by: return cabinet_text(r.made_by) == key;
        case QueryBy::made: return r.made >= q.from && r.made <= q.to;
        default: return false;
        }
    }
    ActiveQuery load_active() const { ActiveQuery a; std::memcpy(&a, active_, sizeof(a)); return a; }
    void store_active(const ActiveQuery& a) { std::memcpy(active_, &a, sizeof(a)); }

private:
    std::int64_t *head_{}, *stage_{};
    std::uint8_t *receipts_{}, *slots_{}, *journal_{}, *data_{}, *indexes_{}, *active_{};
    std::uint64_t receipts_bytes_{}, slots_bytes_{}, journal_bytes_{}, data_bytes_{}, indexes_bytes_{};
    std::size_t slot_count_{}, data_pages_{}, index_capacity_{};
    bool legacy_slots_{};
};

// The bulk load's one pass: every record encoded, paged and indexed in one sorted build (the first power-on's way).
// Returns the number filed; records refused (malformed, duplicate, no room) are counted in the header.
inline std::size_t cabinet_bulk_load(Drawers& d, const std::vector<CabinetRecord>& records) {
    std::array<std::vector<IndexEntry>, cabinet_index_count> entries;
    std::vector<std::uint64_t> units, heats;
    std::size_t filed = 0;
    for (const auto& r : records) {
        std::uint8_t enc[cabinet_max_encoded];
        const std::size_t len = cabinet_valid(r) ? cabinet_encode(r, enc, sizeof(enc)) : 0;
        if (!len) { ++d.h(h_malformed); continue; }
        // duplicates inside the load: the sorted-set check is by a linear pass over the keys filed so far
        bool dup = false;
        const std::uint64_t key = r.kind == cabinet_unit ? r.serial : cabinet_hash(cabinet_text(r.lot));
        auto& seen = r.kind == cabinet_unit ? units : heats;
        const auto at = std::lower_bound(seen.begin(), seen.end(), key);
        if (at != seen.end() && *at == key) {
            // a hash collision is not a duplicate: compare the filed record
            for (const auto& e : entries[r.kind == cabinet_unit ? by_serial : by_lot]) {
                if (e.key != key || e.kind != r.kind) continue;
                CabinetRecord other;
                if (d.page_read(e.rowid, other) &&
                    (r.kind == cabinet_unit ? other.serial == r.serial : cabinet_text(other.lot) == cabinet_text(r.lot)))
                    { dup = true; break; }
            }
        }
        if (dup) { ++d.h(h_duplicates); continue; }
        if (std::size_t(d.h(h_records)) >= d.index_capacity()) { ++d.h(h_full); continue; }
        std::uint64_t rowid{};
        if (d.page_append(enc, len, rowid) != 0) { ++d.h(h_full); continue; }
        seen.insert(at, key);
        const auto keys = cabinet_keys(r);
        for (std::size_t i = 0; i < cabinet_index_count; ++i)
            if (!(i == by_serial && r.kind != cabinet_unit)) entries[i].push_back({keys[i], std::uint32_t(rowid), r.kind});
        ++(r.kind == cabinet_unit ? d.h(h_units) : d.h(h_stocks));
        ++filed;
    }
    for (std::size_t i = 0; i < cabinet_index_count; ++i) d.index_set(i, entries[i]);
    return filed;
}

// Rows of the cabinet: the settings every one saves (a magic and a version), so a row saves something even when it has
// nothing to configure.
struct CabinetNoSettings {
    std::uint32_t tag;
    std::uint32_t version{1};
    bool serialize(OutputArchive& out) const { house::Writer w{out}; return house::open_settings(w, tag, version); }
};

// The settings of cabinet_file, as the builder lays them: an empty file (magic 'CFIL', version 1, no fields).
struct CabinetFileSettings {
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        return house::open_settings(w, house::magic("CFIL"), 1) && w(std::uint64_t(0)).ok;
    }
};

// The settings of cabinet_load: the records the house starts with, in the order they are filed.
struct CabinetLoadSettings {
    std::vector<CabinetRecord> records;
    // The magic 'CLOD', version 2: the count, then each extended record's bytes.
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("CLOD"), 2)) return false;
        w(std::uint64_t(records.size()));
        for (const auto& r : records) w(r);
        return w.ok;
    }
};

ITool* make_cabinet_file();
ITool* make_cabinet_format();
ITool* make_cabinet_recover();
ITool* make_cabinet_load();
ITool* make_cabinet_intake();
ITool* make_cabinet_mill_cert();
ITool* make_cabinet_encode();
ITool* make_cabinet_journal();
ITool* make_cabinet_insert();
ITool* make_cabinet_index();
ITool* make_cabinet_query();
ITool* make_cabinet_receipt();

} // namespace studio::machines

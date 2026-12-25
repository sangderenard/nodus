#pragma once
// The sheet brake's stroke counter and tool wear: the row the brake's table holds after its motion chip. One duty: count
// each bend the brake makes, wear the tool that made it, and put each bend's record out.
//  pin 0 bend records out (BendRecord), 1 clock in (ClockSample, when the table has no `clock_seconds`).
// A stroke is one fold of the brake's fold axis: the lane `fold_lane` of the table's float64 field `pos_field` (the motion
// card's axis positions) rising past `rise` (radians) and returning below half of it; its peak is the commanded bend. The
// tool in use is the table's float64 field `tool_field` (the index in the tool list; 0 when the table has none).
// `pos_field` is a float64 field, or a byte field holding doubles (the motion card's `pos`, five axes of eight bytes).
// The pose follows the delivered bend: during a stroke the row writes the fold lane back as the commanded fold less the
// shortfall the tool carried into the stroke (a worn die bends, and shows its beam, less); whatever reads the card's pose
// reads the delivered angle. The commanded peak is still the one measured (from the chip's own value, not the row's).
// The declared law (settings, per tool): each stroke wears the tool by `wear_per_stroke` times the commanded bend as a fraction
// of a right angle; the delivered bend falls short of the commanded by `shortfall_deg_per_wear` degrees for each unit of wear
// the tool has (a worn die bends less). The house derives both from the brake's materials (engine_toy
// sheet_metal_parts.brake_wear_law: the stock's plastic moment on the nose bar, Archard wear of the nose, Gardiner
// springback of the larger nose radius), so the unit of wear is a metre of nose radius. The record carries the brake's stroke number (house-wide, from 1), the tool's name,
// the tool's own stroke number, its wear after the stroke, the commanded and delivered bend, and the time.
// A radius too small for the sheet's ductility may cut it through. The bend record carries the probability and result.
// Pins 2 and 3 on a certified brake request the stock heat and receive its mill certificate.
// BWER v3 adds the stock lot and station. V4 keeps unfinished strokes and blocked records.
// V5 certifies the selected registered blank against the prepared sheet form before enabling motion.
// Pins 4 and 5 receive the selected blank and return its certificate receipt to the output row.
#include "board_timing_card.h"
#include "row_settings.h"

#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {
struct BendRecord {
    std::uint64_t stroke{};         // the brake's stroke number, from 1, never reused
    std::uint64_t tool_stroke{};    // the tool's own stroke number
    char tool[24]{};                // the tool's name
    double wear{};                  // the tool's wear after this stroke
    double commanded_deg{}, delivered_deg{};
    double made{};                  // the time of the stroke (the table's clock, else the last reading)
    double crack_probability{};
    std::uint64_t cracked{};         // a through crack: the blank was cut at this bend
    std::uint64_t station{};         // one-based bend in the developed pattern, 0 when unspecified
    double inside_radius{}, thickness{}, elongation{}; // at contact, metres and engineering strain
};
inline constexpr std::size_t legacy_bend_record_size = offsetof(BendRecord, crack_probability);
inline constexpr std::size_t v2_bend_record_size = offsetof(BendRecord, station);
struct BrakeTool { std::string name; std::uint64_t strokes{}; double wear{}; };
struct BrakeBend { double x{}, y{}, radius{}; };
struct SheetBlank { std::uint64_t serial{}; char lot[24]{}; };
struct SheetCertificateReceipt {
    SheetBlank blank{};
    std::uint64_t accepted{};
};
// The exact purchased sheet form for which the prepared geometry and wear law are authored.
struct BrakeStockProfile {
    std::string material, form_key, grade;
    double thickness{}, width{}, length{}, nominal_yield_mpa{};
};
struct BrakeWearSettings {
    std::string pos_field = "pos", tool_field = "tool";
    std::uint32_t fold_lane{4};
    double rise{0.02};                          // radians
    double wear_per_stroke{1e-4};               // the declared law's constants
    double shortfall_deg_per_wear{50.};
    std::uint64_t strokes{};                    // the brake's strokes so far
    std::vector<BrakeTool> tools{{"press-die-1", 0, 0.}};
    double thickness{}, nose_radius{}, elongation{}, elongation_spread{};
    std::vector<BrakeBend> bends;
    std::string lot;
    std::uint32_t version{4};
    std::vector<BendRecord> pending;
    std::uint8_t in_stroke{}, have_written{};
    std::uint64_t tool{}, station{};
    double peak{}, shortfall{}, raw{}, written{}, radius{}, clock{};
    BrakeStockProfile stock;
    SheetBlank selected;
    std::uint8_t certificate_requested{}, certificate_resolved{}, certificate_sent{}, certificate_accepted{};
    double certified_thickness{}, certified_elongation{}, certified_yield_mpa{};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("BWER"), version) ||
            !w(pos_field)(tool_field)(fold_lane)(rise)(wear_per_stroke)(shortfall_deg_per_wear)(strokes)(std::uint64_t(tools.size())).ok)
            return false;
        for (const auto& t : tools) w(t.name)(t.strokes)(t.wear);
        if (version >= 2) w(thickness)(nose_radius)(elongation)(elongation_spread)(bends);
        if (version >= 3) w(lot);
        if (version >= 4) w(pending)(in_stroke)(have_written)(tool)(station)(peak)(shortfall)(raw)(written)(radius)(clock);
        if (version >= 5) w(stock.material)(stock.form_key)(stock.grade)(stock.thickness)(stock.width)(stock.length)(stock.nominal_yield_mpa)
            (selected)(certificate_requested)(certificate_resolved)(certificate_sent)(certificate_accepted)
            (certified_thickness)(certified_elongation)(certified_yield_mpa);
        return w.ok;
    }
};
ITool* make_brake_wear();
} // namespace studio::machines

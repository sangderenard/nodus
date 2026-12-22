#pragma once
// A fabricator's output: the row a fabricator machine owns that turns a finished job into a manufactured part with its
// full accounting (engine_toy/manufacture.py). One duty: when the machine finishes a job, order a serial from the house's
// unit register, and on the receipt put the new part into the inventory with its identity carrying the unit code.
//  pin 0 jobs done in (FabricatorJobDone: a job the machine finished that the table does not itself count),
//  1 unit orders out (UnitOrder, to the register's lane for this machine), 2 unit receipts in (UnitReceipt, from the
//  same lane), 3 inventory edits out (InventoryEdit, an append whose text is "<revision>\t<unit code>"),
//  4 marks out (FabricatorMark: what the machine marks on the part and the code it marks), 5 clock in (ClockSample),
//  6 bend records in (BendRecord, the brake's brake_wear row): the strokes and tool a job's bends were made with.
//  7 registered cover blanks out, 8 registered cover blanks in (SheetBlank). A blank on this cable
//  is work in progress. It has one custodian and never simultaneously appears as a loose item.
//  9 selected registered blank to the brake, 10 its sheet certificate receipt. Only a certified selected blank grants motion.
// A finished job is a rise in a counted lane of the machine's own table (the cards' `completed` lanes): the settings
// name the field, the lane and the product that job makes. Where the machine's table has no such count, the machine's
// job row puts its finished jobs on pin 0.
// The unit: make, model, version and lot are the product's (the lot the stock the job drew on, unless the job names one),
// batch = this machine's job counter (a job making several pieces gives them one batch), made = the machine's clock
// (the table's `clock_seconds` field when it has one, else the last reading on pin 5), made_by = the machine's identity,
// order = the job's order document (else "job-<batch>"). A job that finishes after bend records came in on pin 6 names them
// in its order document, "stroke-<first>-<last>:<tool>" (one stroke: "stroke-<n>:<tool>", the tool of the last stroke), and the
// records are then spent; a job the job row gives its own order document keeps that.
// A broken blank issues one unit per fragment, sharing a lot and batch. The matching pickup's
// index and fabrication revision travel with the unit to inventory. Older products without
// an authored pickup use append.
// Marking is how the machine puts the code on the part in its industry's way (the setting `marking`); this row says what
// is marked and the unit code to mark, and does not draw it (the mark_decal row, cabled from pin 4, does).
// A counted lane may be float64, int32 or int64 (the fabricator server's `completed` is an int32).
// The row "fabricator_output", made with no arguments; its settings (magic 'FOUT', version 6) are in
// FabricatorOutputSettings.
#include "board_timing_card.h"
#include "brake_wear.h"
#include "inventory.h"
#include "row_settings.h"
#include "unit_register.h"

#include <cstdint>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {
struct FabricatorJobDone {
    std::int64_t ticket{};
    char product[80]{};            // the product's key in this row's product table
    char model[64]{};              // the model, for a product whose model is the class ("*")
    char lot[24]{};                // the stock lot the job drew on, when it is not the product's
    char order[32]{};              // the order document
    std::uint64_t count{1};        // pieces the job made (one batch)
};
struct FabricatorMark {
    std::int64_t ticket{};
    std::uint64_t serial{};
    double made{};
    char strategy[32]{};           // the machine's marking
    char code[160]{};              // the unit code to mark
    char object[128]{};            // the object the part is of
};
struct FabricatorProduct { std::string key, make, model, version, lot, revision; };
struct FabricatorWatch { std::string field; std::uint32_t lane{}; std::string product, recipe; };
struct FabricatorPickup { std::string recipe, revision; std::int64_t index{}; };
// One process record per physical blank. All fragments refer to this same parent and batch in
// the unit register. Keep the measurements here even after all receipts have left the machine.
struct FormingRecord {
    SheetBlank blank;
    std::uint64_t batch{};
    std::vector<BendRecord> strokes;
};
struct FabricatorPendingJob {
    std::string product, model, lot, order;
    std::uint64_t batch{};
    std::string recipe;
    std::uint64_t parent{};
    // Zero while queued. Once the order leaves, only its original ticket can release the piece.
    std::int64_t ticket{};
    std::string object;
    double made{};
};
inline constexpr std::uint64_t fabricator_batch_jobs_max = 64;

struct FabricatorOutputSettings {
    std::string made_by, marking, clock_field = "clock_seconds";
    std::uint64_t ticket_base{};                 // this machine's tickets start here (one lane of the register each)
    std::vector<FabricatorProduct> products;
    std::vector<FabricatorWatch> watches;
    std::vector<FabricatorPickup> pickups;
    std::uint64_t bends_per_job{};
    bool forwards_blanks{}, receives_blanks{};
    std::uint64_t batches{}, tickets{};
    std::vector<SheetBlank> blanks;
    std::vector<BendRecord> pending_bends;
    std::vector<InventoryEdit> pending_edits;
    std::vector<FabricatorPendingJob> pending_jobs;
    std::vector<double> seen;
    std::vector<char> seeded;
    std::vector<FormingRecord> forming;
    bool certifies_blanks{};
    std::uint64_t selected_blank{};
    bool selected_certified{};
    std::vector<std::uint64_t> unfit_blanks;
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("FOUT"), 6) || !w(made_by)(marking)(clock_field)(ticket_base)(std::uint64_t(products.size())).ok)
            return false;
        for (const auto& p : products) w(p.key)(p.make)(p.model)(p.version)(p.lot)(p.revision);
        w(std::uint64_t(watches.size()));
        for (const auto& k : watches) w(k.field)(k.lane)(k.product)(k.recipe);
        w(bends_per_job)(std::uint64_t(pickups.size()));
        for (const auto& p : pickups) w(p.recipe)(p.revision)(p.index);
        w(std::uint8_t(forwards_blanks))(std::uint8_t(receives_blanks))(batches)(tickets)(blanks)(pending_bends)(pending_edits);
        w(seen)(seeded)(std::uint64_t(pending_jobs.size()));
        for (const auto& j : pending_jobs)
            w(j.product)(j.model)(j.lot)(j.order)(j.batch)(j.recipe)(j.parent)(j.ticket)(j.object)(j.made);
        w(std::uint64_t(forming.size()));
        for (const auto& record : forming) w(record.blank)(record.batch)(record.strokes);
        w(std::uint8_t(certifies_blanks))(selected_blank)(std::uint8_t(selected_certified))(unfit_blanks);
        return w.ok;
    }
};
ITool* make_fabricator_output();
} // namespace studio::machines

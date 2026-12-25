#pragma once
// A fabricator's job: the row a fabricator machine owns that takes an order, draws on the machine's stock, runs for the job's
// duration on the machine's clock, and reports the job done to the machine's output row (house/fabricator_output.h), which
// issues the part's unit. One duty: order in, stock out, time passes, done.
//  pin 0 orders in (FabricatorOrder), 1 jobs done out (FabricatorJobDone, to the output row's pin 0),
//  2 clock in (ClockSample), 3 reports out (FabricatorJobReport: accepted, refused, finished).
// The machine's stock is the table's float64 field named by the setting `stock_field`: one lane per name in `lanes` (a
// material lot, a part, an intermediate piece). A recipe is one job the machine can do (its name is what an order asks
// for): it draws `requires` from the lanes (times the order's count) and, when the order carries a cost, `cost_lane` by
// that cost (an office purchase draws the safe's currency by the price); after `seconds` (per piece, times the order's
// count; an order's own duration, when it gives one, replaces it) it adds `produces` to the lanes, and when the recipe names
// a `product` it reports the job done for that product (a step that only makes an intermediate piece names none).
// Time: the table's `clock_seconds` field when it has one, else the readings on pin 2; with neither, the tick the table was
// given (the machine's own turn). A job takes the stock when it starts, one job at a time, in the order they came; an order
// the stock cannot cover is refused with the lane it lacks. Restocking is a post to the table's field (field_mail).
// The row "fabricator_job", made with no arguments; FJOB v2 retains the stock balance, ongoing job and held receipts.
#include "fabricator_output.h"

#include <cstdint>
#include <string>
#include <vector>

struct ITool;

namespace studio::machines {
struct FabricatorOrder {
    std::int64_t ticket{};
    char recipe[80]{};             // the recipe the order asks for (a product key: an engine is "engine/<identity>")
    char model[64]{};              // the model, for a product whose model is the class ("*")
    char lot[24]{};                // the stock lot the job draws on, when it is not the product's
    char order[32]{};              // the order document
    std::uint64_t count{1};        // pieces
    double cost{};                 // drawn from the recipe's cost lane (0: none)
    double seconds{-1.};           // the job's duration per piece (negative: the recipe's)
};
struct FabricatorJobReport {
    enum Kind : std::int32_t { accepted, refused, finished };
    std::int64_t ticket{};
    std::int32_t kind{};
    char text[48]{};               // why a job was refused (unknown recipe, the lane that is short, queue full)
};
struct JobStock { std::string lane; double count{}; };
struct JobRecipe {
    std::string name, product, cost_lane;
    double seconds{};
    std::vector<JobStock> requires_, produces;
};
inline constexpr std::uint64_t fabricator_job_queue_max = 64;
inline constexpr std::uint64_t fabricator_job_report_max = 256;

struct FabricatorJobSettings {
    std::string stock_field = "stock";
    std::vector<std::string> lanes;
    std::vector<JobRecipe> recipes;
    std::vector<double> stock;
    std::vector<FabricatorOrder> queued;
    std::vector<FabricatorJobDone> done;
    std::vector<FabricatorJobReport> reports;
    FabricatorOrder active{};
    double remaining{},clock{};
    std::uint8_t running{},have_clock{};
    std::uint64_t finished{};
    bool serialize(OutputArchive& out) const {
        house::Writer w{out};
        if (!house::open_settings(w, house::magic("FJOB"), 2) || !w(stock_field)(lanes)(std::uint64_t(recipes.size())).ok) return false;
        for (const auto& r : recipes) {
            w(r.name)(r.product)(r.cost_lane)(r.seconds)(std::uint64_t(r.requires_.size()));
            for (const auto& s : r.requires_) w(s.lane)(s.count);
            w(std::uint64_t(r.produces.size()));
            for (const auto& s : r.produces) w(s.lane)(s.count);
        }
        return w(stock)(queued)(done)(reports)(active)(remaining)(clock)(running)(have_clock)(finished).ok;
    }
};
ITool* make_fabricator_job();
} // namespace studio::machines

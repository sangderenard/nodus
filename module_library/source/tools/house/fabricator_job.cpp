// The fabricator job row (house/fabricator_job.h).
#include "fabricator_job.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <map>
#include <optional>
#include <string_view>
#include <utility>

namespace studio::machines {
namespace {
template <std::size_t N> std::string text_of(const char (&text)[N]) {
    std::size_t n = 0;
    while (n < N && text[n]) ++n;
    return std::string(text, n);
}
template <std::size_t N> void put(char (&text)[N], const std::string& value) {
    std::memset(text, 0, N);
    std::memcpy(text, value.data(), std::min(value.size(), N - 1));
}

class FabricatorJobRow final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "fabricator_job"; }
    // Settings: FabricatorJobSettings (magic 'FJOB', version 1).
    bool serialize(OutputArchive& out) const override { return s_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        FabricatorJobSettings s;
        std::uint64_t n{};
        if (!house::open_settings(r, house::magic("FJOB"), 1) || !r(s.stock_field)(s.lanes)(n).ok || n > 4096 || s.stock_field.empty() ||
            s.lanes.size() > 4096)
            return false;
        for (std::uint64_t i = 0; i < n; ++i) {
            JobRecipe recipe;
            std::uint64_t k{};
            if (!r(recipe.name)(recipe.product)(recipe.cost_lane)(recipe.seconds)(k).ok || k > 64) return false;
            for (std::uint64_t j = 0; j < k; ++j) {
                JobStock stock;
                if (!r(stock.lane)(stock.count).ok) return false;
                recipe.requires_.push_back(std::move(stock));
            }
            if (!r(k).ok || k > 64) return false;
            for (std::uint64_t j = 0; j < k; ++j) {
                JobStock stock;
                if (!r(stock.lane)(stock.count).ok) return false;
                recipe.produces.push_back(std::move(stock));
            }
            s.recipes.push_back(std::move(recipe));
        }
        const auto lane_known = [&](const std::string& lane) { return std::find(s.lanes.begin(), s.lanes.end(), lane) != s.lanes.end(); };
        for (const auto& recipe : s.recipes) {
            if (recipe.name.empty() || recipe.name.size() >= sizeof(FabricatorOrder::recipe) || !std::isfinite(recipe.seconds) ||
                recipe.seconds < 0. || recipe.product.size() >= sizeof(FabricatorJobDone::product) ||
                (!recipe.cost_lane.empty() && !lane_known(recipe.cost_lane)))
                return false;
            for (const auto* list : {&recipe.requires_, &recipe.produces})
                for (const auto& stock : *list)
                    if (!lane_known(stock.lane) || !std::isfinite(stock.count) || stock.count < 0.) return false;
        }
        s_ = std::move(s);
        reset();
        return true;
    }
    const char* name_cstr() const noexcept override { return "Fabricator job"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double, HostAPI&) override {}
    void render(RenderContext&) override {}
    int32_t row_port_count() const override { return 4; }
    ToolRowPort row_port(int32_t pin) const override {
        switch (pin) {
        case 0: return {ToolPortKind::Argument, 0.f, .2f, "orders", sizeof(FabricatorOrder)};
        case 1: return {ToolPortKind::Return, 1.f, .2f, "jobs done", sizeof(FabricatorJobDone)};
        case 2: return {ToolPortKind::Argument, 0.f, .6f, "clock", sizeof(ClockSample)};
        default: return {ToolPortKind::Return, 1.f, .6f, "reports", sizeof(FabricatorJobReport)};
        }
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded = true;
        context.flow_taken = false;
        if (!context.row_ports) return;
        const auto& ports = *context.row_ports;
        std::size_t used{};

        // The machine's time: the table's clock, else a reading on the pin, else the tick it was given.
        double clock = clock_;
        bool have_clock = have_clock_;
        for (ClockSample sample{}; ports.consume(ports.host, 2, &sample, sizeof(sample), &used);)
            if (used == sizeof(sample) && std::isfinite(sample.seconds)) { clock = sample.seconds; have_clock = true; }
        if (const auto* seconds = table_doubles(context, "clock_seconds"); seconds && std::isfinite(*seconds)) { clock = *seconds; have_clock = true; }
        double elapsed = std::isfinite(context.dt) && context.dt > 0. ? context.dt : 0.;
        if (have_clock) elapsed = have_clock_ ? std::max(0., clock - clock_) : 0.;
        clock_ = clock;
        have_clock_ = have_clock;

        auto* stock = table_doubles(context, s_.stock_field.c_str(), s_.lanes.size());

        // Orders.
        for (FabricatorOrder order{}; ports.consume(ports.host, 0, &order, sizeof(order), &used);) {
            if (used != sizeof(order)) continue;
            order.recipe[sizeof(order.recipe) - 1] = 0;
            const auto recipe = std::find_if(s_.recipes.begin(), s_.recipes.end(), [&](const auto& r) { return r.name == order.recipe; });
            const char* refusal = recipe == s_.recipes.end() ? "unknown recipe" : queue_.size() >= fabricator_job_queue_max ? "queue full" :
                                  (!std::isfinite(order.cost) || order.cost < 0. || order.count < 1 || order.count > fabricator_batch_jobs_max) ? "bad order" :
                                  (order.cost > 0. && recipe->cost_lane.empty()) ? "no cost lane" : nullptr;
            FabricatorJobReport report{};
            report.ticket = order.ticket;
            if (refusal) {
                report.kind = FabricatorJobReport::refused;
                put(report.text, refusal);
            } else {
                report.kind = FabricatorJobReport::accepted;
                put(report.text, order.recipe);
                queue_.push_back(order);
            }
            reports_.push_back(report);
        }

        // The running job, or the next one: it takes its stock when it starts.
        while (!running_ && !queue_.empty()) {
            const auto order = queue_.front();
            queue_.pop_front();
            const auto& recipe = *std::find_if(s_.recipes.begin(), s_.recipes.end(), [&](const auto& r) { return r.name == text_of(order.recipe); });
            std::map<std::size_t, double> need;
            for (const auto& item : recipe.requires_) need[lane_of(item.lane)] += item.count * double(order.count);
            if (order.cost > 0.) need[lane_of(recipe.cost_lane)] += order.cost;
            std::string short_lane;
            for (const auto& [lane, count] : need)
                if (!stock || stock[lane] + 1e-9 < count) { short_lane = s_.lanes[lane]; break; }
            FabricatorJobReport report{};
            report.ticket = order.ticket;
            if (!short_lane.empty() || (!stock && !need.empty())) {
                report.kind = FabricatorJobReport::refused;
                put(report.text, short_lane.empty() ? "no stock field" : "short of " + short_lane);
                reports_.push_back(report);
                continue;
            }
            for (const auto& [lane, count] : need) stock[lane] -= count;
            running_ = Running{order, &recipe, (order.seconds >= 0. ? order.seconds : recipe.seconds) * double(order.count)};
        }
        if (running_) {
            running_->remaining -= elapsed;
            if (running_->remaining <= 0.) {
                const auto& order = running_->order;
                const auto& recipe = *running_->recipe;
                if (stock)
                    for (const auto& item : recipe.produces) stock[lane_of(item.lane)] += item.count * double(order.count);
                if (!recipe.product.empty()) {
                    FabricatorJobDone done{};
                    done.ticket = order.ticket;
                    put(done.product, recipe.product);
                    std::memcpy(done.model, order.model, sizeof(done.model));
                    // The lot is the order's when it names one, else the stock the job drew: its recipe's first lane.
                    if (order.lot[0] || recipe.requires_.empty()) std::memcpy(done.lot, order.lot, sizeof(done.lot));
                    else put(done.lot, recipe.requires_.front().lane);
                    std::memcpy(done.order, order.order, sizeof(done.order));
                    done.count = order.count;
                    done_.push_back(done);
                }
                FabricatorJobReport report{};
                report.ticket = order.ticket;
                report.kind = FabricatorJobReport::finished;
                put(report.text, recipe.name);
                reports_.push_back(report);
                running_.reset();
                ++finished_;
            }
        }
        while (!done_.empty() && ports.can_publish(ports.host, 1, 1) && ports.publish(ports.host, 1, &done_.front(), sizeof(FabricatorJobDone)))
            done_.pop_front();
        while (!reports_.empty() && ports.can_publish(ports.host, 3, 1) && ports.publish(ports.host, 3, &reports_.front(), sizeof(FabricatorJobReport)))
            reports_.pop_front();
        // A report nobody takes is not kept past a bounded backlog.
        while (reports_.size() > 256) reports_.pop_front();
    }

private:
    struct Running { FabricatorOrder order; const JobRecipe* recipe{}; double remaining{}; };
    void reset() {
        queue_.clear();
        reports_.clear();
        done_.clear();
        running_.reset();
        have_clock_ = false;
    }
    std::size_t lane_of(const std::string& lane) const {
        return std::size_t(std::find(s_.lanes.begin(), s_.lanes.end(), lane) - s_.lanes.begin());
    }

    FabricatorJobSettings s_;
    std::deque<FabricatorOrder> queue_;
    std::deque<FabricatorJobReport> reports_;
    std::deque<FabricatorJobDone> done_;
    std::optional<Running> running_;
    double clock_{};
    bool have_clock_{};
    std::uint64_t finished_{};
};
} // namespace

ITool* make_fabricator_job() { return new FabricatorJobRow(); }
} // namespace studio::machines

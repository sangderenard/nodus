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
    // The field remains the machine's actual stock. Keep its most recent
    // completed row balance with the exact jobs that have already drawn it.
    bool serialize(OutputArchive& out) const override {
        auto saved=s_;
        saved.stock=stock_;saved.queued.assign(queue_.begin(),queue_.end());
        saved.done.assign(done_.begin(),done_.end());saved.reports.assign(reports_.begin(),reports_.end());
        if(running_){saved.running=1;saved.active=running_->order;saved.remaining=running_->remaining;}
        else {saved.running=0;saved.active={};saved.remaining=0.;}
        saved.clock=clock_;saved.have_clock=have_clock_;saved.finished=finished_;
        return saved.serialize(out);
    }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        FabricatorJobSettings s;
        std::uint64_t n{};std::uint32_t magic{},version{};
        if (!r(magic)(version).ok||magic!=house::magic("FJOB")||version<1||version>2||!r(s.stock_field)(s.lanes)(n).ok || n > 4096 || s.stock_field.empty() ||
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
        if(version>=2) {
            if(!r(s.stock)(s.queued)(s.done)(s.reports)(s.active)(s.remaining)(s.clock)(s.running)(s.have_clock)(s.finished).ok||
                (!s.stock.empty()&&s.stock.size()!=s.lanes.size())||s.queued.size()>fabricator_job_queue_max||
                s.done.size()>fabricator_job_queue_max||s.reports.size()>fabricator_job_report_max||s.running>1||s.have_clock>1||
                !std::isfinite(s.remaining)||s.remaining<0.||!std::isfinite(s.clock))return false;
            const auto known=[&](const FabricatorOrder& order) {
                return std::any_of(s.recipes.begin(),s.recipes.end(),[&](const auto& recipe){return recipe.name==text_of(order.recipe);})&&
                    order.count>=1&&order.count<=fabricator_batch_jobs_max&&std::isfinite(order.cost)&&order.cost>=0.&&std::isfinite(order.seconds);
            };
            if((s.running&&!known(s.active))||!std::ranges::all_of(s.queued,known))return false;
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
        if(restore_stock_) {
            if(!stock){context.succeeded=false;return;}
            std::ranges::copy(stock_,stock);restore_stock_=false;
        }
        // Reports and completions are held under their own FIFO pressure. A
        // connected report wire is lossless, including refusal receipts.
        const bool report_connected=!ports.connected||ports.connected(ports.host,3);
        const auto report_room=[&](){return !report_connected||reports_.size()<fabricator_job_report_max;};
        const auto report_job=[&](const FabricatorJobReport& report){if(report_connected)reports_.push_back(report);};

        // Orders.
        for (FabricatorOrder order{}; report_room()&&ports.consume(ports.host, 0, &order, sizeof(order), &used);) {
            if (used != sizeof(order)) continue;
            order.recipe[sizeof(order.recipe) - 1] = 0;
            const auto recipe = std::find_if(s_.recipes.begin(), s_.recipes.end(), [&](const auto& r) { return r.name == order.recipe; });
            const char* refusal = recipe == s_.recipes.end() ? "unknown recipe" : queue_.size() >= fabricator_job_queue_max ? "queue full" :
                                  (!std::isfinite(order.cost) || order.cost < 0. || !std::isfinite(order.seconds) || order.count < 1 || order.count > fabricator_batch_jobs_max) ? "bad order" :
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
            report_job(report);
        }

        // The running job, or the next one: it takes its stock when it starts.
        while (!running_ && !queue_.empty()&&report_room()) {
            const auto order = queue_.front();
            queue_.pop_front();
            const auto& recipe = *std::find_if(s_.recipes.begin(), s_.recipes.end(), [&](const auto& r) { return r.name == text_of(order.recipe); });
            const double duration=(order.seconds>=0.?order.seconds:recipe.seconds)*double(order.count);
            std::map<std::size_t, double> need;
            for (const auto& item : recipe.requires_) need[lane_of(item.lane)] += item.count * double(order.count);
            if (order.cost > 0.) need[lane_of(recipe.cost_lane)] += order.cost;
            std::string short_lane,invalid_lane;
            for (const auto& [lane, count] : need)
                if (!std::isfinite(count)||!stock||!std::isfinite(stock[lane])||stock[lane]<0.) {invalid_lane=s_.lanes[lane];break;}
                else if(stock[lane]+1e-9<count) {short_lane=s_.lanes[lane];break;}
            FabricatorJobReport report{};
            report.ticket = order.ticket;
            if (!std::isfinite(duration)||!short_lane.empty() || !invalid_lane.empty() || (!stock && !need.empty())) {
                report.kind = FabricatorJobReport::refused;
                put(report.text,!std::isfinite(duration)?"invalid duration":!invalid_lane.empty()?"invalid stock "+invalid_lane:short_lane.empty()?"no stock field":"short of "+short_lane);
                report_job(report);
                continue;
            }
            for (const auto& [lane, count] : need) stock[lane] = std::max(0.,stock[lane]-count);
            running_ = Running{order, &recipe, duration};
        }
        if (running_) {
            running_->remaining=std::max(0.,running_->remaining-elapsed);
            if (running_->remaining == 0.&&report_room()&&done_.size()<fabricator_job_queue_max) {
                const auto& order = running_->order;
                const auto& recipe = *running_->recipe;
                std::map<std::size_t,double> produced;
                for(const auto& item:recipe.produces)produced[lane_of(item.lane)]+=item.count*double(order.count);
                bool valid_stock=true;
                for(const auto& [lane,count]:produced)
                    if(!stock||!std::isfinite(stock[lane])||stock[lane]<0.||!std::isfinite(stock[lane]+count))valid_stock=false;
                if(!valid_stock){if(stock)stock_.assign(stock,stock+s_.lanes.size());context.succeeded=false;return;}
                for(const auto& [lane,count]:produced)stock[lane]+=count;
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
                report_job(report);
                running_.reset();
                ++finished_;
            }
        }
        while (!done_.empty() && ports.can_publish(ports.host, 1, 1) && ports.publish(ports.host, 1, &done_.front(), sizeof(FabricatorJobDone)))
            done_.pop_front();
        while (!reports_.empty() && ports.can_publish(ports.host, 3, 1) && ports.publish(ports.host, 3, &reports_.front(), sizeof(FabricatorJobReport)))
            reports_.pop_front();
        if(stock)stock_.assign(stock,stock+s_.lanes.size());
    }

private:
    struct Running { FabricatorOrder order; const JobRecipe* recipe{}; double remaining{}; };
    void reset() {
        queue_.assign(s_.queued.begin(),s_.queued.end());
        reports_.assign(s_.reports.begin(),s_.reports.end());
        done_.assign(s_.done.begin(),s_.done.end());
        stock_=s_.stock;restore_stock_=!stock_.empty();
        running_.reset();
        if(s_.running) {
            const auto recipe=std::find_if(s_.recipes.begin(),s_.recipes.end(),[&](const auto& item){return item.name==text_of(s_.active.recipe);});
            running_=Running{s_.active,&*recipe,s_.remaining};
        }
        clock_=s_.clock;have_clock_=s_.have_clock;finished_=s_.finished;
        s_.stock.clear();s_.queued.clear();s_.done.clear();s_.reports.clear();s_.running=0;
    }
    std::size_t lane_of(const std::string& lane) const {
        return std::size_t(std::find(s_.lanes.begin(), s_.lanes.end(), lane) - s_.lanes.begin());
    }

    FabricatorJobSettings s_;
    std::deque<FabricatorOrder> queue_;
    std::deque<FabricatorJobReport> reports_;
    std::deque<FabricatorJobDone> done_;
    std::optional<Running> running_;
    std::vector<double> stock_;
    double clock_{};
    bool have_clock_{},restore_stock_{};
    std::uint64_t finished_{};
};
} // namespace

ITool* make_fabricator_job() { return new FabricatorJobRow(); }
} // namespace studio::machines

#include "sheet_job_memory.h"

#include <algorithm>
#include <cstring>
#include <span>
#include <string_view>

namespace studio::machines {
namespace {
class SheetJobMemory final : public ITool {
public:
    const char* id_cstr() const noexcept override { return "sheet_job_memory"; }
    const char* name_cstr() const noexcept override { return "Sheet motion job memory"; }
    void initialize(const ToolInitContext&) override {}
    void shutdown() override {}
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    bool serialize(OutputArchive& out) const override { return settings_.serialize(out); }
    bool deserialize(InputArchive& in) override {
        house::Reader r{in};
        SheetJobMemorySettings settings;
        std::uint64_t count{};
        if (!house::open_settings(r,house::magic("SHJM"),1) || !r(count).ok || count>house::Reader::kMaxCount)
            return false;
        settings.jobs.resize(std::size_t(count));
        for (auto& job : settings.jobs) {
            std::uint8_t external{};
            if (!r(job.tape)(job.next_tape)(job.origin)(external).ok || (!external && job.tape.empty()) ||
                job.tape.size()%sizeof(double) || job.next_tape.size()%sizeof(double) || job.origin.empty()) return false;
            job.external=external!=0;
        }
        settings_=std::move(settings);
        loaded_=-1;
        return true;
    }
    void execute_stack(ToolStackContext& context) override {
        context.succeeded=true;
        if (!context.object || settings_.jobs.empty()) return;
        const auto& table=*context.object;
        const auto field=[&](const char* name,std::string_view type) -> std::span<char> {
            std::uint64_t count{};
            const char* storage{};
            auto* data=static_cast<char*>(table.field(table.host,name,&count,&storage));
            return data && storage && type==storage ? std::span<char>(data,std::size_t(count)*(type=="int32"?4:1)) :
                                                     std::span<char>{};
        };
        std::int32_t recipe{}, phase{};
        auto selected=field("recipe","int32");
        auto running=field("phase","int32");
        if (selected.size()!=sizeof(recipe) || running.size()!=sizeof(phase)) { context.succeeded=false; return; }
        std::memcpy(&recipe,selected.data(),sizeof(recipe));
        std::memcpy(&phase,running.data(),sizeof(phase));
        if (phase) return;
        if (recipe<0 || std::size_t(recipe)>=settings_.jobs.size()) { context.succeeded=false; return; }
        const auto& job=settings_.jobs[std::size_t(recipe)];
        // The custom slot's actual tape is supplied by its job-loading service. Until that service is wired
        // to this board, its prepared bracket placeholder cannot start a manufacture.
        if (job.external) {
            if (auto start=field("start","uint8"); start.size()==1) start[0]=0;
        }
        if (recipe==loaded_) return;
        const auto bytes=job.origin.size()*sizeof(double);
        auto tape=field("tape","uint8"), next=field("next_tape","uint8");
        auto base=field("base","uint8"), pos=field("pos","uint8");
        if (tape.size()<job.tape.size() || next.size()<job.next_tape.size() || base.size()!=bytes || pos.size()!=bytes) {
            context.succeeded=false;
            return;
        }
        std::ranges::fill(tape,0);
        std::ranges::fill(next,0);
        if (!job.external && !job.tape.empty()) std::memcpy(tape.data(),job.tape.data(),job.tape.size());
        if (!job.next_tape.empty()) std::memcpy(next.data(),job.next_tape.data(),job.next_tape.size());
        std::memcpy(base.data(),job.origin.data(),bytes);
        std::memcpy(pos.data(),job.origin.data(),bytes);
        loaded_=recipe;
    }
private:
    SheetJobMemorySettings settings_;
    std::int32_t loaded_{-1};
};
}
ITool* make_sheet_job_memory() { return new SheetJobMemory; }
}

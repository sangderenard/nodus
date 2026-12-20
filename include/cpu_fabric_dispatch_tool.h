#pragma once
// The row's source: module_library/source/tools/cpu_fabric_dispatch.cpp.
//
// The CPU law row: a Turing LLVM law product (`void entry(void** buffers, int32_t* extents)`, positional f64 column
// buffers) run over feeds of the tensor state library. Its settings name the law's feeds:
//   inputs      the feed (base + index) of each input buffer, in the law's argument order
//   outputs     the feed of each output buffer, in the law's output order (buffers = inputs, then outputs)
//   state       next-state pairs: output feed -> the state input feed it is carried back into after each step
//   per_sample  feeds holding steps * batch elements: step k reads / writes element k (k * batch .. k * batch + batch)
//   batch, steps, program id, DLL path and entry, and the row's registered id (one id per program).
// A work token U64[4] {card, base, batch, tag} runs `steps` serial steps in one call and answers a U64[9] receipt
// {status, UINT64_MAX, batch, dispatch ns, tag, base, lease ns, total ns, steps run}.
//
// The spring fabric is one layout of this row (CpuLawLayout::spring()): 27 feeds, feed 26 the u32 control word (and
// the row stride when steps > 1), inputs 0..23, outputs 24/25, and, when steps > 1 only, the neighbour gather over
// 5-8/11-14/17 before each step and the feedback 24 -> 17, 25 -> 23 after it. A law layout carries its state after
// every step, so the state lives in the library between jobs.
//
// On a stateful table (table_object.h) a law row with `columns` set runs on the table's object instead: buffer i is
// the field columns[i] (inputs, then outputs), a per-sample buffer's field holding steps * batch values and any other
// batch. It takes nothing from the stack and leaves nothing on it: the table's rows share the state through its fields.
#include "tensor_state_library_tool.h"
#include "tool_registry.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace nodus::gpu {
struct CpuLawLayout {
    // Law: the law takes one pointer per buffer, `void entry(void** buffers, void*)`. Arrays: the law takes its inputs
    // packed in one f64 array and writes its outputs packed in another, `void entry(const double* in, double* out)`
    // (the "f64-input-output-arrays" form Turing's symbolic world physics compiles); in object mode the row packs the
    // input fields in the layout's order, calls the law once per step, and writes each output back to its field.
    enum class Kind : std::uint32_t { Spring = 0, Law = 1, Arrays = 2 };
    Kind kind = Kind::Spring;
    std::vector<std::uint32_t> inputs, outputs, per_sample;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> state;   // output feed -> state input feed
    static CpuLawLayout spring();
    bool valid() const;
};
// A lookup (object mode): before each step the row reads a medium at a position the table's fields give, into a
// field the law reads, as the web's host does between samples. The medium is loaded whole: a field of the table
// (storage uint64) holds the handle of a tensor with all of it, F32 or F64, any size; a handle of 0 is no medium and
// reads 0.
//   image  tensor [channels, height, width] (a picture's R, G, B and alpha) or, one channel, [height, width]; at =
//          (pixel, line), grid = (pixels, lines): pixel and line are floored, 0 outside the grid, else channel
//          min(channel, channels - 1)'s texel at ((pixel + 0.5) / pixels * width, (line + 0.5) / lines * height),
//          floored and clamped to the medium.
//   audio  tensor [channels, samples]; at = (time in seconds), rate = the field holding the medium's sample rate:
//          channel min(channel, channels - 1), sample floor(time * rate), 0 outside the medium.
// A position, grid or rate field holding a frame of values is read at the step; one holding a single value, at it.
struct CpuLawLookup {
    enum class Kind : std::uint32_t { Image = 0, Audio = 1 };
    Kind kind = Kind::Image;
    std::string target, medium, rate;
    std::vector<std::string> at, grid;
    std::uint32_t channel = 0;
};
struct CpuLawSettings {
    std::string id = "nodus.fabric.dispatch.cpu";
    std::string dll, entry;
    std::uint64_t batch = 0;
    std::uint32_t steps = 1;
    std::uint64_t program_id = 1;
    CpuLawLayout layout = CpuLawLayout::spring();
    std::vector<std::string> columns;   // the table object's field for each buffer, inputs then outputs (object mode)
    std::vector<CpuLawLookup> lookups;  // read before each step (object mode)
    // An output the law gives as one of its inputs unchanged has no buffer (the law-row manifest's "passthrough"):
    // (output field, input field), the input's values copied into the output after the steps (object mode).
    std::vector<std::pair<std::string, std::string>> passthrough;
    bool object_mode() const { return !columns.empty(); }
    // The row's settings as it saves them (magic "CFD1", version 5): the one definition of the format, used by
    // CpuFabricDispatchTool::serialize and by whoever lays a law row (the house build) without making the row.
    bool serialize(OutputArchive& out) const {
        auto u32=[&](std::uint32_t v){return out.write(&v,sizeof(v));};
        auto u64=[&](std::uint64_t v){return out.write(&v,sizeof(v));};
        auto str=[&](const std::string& v){return u32(static_cast<std::uint32_t>(v.size()))&&(v.empty()||out.write(v.data(),v.size()));};
        auto vec=[&](const auto& v){
            if(!u64(v.size()))return false;
            for(const auto x:v)if(!u64(static_cast<std::uint64_t>(x)))return false;
            return true;
        };
        const auto& s=*this;
        if(!(u32(0x31444643u)&&u32(5u)&&str(s.id)&&str(s.dll)&&str(s.entry)&&
             u64(s.batch)&&u64(s.steps)&&u64(s.program_id)&&u32(static_cast<std::uint32_t>(s.layout.kind))&&
             vec(s.layout.inputs)&&vec(s.layout.outputs)&&vec(s.layout.per_sample)&&u64(s.layout.state.size())))
            return false;
        for(const auto& [from,to]:s.layout.state)if(!u64(from)||!u64(to))return false;
        if(!u64(s.columns.size()))return false;
        for(const auto& c:s.columns)if(!str(c))return false;
        if(!u64(s.lookups.size()))return false;
        for(const auto& l:s.lookups){
            if(!u32(static_cast<std::uint32_t>(l.kind))||!str(l.target)||!str(l.medium)||!str(l.rate)||!u64(l.at.size()))
                return false;
            for(const auto& c:l.at)if(!str(c))return false;
            if(!u64(l.grid.size()))return false;
            for(const auto& c:l.grid)if(!str(c))return false;
            if(!u32(l.channel))return false;
        }
        if(!u64(s.passthrough.size()))return false;
        for(const auto& [output,input]:s.passthrough)if(!str(output)||!str(input))return false;
        return true;
    }
};

class CpuFabricDispatchTool final : public ITool {
public:
    CpuFabricDispatchTool(TensorStateLibraryTool& library,std::string dll,
                          std::string entry,std::uint64_t batch,
                          std::uint32_t steps_per_loadout=1,
                          std::uint64_t program_id=1);
    CpuFabricDispatchTool(TensorStateLibraryTool& library,CpuLawSettings settings);
    CpuFabricDispatchTool();                  // no library: the row refuses until a host gives it one; settings from configure()/saved state
    void configure(std::string dll,std::string entry,std::uint64_t batch,
                   std::uint32_t steps_per_loadout=1,std::uint64_t program_id=1);
    bool configure(CpuLawSettings settings);
    const CpuLawSettings& settings() const noexcept {return settings_;}
    bool serialize(OutputArchive& out) const override;
    bool deserialize(InputArchive& in) override;
    const char* id_cstr() const noexcept override {return settings_.id.c_str();}
    const char* name_cstr() const noexcept override {
        return settings_.layout.kind==CpuLawLayout::Kind::Spring?"CPU fabric dispatch":"CPU law";
    }
    ToolCaps caps() const override {return ToolCaps::None;}
    int32_t port_count() const override {return settings_.object_mode()?0:2;}
    ToolPortSpec port_spec(int32_t index) const override {
        if(settings_.object_mode())return {};   // no stack argument or return: it works on the table's fields
        if(index==0)return {ToolPortKind::Argument,1};
        if(index==1)return {ToolPortKind::Return,1};
        return {};
    }
    void initialize(const ToolInitContext&) override;
    void shutdown() override;
    void tick(double,HostAPI&) override {}
    void render(RenderContext&) override {}
    void execute_stack(ToolStackContext&) override;
    // It only reads the work token it pops; the table's returns row hands it on to the mint (tool_api.h).
    ToolTensorRole tensor_role() const override {return ToolTensorRole::Borrower;}
    // Its receipt comes from the mint on its own port "blank" when one of the right size is lent (mint_blank.h).
    int32_t row_port_count() const override {return 1;}
    ToolRowPort row_port(int32_t index) const override {
        return index==0?ToolRowPort{ToolPortKind::Argument,0.0f,0.5f,"blank",8}:ToolRowPort{};
    }
private:
    bool run_on_object(ToolStackContext& context);
    void open_program();   // loads settings_.dll and its entry, once a configuration names them
    TensorStateLibraryTool* library_=nullptr;
    CpuLawSettings settings_;
    void* module_=nullptr;
    void (*entry_)(void**,int32_t*)=nullptr;
    void (*reset_)()=nullptr;
    std::uint32_t (*take_)()=nullptr;
};
// The spring layout under the id nodus.fabric.dispatch.cpu.
bool register_cpu_fabric_dispatcher(ToolRegistry& registry,
    TensorStateLibraryTool& library,const std::string& dll,
    const std::string& entry,std::uint64_t batch,
    std::uint32_t steps_per_loadout=1,std::uint64_t program_id=1);
// Any layout under its own id (settings.id): one registered row per program.
bool register_cpu_law_row(ToolRegistry& registry,TensorStateLibraryTool& library,const CpuLawSettings& settings);
// An object-mode law row (settings.columns set) under its own id: it runs on its stateful table's fields and needs no
// library.
bool register_cpu_law_row(ToolRegistry& registry,const CpuLawSettings& settings);
// The CPU law category (nodus.cpu_law) as a blank row, which a saved row's state configures.
bool register_cpu_law_category(ToolRegistry& registry);
} // namespace nodus::gpu

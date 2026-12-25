#pragma once
// Rows run one after another on a stack of their own, outside any table: what a table does with its stack rows, for a row
// that carries others (row_worker.cpp, work_shift.cpp). Only rows without row ports: such a row's whole world is its stack.
#include "platform_library.h"
#include "tool_api.h"
#include "value_types.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

namespace nodus::work {

class CarriedRow {
public:
    static std::unique_ptr<CarriedRow> open(const std::string& library, const std::vector<uint8_t>& settings, std::string& why) {
        std::unique_ptr<CarriedRow> r(new CarriedRow);
        r->module_ = platform_library_open(library.c_str());
        if (!r->module_) { why = "cannot load " + library; return nullptr; }
        const auto make = reinterpret_cast<ITool* (*)()>(platform_library_symbol(r->module_, "create_tool"));
        r->end_ = reinterpret_cast<void (*)(ITool*)>(platform_library_symbol(r->module_, "destroy_tool"));
        if (!make || !r->end_ || !(r->tool_ = make())) { why = library + " makes no row"; return nullptr; }
        r->tool_->initialize(ToolInitContext{});
        if (r->tool_->row_port_count() > 0) { why = "the row works on ports, not on its stack"; return nullptr; }
        if (!settings.empty()) {
            MemoryInputArchive in(settings);
            if (!r->tool_->deserialize(in)) { why = "the row does not take its settings"; return nullptr; }
        }
        raw_stack_init_frame(r->frame_, 1 << 16);
        return r;
    }
    ~CarriedRow() {
        if (tool_) { tool_->shutdown(); end_(tool_); }
        raw_stack_free_mask(frame_);
        if (frame_.backend) gp_mem_backend_release(frame_.backend);
        platform_library_close(module_);
    }
    CarriedRow(const CarriedRow&) = delete;
    CarriedRow& operator=(const CarriedRow&) = delete;
    // `stack` holds the tensors, bottom first, before and after. False: the row refused, or left something else behind.
    bool run(std::vector<uint64_t>& stack, double dt) {
        const auto given = stack;
        for (const auto t : stack) if (!raw_stack_push_abstract_tensor(frame_, {t})) { frame_.byte_count = 0; return false; }
        ToolStackContext c{};
        c.stack.raw = &frame_;
        c.dt = dt;
        tool_->execute_stack(c);
        stack.clear();
        nodus::tensors::AbstractTensorHandle t{};
        while (raw_stack_pop_abstract_tensor(frame_, t)) stack.push_back(t.id);
        std::reverse(stack.begin(), stack.end());
        const bool clean = frame_.byte_count == 0;
        frame_.byte_count = 0;
        // A Borrower row leaves what it used up to the table; the others end it themselves.
        if (c.succeeded && tool_->tensor_role() == ToolTensorRole::Borrower)
            for (const auto h : given) if (std::find(stack.begin(), stack.end(), h) == stack.end()) nodus_tensor_destroy(h);
        return c.succeeded && clean;
    }
private:
    CarriedRow() = default;
    void* module_ = nullptr;
    ITool* tool_ = nullptr;
    void (*end_)(ITool*) = nullptr;
    RawStackFrame frame_{};
};
}  // namespace nodus::work

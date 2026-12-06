// Module preview builder interface (module frame send/receive layout workspace).
#pragma once

#include <stdint.h>

#include "table_abi.h"
#include "value_types.h"

#ifdef __cplusplus
extern "C" {
#endif

// Input description for module preview generation.
typedef struct GP_ModulePreviewInput {
    int32_t rows;
    int32_t cols;
    int32_t layout_strategy;
    const void* send_ptrs[16];
    const void* receive_ptrs[16];
    float stack_tail[64];
    int32_t stack_tail_count;
    // Owned by the canvas for this render call: row-major F64 image from the
    // top AbstractTensor on the module stack.
    const double* tensor_values;
    int32_t tensor_width;
    int32_t tensor_height;
    // Optional pointer to the module-local raw stack (typed values).
    RawStackFrame* raw_stack;
} GP_ModulePreviewInput;

// Output buffer for module preview generation.
typedef struct GP_ModulePreviewOutput {
    uint8_t* rgba;
    int32_t width_px;
    int32_t height_px;
    int32_t pitch_bytes;
    GP_TableHitBox* hitboxes;
    int32_t hitbox_capacity;
    int32_t hitbox_count;
} GP_ModulePreviewOutput;

// Build the module preview layer (image + hitboxes). Intended to be called
// from the UI tick; fill in here for layout experiments.
void gp_module_preview_build(const GP_ModulePreviewInput* input, GP_ModulePreviewOutput* output);

#ifdef __cplusplus
}
#endif

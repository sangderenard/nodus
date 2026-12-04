#pragma once
// A row's output tensor taken from the mint (research case 6393486c), the rule the artifact importer's compiled rows
// follow (src/artifact_importer.cpp): each output is taken from the row's own port "blank" when the mint has lent one
// of exactly the output's dtype and shape, and created here otherwise. A lent blank that does not fit is destroyed.
// The blank arrives zeroed; the row writes every byte of it.
#include "tool_api.h"
#include "common/tensors/abstraction/tensor_abi.h"

#include <cstdint>
#include <cstdio>

namespace nodus {
inline std::uint64_t mint_blank_or_create(const ToolStackContext& ctx, std::int32_t port, std::int32_t dtype,
                                          std::uint32_t rank, const std::uint64_t* shape) {
    if (ctx.row_ports && ctx.row_ports->consume) {
        std::uint64_t blank = 0;
        std::size_t got = 0;
        if (ctx.row_ports->consume(ctx.row_ports->host, port, &blank, sizeof(blank), &got) && got == sizeof(blank) &&
            blank) {
            NodusTensorDesc d{};
            bool fits = nodus_tensor_describe(blank, &d) == NODUS_OK && d.dtype == dtype && d.rank == rank;
            for (std::uint32_t a = 0; fits && a < rank; ++a) fits = d.shape[a] == shape[a];
            if (fits) return blank;
            std::fprintf(stderr, "[mint blank] lent blank does not fit the row's output; destroyed\n");
            nodus_tensor_destroy(blank);
        }
    }
    return nodus_tensor_create(dtype, rank, shape);
}
}  // namespace nodus

"""Link a fixed-shape compile_row_table product into a stdio executable.

Each turn starts with the compiled product's full ABI buffers in order,
including state. The reply holds the same buffers after the turn. The caller
owns those bytes between turns and can restart the console at a frame boundary.
"""

import argparse
import hashlib
import importlib.util
import json
import math
from pathlib import Path
import re
import subprocess

from compile_row_table import _LL, _read_product


def wrap(abi):
    if not re.fullmatch(r"[A-Za-z_][A-Za-z_0-9]*", abi.entry):
        raise ValueError("Invalid compiled table entry")
    sizes = [math.prod(abi.values[key][2]) * _LL[abi.values[key][1]][1] for key in abi.buffers]
    if not sizes or any(size <= 0 for size in sizes) or sum(sizes) > 64 << 20:
        raise ValueError("A console table needs a fixed frame of up to 64 MiB")

    declarations = []
    reads = []
    writes = []
    offset = 0
    for index, size in enumerate(sizes):
        declarations.append(f"    static _Alignas(64) unsigned char field_{index}[{size}];")
        reads.append(f"        memcpy(field_{index}, frame + {offset}, {size});")
        writes.append(f"        memcpy(frame + {offset}, field_{index}, {size});")
        offset += size
    pointers = ", ".join(f"field_{i}" for i in range(len(sizes)))
    return r"""/* The table's fixed buffer ABI, one complete turn per frame. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif
#include "turing_validation_runtime.h"

extern void ENTRY(void **buffers, int32_t *extents);
int main(void) {
#if defined(_WIN32)
    if (_setmode(_fileno(stdin), _O_BINARY) < 0 ||
        _setmode(_fileno(stdout), _O_BINARY) < 0) return 1;
#endif
DECLARATIONS
    void *buffers[] = {POINTERS};
    static unsigned char frame[FRAME_BYTES];
    for (;;) {
        const size_t count = fread(frame, 1, sizeof(frame), stdin);
        if (!count && feof(stdin) && !ferror(stdin)) return 0;
        if (count != sizeof(frame)) {
            fputs("Incomplete table input frame\n", stderr);
            return 2;
        }
READS
        turing_validation_error_reset();
        ENTRY(buffers, NULL);
        uint32_t validation = turing_validation_error_take();
        if (validation) {
            fprintf(stderr, "Table validation failed: %u\n", validation);
            return 3;
        }
WRITES
        if (fwrite(frame, 1, sizeof(frame), stdout) != sizeof(frame)
            || fflush(stdout) != 0) return 4;
    }
}
""".replace("DECLARATIONS", "\n".join(declarations)).replace("POINTERS", pointers).replace(
        "ENTRY", abi.entry).replace("FRAME_BYTES", str(offset)).replace(
        "READS", "\n".join(reads)).replace("WRITES", "\n".join(writes)), offset


def compile_console(product: Path, turing_root: Path, output: Path):
    abi = _read_product(product)
    source, frame_size = wrap(abi)
    ziglang = importlib.util.find_spec("ziglang")
    if ziglang is None:
        raise ValueError("The table toolchain's ziglang package is required")
    zig_root = Path(ziglang.origin).parent
    zig = zig_root / ("zig.exe" if (zig_root / "zig.exe").exists() else "zig")
    runtime = turing_root / "src/common/tensors/accelerator_backends/c_backend"
    output = output.resolve()
    output.parent.mkdir(parents=True, exist_ok=True)
    wrapper = output.with_name(output.name + ".c")
    wrapper.write_text(source, encoding="utf8")
    command = [str(zig), "cc", "-O3", "-I", str(runtime), str(wrapper), str(abi.llvm_path.resolve()),
               str(runtime / "turing_validation_runtime.c"), "-o", str(output)]
    subprocess.run(command, check=True)
    with output.open("rb") as binary:
        digest = hashlib.file_digest(binary, "sha256").hexdigest()
    return {"table": abi.entry, "console": str(output), "frame_bytes": frame_size, "sha256": digest}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("product", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--turing-root", type=Path, required=True)
    args = parser.parse_args()
    print(json.dumps(compile_console(args.product, args.turing_root, args.output)))

# Tensor law, tensor row, tensor handle: which "abstract tensor" is meant

2026-12-23. The owner asked for names that tell apart "abstract tensor itool row programming" and "abstract tensor python
prototype abstract tensor to lower", because "abstract tensor" alone had come to mean either. Say one of these instead.

| Say | It is | Written as | Its program is |
|---|---|---|---|
| **tensor law** | A Python function over Turing's `AbstractTensor`, meant to be lowered | Python source, e.g. `turing/examples/nodus_laws/light_sum.py` | the function's text, lowered whole |
| **tensor row** | One Nodus row (an `ITool`) that does one operation on the tensors that reach it | catalogue ids `abstract_tensor.*`, placed in a table | none of its own: it is one operation |
| **row program** | Tensor rows joined by stacks and cables to do a larger job | a table or a canvas | the canvas: its rows and cables |
| **tensor handle** | The 8-byte number a cable carries for a tensor held by the tensor core | `NodusTensorDesc`, `nodus_tensor_*` (`tensor_abi.h`) | data, not a program |

`AbstractTensor` with no other word means Turing's Python class, and only that. The C++ class of the same name in
`nodus::tensors` is **the tensor core's tensor**.

## The stages of a law

**symbolic law** (SymPy) → **tensor law** (AbstractTensor Python) → **compiled law** (a native library, Wasm or shader).
A tensor law also runs as plain Python before it is compiled; that is the *eager* law, the prototype. The first stage is
optional: a tensor law may be written directly.

## Where the two meet

A compiled law enters Nodus in one of two ways, and neither makes it a row program:

- **As a row**: `tools/turing_row_tool_compiler.py` compiles the law and Nodus adopts it as a plugin row. The basic tensor
  rows are made this way: `module_library/source/tools/abstract_tensor_add.py` is a tensor law of one operation, and
  `abstract_tensor.add` is the tensor row compiled from it. The file is the law; the thing in the table is the row.
- **By a law worker**: `nodus.law.worker` (`include/law_worker.h`) runs compiled laws on orders that carry their tensors,
  on this machine or a linked one.

## Telling them apart

| | tensor law | row program |
|---|---|---|
| Changed by | editing Python and compiling again | moving rows and cables, live |
| Operations are joined by | the compiler: they fuse, and values between them need not exist | cables: every value between rows is a tensor someone can look at |
| Seen in the graph view as | one table's time | every row and path with its own time, queue and settings |
| Suits | arithmetic with many small steps, the same shape each time | work whose parts run at different rates, wait on each other, or are to be rearranged |

`a + b` in a law is not the row `abstract_tensor.add`: compiling a law places no rows, and a row program is not lowered by
Turing unless its table is itself compiled into one plugin.

Existing ids, file names and saved canvases keep their names. These are the words for documents, comments, reports and
conversation.

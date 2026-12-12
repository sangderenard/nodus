"""Compile a table of Turing-compiled rows into one row: the rows' LLVM joined into one plugin (research case 6393486c).

Owner, 2026-11-18: "the llvm sources get concated together as the compiled table, you know, compiled canvases, they
become plugins that have a history of development that started with nothing more than a python program".

A table's row program runs on its stack: the Input row pushes the table's inputs, each row pops its arguments and
pushes its results, and the Output row pops the table's outputs. This tool runs that program over buffer *values*
instead of tensors, at compile time:

- a compiled row (module_library/products/<id>, NODUS BUFFER ABI V2, backend llvm) consumes its INPUT values in
  stack order and produces its OUTPUT values. Each value's dtype and shape must equal what the row's ABI declares.
- tensor_handle_dup pushes the top value again: one buffer, read twice.
- tensor_returns is the borrowed-tensor return path. In one compiled call every intermediate lives only for that call,
  so it compiles to nothing.

The joined entry ``void <table>(void** buffers, int32_t* extents)`` takes the table's inputs, then its outputs, then
one workspace per intermediate value, and calls each row's entry on its own buffer list in program order. Each row's
LLVM module is the one Turing emitted for it (backend/<id>.ll), linked unchanged with llvmlite.link_modules, the
mechanism Turing uses to link LLVM modules (llvm_signal_math.link_llvm_trig_solver). Row entries become internal, so
the library exports only the table's entry. Turing's compile_artifact builds it. The descriptor is NODUS BUFFER ABI V2:
the inputs and outputs as the table's columns, the intermediates as WORKSPACE.

The product directory keeps the history: the table program, and for each row its authored Python source and digest.

Usage: compile_row_table.py <table.json>, where table.json is
    {"table": "<entry>", "module_library_root": "...", "turing_root": "...",
     "inputs": [{"name": "x", "dtype": "f64", "shape": [4, 4]}],
     "rows": ["tensor_handle_dup", "<product id>", ...],
     "outputs": ["result"]}
It prints one JSON line: the product directory, descriptor, library and joined source.

The object form compiles a stateful table (a table with a representative class, include/table_object.h) whose rows
share its fields, its logical flow rows included (ToolFlow, include/tool_api.h; the control half of Turing's dual IR):

    {"table": "<entry>", "turing_root": "...", "products_root": "...",
     "fields": [{"name": "i", "dtype": "f64", "shape": [1]}, ...],
     "rows": [{"flow": "loop", "loop": 0, "state": null, "commits": [[], [["i", "i_next"]]]},
              {"product": "<product dir or id>", "bind": {"<column>": "<field>"}},
              {"flow": "break", "condition": "more", "expect": 0},
              {"flow": "if", "condition": "odd"}, ..., {"flow": "else"}, ..., {"flow": "end", "commits": [[...], [...]]},
              {"flow": "switch", "condition": "i"}, {"flow": "case", "case": 0}, ..., {"flow": "default"}, ...,
              {"flow": "continue", "condition": "odd"}, ...]}

Each product row is called on the fields its columns name (COLUMN records; `bind` renames them, as the table's tool
row state does). An output whose field is also one of the row's inputs (a state column carried back, `heat_next` bound
to `heat`) is written to scratch and copied after the call, as the row tool's wrapper does in the table
(src/artifact_importer.cpp, object mode), so it never aliases the input it is computed from. The flow rows pair as the table pairs them (include/table_flow.h) and become the joined entry's own
control flow: a condition is the first value of its field; a phi or merge commit copies one field into another; a
once-per-turn Loop ("loop": 1 then on, 2 then the turn ends) keeps its suspended flag in the field its "state" names,
and a top-level Break returns (the turn ends). The entry takes one buffer per field, in field order, each VALUE OUTPUT
with its COLUMN record, so the adopted row reads and writes the table's own fields.
"""

from __future__ import annotations

import hashlib
import json
import os
import re
import shlex
import sys
from dataclasses import dataclass, field
from pathlib import Path

# The rows whose compiled meaning is a stack operation, by their declared ids.
STACK_ROWS = {"tensor_handle_dup": "dup", "tensor_returns": "returns"}
_IDENTIFIER = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")


class TableError(ValueError):
    pass


@dataclass
class Value:
    name: str
    dtype: str
    shape: tuple[int, ...]
    role: str = "WORKSPACE"


@dataclass
class RowAbi:
    product: str
    entry: str
    values: dict[str, tuple[str, str, tuple[int, ...]]] = field(default_factory=dict)  # id -> (role, dtype, shape)
    buffers: list[str] = field(default_factory=list)
    llvm_path: Path | None = None
    descriptor: Path | None = None


def read_row_abi(products: Path, product: str) -> RowAbi:
    backend = products / product / "backend"
    descriptor = backend / f"{product}.nodus_buffer_abi.txt"
    if not descriptor.is_file():
        raise TableError(f"row {product!r} has no NODUS BUFFER ABI descriptor at {descriptor}")
    abi = RowAbi(product=product, entry="", llvm_path=backend / f"{product}.ll", descriptor=descriptor)
    lines = descriptor.read_text(encoding="utf-8").splitlines()
    if not lines or lines[0].strip() != "NODUS BUFFER ABI V2":
        raise TableError(f"row {product!r}: descriptor is not NODUS BUFFER ABI V2")
    for line in lines[1:]:
        parts = shlex.split(line)
        if not parts:
            continue
        tag = parts[0]
        if tag == "BACKEND" and parts[1] != "llvm":
            raise TableError(f"row {product!r}: backend {parts[1]!r}; a compiled table joins LLVM rows")
        elif tag == "ENTRY":
            abi.entry = parts[1]
        elif tag == "EXTENT":
            raise TableError(f"row {product!r} takes runtime extents; a compiled table joins fixed-shape rows")
        elif tag == "VALUE":
            role, vid, dtype, rank = parts[1], parts[2], parts[3], int(parts[4])
            dims = tuple(int(d) for d in parts[5:5 + rank])
            if len(dims) != rank:
                raise TableError(f"row {product!r}: value {vid} is runtime-sized; a compiled table joins fixed shapes")
            abi.values[vid] = (role, dtype, dims)
        elif tag == "BUFFER":
            abi.buffers.append(parts[1])
    if not abi.entry or not abi.llvm_path.is_file():
        raise TableError(f"row {product!r}: missing ENTRY or its LLVM module {abi.llvm_path}")
    return abi


def plan_table(spec: dict, products: Path):
    """Run the row program over values. Returns (values, calls, outputs, row abis)."""
    values: list[Value] = []
    stack: list[Value] = []
    for item in spec["inputs"]:
        v = Value(str(item["name"]), str(item["dtype"]), tuple(int(d) for d in item["shape"]), "INPUT")
        values.append(v)
        stack.append(v)
    calls: list[tuple[RowAbi, list[Value]]] = []
    abis: dict[str, RowAbi] = {}
    for position, row in enumerate(spec["rows"]):
        kind = STACK_ROWS.get(row)
        if kind == "dup":
            if not stack:
                raise TableError(f"row {position} (dup): empty stack")
            stack.append(stack[-1])
            continue
        if kind == "returns":
            continue
        abi = abis.get(row) or read_row_abi(products, row)
        abis[row] = abi
        ins = [vid for vid in abi.buffers if abi.values[vid][0] == "INPUT"]
        outs = [vid for vid in abi.buffers if abi.values[vid][0] == "OUTPUT"]
        if any(abi.values[vid][0] == "WORKSPACE" for vid in abi.buffers):
            raise TableError(f"row {position} ({row}) has workspaces; not joined yet")
        if len(stack) < len(ins):
            raise TableError(f"row {position} ({row}) needs {len(ins)} values; the stack holds {len(stack)}")
        popped = stack[len(stack) - len(ins):]
        del stack[len(stack) - len(ins):]
        bound: dict[str, Value] = {}
        for vid, value in zip(ins, popped):  # the wrapper pops its last input first: inputs in stack order
            _role, dtype, shape = abi.values[vid]
            if (value.dtype, value.shape) != (dtype, shape):
                raise TableError(f"row {position} ({row}) input {vid} is {dtype}{list(shape)}; "
                                 f"the stack gives {value.name} {value.dtype}{list(value.shape)}")
            bound[vid] = value
        for k, vid in enumerate(outs):
            _role, dtype, shape = abi.values[vid]
            v = Value(f"r{position}_{k}", dtype, shape)
            values.append(v)
            bound[vid] = v
            stack.append(v)
        calls.append((abi, [bound[vid] for vid in abi.buffers]))
    names = [str(n) for n in spec["outputs"]]
    if len(stack) != len(names):
        raise TableError(f"the program leaves {len(stack)} values for {len(names)} outputs")
    outputs = list(stack)
    for v, name in zip(outputs, names):
        if v.role == "INPUT":
            raise TableError(f"output {name!r} is the table input {v.name!r} passed through")
        v.role, v.name = "OUTPUT", name
    return values, calls, outputs, abis


def table_llvm(table: str, order: list[Value], calls) -> str:
    slot = {id(v): i for i, v in enumerate(order)}
    lines = [f'source_filename = "nodus.compiled-table.{table}"', "", f"define void @{table}(ptr %buffers, ptr %extents) {{",
             "entry:"]
    for i in range(len(order)):
        lines.append(f"  %b{i}.addr = getelementptr ptr, ptr %buffers, i64 {i}")
        lines.append(f"  %b{i} = load ptr, ptr %b{i}.addr, align 8")
    for c, (abi, args) in enumerate(calls):
        lines.append(f"  %call{c} = alloca [{len(args)} x ptr], align 8")
        for k, v in enumerate(args):
            lines.append(f"  %call{c}.{k} = getelementptr [{len(args)} x ptr], ptr %call{c}, i64 0, i64 {k}")
            lines.append(f"  store ptr %b{slot[id(v)]}, ptr %call{c}.{k}, align 8")
        lines.append(f"  call void @{abi.entry}(ptr %call{c}, ptr null)")
    lines += ["  ret void", "}", ""]
    for entry in sorted({abi.entry for abi, _ in calls}):
        lines.append(f"declare void @{entry}(ptr, ptr)")
    return "\n".join(lines) + "\n"


FLOWS = ("loop", "if", "else", "switch", "case", "default", "end", "break", "continue")
_LL = {"f64": ("double", 8), "f32": ("float", 4), "i64": ("i64", 8), "i32": ("i32", 4), "u8": ("i8", 1)}


def pair_flow(rows: list[dict]):
    """The flow rows paired as brackets, as include/table_flow.h pairs a table's declared roles."""
    n = len(rows)
    block, end, else_row, arms, opened = [-1] * n, [-1] * n, [-1] * n, [[] for _ in range(n)], []
    for r, row in enumerate(rows):
        f = row.get("flow")
        if f is None:
            continue
        if f not in FLOWS:
            raise TableError(f"row {r}: unknown flow {f!r}")
        if f in ("loop", "if", "switch"):
            opened.append(r)
        elif f == "else":
            if not opened or rows[opened[-1]]["flow"] != "if" or else_row[opened[-1]] >= 0:
                raise TableError(f"row {r}: an else outside an if, or a second else")
            else_row[opened[-1]] = r
            block[r] = opened[-1]
        elif f in ("case", "default"):
            if not opened or rows[opened[-1]]["flow"] != "switch":
                raise TableError(f"row {r}: a {f} outside a switch")
            arms[opened[-1]].append(r)
            block[r] = opened[-1]
        elif f == "end":
            if not opened:
                raise TableError(f"row {r}: an end with no open loop, if or switch")
            end[opened[-1]] = r
            block[r] = opened.pop()
        else:  # break, continue: the enclosing loop
            block[r] = next((o for o in reversed(opened) if rows[o]["flow"] == "loop"), -1)
    if opened:
        raise TableError(f"row {opened[-1]}: a {rows[opened[-1]]['flow']} with no end")
    return block, end, else_row, arms


def object_table_llvm(table: str, fields: list[Value], rows: list[dict], calls: dict[int, tuple[RowAbi, list[Value]]]) -> str:
    """The joined entry of a stateful table: one buffer per field; product rows called on their fields; flow rows as
    branches (the table's turn: a top-level Break returns, a top-level Continue goes back to the first row)."""
    slot = {v.name: i for i, v in enumerate(fields)}
    by_name = {v.name: v for v in fields}
    block, end, else_row, arms = pair_flow(rows)
    n = len(rows)
    out = [f'source_filename = "nodus.compiled-table.{table}"', "",
           f"define void @{table}(ptr %buffers, ptr %extents) {{", "entry:"]
    for i in range(len(fields)):
        out.append(f"  %f{i}.addr = getelementptr ptr, ptr %buffers, i64 {i}")
        out.append(f"  %f{i} = load ptr, ptr %f{i}.addr, align 8")
    tmp = [0]

    def t() -> str:
        tmp[0] += 1
        return f"%t{tmp[0]}"

    def field(name: str) -> Value:
        if name not in by_name:
            raise TableError(f"no field {name!r} in the table's class")
        return by_name[name]

    def scalar(name: str) -> str:
        """The field's first value, as a double."""
        v = field(name)
        ty, _ = _LL.get(v.dtype, (None, 0))
        if ty is None:
            raise TableError(f"field {name!r}: dtype {v.dtype} cannot be a condition")
        x = t()
        out.append(f"  {x} = load {ty}, ptr %f{slot[name]}, align {_LL[v.dtype][1]}")
        if ty in ("double",):
            return x
        y = t()
        out.append(f"  {y} = {'fpext float' if ty == 'float' else 'sitofp ' + ty} {x} to double")
        return y

    def commits(pairs) -> None:
        for dst, src in pairs:
            d, s_ = field(dst), field(src)
            if d.dtype != s_.dtype:
                raise TableError(f"commit {dst} <- {src}: {d.dtype} and {s_.dtype}")
            count = min(_count(d.shape), _count(s_.shape))
            out.append(f"  call void @llvm.memmove.p0.p0.i64(ptr %f{slot[dst]}, ptr %f{slot[src]}, "
                       f"i64 {count * _LL[d.dtype][1]}, i1 false)")

    def taken(row: dict) -> str:
        """i1: the row's condition taken (nonzero == expect)."""
        if not row.get("condition"):
            raise TableError(f"a {row['flow']} row reads its condition from a field here (condition): a compiled table "
                             "has no stack")
        x = scalar(row["condition"])
        c = t()
        out.append(f"  {c} = fcmp {'une' if int(row.get('expect', 1)) else 'oeq'} double {x}, 0.0")
        return c

    def mode(L: int) -> int:
        m = int(rows[L].get("loop", 0))
        if m not in (0, 1, 2):
            raise TableError(f"row {L}: loop mode {m}")
        if m and not rows[L].get("state"):
            raise TableError(f"row {L}: a once-per-turn loop names the field that keeps its suspended flag (state)")
        return m

    def fall(r: int) -> str:
        """The label reached by going on into row r."""
        if r >= n:
            return "done"
        f = rows[r].get("flow")
        if f == "else":
            return f"r{end[block[r]]}.t"
        if f in ("case", "default"):
            return f"r{end[block[r]]}"
        if f == "end":
            b = block[r]
            if rows[b]["flow"] == "loop":
                return f"it{b}"
            if rows[b]["flow"] == "if":
                return f"r{r}.f" if else_row[b] >= 0 else f"r{r}.t"
        return f"r{r}"

    out.append(f"  br label %{fall(0)}")
    for r, row in enumerate(rows):
        f = row.get("flow")
        if f is None:
            abi, args = calls[r]
            out.append(f"r{r}:")
            c = t()
            out.append(f"  {c} = alloca [{len(args)} x ptr], align 8")
            read = {v.name for vid, v in zip(abi.buffers, args) if abi.values[vid][0] == "INPUT"}
            copies = []
            for k, (vid, v) in enumerate(zip(abi.buffers, args)):
                where = f"%f{slot[v.name]}"
                if abi.values[vid][0] == "OUTPUT" and v.name in read:   # carried back: scratch, copied after
                    _role, dtype, shape = abi.values[vid]
                    size = _count(shape) * _LL[dtype][1]
                    where = t()
                    out.append(f"  {where} = alloca [{size} x i8], align 8")
                    copies.append((slot[v.name], where, size))
                g = t()
                out.append(f"  {g} = getelementptr [{len(args)} x ptr], ptr {c}, i64 0, i64 {k}")
                out.append(f"  store ptr {where}, ptr {g}, align 8")
            out.append(f"  call void @{abi.entry}(ptr {c}, ptr null)")
            for field_slot, scratch, size in copies:
                out.append(f"  call void @llvm.memmove.p0.p0.i64(ptr %f{field_slot}, ptr {scratch}, i64 {size}, i1 false)")
            out.append(f"  br label %{fall(r + 1)}")
        elif f == "loop":
            m = mode(r)
            if m and row["state"] not in by_name:
                raise TableError(f"row {r}: no field {row['state']!r} for the loop's suspended flag")
            ph = row.get("commits") or [[], []]
            out.append(f"r{r}:")  # arriving from above
            if m:
                st = row["state"]
                x = scalar(st)
                c = t()
                out.append(f"  {c} = fcmp une double {x}, 0.0")
                out.append(f"  br i1 {c}, label %r{r}.resume, label %r{r}.enter")
                out.append(f"r{r}.resume:")
                _store_zero(out, field(st), slot[st])
                out.append(f"  br label %r{r}.back")
                out.append(f"r{r}.enter:")
            commits(ph[0])
            out.append(f"  br label %r{r}.body")
            out.append(f"r{r}.back:")
            commits(ph[1])
            out.append(f"  br label %r{r}.body")
            out.append(f"r{r}.body:")
            out.append(f"  br label %{fall(r + 1)}")
            # the loop goes round: within the turn, or once per turn
            out.append(f"it{r}:")
            if m:
                _store_one(out, field(row["state"]), slot[row["state"]])
                out.append("  br label %done" if m == 2 else f"  br label %{fall(end[r] + 1)}")
            else:
                out.append(f"  br label %r{r}.back")
            # leaving it for good
            out.append(f"brk{r}:")
            if m:
                _store_zero(out, field(row["state"]), slot[row["state"]])
            out.append(f"  br label %{fall(end[r] + 1)}")
        elif f == "if":
            out.append(f"r{r}:")
            c = taken(row)
            false = f"r{else_row[r] + 1}" if else_row[r] >= 0 else f"r{end[r]}.f"
            if else_row[r] >= 0:
                false = fall(else_row[r] + 1)
            out.append(f"  br i1 {c}, label %{fall(r + 1)}, label %{false}")
        elif f == "switch":
            out.append(f"r{r}:")
            x = scalar(row["condition"])
            fallback = next((fall(a + 1) for a in arms[r] if rows[a]["flow"] == "default"), f"r{end[r]}")
            cases = [a for a in arms[r] if rows[a]["flow"] == "case"]
            for k, a in enumerate(cases):
                c = t()
                out.append(f"  {c} = fcmp oeq double {x}, {float(rows[a].get('case', 0.0))!r}")
                nxt = f"r{r}.c{k + 1}" if k + 1 < len(cases) else fallback
                out.append(f"  br i1 {c}, label %{fall(a + 1)}, label %{nxt}")
                if k + 1 < len(cases):
                    out.append(f"r{r}.c{k + 1}:")
            if not cases:
                out.append(f"  br label %{fallback}")
        elif f == "end":
            b = block[r]
            if rows[b]["flow"] == "if":
                mg = row.get("commits") or [[], []]
                out.append(f"r{r}.t:")
                commits(mg[0])
                out.append(f"  br label %{fall(r + 1)}")
                out.append(f"r{r}.f:")
                commits(mg[1])
                out.append(f"  br label %{fall(r + 1)}")
            elif rows[b]["flow"] == "switch":
                out.append(f"r{r}:")
                out.append(f"  br label %{fall(r + 1)}")
        elif f in ("break", "continue"):
            out.append(f"r{r}:")
            L = block[r]
            target = (f"brk{L}" if L >= 0 else "done") if f == "break" else (f"it{L}" if L >= 0 else fall(0))
            if row.get("condition"):
                c = taken(row)
                out.append(f"  br i1 {c}, label %{target}, label %{fall(r + 1)}")
            else:
                out.append(f"  br label %{target}")
        # else / case / default rows have no code: the arm above goes on to its End
    out += ["done:", "  ret void", "}", "", "declare void @llvm.memmove.p0.p0.i64(ptr, ptr, i64, i1)"]
    for entry in sorted({abi.entry for abi, _ in calls.values()}):
        out.append(f"declare void @{entry}(ptr, ptr)")
    return "\n".join(out) + "\n"


def _count(shape) -> int:
    n = 1
    for d in shape:
        n *= int(d)
    return n


def _store_scalar(out: list, v: Value, slot: int, value: float) -> None:
    ty, _ = _LL[v.dtype]
    lit = repr(float(value)) if ty in ("double", "float") else str(int(value))
    out.append(f"  store {ty} {lit}, ptr %f{slot}, align {_LL[v.dtype][1]}")


def _store_zero(out, v, slot):
    _store_scalar(out, v, slot, 0)


def _store_one(out, v, slot):
    _store_scalar(out, v, slot, 1)


def read_row_columns(descriptor: Path) -> dict[str, str]:
    """A row product's COLUMN records: value id -> column."""
    columns = {}
    for line in descriptor.read_text(encoding="utf-8").splitlines():
        parts = shlex.split(line)
        if parts and parts[0] == "COLUMN":
            columns[parts[1]] = parts[2]
    return columns


def plan_object_table(spec: dict, products: Path):
    """The fields, and each product row's call on its fields: (fields, calls by row, row abis)."""
    fields = [Value(str(f["name"]), str(f["dtype"]), tuple(int(d) for d in f["shape"]), "OUTPUT") for f in spec["fields"]]
    by_name = {v.name: v for v in fields}
    if len(by_name) != len(fields):
        raise TableError("a field is named twice")
    calls: dict[int, tuple[RowAbi, list[Value]]] = {}
    abis: dict[str, RowAbi] = {}
    for r, row in enumerate(spec["rows"]):
        if "flow" in row:
            continue
        product = str(row["product"])
        where = Path(product)
        root, pid = (where.parent, where.name) if where.is_absolute() else (products, product)
        abi = abis.get(str(root / pid))
        if abi is None:
            abi = read_row_abi(root, pid) if (root / pid / "backend" / f"{pid}.nodus_buffer_abi.txt").is_file() \
                else _read_product(root / pid)
            abis[str(root / pid)] = abi
        columns = read_row_columns(abi.descriptor)
        bind = {str(k): str(v) for k, v in (row.get("bind") or {}).items()}
        args = []
        for vid in abi.buffers:
            role, dtype, shape = abi.values[vid]
            if role == "WORKSPACE":
                raise TableError(f"row {r} ({pid}) has workspaces; not joined yet")
            if vid not in columns:
                raise TableError(f"row {r} ({pid}): value {vid} names no column (COLUMN record)")
            name = bind.get(columns[vid], columns[vid])
            if name not in by_name:
                raise TableError(f"row {r} ({pid}): column {columns[vid]!r} is field {name!r}, not in the class")
            v = by_name[name]
            if (v.dtype, _count(v.shape)) != (dtype, _count(shape)) and _count(v.shape) < _count(shape):
                raise TableError(f"row {r} ({pid}): field {name!r} is {v.dtype}{list(v.shape)}; "
                                 f"the row's {columns[vid]!r} is {dtype}{list(shape)}")
            args.append(v)
        calls[r] = (abi, args)
    return fields, calls, abis


def _read_product(product_dir: Path) -> RowAbi:
    """A row-tool product directory (tools/turing_row_tool_compiler.py output): its backend's one descriptor."""
    found = list((product_dir / "backend").glob("*.nodus_buffer_abi.txt"))
    if len(found) != 1:
        raise TableError(f"{product_dir}: expected one NODUS BUFFER ABI descriptor in backend/, found {len(found)}")
    entry = found[0].name[: -len(".nodus_buffer_abi.txt")]
    abi = read_row_abi(product_dir.parent, product_dir.name) if entry == product_dir.name else None
    if abi is None:
        tmp = RowAbi(product=product_dir.name, entry="", llvm_path=product_dir / "backend" / f"{entry}.ll")
        for line in found[0].read_text(encoding="utf-8").splitlines()[1:]:
            parts = shlex.split(line)
            if not parts:
                continue
            if parts[0] == "ENTRY":
                tmp.entry = parts[1]
            elif parts[0] == "EXTENT":
                raise TableError(f"{product_dir}: runtime extents; a compiled table joins fixed-shape rows")
            elif parts[0] == "VALUE":
                rank = int(parts[4])
                tmp.values[parts[2]] = (parts[1], parts[3], tuple(int(d) for d in parts[5:5 + rank]))
            elif parts[0] == "BUFFER":
                tmp.buffers.append(parts[1])
        abi = tmp
    abi.descriptor = found[0]
    return abi


def object_descriptor_text(table: str, fields: list[Value]) -> str:
    out = ["NODUS BUFFER ABI V2", 'BACKEND "llvm"', f'TOOL "compiled_table.{table}.llvm" "compiled table {table} (llvm)"',
           f'ENTRY "{table}"', 'EXTENT_DTYPE "i32"']
    for v in fields:
        out.append(f'VALUE OUTPUT "%{v.name}" "{v.dtype}" {len(v.shape)} ' + " ".join(str(d) for d in v.shape))
    for v in fields:
        out.append(f'COLUMN "%{v.name}" "{v.name}"')
    for v in fields:
        out.append(f'BUFFER "%{v.name}"')
    return "\n".join(out) + "\n"


def descriptor_text(table: str, order: list[Value]) -> str:
    out = ["NODUS BUFFER ABI V2", 'BACKEND "llvm"', f'TOOL "compiled_table.{table}.llvm" "compiled table {table} (llvm)"',
           f'ENTRY "{table}"', 'EXTENT_DTYPE "i32"']
    for v in order:
        out.append(f'VALUE {v.role} "%{v.name}" "{v.dtype}" {len(v.shape)} ' + " ".join(str(d) for d in v.shape))
    for v in order:
        out.append(f'BUFFER "%{v.name}"')
    return "\n".join(out) + "\n"


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main(spec_path: str) -> dict:
    spec = json.loads(Path(spec_path).read_text(encoding="utf-8"))
    table = str(spec["table"])
    if not _IDENTIFIER.fullmatch(table):
        raise TableError(f"invalid table entry {table!r}")
    # A table program kept with the row sources (module_library/source/tools/<table>.table.json) names neither root:
    # the library is the one it sits in, and Turing is NODUS_TURING_ROOT.
    library_root = Path(spec.get("module_library_root") or Path(spec_path).resolve().parents[2]).resolve()
    spec.setdefault("turing_root", os.environ.get("NODUS_TURING_ROOT", ""))
    if not spec["turing_root"]:
        raise TableError("no Turing root: name turing_root in the table or set NODUS_TURING_ROOT")
    products = Path(spec.get("products_root") or library_root / "products").resolve()
    stateful = "fields" in spec
    if stateful:
        order, object_calls, abis = plan_object_table(spec, products)
        entry_llvm = object_table_llvm(table, order, list(spec["rows"]), object_calls)
    else:
        values, calls, outputs, abis = plan_table(spec, products)
        order = [v for v in values if v.role == "INPUT"] + outputs + [v for v in values if v.role == "WORKSPACE"]
        entry_llvm = table_llvm(table, order, calls)

    from llvmlite import binding as llvm  # the linker Turing itself uses (parse and link need no target set-up)
    destination = llvm.parse_assembly(entry_llvm)
    for abi in abis.values():
        destination.link_in(llvm.parse_assembly(abi.llvm_path.read_text(encoding="utf-8")))
    for abi in abis.values():
        destination.get_function(abi.entry).linkage = "internal"
    destination.triple = llvm.parse_assembly(next(iter(abis.values())).llvm_path.read_text(encoding="utf-8")).triple
    destination.verify()
    joined = str(destination)

    product_dir = products / table
    backend = product_dir / "backend"
    backend.mkdir(parents=True, exist_ok=True)
    descriptor = backend / f"{table}.nodus_buffer_abi.txt"
    descriptor.write_text(object_descriptor_text(table, order) if stateful else descriptor_text(table, order),
                          encoding="utf-8", newline="\n")

    turing = Path(spec["turing_root"]).resolve()
    sys.path.insert(0, str(turing))
    try:
        from src.compiler.ssa_llvm_backend import LLVMFunctionArtifact, compile_artifact
    finally:
        sys.path.pop(0)
    artifact = LLVMFunctionArtifact(name=table, llvm_ir=joined, buffer_order=(), buffer_shapes=(), extent_order=(),
                                    shortfalls=())
    built = compile_artifact(artifact, directory=backend)
    library = Path(built.library_path) if built.library_path else backend / f"{table}.dll"
    if not library.is_file():
        raise TableError(f"compile_artifact produced no library for {table}")

    history = {
        "schema": "nodus-compiled-table-v1",
        "table": table,
        "program": ({"fields": spec["fields"], "rows": spec["rows"]} if stateful else
                    {"inputs": spec["inputs"], "rows": spec["rows"], "outputs": spec["outputs"]}),
        "buffers": [{"name": v.name, "role": v.role, "dtype": v.dtype, "shape": list(v.shape)} for v in order],
        "rows": [{
            "product": abi.product, "entry": abi.entry,
            "authored_source": str(abi.llvm_path.parent.parent / "authored-source.py"),
            "authored_source_sha256": sha256(abi.llvm_path.parent.parent / "authored-source.py"),
            "llvm_sha256": sha256(abi.llvm_path),
        } for abi in abis.values()],
        "joined_llvm": f"backend/{table}.ll",
        "joined_llvm_sha256": sha256(backend / f"{table}.ll"),
        "library": library.relative_to(product_dir).as_posix(),
        "library_sha256": sha256(library),
    }
    (product_dir / "nodus-compiled-table.json").write_text(json.dumps(history, indent=2) + "\n", encoding="utf-8")
    # Adopted as a row tool product (src/turing_product_adopter.cpp): its manifest and receipt, the joined rows'
    # history kept beside them.
    manifest = {"schema": "nodus-turing-row-tool-product-v1", "loadable": True, "backend": "llvm", "row_entry": table,
                "compiled_table": "nodus-compiled-table.json",
                "artifacts": [{"kind": "native-library", "path": library.relative_to(product_dir).as_posix()},
                              {"kind": "buffer-abi", "path": descriptor.relative_to(product_dir).as_posix()}]}
    (product_dir / "nodus-row-tool-product.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    receipt = product_dir / "nodus-row-tool-product.receipt"
    receipt.write_text("NODUS ROW TOOL PRODUCT V1\nBACKEND \"llvm\"\nMANIFEST \"nodus-row-tool-product.json\"\n"
                       f"ABI \"{descriptor.relative_to(product_dir).as_posix()}\"\n"
                       f"BINARY \"{library.relative_to(product_dir).as_posix()}\"\n", encoding="utf-8", newline="\n")
    return {"product_dir": str(product_dir), "descriptor": str(descriptor), "library": str(library),
            "joined_llvm": str(backend / f"{table}.ll"), "receipt": str(receipt)}


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    print(json.dumps(main(sys.argv[1])))

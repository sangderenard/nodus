"""Compile a Python row through Turing and retain a Nodus tool product.

This module is deliberately a Nodus-side adapter.  Turing is treated as an
external compiler and is entered only through
``src.compiler.fortran_c_shell.lower_ast_source_to_ssa``.  Backend emitters
consume the returned repository SSA without a second lowering path.

CLI usage::

    python tools/turing_row_tool_compiler.py --request row.json

An opt-in Site-only source request uses ``unstable_source_only: true`` and
``source_names`` instead of a row entry or column ABI. It requires an explicit
Turing root, extraction contract and trusted ``site_artifact_context``. Site
must enforce owner permissions before dispatch. The existing source divider
partitions and emits C/LLVM/Fortran source without native build or adoption.

The default tensor row request is JSON.  It must contain ``row_entry``, ``columns``, ``backend``
(``c``, ``llvm`` or ``fortran``), ``output_dir``, ``extraction_contract``, and
exactly one of ``source_path`` or ``source_text``.  The extraction contract is
the caller-selected Turing contract; this adapter never synthesizes one.
Columns distinguish ``shape: []`` (scalar), a concrete extent list, and
``rank: N, shape: null`` (runtime-sized tensor).  A dynamic output names an
input/inout ``shape_from`` column whose handle supplies its allocation shape.
``global_scope: true`` wraps the submitted body in the named row function using
the input/inout columns as parameters; both the authored text and that
deterministic submitted source are retained.

An optional ``ssa_composition`` object selects Turing's existing partitioned
SSA composer::

    {"directory": "...", "options": {"jobs": 2}}

The adapter always sets ``ssa_composition`` true.  It never links SSA itself.

A row that already runs as Python (a NODUSPYROW descriptor) is requested with
``python_row: {"module": "...", "call_outs": "none" | "leaving" | "direct"}``
beside ``source_path`` and ``row_entry``.  The submitted source is one function
that imports the callable and calls it, so the module itself is admitted by path
and unchanged, with every module of ours it imports (found beside it or on
PYTHONPATH; the interpreter's own and installed ones are not ours).  Its columns
are the row's ports: a name may stand once as input and once as output, an output
may be given back by the program in another dtype than its port (a PORT record)
and may be one of the inputs (a PASS record).  With call-outs the contract is
Turing's own tools/python_rows/row_order.py ``call_out_sheet``.
"""

from __future__ import annotations

import argparse
import ast
from contextlib import ExitStack, contextmanager, redirect_stderr, redirect_stdout
import dataclasses
import hashlib
import importlib
import importlib.machinery
import json
import os
import pickle
import re
import subprocess
import sys
import tempfile
import traceback
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Mapping, Protocol, Sequence


SOURCE_PRODUCT_SCHEMA = "nodus-turing-source-only-product-v1"
PRODUCT_SCHEMA = "nodus-turing-row-tool-product-v1"
BUFFER_ABI_SCHEMA = "nodus-turing-buffer-abi-v2"
REQUEST_SCHEMA = "nodus-turing-row-tool-request-v1"
ADOPTION_RECEIPT_NAME = "nodus-row-tool-product.receipt"
_BACKENDS = {"c", "llvm", "fortran"}
_COLUMN_ROLES = {"input", "output", "inout"}
_IDENTIFIER = re.compile(r"^[A-Za-z_]\w*$")


class ProductError(RuntimeError):
    """The requested product cannot be represented truthfully."""


@dataclasses.dataclass(frozen=True)
class Column:
    name: str
    role: str
    dtype: str
    rank: int = 0
    # ``()`` is a scalar, a concrete tuple is a fixed tensor, and ``None`` is
    # a rank-known tensor whose extents arrive with the Nodus handle.
    shape: tuple[int, ...] | None = ()
    # Dynamic outputs/workspaces need an allocation authority before the
    # compiled entry can run.  The named input/inout column supplies the
    # extents axis-for-axis; Turing remains unaware of the Nodus handle.
    shape_from: str | None = None

    @classmethod
    def from_mapping(cls, value: Mapping[str, Any]) -> "Column":
        name = str(value.get("name") or "")
        role = str(value.get("role") or "")
        dtype = str(value.get("dtype") or "")
        raw_rank = value.get("rank")
        raw_shape = value.get("shape") if "shape" in value else ()
        if raw_shape is None:
            rank = int(raw_rank or 0)
            shape = None if rank else ()
        else:
            shape = tuple(int(item) for item in raw_shape)
            rank = len(shape) if raw_rank is None else int(raw_rank)
        shape_from = (
            None if value.get("shape_from") is None
            else str(value.get("shape_from"))
        )
        if not _IDENTIFIER.fullmatch(name):
            raise ValueError(f"invalid column name {name!r}")
        if role not in _COLUMN_ROLES:
            raise ValueError(f"column {name!r} has unsupported role {role!r}")
        if not dtype:
            raise ValueError(f"column {name!r} requires a dtype")
        if rank < 0:
            raise ValueError(f"column {name!r} has invalid rank {rank}")
        if shape is not None:
            if len(shape) != rank:
                raise ValueError(
                    f"column {name!r} rank {rank} disagrees with shape {shape!r}"
                )
            if any(extent <= 0 for extent in shape):
                raise ValueError(f"column {name!r} has invalid shape {shape!r}")
        elif rank == 0:
            raise ValueError(f"column {name!r} cannot have an unknown scalar shape")
        if shape_from is not None:
            if not _IDENTIFIER.fullmatch(shape_from):
                raise ValueError(
                    f"column {name!r} has invalid shape_from {shape_from!r}"
                )
            if shape is not None:
                raise ValueError(
                    f"column {name!r} may use shape_from only with shape null"
                )
        return cls(
            name=name, role=role, dtype=dtype, rank=rank,
            shape=shape, shape_from=shape_from,
        )

    def to_mapping(self) -> dict[str, Any]:
        result = {
            "name": self.name,
            "role": self.role,
            "dtype": self.dtype,
            "rank": self.rank,
            "shape": None if self.shape is None else list(self.shape),
        }
        if self.shape_from is not None:
            result["shape_from"] = self.shape_from
        return result


@dataclasses.dataclass(frozen=True)
class RowToolRequest:
    row_entry: str
    columns: tuple[Column, ...]
    backend: str
    output_dir: Path
    source_path: Path | None = None
    source_text: str | None = None
    global_scope: bool = False
    product_name: str | None = None
    turing_root: Path | None = None
    extraction_contract: Path | None = None
    ssa_composition_directory: Path | None = None
    ssa_composition_options: Mapping[str, Any] = dataclasses.field(
        default_factory=dict
    )
    allow_uncompiled: bool = True
    site_artifact_context: Mapping[str, Any] | None = None
    unstable_source_only: bool = False
    source_names: tuple[str, ...] = ()
    python_row: Mapping[str, str] | None = None
    tool_id: str | None = None
    tool_name: str | None = None

    @classmethod
    def from_mapping(cls, value: Mapping[str, Any]) -> "RowToolRequest":
        if "unstable_source_only" in value and type(value["unstable_source_only"]) is not bool:
            raise ValueError("unstable_source_only must be a boolean")
        if value.get("unstable_source_only") is True:
            return _source_only_request(value)
        if "source_names" in value:
            raise ValueError("source_names requires unstable_source_only")
        source_path = value.get("source_path")
        source_text = value.get("source_text")
        if (source_path is None) == (source_text is None):
            raise ValueError("request requires exactly one of source_path or source_text")
        row_entry = str(value.get("row_entry") or "")
        if not _IDENTIFIER.fullmatch(row_entry):
            raise ValueError(f"invalid row entry {row_entry!r}")
        backend = str(value.get("backend") or "").lower()
        if backend not in _BACKENDS:
            raise ValueError(f"unsupported backend {backend!r}")
        columns = tuple(Column.from_mapping(item) for item in value.get("columns") or ())
        if not columns:
            raise ValueError("request requires an ordered, non-empty column ABI")
        python_row = value.get("python_row")
        if python_row is not None:
            python_row = {"module": str(python_row.get("module") or ""), "call_outs": str(python_row.get("call_outs") or "none")}
            if not _IDENTIFIER.fullmatch(python_row["module"]) or source_path is None:
                raise ValueError("python_row requires a module name and its source_path")
            if python_row["call_outs"] not in {"none", "leaving", "direct"}:
                raise ValueError(f"unsupported call_outs {python_row['call_outs']!r}")
            if any(column.role == "inout" or (column.shape, column.rank) != ((None, 1) if column.dtype == "bytes" else ((), 0))
                   for column in columns):
                raise ValueError("python_row columns are the row's number and bytes ports")
        for names in ([column.name for column in columns if column.role in roles] for roles in (
                ({"input"}, {"output"}) if python_row else (_COLUMN_ROLES,))):
            if len(names) != len(set(names)):
                raise ValueError("column names must be unique")
        columns_by_name = {column.name: column for column in columns}
        for column in columns:
            if column.shape is None and column.role in {"output", "inout"} and not python_row:
                if column.shape_from is None and column.role == "output":
                    raise ValueError(
                        f"dynamic output column {column.name!r} requires shape_from"
                    )
            if column.shape_from is None:
                continue
            source = columns_by_name.get(column.shape_from)
            if source is None or source.role not in {"input", "inout"}:
                raise ValueError(
                    f"column {column.name!r} shape_from must name an input/inout column"
                )
            if source.rank != column.rank:
                raise ValueError(
                    f"column {column.name!r} rank does not match shape source "
                    f"{source.name!r}"
                )
        output_dir = value.get("output_dir")
        if not output_dir:
            raise ValueError("request requires output_dir")
        extraction_contract = value.get("extraction_contract")
        if not extraction_contract:
            raise ValueError("request requires an explicit extraction_contract")
        composition = value.get("ssa_composition")
        composition_directory = None
        composition_options: Mapping[str, Any] = {}
        if composition is not None:
            if not isinstance(composition, Mapping) or not composition.get("directory"):
                raise ValueError("ssa_composition requires a directory")
            composition_directory = Path(str(composition["directory"]))
            composition_options = dict(composition.get("options") or {})
            if composition_options.get("ssa_composition") is False:
                raise ValueError("ssa_composition cannot disable Turing's composer")
            composition_options["ssa_composition"] = True
        return cls(
            row_entry=row_entry,
            columns=columns,
            backend=backend,
            output_dir=Path(str(output_dir)),
            source_path=None if source_path is None else Path(str(source_path)),
            source_text=None if source_text is None else str(source_text),
            global_scope=bool(value.get("global_scope", False)),
            product_name=(
                None if value.get("product_name") is None
                else str(value["product_name"])
            ),
            turing_root=(
                None if value.get("turing_root") is None
                else Path(str(value["turing_root"]))
            ),
            extraction_contract=Path(str(extraction_contract)),
            ssa_composition_directory=composition_directory,
            ssa_composition_options=composition_options,
            allow_uncompiled=bool(value.get("allow_uncompiled", True)),
            site_artifact_context=value.get("site_artifact_context"),
            python_row=python_row,
            tool_id=None if value.get("tool_id") is None else str(value["tool_id"]),
            tool_name=None if value.get("tool_name") is None else str(value["tool_name"]),
        )


def _python_row_sources(module: str, source: Path) -> list[tuple[str, Path]]:
    """The row's module and the modules of ours it imports itself. Nothing is imported to find them."""
    search = [str(source.parent), *filter(None, os.environ.get("PYTHONPATH", "").split(os.pathsep))]
    interpreter = [Path(root).resolve() for root in {sys.prefix, sys.base_prefix}]
    found, wanted = {module: source}, []
    for node in ast.walk(ast.parse(source.read_bytes())):
        if isinstance(node, ast.Import):
            wanted += [item.name for item in node.names]
        elif isinstance(node, ast.ImportFrom) and node.module and not node.level:      # a row's module is in no package
            wanted += [node.module, *(f"{node.module}.{item.name}" for item in node.names)]
    for full in wanted:
        parts, places = full.split("."), search
        for depth in range(1, len(parts) + 1):
            part = ".".join(parts[:depth])
            spec = None if parts[0] in sys.stdlib_module_names else importlib.machinery.PathFinder.find_spec(part, places)
            if spec is None:
                break
            origin = Path(spec.origin).resolve() if spec.origin and spec.origin.endswith(".py") else None
            if origin is not None and any(origin.is_relative_to(root) for root in interpreter):
                break
            if origin is not None and origin.stat().st_size:
                found.setdefault(part, origin)
            if spec.submodule_search_locations is None:
                break
            places = list(spec.submodule_search_locations)
    return list(found.items())


def _write_python_row_compiler(sheet: Path, output: Path) -> None:
    """The compiler this process is, one ``<sha256> <module> <path>`` a line: Turing's own record of a build
    (``native_law_kernels.route_compiler_record``: every ``src`` module loaded so far), then what takes part outside its
    ``src``: the contract, this driver and the call-out finder."""
    from src.compiler import native_law_kernels as pieces
    root = Path(pieces.__file__).resolve().parents[2]
    lines = [f"{digest} {name} {(root / relative).as_posix()}\n"
             for name, relative, digest in pieces.route_compiler_record().modules]
    finder = getattr(sys.modules.get("row_order"), "__file__", None)
    for path in filter(None, (sheet, Path(__file__).resolve(), finder and Path(finder).resolve())):
        lines.append(f"{_sha256(path)} {path.name} {path.as_posix()}\n")
    _write_text(output / "python-row-compiler.txt", "".join(lines))


def _python_type(column: Column) -> str:
    return "bytes" if column.dtype == "bytes" else "float" if column.dtype.startswith("float") else "int"


def _python_row_text(request: RowToolRequest) -> str:
    inputs = [column for column in request.columns if column.role == "input"]
    given, gives = ", ".join(column.name for column in inputs), ""
    ports = given
    if any(column.dtype == "bytes" for column in request.columns):       # Turing gives out bytes only where they are declared
        ports = ", ".join(f"{column.name}: {_python_type(column)}" for column in inputs)
        outputs = [_python_type(column) for column in request.columns if column.role == "output"]
        gives = " -> " + (outputs[0] if len(outputs) == 1 else f"tuple[{', '.join(outputs)}]" if outputs else "None")
    return (f"from {request.python_row['module']} import {request.row_entry}\n\n"
            f"def {_PYTHON_ROW_ENTRY}({ports}){gives}:\n    return {request.row_entry}({given})\n")


_PYTHON_ROW_ENTRY = "row"


def _python_row_contract(request: RowToolRequest, sheet: Path, sources: list[tuple[str, Path]], output: Path) -> Any:
    """Turing's contract for the submitted function: the sheet, the admitted sources and what each port is."""
    from src.compiler.extraction_contract import ExtractionContract
    module, call_outs = request.python_row["module"], request.python_row["call_outs"]
    if call_outs != "none":
        saved = list(sys.path)
        sys.path[:0] = [str(sources[0][1].parent), str(sheet.parents[1] / "tools" / "python_rows")]
        try:
            finder = importlib.import_module("row_order")
            found, on_values = finder.call_outs(importlib.import_module(module), request.row_entry, call_outs)
            if not found:
                raise ProductError("no call a call-out rule can name")
            _write_json(output / "call-outs.json", {".".join(key): dtype for key, dtype in sorted(found.items())}
                        | {"calls_on_values": on_values})
            sheet = finder.call_out_sheet(found, output, "call-outs")
        finally:
            sys.path[:] = saved
    values = [{"function": _PYTHON_ROW_ENTRY, "parameter": column.name, "python_type": f"builtins.{_python_type(column)}"}
              | ({"storage": "span", "dtype": "int64", "rank": 1} if column.dtype == "bytes"        # an int64 for each byte
                 else {"storage": "scalar", "dtype": column.dtype, "rank": 0})
              for column in request.columns if column.role == "input"]
    return ExtractionContract(sheet).with_sources(sources).with_program_abi({"records": {}, "bindings": [], "values": values})


def _valid_authored_name(name: Any) -> bool:
    """Validate catalogue spelling, not source structure or a replacement partition.

    Turing's source divider uses C.m and f.<locals>.g, including repeated
    lexical nesting. Preserve those names verbatim for the existing divider.
    """
    if not isinstance(name, str):
        return False
    parts = name.split(".")
    return all(
        part.isidentifier() or (
            part == "<locals>" and 0 < index < len(parts) - 1
            and parts[index - 1].isidentifier() and parts[index + 1].isidentifier()
        )
        for index, part in enumerate(parts)
    )


def _source_only_request(value: Mapping[str, Any]) -> RowToolRequest:
    allowed = {"unstable_source_only", "source_names", "source_text", "source_path",
               "backend", "output_dir", "extraction_contract", "turing_root",
               "site_artifact_context"}
    if set(value) - allowed:
        raise ValueError("source-only request has unsupported or mixed-mode fields: "
                         + ", ".join(sorted(set(value) - allowed)))
    names = value.get("source_names")
    if (not isinstance(names, (list, tuple)) or not names
            or any(not _valid_authored_name(name) for name in names)
            or len(set(names)) != len(names)):
        raise ValueError("source_names must be non-empty unique authored names")
    # The existing divider maps qualified names to directory stems.
    stems = [re.sub(r"\W+", "_", name).strip("_") or "entry" for name in names]
    if len(set(stems)) != len(stems):
        raise ValueError("source_names collide in divider output paths")
    if (value.get("source_path") is None) == (value.get("source_text") is None):
        raise ValueError("request requires exactly one of source_path or source_text")
    if value.get("source_text") is not None and not isinstance(value["source_text"], str):
        raise ValueError("source_text must be a string")
    for key in ("output_dir", "extraction_contract", "turing_root"):
        if not isinstance(value.get(key), (str, Path)) or not str(value[key]):
            raise ValueError(f"source-only request requires {key}")
    if value.get("backend") not in _BACKENDS:
        raise ValueError("unsupported source-only backend")
    if not isinstance(value.get("site_artifact_context"), Mapping):
        raise ValueError("source-only request requires site_artifact_context")
    request = RowToolRequest(
        row_entry="", columns=(), backend=value["backend"], output_dir=Path(value["output_dir"]),
        source_text=value.get("source_text"),
        source_path=Path(value["source_path"]) if value.get("source_path") is not None else None,
        extraction_contract=Path(value["extraction_contract"]), turing_root=Path(value["turing_root"]),
        site_artifact_context=value["site_artifact_context"], unstable_source_only=True,
        source_names=tuple(names))
    _site_context(request)
    return request


class SourceDividerBoundary:
    """Use the existing divider child entry inside the already isolated host."""

    def __init__(self, root: Path):
        self.root = root.resolve()

    def attempt(self, spec: Path) -> int:
        sys.path.insert(0, str(self.root))
        try:
            from examples.meowdoku.source_divider import _attempt_main
            return _attempt_main(str(spec))
        finally:
            sys.path.pop(0)


def _compile_source_only(request: RowToolRequest, *, compiler=None) -> dict[str, Any]:
    output = request.output_dir.resolve()
    authored, origin = _read_authored_source(request)
    contract = request.extraction_contract.resolve()
    _write_text(output / "authored-source.py", authored)
    _write_bytes(output / "extraction-contract.yaml", contract.read_bytes())
    work = output / "compiler-work"
    backend = work / "source-divider"
    backend.mkdir(parents=True, exist_ok=True)
    spec_path = work / "source-divider-request.json"
    _write_json(spec_path, {"names": list(request.source_names), "backend": request.backend,
                           "source_file": str(output / "authored-source.py"),
                           "out_dir": str(backend),
                           "extraction_contract": str(output / "extraction-contract.yaml")})
    boundary = compiler if compiler is not None else SourceDividerBoundary(request.turing_root)
    with _compiler_working_directory(work):
        rc = boundary.attempt(spec_path)
    if rc != 0:
        raise ProductError(f"source divider child returned {rc}")
    attempt = json.loads((backend / "attempt.json").read_text(encoding="utf-8"))
    entries = attempt["entries"]
    if [entry.get("name") for entry in entries] != list(request.source_names):
        raise ProductError("source divider result names do not match request")
    for entry in entries:
        if entry.get("state") == "complete":
            if entry.get("note") != "emitted-not-built":
                raise ProductError("source divider returned a non-source product")
            product = backend / entry["product"]
            _product_relative(output, product)
            if not product.is_file() or _sha256(product) != entry.get("sha256"):
                raise ProductError("source divider product missing or hash mismatch")
    state = "emitted-not-built" if all(e["state"] == "complete" for e in entries) else "refused"
    sys.stdout.flush()
    sys.stderr.flush()
    records = [_artifact_record(output, path, "compiler-side-product" if path.is_relative_to(work)
                                else "authored-source" if path.name == "authored-source.py"
                                else "extraction-contract")
               for path in sorted(output.rglob("*")) if path.is_file()
               and path.name not in {"site-artifact-lifecycle.json", "nodus-row-tool-product.json"}]
    manifest = {"schema": SOURCE_PRODUCT_SCHEMA, "request_schema": REQUEST_SCHEMA,
                "unstable_source_only": True, "state": state, "note": state,
                "backend": request.backend, "source_names": list(request.source_names),
                "site_artifact_context": _site_context(request),
                "source": {"origin": origin, "authored_sha256": _sha256(output / "authored-source.py"),
                           "extraction_contract": "extraction-contract.yaml"},
                "attempt": attempt, "loadable": False, "binary": None,
                "adoption_receipt": None, "buffer_abi": None, "artifacts": records}
    _write_json(output / "nodus-row-tool-product.json", manifest)
    return manifest


class CompilerBoundary(Protocol):
    head: str
    toolchain: Mapping[str, Any]

    def lower(self, source: str, entrypoint: str, **kwargs: Any) -> tuple[Any, Any, Any]: ...

    def emit_c(self, module: Any, root: str, *, entry_name: str) -> Any: ...

    def compile_c(self, artifact: Any, directory: Path) -> Any: ...

    def emit_llvm(self, module: Any, root: str, *, entry_name: str) -> Any: ...

    def compile_llvm(self, artifact: Any, directory: Path) -> Any: ...

    def emit_fortran(
        self, module: Any, *, name: str, outputs: Any, exports: Sequence[str]
    ) -> Any: ...

    def compile_fortran(
        self, artifact: Any, directory: Path, *, entrypoint: str, name: str
    ) -> Any: ...


def _sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _write_text(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_name(path.name + ".tmp")
    temporary.write_text(text, encoding="utf-8", newline="\n")
    os.replace(temporary, path)


def _write_bytes(path: Path, payload: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_name(path.name + ".tmp")
    temporary.write_bytes(payload)
    os.replace(temporary, path)


def _write_json(path: Path, value: Any) -> None:
    _write_text(path, json.dumps(value, indent=2, sort_keys=True) + "\n")


@contextmanager
def _compiler_working_directory(path: Path):
    """Contain public-compiler relative side products inside the product."""

    path.mkdir(parents=True, exist_ok=True)
    previous = Path.cwd()
    os.chdir(path)
    try:
        yield
    finally:
        os.chdir(previous)


def _safe_name(value: str) -> str:
    cleaned = re.sub(r"[^A-Za-z0-9_]", "_", value)
    if not cleaned or cleaned[0].isdigit():
        cleaned = "row_" + cleaned
    return cleaned


def _read_authored_source(request: RowToolRequest) -> tuple[str, str | None]:
    if request.source_path is not None:
        path = request.source_path.resolve()
        with path.open(encoding="utf-8", newline="") as stream:
            return stream.read(), path.as_posix()
    assert request.source_text is not None
    return request.source_text, None


def _submitted_source(request: RowToolRequest, authored: str) -> str:
    if request.python_row:
        return _python_row_text(request)
    if not request.global_scope:
        return authored
    if re.search(r"^\s*from\s+__future__\s+import\s+", authored, re.MULTILINE):
        raise ValueError("global-scope row bodies cannot contain __future__ imports")
    parameters = [
        column.name for column in request.columns
        if column.role in {"input", "inout"}
    ]
    body = authored.splitlines()
    if not body or not any(line.strip() for line in body):
        body = ["pass"]
    indented = "\n".join("    " + line if line else "" for line in body)
    return f"def {request.row_entry}({', '.join(parameters)}):\n{indented}\n"


def _value_id(value: Any) -> int:
    return int(getattr(value, "id"))


def _root_function(module: Any, root: str) -> Any:
    functions = getattr(module, "functions", None)
    if not isinstance(functions, Mapping) or root not in functions:
        raise ProductError(f"lowered SSA has no exported root {root!r}")
    return functions[root]


def _published_outputs(outputs: Any, root: str) -> tuple[Any, ...]:
    if not isinstance(outputs, Mapping):
        return ()
    return tuple(outputs.get(root, ()))


def _render_textual_ssa(module: Any, exports: Sequence[str]) -> str | None:
    """Render a diagnostic SSA listing without claiming a reloadable format."""

    functions = getattr(module, "functions", None)
    if not isinstance(functions, Mapping):
        return None
    lines = ["; NODUS DIAGNOSTIC SSA V1 (repository-ssa.pkl is authoritative)"]
    lines.append("; exports: " + ", ".join(map(str, exports)))
    for name in sorted(functions):
        function = functions[name]
        args = tuple(getattr(function, "args", ()) or ())
        lines.append(
            f"function {name}("
            + ", ".join(f"%t{_value_id(arg)}:{getattr(arg, 'dtype', None)}" for arg in args)
            + ")"
        )
        blocks = getattr(function, "blocks", None)
        if not isinstance(blocks, Mapping):
            return None
        for block_name, block in blocks.items():
            lines.append(f"  {block_name}:")
            for instruction in tuple(getattr(block, "instrs", ()) or ()):
                result = getattr(instruction, "res", None)
                prefix = "" if result is None else f"%t{_value_id(result)} = "
                operands = " ".join(
                    f"%t{_value_id(argument)}"
                    for argument in tuple(getattr(instruction, "args", ()) or ())
                )
                lines.append(
                    f"    {prefix}{getattr(instruction, 'op', '<unknown>')} {operands}".rstrip()
                )
            successors = tuple(getattr(block, "successors", ()) or ())
            if successors:
                lines.append("    ; successors: " + ", ".join(map(str, successors)))
    return "\n".join(lines) + "\n"


def _normalize_shape(shape: Any) -> list[int]:
    return [int(item) for item in tuple(shape or ())]


def _ssa_spelling(value_id: int) -> str:
    return f"%t{int(value_id)}"


def _nodus_dtype(dtype: Any) -> str:
    spelling = str(dtype).lower()
    aliases = {
        "double": "f64", "float64": "f64", "f64": "f64",
        "float": "f32", "float32": "f32", "f32": "f32",
        "int8": "i8", "i8": "i8", "int16": "i16", "i16": "i16",
        "int32": "i32", "i32": "i32", "int64": "i64", "i64": "i64",
        "uint8": "u8", "u8": "u8", "uint16": "u16", "u16": "u16",
        "uint32": "u32", "u32": "u32", "uint64": "u64", "u64": "u64",
        "bool": "bool", "i1": "bool", "uintp": "u64",
    }
    try:
        return aliases[spelling]
    except KeyError as error:
        raise ProductError(f"NODUS BUFFER ABI V2 cannot spell dtype {dtype!r}") from error


def _quoted(value: Any) -> str:
    return json.dumps("" if value is None else str(value), ensure_ascii=False)


def _bytes_buffer(index: int, value_id: int, role: str, name: str, dtype: str, shape: list[int], artifact: Any,
                  argument_ids: list[int]) -> dict[str, Any]:
    """The buffer of a bytes port, an int64 for each byte: an input's is as long as what the row is given; a result's has the
    room of an input and a cell that says how much of it is used, or is memory of the program's own, or has a fixed length."""
    if dtype != "i64":
        raise ProductError(f"bytes column {name!r} has a program buffer of {dtype!r}")
    spelled = lambda other: _quoted(_ssa_spelling(int(other)))
    sources, sized_by, extent = [None], [], None
    if role != "input":
        owned = {int(ports[0]): ports[1:] for ports in getattr(artifact, "output_heap_sequences", ()) or ()}.get(value_id)
        length = dict(getattr(artifact, "output_length_sources", ()) or ()).get(value_id)
        room = dict((*(getattr(artifact, "output_extent_sources", ()) or ()),
                     *(getattr(artifact, "output_capacity_sources", ()) or ()))).get(value_id)
        if owned:
            if str(owned[3]) != "int64":
                raise ProductError(f"bytes column {name!r} is program memory of {owned[3]!r}")
            sized_by = [("OWNED", f"LENGTH {spelled(owned[0])} CAPACITY {spelled(owned[1])}")]
        elif room is not None:
            if int(room) not in argument_ids:
                raise ProductError(f"bytes column {name!r} takes its room from no input of the row")
            sources = [{"ssa_value_id": int(room), "axis": 0}]
        elif len(shape) == 1 and shape[0] > 0:
            extent = shape[0]
        else:
            raise ProductError(f"bytes column {name!r} has no length the program states")
        if length is not None and not owned:
            sized_by = [("LENGTH", f"FROM {spelled(length)}")]
    return {"position": index, "ssa_value_id": value_id, "role": role, "column": name, "dtype": dtype, "rank": 1,
            "shape": [extent], "shape_sources": sources, "sized_by": sized_by}


def _buffer_abi(
    request: RowToolRequest,
    artifact: Any,
    module: Any,
    outputs: Any,
    root: str,
) -> tuple[dict[str, Any], str]:
    function = _root_function(module, root)
    # The program's inputs are the root formals that are not the compiler's frame workspace (Turing's
    # compiled_program_api.is_frame_workspace). Program: ``a.to_dtype('int64')``; the literal 'int64' left two frame
    # formals (its length and capacity cells), counted as inputs: "column count does not match root argument count:
    # 1 != 3" (2026-11-18, case 6393486c). The backend owns those frames; they are not in buffer_order.
    argument_ids = [
        _value_id(value) for value in tuple(getattr(function, "args", ()) or ())
        if _TURING_IS_FRAME_WORKSPACE is None or not _TURING_IS_FRAME_WORKSPACE(value)
    ]
    input_columns = [column for column in request.columns if column.role in {"input", "inout"}]
    unused: list[Column] = []
    names = dict((getattr(function, "metadata", None) or {}).get("parameter_names") or ()) if request.python_row else {}
    if names:
        # Turing drops a formal its program does not read, and gives a bytes one its length and capacity cells, which are
        # the program's to fill. Every formal is one of these, or the row cannot give it.
        unused = [column for column in input_columns if column.name not in names]
        input_columns = [column for column in input_columns if column.name in names]
        named = [int(names[column.name]) for column in input_columns]
        accounts = {_value_id(value): dict(getattr(value, "accounting", None) or {}) for value in function.args}
        other = [value_id for value_id in argument_ids
                 if value_id not in named and accounts[value_id].get("program_abi_parameter") not in names]
        if other:
            raise ProductError(f"the program has inputs that are no port of the row: {other!r}")
        argument_ids = named
    output_ids = [_value_id(value) for value in _published_outputs(outputs, root)]
    published = list(output_ids)
    if request.python_row:                      # an output the program already holds has no buffer of its own
        output_ids = [value_id for at, value_id in enumerate(published)
                      if value_id not in argument_ids and value_id not in published[:at]]
    overlap = set(argument_ids) & set(output_ids)
    if overlap:
        raise ProductError(
            "buffer ABI cannot classify values that are both inputs and outputs: "
            + repr(sorted(overlap))
        )
    output_columns = [column for column in request.columns if column.role in {"output", "inout"}]
    if len(input_columns) != len(argument_ids):
        raise ProductError(
            "declared input/inout column count does not match root argument count: "
            f"{len(input_columns)} != {len(argument_ids)}"
        )
    if len(output_columns) != len(published):
        raise ProductError(
            "declared output/inout column count does not match published output count: "
            f"{len(output_columns)} != {len(published)}"
        )
    input_names = {
        value_id: input_columns[index].name
        for index, value_id in enumerate(argument_ids)
        if index < len(input_columns)
    }
    output_names = {
        value_id: output_columns[published.index(value_id)].name
        for value_id in output_ids
    }
    columns_by_name = {column.name: column for column in input_columns}
    output_columns_by_name = {column.name: column for column in output_columns}
    input_ids_by_name = {
        input_columns[index].name: value_id
        for index, value_id in enumerate(argument_ids)
    }
    order = tuple(int(item) for item in getattr(artifact, "buffer_order", ()) or ())
    # The element dtype is the value's identity; the backend's buffer_dtypes are its storage spelling (LLVM's i64
    # carries no sign, so a uint64 column would read back as i64). Use the element dtypes when the backend has them.
    element_dtypes = tuple(getattr(artifact, "buffer_element_dtypes", ()) or ())
    dtypes = element_dtypes or tuple(getattr(artifact, "buffer_dtypes", ()) or ())
    shapes = tuple(getattr(artifact, "buffer_shapes", ()) or ())
    if len(dtypes) not in {0, len(order)} or len(shapes) not in {0, len(order)}:
        raise ProductError("backend buffer metadata does not match buffer_order")
    ranks = tuple(getattr(artifact, "buffer_ranks", ()) or ())
    if len(ranks) not in {0, len(order)}:
        raise ProductError("backend buffer metadata does not match buffer_order")
    if len(order) != len(set(order)):
        raise ProductError("backend buffer_order contains duplicate identities")
    missing_boundary = (set(argument_ids) | set(output_ids)) - set(order)
    if missing_boundary:
        raise ProductError(
            "backend buffer_order omits public values " + repr(sorted(missing_boundary))
        )
    buffers = []
    for index, value_id in enumerate(order):
        role = (
            "inout" if value_id in input_names and value_id in output_names
            else "input" if value_id in input_names
            else "output" if value_id in output_names
            else "workspace"
        )
        artifact_shape = _normalize_shape(shapes[index]) if shapes else []
        column_name = output_names.get(value_id, input_names.get(value_id))
        column = (output_columns_by_name if value_id in output_names else columns_by_name).get(column_name) if column_name else None
        dtype = _nodus_dtype(dtypes[index] if dtypes else "float64")
        if column is None and request.python_row and ranks and ranks[index] != len(artifact_shape):
            raise ProductError(f"workspace buffer {value_id} has no size the row can give it")
        if column is not None and column.dtype == "bytes":
            if role == "output" and value_id in {int(ports[0]) for ports in getattr(artifact, "output_heap_sequences", ()) or ()}:
                dtype = "i64"                   # the buffer is the address of the program's memory; its elements are the bytes
            buffers.append(_bytes_buffer(index, value_id, role, column.name, dtype, artifact_shape, artifact, argument_ids))
            continue
        if column is not None and dtype != _nodus_dtype(column.dtype) and not (request.python_row and role == "output"):
            raise ProductError(
                f"backend dtype {dtype!r} disagrees with column "
                f"{column.name!r} dtype {column.dtype!r}"
            )
        shape_sources: list[dict[str, int] | None] = []
        if column is None:
            if any(extent <= 0 for extent in artifact_shape):
                raise ProductError(
                    f"workspace buffer {value_id} has an invalid shape {artifact_shape!r}"
                )
            rank = len(artifact_shape)
            shape: list[int | None] = list(artifact_shape)
            shape_sources = [None] * rank
        elif column.shape is not None:
            shape = list(column.shape)
            rank = column.rank
            if artifact_shape and artifact_shape != shape:
                raise ProductError(
                    f"backend shape {artifact_shape!r} disagrees with column "
                    f"{column.name!r} shape {shape!r}"
                )
            shape_sources = [None] * rank
        else:
            # A nonempty backend shape means the emitted program was
            # specialized despite the caller asking for a runtime-sized row.
            # Advertising it as dynamic would make the wrapper unsound.
            if artifact_shape:
                raise ProductError(
                    f"backend specialized dynamic column {column.name!r} to "
                    f"shape {artifact_shape!r}"
                )
            rank = column.rank
            shape = [None] * rank
            source_name = column.shape_from
            if role == "output" and column.role == "inout" and source_name is None:
                source_name = column.name
            if role in {"output", "workspace"}:
                if source_name is None:
                    raise ProductError(
                        f"dynamic {role} column {column.name!r} requires shape_from"
                    )
                source_id = input_ids_by_name.get(source_name)
                if source_id is None:
                    raise ProductError(
                        f"dynamic column {column.name!r} names unavailable shape source "
                        f"{source_name!r}"
                    )
                shape_sources = [
                    {"ssa_value_id": int(source_id), "axis": axis}
                    for axis in range(rank)
                ]
            else:
                source_id = (
                    int(value_id)
                    if source_name is None
                    else input_ids_by_name.get(source_name)
                )
                if source_id is None:
                    raise ProductError(
                        f"dynamic column {column.name!r} names unavailable shape source "
                        f"{source_name!r}"
                    )
                shape_sources = [
                    {"ssa_value_id": int(source_id), "axis": axis}
                    for axis in range(rank)
                ]
        buffers.append({
            "position": index,
            "ssa_value_id": value_id,
            "role": role,
            "column": column_name,
            "dtype": dtype,
            "rank": rank,
            "shape": shape,
            "shape_sources": shape_sources,
        })
    extent_order = [list(item) for item in tuple(
        getattr(artifact, "extent_order", ()) or ()
    )]
    for extent in extent_order:
        if len(extent) != 3:
            raise ProductError(
                f"NODUS BUFFER ABI V2 extent must have value, kind, and axis; got {extent!r}"
            )
        value_id, kind, axis = extent
        kind = str(kind).lower()
        if kind in {"shape", "dim"}:
            if axis is None:
                raise ProductError(f"axis-addressed extent lacks an axis: {extent!r}")
        elif kind in {"element_count", "numel", "rank"}:
            if axis is not None:
                raise ProductError(f"whole-descriptor extent unexpectedly names an axis: {extent!r}")
        else:
            raise ProductError(f"unsupported NODUS BUFFER ABI V2 extent kind: {extent!r}")
        try:
            extent_buffer = next(
                item for item in buffers if item["ssa_value_id"] == int(value_id)
            )
        except StopIteration:
            raise ProductError(f"extent names unknown buffer {value_id!r}")
        if kind in {"shape", "dim"} and (
            int(axis) < 0 or int(axis) >= int(extent_buffer["rank"])
        ):
            raise ProductError(f"extent has invalid axis {axis!r}")
    tool_id = request.tool_id or f"imported.{_safe_name(request.product_name or request.row_entry)}.{request.backend}"
    descriptor = {
        "schema": BUFFER_ABI_SCHEMA,
        "backend": request.backend,
        "symbol": str(getattr(artifact, "name")),
        "row_entry": request.row_entry,
        "columns": [column.to_mapping() for column in request.columns],
        "arguments": argument_ids,
        "outputs": output_ids,
        "buffer_order": list(order),
        "buffers": buffers,
        "extent_order": extent_order,
        "tool_id": tool_id,
        "tool_name": request.tool_name or f"compiled {request.row_entry} ({request.backend})",
        "call": (
            "void symbol(void **buffers, int64_t *extents)"
            if request.backend == "c"
            else "void symbol(void **buffers, int32_t *extents)"
        ),
    }
    extent_dtype = "i64" if request.backend == "c" else "i32"
    descriptor["extent_dtype"] = extent_dtype
    lines = [
        "NODUS BUFFER ABI V2",
        f"BACKEND {_quoted(request.backend)}",
        f"TOOL {_quoted(tool_id)} {_quoted(descriptor['tool_name'])}",
        f"ENTRY {_quoted(descriptor['symbol'])}",
        f"EXTENT_DTYPE {_quoted(extent_dtype)}",
    ]
    # The row's outputs are the OUTPUT values in the order they stand here, and a Python row's order is its ports', not
    # the backend's: every value of one is written in the order of the columns.
    carried: list[str] = []
    listed = buffers
    if request.python_row:
        columns_by_role = {(column.role, column.name): column for column in request.columns}
        by_id = {buffer["ssa_value_id"]: buffer for buffer in buffers}
        at_name = {column.name: by_id[value_id] for column, value_id in zip(input_columns, argument_ids)}
        for column in unused:
            size = [None] if column.dtype == "bytes" else []
            at_name[column.name] = {"role": "input", "spelling": f"unused.{column.name}", "column": column.name, "rank": len(size),
                                    "shape": size, "dtype": "i64" if size else _nodus_dtype(column.dtype)}
            carried.append(f"UNUSED {_quoted(at_name[column.name]['spelling'])}")
        inputs = [at_name[column.name] for column in request.columns if column.role == "input"]
        carried += [f"PORT {_quoted(buffer.get('spelling') or _ssa_spelling(buffer['ssa_value_id']))} \"bytes\""
                    for buffer in inputs if columns_by_role["input", buffer["column"]].dtype == "bytes"]
        listed = inputs + [b for b in buffers if b["role"] == "workspace"]
        for at, (value_id, column) in enumerate(zip(published, output_columns)):
            buffer, port = by_id[value_id], "bytes" if column.dtype == "bytes" else _nodus_dtype(column.dtype)
            spelling = _ssa_spelling(value_id)
            if value_id in argument_ids or value_id in published[:at]:
                spelling += f".{at}"
                listed.append(buffer | {"role": "output", "spelling": spelling, "column": column.name})
                carried.append(f"PASS {_quoted(spelling)} FROM {_quoted(_ssa_spelling(value_id))}")
            else:
                listed.append(buffer)
            if buffer["dtype"] != port:
                carried.append(f"PORT {_quoted(spelling)} {_quoted(port)}")
            if value_id not in argument_ids and value_id not in published[:at]:
                carried += [f"{record} {_quoted(spelling)} {rest}" for record, rest in buffer.get("sized_by", ())]
        if getattr(artifact, "output_heap_sequences", ()):
            carried.append(f"RELEASE {_quoted(artifact.release_entry_name)}")
    for buffer in listed:
        shape = buffer["shape"]
        lines.append(
            "VALUE "
            f"{str(buffer['role']).upper()} {_quoted(buffer.get('spelling') or _ssa_spelling(buffer['ssa_value_id']))} "
            f"{_quoted(buffer['dtype'])} {buffer['rank']}"
            + (
                " " + " ".join("?" if extent is None else str(extent) for extent in shape)
                if shape else ""
            )
        )
    # The column each value is: a table with a representative class gives the row the object's field of that name
    # (artifact_importer's object mode), so the row reads and writes the table's state in place.
    for buffer in listed:
        if buffer["column"]:
            lines.append(f"COLUMN {_quoted(buffer.get('spelling') or _ssa_spelling(buffer['ssa_value_id']))} {_quoted(buffer['column'])}")
    lines += carried
    for value_id in order:
        lines.append(f"BUFFER {_quoted(_ssa_spelling(value_id))}")
    for value_id, kind, axis in descriptor["extent_order"]:
        normalized_kind = str(kind).lower()
        if normalized_kind in {"shape", "dim"}:
            selector = str(int(axis))
        elif normalized_kind in {"element_count", "numel"}:
            selector = "ELEMENT_COUNT"
        else:
            selector = "RANK"
        lines.append(f"EXTENT {_quoted(_ssa_spelling(value_id))} {selector}")
    for buffer in buffers:
        for axis, source in enumerate(buffer["shape_sources"]):
            if source is None or source["ssa_value_id"] == buffer["ssa_value_id"]:
                continue
            lines.append(
                f"SHAPE {_quoted(_ssa_spelling(buffer['ssa_value_id']))} {axis} "
                f"FROM {_quoted(_ssa_spelling(source['ssa_value_id']))} "
                f"{source['axis']}"
            )
    return descriptor, "\n".join(lines) + "\n"


def _artifact_record(root: Path, path: Path, kind: str) -> dict[str, Any]:
    resolved = path.resolve()
    try:
        display = resolved.relative_to(root.resolve()).as_posix()
    except ValueError:
        display = resolved.as_posix()
    return {
        "kind": kind,
        "path": display,
        "bytes": resolved.stat().st_size,
        "sha256": _sha256(resolved),
    }


def _product_relative(root: Path, path: Path) -> str:
    try:
        relative = path.resolve().relative_to(root.resolve())
    except ValueError as error:
        raise ProductError(
            f"adoptable artifact is outside the product root: {path}"
        ) from error
    if not relative.parts or any(part == ".." for part in relative.parts):
        raise ProductError(f"invalid product-relative artifact path: {relative}")
    return relative.as_posix()


def _write_adoption_receipt(
    root: Path,
    *,
    backend: str,
    manifest_path: Path,
    abi_path: Path,
    binary_path: Path,
) -> Path:
    """Publish the adopter's closed, product-root-relative handoff."""

    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    if manifest.get("schema") != PRODUCT_SCHEMA or manifest.get("loadable") is not True:
        raise ProductError("adoption receipt requires a loadable product manifest")
    for path in (manifest_path, abi_path, binary_path):
        if not path.is_file():
            raise ProductError(f"adoption receipt artifact is missing: {path}")
    lines = [
        "NODUS ROW TOOL PRODUCT V1",
        f"BACKEND {_quoted(backend)}",
        f"MANIFEST {_quoted(_product_relative(root, manifest_path))}",
        f"ABI {_quoted(_product_relative(root, abi_path))}",
        f"BINARY {_quoted(_product_relative(root, binary_path))}",
    ]
    receipt = root / ADOPTION_RECEIPT_NAME
    _write_text(receipt, "\n".join(lines) + "\n")
    return receipt


def _compiler_head(root: Path) -> str:
    try:
        completed = subprocess.run(
            ["git", "-C", str(root), "rev-parse", "HEAD"],
            check=True, capture_output=True, text=True,
        )
        return completed.stdout.strip()
    except (OSError, subprocess.SubprocessError):
        return "unknown"


_TURING_IS_FRAME_WORKSPACE: Any = None   # set by TuringBoundary from Turing's compiled_program_api


class TuringBoundary:
    """Late imports keep Turing external to Nodus and easy to test."""

    def __init__(self, root: Path):
        self.root = root.resolve()
        if not (self.root / "src" / "compiler" / "fortran_c_shell.py").is_file():
            raise FileNotFoundError(f"Turing compiler not found at {self.root}")
        sys.path.insert(0, str(self.root))
        try:
            from src.compiler.fortran_c_shell import lower_ast_source_to_ssa
            from src.compiler.project_compilation_product import (
                compiler_toolchain_fingerprint,
            )
            from src.compiler.ssa_c_backend import emit_ssa_module_to_c
            from src.compiler.ssa_fortran_backend import emit_module
            from src.compiler.ssa_llvm_backend import (
                compile_artifact,
                emit_ssa_function_to_llvm,
            )
            from src.compiler.fortran_c_shell import compile_fortran_module_c_shell
            # The authored tensor kernels: every other Turing caller (native_package, external_functions,
            # vehicle_python_compilation) lowers tensor calls against this reference. Without it a tensor op
            # such as matmul, stack, cat, gather or full_like reached the LLVM emitter un-lowered and was refused
            # "operation has no repository LLVM emission" (2026-11-18, case 6393486c).
            from src.common.tensors.accelerator_backends.c_backend_llvm_ssa import (
                c_backend_repository_ssa_reference,
            )
            from src.common.tensors.abstraction import AbstractTensor
            # Turing's own classification of a root formal the compiler gave the entry frame (a sequence's length and
            # capacity cells, a linked call's or returned record's storage): role "workspace" in its compiled program
            # API, never an input column.
            from src.compiler.compiled_program_api import is_frame_workspace
        finally:
            sys.path.pop(0)
        global _TURING_IS_FRAME_WORKSPACE
        _TURING_IS_FRAME_WORKSPACE = is_frame_workspace
        self._lower = lower_ast_source_to_ssa
        self._tensor_reference = c_backend_repository_ssa_reference
        self._abstract_tensor = AbstractTensor
        self._emit_c = emit_ssa_module_to_c
        self._emit_llvm = emit_ssa_function_to_llvm
        self._compile_llvm = compile_artifact
        self._emit_fortran = emit_module
        self._compile_fortran = compile_fortran_module_c_shell
        self.head = _compiler_head(self.root)
        self.toolchain = compiler_toolchain_fingerprint()

    def lower(self, source: str, entrypoint: str, **kwargs: Any) -> tuple[Any, Any, Any]:
        kwargs.setdefault("tensor_ssa_reference", self._tensor_reference())
        bindings = dict(kwargs.pop("python_bindings", None) or {})
        bindings.setdefault("AbstractTensor", self._abstract_tensor)
        return self._lower(source, entrypoint, python_bindings=bindings, **kwargs)

    def emit_c(self, module: Any, root: str, *, entry_name: str) -> Any:
        return self._emit_c(module, root, entry_name=entry_name)

    @staticmethod
    def compile_c(artifact: Any, directory: Path) -> Any:
        return artifact.compile(directory)

    def emit_llvm(self, module: Any, root: str, *, entry_name: str) -> Any:
        return self._emit_llvm(module, root, entry_name=entry_name)

    def compile_llvm(self, artifact: Any, directory: Path) -> Any:
        return self._compile_llvm(artifact, directory=directory)

    def emit_fortran(
        self, module: Any, *, name: str, outputs: Any, exports: Sequence[str]
    ) -> Any:
        return self._emit_fortran(
            module, name=name, outputs=outputs, extra_roots=tuple(exports)
        )

    def compile_fortran(
        self, artifact: Any, directory: Path, *, entrypoint: str, name: str
    ) -> Any:
        return self._compile_fortran(
            artifact, {}, directory, entrypoint=entrypoint, name=name,
            standalone=False, library=True,
        )


# Existing compiler configuration knobs, scoped to the isolated site job process.
_SITE_DIRECTORIES = {
    "TURING_COMPILER_ARTIFACT_ROOT": "compiler-artifacts",
    "TURING_IDENTITY_SPILL_DIR": "identity-spill",
    "TURING_SYMPY_DUAL_IR_CACHE_DIR": "sympy-dual-ir",
    "TURING_HOST_SSA_CACHE": "host-ssa",
    "TURING_LAW_NATIVE_CACHE": "native-laws",
    "TURING_LAW_MODULE_CACHE_DIR": "law-modules",
    "TURING_ACCELERATOR_CACHE_DIR": "accelerators",
    "TURING_GLSL_CACHE_DIR": "glsl",
    "TURING_COMPILER_USAGE_TRACE_ROOT": "usage-traces",
    "TMP": "tmp", "TEMP": "tmp", "TMPDIR": "tmp",
}


def _site_context(request: RowToolRequest) -> dict[str, Any] | None:
    context = request.site_artifact_context
    if context is None:
        return None
    if not isinstance(context, Mapping):
        raise ValueError("site_artifact_context must be an object")
    owner = context.get("owner_id")
    if type(owner) is not int or owner <= 0:
        raise ValueError("site artifact owner_id must be a positive integer")
    workspace = context.get("workspace_id")
    if not isinstance(workspace, str) or not re.fullmatch(r"[0-9a-fA-F]{32}", workspace):
        raise ValueError("site artifact workspace_id must be an existing lease ID")
    job = context.get("job_id")
    if not isinstance(job, str) or not job.strip():
        raise ValueError("site artifact job_id is required")
    raw_directory = context.get("job_directory")
    if not isinstance(raw_directory, str) or not Path(raw_directory).is_absolute():
        raise ValueError("site artifact job_directory must be absolute")
    output = request.output_dir.resolve()
    if output != Path(raw_directory).resolve():
        raise ProductError("site output_dir must equal its ledger job_directory")
    forbidden = [Path(__file__).resolve().parents[1]]
    if request.turing_root is not None:
        forbidden.append(request.turing_root.resolve())
    if any(output.is_relative_to(root) for root in forbidden) or any(
        (parent / ".git").exists() for parent in (output, *output.parents)
    ):
        raise ProductError("site artifacts must be outside repository worktrees")
    if request.ssa_composition_directory is not None:
        _product_relative(output, request.ssa_composition_directory)
    # Existing links/junctions must not redirect writes out of this job.
    if output.exists():
        for path in output.rglob("*"):
            _product_relative(output, path)
            if path.name == ".git":
                raise ProductError("site artifact directory contains a repository")
    return {"owner_id": owner, "workspace_id": workspace, "job_id": job,
            "job_directory": str(output)}


@contextmanager
def _site_compiler_diagnostics(output: Path):
    """Capture Python, CRT and inherited child output in this isolated process."""
    work = output / "compiler-work"
    work.mkdir(parents=True, exist_ok=True)
    paths = [work / "stdout.log", work / "stderr.log"]
    for path in paths:
        _product_relative(output, path)
    # Python streams can be wrappers (including pytest capture); preserve those
    # separately from the process descriptors that native tools inherit.
    sys.stdout.flush()
    sys.stderr.flush()
    windows = None
    if os.name == "nt":
        import ctypes
        import msvcrt
        from ctypes import wintypes
        windows = ctypes.WinDLL("kernel32", use_last_error=True)
        windows.GetStdHandle.argtypes = [wintypes.DWORD]
        windows.GetStdHandle.restype = wintypes.HANDLE
        windows.SetStdHandle.argtypes = [wintypes.DWORD, wintypes.HANDLE]
        windows.SetStdHandle.restype = wintypes.BOOL

        def set_handle(number, handle):
            if not windows.SetStdHandle(number, handle):
                raise ctypes.WinError(ctypes.get_last_error())

    saved = []
    with ExitStack() as stack:
        streams = [stack.enter_context(path.open("a", encoding="utf-8", buffering=1))
                   for path in paths]
        try:
            for descriptor, stream, handle_number in zip((1, 2), streams, (-11, -12)):
                duplicate = os.dup(descriptor)
                inheritable = os.get_inheritable(descriptor)
                handle = windows.GetStdHandle(handle_number) if windows is not None else None
                handle_matches_fd = (windows is not None and
                                     handle == msvcrt.get_osfhandle(descriptor))
                saved.append((descriptor, duplicate, inheritable, handle_number,
                              handle, handle_matches_fd))
                os.dup2(stream.fileno(), descriptor, inheritable=True)
                if windows is not None:
                    set_handle(handle_number, msvcrt.get_osfhandle(descriptor))
            with redirect_stdout(streams[0]), redirect_stderr(streams[1]):
                try:
                    yield
                except BaseException:
                    traceback.print_exc(file=streams[1])
                    raise
                finally:
                    streams[0].flush()
                    streams[1].flush()
        finally:
            # Restore before closing the log streams or returning to CLI output.
            restore_error = None
            for descriptor, duplicate, inheritable, handle_number, handle, matches_fd in reversed(saved):
                try:
                    os.dup2(duplicate, descriptor, inheritable=inheritable)
                    if windows is not None:
                        set_handle(handle_number, msvcrt.get_osfhandle(descriptor)
                                   if matches_fd else handle)
                except OSError as error:
                    restore_error = restore_error or error
                finally:
                    os.close(duplicate)
            if restore_error is not None:
                raise restore_error


@contextmanager
def _site_compiler_environment(output: Path):
    previous = {key: os.environ.get(key)
                for key in (*_SITE_DIRECTORIES, "PYTHONDONTWRITEBYTECODE")}
    old_tempdir = tempfile.tempdir
    old_bytecode = sys.dont_write_bytecode
    try:
        for key, relative in _SITE_DIRECTORIES.items():
            directory = output / "compiler-work" / relative
            _product_relative(output, directory)
            directory.mkdir(parents=True, exist_ok=True)
            os.environ[key] = str(directory)
        tempfile.tempdir = os.environ["TMPDIR"]
        # Imports must not create __pycache__ beside compiler sources.
        sys.dont_write_bytecode = True
        os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
        yield
    finally:
        tempfile.tempdir = old_tempdir
        sys.dont_write_bytecode = old_bytecode
        for key, value in previous.items():
            if value is None:
                os.environ.pop(key, None)
            else:
                os.environ[key] = value


def compile_row_tool(
    request: RowToolRequest | Mapping[str, Any],
    *,
    compiler: CompilerBoundary | None = None,
) -> dict[str, Any]:
    """Compile a product; site callers supply trusted ledger ownership metadata.

    The adapter runs in a dedicated subprocess: cwd, environment and tempfile
    state are process-global. This metadata is not authentication; only the
    site bridge may resolve the owner and workspace lease.
    """
    if not isinstance(request, RowToolRequest):
        request = RowToolRequest.from_mapping(request)
    if type(request.unstable_source_only) is not bool:
        raise ValueError("unstable_source_only must be a boolean")
    if request.source_names and not request.unstable_source_only:
        raise ValueError("source_names requires unstable_source_only")
    if request.unstable_source_only:
        if (request.row_entry or request.columns or request.global_scope or request.ssa_composition_directory
                or request.ssa_composition_options or request.product_name):
            raise ValueError("source-only request cannot carry a tensor row ABI or composition")
        # Revalidate dataclass callers before creating any artifacts.
        request = _source_only_request({
            "unstable_source_only": True, "source_names": request.source_names,
            "source_text": request.source_text, "source_path": request.source_path,
            "backend": request.backend, "output_dir": request.output_dir,
            "extraction_contract": request.extraction_contract, "turing_root": request.turing_root,
            "site_artifact_context": request.site_artifact_context})
        if not request.extraction_contract.is_file():
            raise FileNotFoundError("source-only extraction contract does not exist")
        _read_authored_source(request)
        # Never delete or reuse an earlier runnable product or stale attempt.
        if request.output_dir.exists() and any(request.output_dir.iterdir()):
            raise ProductError("source-only output directory must be empty")
    context = _site_context(request)
    if context is None:
        return _compile_row_tool(request, compiler=compiler)
    output = request.output_dir.resolve()
    output.mkdir(parents=True, exist_ok=True)
    receipt = output / "site-artifact-lifecycle.json"
    lifecycle = {"schema": "nodus-site-artifact-lifecycle-v1", **context,
                 "started_at": datetime.now(timezone.utc).isoformat(),
                 "state": "running", "automatic_deletion": False}
    _write_json(receipt, lifecycle)
    try:
        with _site_compiler_environment(output), _site_compiler_diagnostics(output):
            manifest = (_compile_source_only(request, compiler=compiler) if request.unstable_source_only
                        else _compile_row_tool(request, compiler=compiler))
        lifecycle["state"] = (manifest["state"] if request.unstable_source_only
                              else "completed" if manifest["loadable"] else "uncompiled")
        return manifest
    except BaseException as error:
        lifecycle["state"] = "failed"
        lifecycle["error"] = {"type": type(error).__name__, "message": str(error)}
        raise
    finally:
        lifecycle["finished_at"] = datetime.now(timezone.utc).isoformat()
        _write_json(receipt, lifecycle)


def _compile_row_tool(
    request: RowToolRequest | Mapping[str, Any],
    *,
    compiler: CompilerBoundary | None = None,
) -> dict[str, Any]:
    """Compile and retain one row product, returning its manifest mapping."""

    if not isinstance(request, RowToolRequest):
        request = RowToolRequest.from_mapping(request)
    if request.extraction_contract is None:
        raise ValueError("request requires an explicit extraction_contract")
    if request.backend == "fortran" and any(
        column.shape is None for column in request.columns
    ):
        raise ProductError(
            "runtime-sized columns require the C/LLVM buffer ABI; the Fortran "
            "compiled-program importer does not yet carry dynamic output shape sources"
        )
    output = request.output_dir.resolve()
    output.mkdir(parents=True, exist_ok=True)
    # A rerun that does not produce a loadable product must not leave an older
    # valid-looking adoption handoff beside its new non-loadable manifest.
    (output / ADOPTION_RECEIPT_NAME).unlink(missing_ok=True)
    extraction_source = request.extraction_contract.resolve()
    if not extraction_source.is_file():
        raise FileNotFoundError(
            f"extraction contract does not exist: {extraction_source}"
        )
    product_name = _safe_name(request.product_name or request.row_entry)
    authored, authored_origin = _read_authored_source(request)
    submitted = _submitted_source(request, authored)
    authored_path = output / "authored-source.py"
    submitted_path = output / "submitted-source.py"
    retained_contract_path = output / "extraction-contract.yaml"
    compiler_work = output / "compiler-work"
    _write_text(authored_path, authored)
    _write_text(submitted_path, submitted)
    _write_bytes(retained_contract_path, extraction_source.read_bytes())

    row_sources: list[tuple[str, Path]] = []
    if request.python_row:
        # Written before the compiler starts: what a result was made from is known of a row that does not compile too.
        row_sources = _python_row_sources(request.python_row["module"], request.source_path.resolve())
        _write_text(output / "python-row-sources.txt", "".join(f"{path.as_posix()}\n" for _name, path in row_sources))

    if compiler is None:
        turing_root = (
            request.turing_root.resolve()
            if request.turing_root is not None
            else Path(__file__).resolve().parents[2] / "turing"
        )
        # Importing Turing activates compiler bootstrap modules which may emit
        # generated helper receipts relative to the process working directory.
        # Keep those products beside the rest of this compilation rather than
        # allowing the adapter to dirty the Nodus checkout before lowering even
        # begins.
        with _compiler_working_directory(compiler_work):
            compiler = TuringBoundary(turing_root)

    lower_options: dict[str, Any] = {
        "name": product_name,
        "runtime_closure_only": True,
    }
    lower_options["extraction_contract"] = retained_contract_path
    if request.python_row:
        lower_options["name"] = lower_options["source_module"] = product_name + "_row"
        # Python of ours, not tensor source: lowered against what it imports, with the compiler's own closure of it, and
        # without the authored tensor kernels a tensor row is lowered against.
        del lower_options["runtime_closure_only"]
        lower_options["tensor_ssa_reference"] = None
        # Until the end: the compiler imports the row's module by name to see what the submitted function calls.
        sys.path[:0] = [str(compiler.root), str(row_sources[0][1].parent)]
        # For a try that is stopped before its end; main writes it again with what was imported on the way.
        _write_python_row_compiler(extraction_source, output)
        lower_options["extraction_contract"] = _python_row_contract(request, extraction_source, row_sources, output)
    if request.ssa_composition_directory is not None:
        composition_directory = request.ssa_composition_directory.resolve()
        composition_directory.mkdir(parents=True, exist_ok=True)
        lower_options["partitioned_directory"] = composition_directory
        lower_options["partitioned_options"] = dict(request.ssa_composition_options)
    with _compiler_working_directory(compiler_work):
        module, outputs, exports_value = compiler.lower(
            submitted, _PYTHON_ROW_ENTRY if request.python_row else request.row_entry, **lower_options
        )
    exports = tuple(map(str, exports_value or ()))
    if not exports:
        raise ProductError("Turing lowering produced no exported row entry")
    root = exports[0]
    _root_function(module, root)

    ssa_path = output / "repository-ssa.pkl"
    with ssa_path.open("wb") as stream:
        pickle.dump((module, outputs, exports), stream, protocol=5)
    textual = _render_textual_ssa(module, exports)
    textual_path = None
    if textual is not None:
        textual_path = output / "repository-ssa.txt"
        _write_text(textual_path, textual)

    backend_dir = output / "backend"
    backend_dir.mkdir(parents=True, exist_ok=True)
    binary_path: Path | None = None
    abi_path: Path | None = None
    backend_source_path: Path
    build_error: dict[str, str] | None = None
    buffer_abi_manifest: dict[str, Any] | None = None

    with _compiler_working_directory(compiler_work):
        if request.backend == "c":
            artifact = compiler.emit_c(module, root, entry_name=product_name)
            if not bool(getattr(artifact, "complete", False)):
                raise ProductError(f"C emission incomplete: {getattr(artifact, 'shortfalls', ())!r}")
            if not _IDENTIFIER.fullmatch(str(artifact.name)):
                raise ProductError("invalid backend artifact name")
            backend_source_path = backend_dir / f"{artifact.name}.c"
            _write_text(backend_source_path, str(artifact.source))
            abi_path = backend_dir / f"{artifact.name}.nodus_buffer_abi.txt"
            buffer_abi_manifest, buffer_abi_text = _buffer_abi(
                request, artifact, module, outputs, root
            )
            _write_text(abi_path, buffer_abi_text)
            try:
                built = compiler.compile_c(artifact, backend_dir)
                candidate = getattr(built, "library_path", None)
                if candidate is not None and Path(candidate).is_file():
                    binary_path = Path(candidate)
            except Exception as error:  # build receipt is retained, never hidden
                build_error = {"type": type(error).__name__, "message": str(error)}
        elif request.backend == "llvm":
            artifact = compiler.emit_llvm(module, root, entry_name=product_name)
            if not bool(getattr(artifact, "complete", False)):
                raise ProductError(
                    f"LLVM emission incomplete: {getattr(artifact, 'shortfalls', ())!r}"
                )
            if not _IDENTIFIER.fullmatch(str(artifact.name)):
                raise ProductError("invalid backend artifact name")
            backend_source_path = backend_dir / f"{artifact.name}.ll"
            _write_text(backend_source_path, str(artifact.llvm_ir))
            abi_path = backend_dir / f"{artifact.name}.nodus_buffer_abi.txt"
            buffer_abi_manifest, buffer_abi_text = _buffer_abi(
                request, artifact, module, outputs, root
            )
            _write_text(abi_path, buffer_abi_text)
            try:
                built = compiler.compile_llvm(artifact, backend_dir)
                candidate = getattr(built, "library_path", None)
                if candidate is not None and Path(candidate).is_file():
                    binary_path = Path(candidate)
            except Exception as error:
                build_error = {"type": type(error).__name__, "message": str(error)}
        else:
            artifact = compiler.emit_fortran(
                module, name=product_name, outputs=outputs, exports=exports
            )
            if not bool(getattr(artifact, "complete", False)):
                raise ProductError(
                    f"Fortran emission incomplete: {getattr(artifact, 'shortfalls', ())!r}"
                )
            if not _IDENTIFIER.fullmatch(str(artifact.name)):
                raise ProductError("invalid backend artifact name")
            backend_source_path = Path(artifact.write(backend_dir))
            candidate_api = backend_source_path.with_suffix(".api.yaml")
            if candidate_api.is_file():
                abi_path = candidate_api
            try:
                built = compiler.compile_fortran(
                    artifact, backend_dir, entrypoint=root, name=product_name
                )
                candidate = getattr(built, "executable_path", None)
                if candidate is not None and Path(candidate).is_file():
                    binary_path = Path(candidate)
                built_api = getattr(built, "api_path", None)
                if built_api is not None and Path(built_api).is_file():
                    abi_path = Path(built_api)
            except Exception as error:
                build_error = {"type": type(error).__name__, "message": str(error)}

    if build_error is not None and not request.allow_uncompiled:
        raise ProductError(
            f"native {request.backend} build failed: "
            f"{build_error['type']}: {build_error['message']}"
        )
    if binary_path is None and build_error is None:
        build_error = {
            "type": "MissingBinary",
            "message": "backend build returned without a compiled library",
        }
        if not request.allow_uncompiled:
            raise ProductError(build_error["message"])

    if request.site_artifact_context is not None:
        for path in (backend_source_path, abi_path, binary_path):
            if path is not None:
                _product_relative(output, path)

    # Diagnostic records must include buffered output emitted during compilation.
    sys.stdout.flush()
    sys.stderr.flush()
    artifact_records = [
        _artifact_record(output, authored_path, "authored-source"),
        _artifact_record(output, submitted_path, "submitted-source"),
        _artifact_record(output, retained_contract_path, "extraction-contract"),
        _artifact_record(output, ssa_path, "repository-ssa"),
        _artifact_record(output, backend_source_path, "backend-source"),
    ]
    if textual_path is not None:
        artifact_records.append(_artifact_record(output, textual_path, "diagnostic-ssa"))
    if abi_path is not None:
        artifact_records.append(_artifact_record(output, abi_path, "abi-descriptor"))
    if binary_path is not None:
        artifact_records.append(_artifact_record(output, binary_path, "native-library"))
    tracked_paths = {str(Path(record["path"])) for record in artifact_records}
    for side_product in sorted(path for path in compiler_work.rglob("*") if path.is_file()):
        relative = _product_relative(output, side_product)
        if str(Path(relative)) in tracked_paths:
            continue
        artifact_records.append(
            _artifact_record(output, side_product, "compiler-side-product")
        )
        tracked_paths.add(str(Path(relative)))

    loadable = binary_path is not None and abi_path is not None
    manifest = {
        "schema": PRODUCT_SCHEMA,
        "request_schema": REQUEST_SCHEMA,
        "site_artifact_context": _site_context(request),
        "product_name": product_name,
        "backend": request.backend,
        "row_entry": request.row_entry,
        "ssa_root": root,
        "exports": list(exports),
        "columns": [column.to_mapping() for column in request.columns],
        "source": {
            "origin": authored_origin,
            "global_scope_wrapped": request.global_scope,
            "authored_sha256": _sha256(authored_path),
            "submitted_sha256": _sha256(submitted_path),
            "extraction_contract": "extraction-contract.yaml",
            "extraction_contract_sha256": _sha256(retained_contract_path),
        },
        "composition": (
            None if request.ssa_composition_directory is None else {
                "mechanism": "turing-public-partitioned-ssa-composition",
                "directory": request.ssa_composition_directory.resolve().as_posix(),
                "options": dict(request.ssa_composition_options),
            }
        ),
        "compiler": {
            "public_entry": "src.compiler.fortran_c_shell.lower_ast_source_to_ssa",
            "git_head": str(compiler.head),
            "toolchain_fingerprint": dict(compiler.toolchain),
        },
        "loadable": loadable,
        "build_error": build_error,
        "buffer_abi": buffer_abi_manifest,
        "adoption_receipt": ADOPTION_RECEIPT_NAME if loadable else None,
        "artifacts": artifact_records,
    }
    manifest_path = output / "nodus-row-tool-product.json"
    _write_json(manifest_path, manifest)
    if loadable:
        assert abi_path is not None and binary_path is not None
        _write_adoption_receipt(
            output,
            backend=request.backend,
            manifest_path=manifest_path,
            abi_path=abi_path,
            binary_path=binary_path,
        )
    return manifest


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--request", required=True, type=Path)
    parser.add_argument("--output-dir", type=Path, help="override request output_dir")
    parser.add_argument("--turing-root", type=Path, help="override request turing_root")
    return parser


def main(argv: Sequence[str] | None = None) -> int:
    arguments = _parser().parse_args(argv)
    request_data = json.loads(arguments.request.read_text(encoding="utf-8"))
    if arguments.output_dir is not None:
        request_data["output_dir"] = str(arguments.output_dir)
    if arguments.turing_root is not None:
        request_data["turing_root"] = str(arguments.turing_root)
    try:
        manifest = compile_row_tool(request_data)
    except Exception as error:
        print(f"turing-row-tool: {type(error).__name__}: {error}", file=sys.stderr)
        if request_data.get("python_row"):
            _write_text(Path(request_data["output_dir"]) / "failure.txt", f"{type(error).__name__}: {error}\n")
        return 1
    finally:
        output = Path(request_data["output_dir"]).resolve()
        if request_data.get("python_row") and (output / "python-row-compiler.txt").is_file():
            _write_python_row_compiler(Path(request_data["extraction_contract"]).resolve(), output)
    print((Path(request_data["output_dir"]).resolve() / "nodus-row-tool-product.json"))
    if manifest.get("unstable_source_only"):
        return 0 if manifest["state"] == "emitted-not-built" else 1
    return 0 if manifest["loadable"] or request_data.get("allow_uncompiled", True) else 1


if __name__ == "__main__":
    raise SystemExit(main())

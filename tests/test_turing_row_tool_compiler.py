from __future__ import annotations

from dataclasses import dataclass, field
import os
from pathlib import Path
from types import SimpleNamespace

import pytest

from tools.turing_row_tool_compiler import (
    ADOPTION_RECEIPT_NAME,
    BUFFER_ABI_SCHEMA,
    PRODUCT_SCHEMA,
    ProductError,
    compile_row_tool,
)


@dataclass
class FakeValue:
    id: int
    dtype: str = "float64"
    shape: tuple[int, ...] = ()


@dataclass
class FakeInstruction:
    op: str
    args: list[FakeValue]
    res: FakeValue | None


@dataclass
class FakeBlock:
    instrs: list[FakeInstruction] = field(default_factory=list)
    successors: list[str] = field(default_factory=list)


@dataclass
class FakeFunction:
    name: str
    args: list[FakeValue]
    blocks: dict[str, FakeBlock]


@dataclass
class FakeModule:
    functions: dict[str, FakeFunction]


class FakeBufferArtifact:
    def __init__(self, backend: str, *, complete: bool = True):
        self.name = f"row_{backend}"
        self.complete = complete
        self.shortfalls = () if complete else ("unsupported",)
        self.source = "void row_c(void **buffers, long long *extents) {}\n"
        self.llvm_ir = "define void @row_llvm(ptr %buffers, ptr %extents) { ret void }\n"
        self.buffer_order = (1, 2, 99, 3)
        self.buffer_dtypes = ("double", "float64", "i64", "f64")
        self.buffer_shapes = ((), (), (4,), ())
        self.extent_order = ()
        self.library_path = None


class FakeFortranArtifact:
    name = "row_fortran"
    source = "module row_fortran\nend module\n"
    complete = True
    shortfalls = ()

    def write(self, directory: Path) -> Path:
        directory.mkdir(parents=True, exist_ok=True)
        source = directory / "row_fortran.f90"
        source.write_text(self.source, encoding="utf-8")
        source.with_suffix(".api.yaml").write_text(
            "schema: turing-compiled-program-api-v1\n"
            "module: row_fortran\nlanguage: fortran\nentry: row_fortran\n"
            "metadata: {}\nentry_points: []\n",
            encoding="utf-8",
        )
        return source


class FakeCompiler:
    head = "a" * 40
    toolchain = {"schema": "fake-toolchain-v1", "files": []}

    def __init__(self, *, build: bool = True, complete: bool = True):
        self.build = build
        self.complete = complete
        self.lower_calls = []

    def lower(self, source, entrypoint, **kwargs):
        self.lower_calls.append((source, entrypoint, kwargs))
        Path("generated_ssa_helpers.py").write_text("# retained helper\n", encoding="utf-8")
        identity_logs = Path("artifacts") / "identity_logs"
        identity_logs.mkdir(parents=True, exist_ok=True)
        (identity_logs / "fake.jsonl").write_text("{}\n", encoding="utf-8")
        left, right, result = FakeValue(1), FakeValue(2), FakeValue(3)
        workspace = FakeValue(99, "i64", (4,))
        block = FakeBlock([FakeInstruction("Add", [left, right], result)])
        module = FakeModule({"lowered_row": FakeFunction(
            "lowered_row", [left, right], {"entry": block}
        )})
        # Keep workspace reachable only through the backend's complete buffer
        # order; this proves the product does not silently omit it.
        assert workspace.id == 99
        return module, {"lowered_row": (result,)}, ("lowered_row",)

    def emit_c(self, module, root, *, entry_name):
        return FakeBufferArtifact("c", complete=self.complete)

    def emit_llvm(self, module, root, *, entry_name):
        return FakeBufferArtifact("llvm", complete=self.complete)

    def compile_c(self, artifact, directory):
        return self._build(artifact, directory)

    def compile_llvm(self, artifact, directory):
        return self._build(artifact, directory)

    def _build(self, artifact, directory):
        if not self.build:
            raise FileNotFoundError("test toolchain unavailable")
        artifact.library_path = directory / f"{artifact.name}.dll"
        artifact.library_path.write_bytes(b"fake-dll")
        return artifact

    def emit_fortran(self, module, *, name, outputs, exports):
        return FakeFortranArtifact()

    def compile_fortran(self, artifact, directory, *, entrypoint, name):
        if not self.build:
            raise FileNotFoundError("test Fortran compiler unavailable")
        library = directory / f"{name}.dll"
        library.write_bytes(b"fake-fortran-dll")
        return SimpleNamespace(
            executable_path=library,
            api_path=directory / "row_fortran.api.yaml",
        )


def request(tmp_path: Path, backend: str = "c") -> dict:
    contract = tmp_path / "extraction-contract.yaml"
    contract.write_text("test: fake-boundary-contract\n", encoding="utf-8")
    return {
        "source_text": "total = left + right\nreturn total\n",
        "global_scope": True,
        "row_entry": "combine",
        "columns": [
            {"name": "left", "role": "input", "dtype": "f64", "shape": []},
            {"name": "right", "role": "input", "dtype": "f64", "shape": []},
            {"name": "total", "role": "output", "dtype": "f64", "shape": []},
        ],
        "backend": backend,
        "output_dir": str(tmp_path / "product"),
        "extraction_contract": str(contract),
        "ssa_composition": {
            "directory": str(tmp_path / "composition"),
            "options": {"jobs": 2},
        },
    }


def test_c_product_uses_public_composer_and_retains_complete_buffer_abi(tmp_path):
    compiler = FakeCompiler()
    manifest = compile_row_tool(request(tmp_path), compiler=compiler)

    submitted, entrypoint, options = compiler.lower_calls[0]
    assert entrypoint == "combine"
    assert submitted == (
        "def combine(left, right):\n"
        "    total = left + right\n"
        "    return total\n"
    )
    assert options["partitioned_directory"] == (tmp_path / "composition").resolve()
    assert options["partitioned_options"] == {"jobs": 2, "ssa_composition": True}
    assert options["extraction_contract"] == (
        tmp_path / "product" / "extraction-contract.yaml"
    ).resolve()
    assert manifest["schema"] == PRODUCT_SCHEMA
    assert manifest["loadable"] is True
    assert manifest["compiler"]["public_entry"].endswith("lower_ast_source_to_ssa")
    assert manifest["buffer_abi"]["schema"] == BUFFER_ABI_SCHEMA
    assert manifest["buffer_abi"]["call"].endswith("int64_t *extents)")
    assert [item["role"] for item in manifest["buffer_abi"]["buffers"]] == [
        "input", "input", "workspace", "output"
    ]

    descriptor = (tmp_path / "product" / "backend" / "row_c.nodus_buffer_abi.txt").read_text()
    assert descriptor.startswith("NODUS BUFFER ABI V2\n")
    assert 'TOOL "imported.combine.c" "compiled combine (c)"' in descriptor
    assert 'EXTENT_DTYPE "i64"' in descriptor
    assert 'VALUE WORKSPACE "%t99" "i64" 1 4' in descriptor
    assert [line for line in descriptor.splitlines() if line.startswith("BUFFER ")] == [
        'BUFFER "%t1"', 'BUFFER "%t2"', 'BUFFER "%t99"', 'BUFFER "%t3"'
    ]
    assert (tmp_path / "product" / "repository-ssa.pkl").is_file()
    assert (tmp_path / "product" / "extraction-contract.yaml").is_file()
    assert (tmp_path / "product" / "repository-ssa.txt").is_file()
    assert (tmp_path / "product" / "compiler-work" / "generated_ssa_helpers.py").is_file()
    assert (
        tmp_path / "product" / "compiler-work" / "artifacts" / "identity_logs" / "fake.jsonl"
    ).is_file()
    assert sum(
        item["kind"] == "compiler-side-product" for item in manifest["artifacts"]
    ) == 2
    assert all(len(item["sha256"]) == 64 for item in manifest["artifacts"])
    assert manifest["adoption_receipt"] == ADOPTION_RECEIPT_NAME
    assert (tmp_path / "product" / ADOPTION_RECEIPT_NAME).read_text() == (
        "NODUS ROW TOOL PRODUCT V1\n"
        'BACKEND "c"\n'
        'MANIFEST "nodus-row-tool-product.json"\n'
        'ABI "backend/row_c.nodus_buffer_abi.txt"\n'
        'BINARY "backend/row_c.dll"\n'
    )


def test_llvm_unavailable_toolchain_retains_source_and_marks_non_loadable(tmp_path):
    compiler = FakeCompiler(build=False)
    manifest = compile_row_tool(request(tmp_path, "llvm"), compiler=compiler)
    assert manifest["loadable"] is False
    assert manifest["build_error"]["type"] == "FileNotFoundError"
    assert manifest["adoption_receipt"] is None
    assert not (tmp_path / "product" / ADOPTION_RECEIPT_NAME).exists()
    descriptor = (
        tmp_path / "product" / "backend" / "row_llvm.nodus_buffer_abi.txt"
    ).read_text()
    assert 'EXTENT_DTYPE "i32"' in descriptor
    assert manifest["buffer_abi"]["call"].endswith("int32_t *extents)")
    assert (tmp_path / "product" / "backend" / "row_llvm.ll").is_file()


def test_non_loadable_rerun_removes_stale_adoption_receipt(tmp_path):
    first = request(tmp_path, "llvm")
    assert compile_row_tool(first, compiler=FakeCompiler())["loadable"] is True
    receipt = tmp_path / "product" / ADOPTION_RECEIPT_NAME
    assert receipt.is_file()
    second = compile_row_tool(first, compiler=FakeCompiler(build=False))
    assert second["loadable"] is False
    assert not receipt.exists()


def test_incomplete_backend_artifact_is_refused(tmp_path):
    with pytest.raises(ProductError, match="C emission incomplete"):
        compile_row_tool(request(tmp_path), compiler=FakeCompiler(complete=False))
    assert not (tmp_path / "product" / "nodus-row-tool-product.json").exists()


def test_request_requires_explicit_extraction_contract(tmp_path):
    malformed = request(tmp_path)
    del malformed["extraction_contract"]
    with pytest.raises(ValueError, match="explicit extraction_contract"):
        compile_row_tool(malformed, compiler=FakeCompiler())


def test_llvm_reduction_rejects_a_native_port_dtype_mismatch(tmp_path):
    compiler = FakeCompiler()
    emit = compiler.emit_llvm

    def wrong_dtype(*args, **kwargs):
        artifact = emit(*args, **kwargs)
        artifact.buffer_element_dtypes = ("float64","i64","i64","float64")
        return artifact

    compiler.emit_llvm = wrong_dtype
    with pytest.raises(ProductError, match="backend dtype 'i64' disagrees with column 'right'"):
        compile_row_tool(request(tmp_path,"llvm"),compiler=compiler)


def test_fortran_product_retains_turing_api_descriptor(tmp_path):
    manifest = compile_row_tool(request(tmp_path, "fortran"), compiler=FakeCompiler())
    assert manifest["loadable"] is True
    assert manifest["buffer_abi"] is None
    kinds = {item["kind"] for item in manifest["artifacts"]}
    assert "abi-descriptor" in kinds
    assert (tmp_path / "product" / "backend" / "row_fortran.api.yaml").is_file()
    assert (tmp_path / "product" / ADOPTION_RECEIPT_NAME).read_text() == (
        "NODUS ROW TOOL PRODUCT V1\n"
        'BACKEND "fortran"\n'
        'MANIFEST "nodus-row-tool-product.json"\n'
        'ABI "backend/row_fortran.api.yaml"\n'
        'BINARY "backend/combine.dll"\n'
    )


def test_element_count_extent_is_preserved_instead_of_mistranslated(tmp_path):
    compiler = FakeCompiler()
    original = compiler.emit_c

    def emit_c(*args, **kwargs):
        artifact = original(*args, **kwargs)
        artifact.extent_order = ((1, "numel", None),)
        return artifact

    compiler.emit_c = emit_c
    manifest = compile_row_tool(request(tmp_path), compiler=compiler)
    descriptor = (
        tmp_path / "product" / "backend" / "row_c.nodus_buffer_abi.txt"
    ).read_text()
    assert manifest["buffer_abi"]["extent_order"] == [[1, "numel", None]]
    assert 'EXTENT "%t1" ELEMENT_COUNT' in descriptor


def test_unknown_extent_kind_is_refused(tmp_path):
    compiler = FakeCompiler()
    original = compiler.emit_c

    def emit_c(*args, **kwargs):
        artifact = original(*args, **kwargs)
        artifact.extent_order = ((1, "mystery", None),)
        return artifact

    compiler.emit_c = emit_c
    with pytest.raises(ProductError, match="unsupported .* extent kind"):
        compile_row_tool(request(tmp_path), compiler=compiler)


def test_dynamic_rank_and_shape_sources_survive_into_buffer_abi(tmp_path):
    compiler = FakeCompiler()
    original = compiler.emit_c

    def emit_c(*args, **kwargs):
        artifact = original(*args, **kwargs)
        artifact.extent_order = ((1, "dim", 0),)
        return artifact

    compiler.emit_c = emit_c
    dynamic = request(tmp_path)
    dynamic["columns"] = [
        {"name": "left", "role": "input", "dtype": "f64",
         "rank": 1, "shape": None},
        {"name": "right", "role": "input", "dtype": "f64",
         "rank": 1, "shape": None, "shape_from": "left"},
        {"name": "total", "role": "output", "dtype": "f64",
         "rank": 1, "shape": None, "shape_from": "left"},
    ]

    manifest = compile_row_tool(dynamic, compiler=compiler)
    descriptor = (
        tmp_path / "product" / "backend" / "row_c.nodus_buffer_abi.txt"
    ).read_text()
    assert manifest["buffer_abi"]["columns"] == dynamic["columns"]
    assert 'VALUE INPUT "%t1" "f64" 1 ?' in descriptor
    assert 'VALUE INPUT "%t2" "f64" 1 ?' in descriptor
    assert 'VALUE OUTPUT "%t3" "f64" 1 ?' in descriptor
    assert 'EXTENT "%t1" 0' in descriptor
    assert 'SHAPE "%t2" 0 FROM "%t1" 0' in descriptor
    assert 'SHAPE "%t3" 0 FROM "%t1" 0' in descriptor


def test_dynamic_output_requires_explicit_shape_source(tmp_path):
    malformed = request(tmp_path)
    malformed["columns"][-1] = {
        "name": "total", "role": "output", "dtype": "f64",
        "rank": 1, "shape": None,
    }
    with pytest.raises(ValueError, match="requires shape_from"):
        compile_row_tool(malformed, compiler=FakeCompiler())


def test_dynamic_fortran_refuses_before_legacy_importer_can_narrow_it(tmp_path):
    dynamic = request(tmp_path, "fortran")
    dynamic["columns"] = [
        {"name": "left", "role": "input", "dtype": "f64",
         "rank": 1, "shape": None},
        {"name": "right", "role": "input", "dtype": "f64",
         "rank": 1, "shape": None, "shape_from": "left"},
        {"name": "total", "role": "output", "dtype": "f64",
         "rank": 1, "shape": None, "shape_from": "left"},
    ]
    with pytest.raises(ProductError, match="C/LLVM buffer ABI"):
        compile_row_tool(dynamic, compiler=FakeCompiler())


def test_declared_input_count_must_equal_root_argument_count(tmp_path):
    malformed = request(tmp_path)
    malformed["columns"] = malformed["columns"][1:]
    with pytest.raises(ProductError, match="input/inout column count"):
        compile_row_tool(malformed, compiler=FakeCompiler())


def test_declared_output_count_must_equal_published_output_count(tmp_path):
    malformed = request(tmp_path)
    malformed["columns"].append(
        {"name": "extra", "role": "output", "dtype": "f64", "shape": []}
    )
    with pytest.raises(ProductError, match="output/inout column count"):
        compile_row_tool(malformed, compiler=FakeCompiler())


@pytest.mark.skipif(
    os.environ.get("NODUS_RUN_TURING_ROW_REAL") != "1",
    reason="set NODUS_RUN_TURING_ROW_REAL=1 for the real compiler backend tests",
)
@pytest.mark.parametrize("backend", ("c", "llvm", "fortran"))
def test_real_turing_public_boundary_opt_in(tmp_path, backend):
    turing_root = Path(__file__).resolve().parents[2] / "turing"
    if not turing_root.is_dir():
        pytest.skip("sibling Turing checkout is absent")
    real_request = {
        "source_text": "def add(left, right):\n    return left + right\n",
        "row_entry": "add",
        "columns": [
            {"name": "left", "role": "input", "dtype": "f64"},
            {"name": "right", "role": "input", "dtype": "f64"},
            {"name": "total", "role": "output", "dtype": "f64"},
        ],
        "backend": backend,
        "output_dir": str(tmp_path / f"real-product-{backend}"),
        "turing_root": str(turing_root),
        "extraction_contract": str(
            turing_root / "extraction_contracts" / "program_extraction.yaml"
        ),
        "allow_uncompiled": False,
    }
    nodus_root = Path(__file__).resolve().parents[1]
    side_paths = (
        nodus_root / "generated_ssa_helpers.py",
        nodus_root / "ssa_helper_metadata.json",
    )
    before = {path: path.stat().st_mtime_ns if path.exists() else None for path in side_paths}
    identity_root = nodus_root / "artifacts" / "identity_logs"
    before_logs = set(identity_root.glob("*")) if identity_root.exists() else set()
    manifest = compile_row_tool(real_request)
    assert manifest["schema"] == PRODUCT_SCHEMA
    assert manifest["compiler"]["git_head"] != "unknown"
    assert manifest["loadable"] is True
    product = tmp_path / f"real-product-{backend}"
    assert (product / "repository-ssa.pkl").is_file()
    assert (product / ADOPTION_RECEIPT_NAME).is_file()
    assert before == {
        path: path.stat().st_mtime_ns if path.exists() else None for path in side_paths
    }
    after_logs = set(identity_root.glob("*")) if identity_root.exists() else set()
    assert after_logs == before_logs


def site_request(tmp_path):
    data = request(tmp_path)
    data["ssa_composition"]["directory"] = str(tmp_path / "product" / "composition")
    data["site_artifact_context"] = {
        "owner_id": 7, "workspace_id": "a" * 32, "job_id": "divider-17",
        "job_directory": str(tmp_path / "product"),
    }
    return data


def test_site_job_routes_all_existing_caches_and_restores_state(tmp_path, monkeypatch):
    import tempfile
    import json
    import sys
    from tools.turing_row_tool_compiler import _SITE_DIRECTORIES

    class EnvironmentCompiler(FakeCompiler):
        def lower(self, *args, **kwargs):
            output = tmp_path / "product"
            for key in _SITE_DIRECTORIES:
                path = Path(os.environ[key])
                assert path.is_relative_to(output)
                (path / "retained.txt").write_text(key)
            assert Path(tempfile.gettempdir()).is_relative_to(output)
            assert sys.dont_write_bytecode
            assert os.environ["PYTHONDONTWRITEBYTECODE"] == "1"
            return super().lower(*args, **kwargs)

    monkeypatch.setenv("TURING_HOST_SSA_CACHE", "old-cache")
    before = dict(os.environ)
    old_temp = tempfile.tempdir
    old_cwd = Path.cwd()
    manifest = compile_row_tool(site_request(tmp_path), compiler=EnvironmentCompiler())
    assert dict(os.environ) == before
    assert tempfile.tempdir == old_temp
    assert Path.cwd() == old_cwd
    assert manifest["site_artifact_context"]["owner_id"] == 7
    lifecycle = json.loads((tmp_path / "product" / "site-artifact-lifecycle.json").read_text())
    assert lifecycle["state"] == "completed"
    assert lifecycle["automatic_deletion"] is False
    assert lifecycle["finished_at"] >= lifecycle["started_at"]
    assert sum(item["path"].endswith("retained.txt") for item in manifest["artifacts"]) == len(set(_SITE_DIRECTORIES.values()))


def test_site_failure_keeps_ownership_and_restores_environment(tmp_path):
    import json
    import tempfile

    class BrokenCompiler(FakeCompiler):
        def lower(self, *args, **kwargs):
            Path("failure.log").write_text("diagnostic")
            raise RuntimeError("fake lowering failure")

    before = dict(os.environ)
    old_temp = tempfile.tempdir
    old_cwd = Path.cwd()
    with pytest.raises(RuntimeError, match="fake lowering failure"):
        compile_row_tool(site_request(tmp_path), compiler=BrokenCompiler())
    assert dict(os.environ) == before
    assert tempfile.tempdir == old_temp
    assert Path.cwd() == old_cwd
    lifecycle = json.loads((tmp_path / "product" / "site-artifact-lifecycle.json").read_text())
    assert lifecycle["state"] == "failed"
    assert lifecycle["workspace_id"] == "a" * 32
    assert (tmp_path / "product" / "compiler-work" / "failure.log").is_file()


@pytest.mark.parametrize("field,value", [("owner_id", 0), ("owner_id", True),
    ("workspace_id", "bad"), ("job_id", ""), ("job_directory", "relative")])
def test_site_rejects_invalid_context_before_writes(tmp_path, field, value):
    data = site_request(tmp_path)
    data["site_artifact_context"][field] = value
    with pytest.raises(ValueError):
        compile_row_tool(data, compiler=FakeCompiler())
    assert not (tmp_path / "product").exists()


def test_site_rejects_output_override_and_composition_escape(tmp_path):
    data = site_request(tmp_path)
    data["output_dir"] = str(tmp_path / "elsewhere")
    with pytest.raises(ProductError, match="ledger job_directory"):
        compile_row_tool(data, compiler=FakeCompiler())
    data = site_request(tmp_path)
    data["ssa_composition"]["directory"] = str(tmp_path / "outside")
    with pytest.raises(ProductError, match="outside the product root"):
        compile_row_tool(data, compiler=FakeCompiler())
    assert not (tmp_path / "product").exists()


@pytest.mark.parametrize("git_file", [False, True])
def test_site_rejects_repository_and_worktree_outputs(tmp_path, git_file):
    marker = tmp_path / ".git"
    if git_file:
        marker.write_text("gitdir: elsewhere")
    else:
        marker.mkdir()
    with pytest.raises(ProductError, match="outside repository"):
        compile_row_tool(site_request(tmp_path), compiler=FakeCompiler())
    assert not (tmp_path / "product").exists()


def test_site_rejects_existing_output_symlink_escape(tmp_path):
    output = tmp_path / "product"
    output.mkdir()
    outside = tmp_path / "outside"
    outside.mkdir()
    try:
        (output / "compiler-work").symlink_to(outside, target_is_directory=True)
    except OSError:
        pytest.skip("creating symlinks is not permitted")
    with pytest.raises(ProductError, match="outside the product root"):
        compile_row_tool(site_request(tmp_path), compiler=FakeCompiler())
    assert not list(outside.iterdir())


def test_site_environment_applies_before_boundary_import(tmp_path, monkeypatch):
    import tools.turing_row_tool_compiler as adapter

    def fake_boundary(root):
        assert Path(os.environ["TURING_HOST_SSA_CACHE"]).is_relative_to(tmp_path / "product")
        assert Path.cwd() == tmp_path / "product" / "compiler-work"
        return FakeCompiler()

    monkeypatch.setattr(adapter, "TuringBoundary", fake_boundary)
    assert compile_row_tool(site_request(tmp_path))["loadable"]


def test_site_rejects_backend_filename_escape_before_write(tmp_path):
    class EscapingCompiler(FakeCompiler):
        def emit_c(self, *args, **kwargs):
            artifact = super().emit_c(*args, **kwargs)
            artifact.name = "../../escape"
            return artifact

    with pytest.raises(ProductError, match="invalid backend artifact name"):
        compile_row_tool(site_request(tmp_path), compiler=EscapingCompiler())
    assert not (tmp_path / "escape.c").exists()


def test_site_rejects_external_backend_return(tmp_path):
    class ExternalCompiler(FakeCompiler):
        def compile_c(self, artifact, directory):
            return SimpleNamespace(library_path=tmp_path / "existing.dll")

    (tmp_path / "existing.dll").write_bytes(b"not a native library")
    with pytest.raises(ProductError, match="outside the product root"):
        compile_row_tool(site_request(tmp_path), compiler=ExternalCompiler())
    assert not (tmp_path / "product" / ADOPTION_RECEIPT_NAME).exists()


def test_site_captures_python_fd_and_child_diagnostics(tmp_path, monkeypatch):
    import sys
    import subprocess
    import hashlib
    import tools.turing_row_tool_compiler as adapter

    class NoisyCompiler(FakeCompiler):
        def lower(self, *args, **kwargs):
            print("python stdout")
            print("python stderr", file=sys.stderr)
            os.write(1, b"fd stdout\n")
            os.write(2, b"fd stderr\n")
            # Only a plain Python printing process, never a compiler or build.
            subprocess.run([sys.executable, "-c", "import sys; print('child stdout'); print('child stderr', file=sys.stderr)"], check=True)
            return super().lower(*args, **kwargs)

    def fake_boundary(root):
        print("boundary import stdout")
        print("boundary import stderr", file=sys.stderr)
        return NoisyCompiler()

    monkeypatch.setattr(adapter, "TuringBoundary", fake_boundary)
    old_streams = (sys.stdout, sys.stderr)
    old_inheritable = (os.get_inheritable(1), os.get_inheritable(2))
    manifest = compile_row_tool(site_request(tmp_path))
    assert (sys.stdout, sys.stderr) == old_streams
    assert (os.get_inheritable(1), os.get_inheritable(2)) == old_inheritable
    work = tmp_path / "product" / "compiler-work"
    for name in ("stdout", "stderr"):
        path = work / f"{name}.log"
        contents = path.read_text()
        for origin in ("python", "fd", "child", "boundary import"):
            assert f"{origin} {name}" in contents
        record = next(item for item in manifest["artifacts"] if item["path"] == f"compiler-work/{name}.log")
        assert record["bytes"] == path.stat().st_size
        assert record["sha256"] == hashlib.sha256(path.read_bytes()).hexdigest()
    print("post-compile CLI output")
    assert "post-compile CLI output" not in (work / "stdout.log").read_text()


def test_site_diagnostic_failure_restores_streams_and_retains_traceback(tmp_path):
    import sys
    from tools.turing_row_tool_compiler import _site_compiler_diagnostics

    old_streams = (sys.stdout, sys.stderr)
    before = (os.fstat(1), os.fstat(2))
    with pytest.raises(RuntimeError, match="deliberate diagnostic failure"):
        with _site_compiler_diagnostics(tmp_path):
            print("failure stdout")
            print("failure stderr", file=sys.stderr)
            raise RuntimeError("deliberate diagnostic failure")
    assert (sys.stdout, sys.stderr) == old_streams
    after = (os.fstat(1), os.fstat(2))
    assert [(s.st_dev, s.st_ino, s.st_mode) for s in before] == [(s.st_dev, s.st_ino, s.st_mode) for s in after]
    assert "failure stdout" in (tmp_path / "compiler-work" / "stdout.log").read_text()
    error = (tmp_path / "compiler-work" / "stderr.log").read_text()
    assert "failure stderr" in error
    assert "Traceback" in error
    assert "RuntimeError: deliberate diagnostic failure" in error
    # A second job must get its own output rather than reusing closed handles.
    with _site_compiler_diagnostics(tmp_path / "second"):
        os.write(1, b"second fd output\n")
    assert "second fd output" in (tmp_path / "second" / "compiler-work" / "stdout.log").read_text()


def python_row_request(tmp_path: Path, columns) -> dict:
    (tmp_path / "beside.py").write_text("LIMIT = 3\n", encoding="utf-8")
    source = tmp_path / "counter.py"
    source.write_text("import json\nimport beside\nfrom pathlib import Path\n\ndef count(left, right):\n    return 1, left, 1\n", encoding="utf-8")
    return {"source_path": str(source), "row_entry": "count", "backend": "llvm", "output_dir": str(tmp_path / "product"),
            "extraction_contract": str(tmp_path / "sheet.yaml"), "tool_id": "chip.counter", "tool_name": "the counter",
            "python_row": {"module": "counter", "call_outs": "none"},
            "columns": [{"name": n, "role": r, "dtype": d, "shape": []} for n, r, d in columns]}


def test_a_python_row_submits_one_function_that_calls_its_callable_and_admits_what_its_module_imports(tmp_path):
    from tools import turing_row_tool_compiler as driver

    ports = [("left", "input", "float64"), ("right", "input", "float64"), ("total", "output", "float64"),
             ("left", "output", "float64"), ("full", "output", "uint8")]
    request = driver.RowToolRequest.from_mapping(python_row_request(tmp_path, ports))
    assert driver._submitted_source(request, "") == (
        "from counter import count\n\ndef row(left, right):\n    return count(left, right)\n")
    assert [name for name, _path in driver._python_row_sources("counter", request.source_path)] == ["counter", "beside"]
    # one name twice in one direction is still two columns that cannot be told apart
    with pytest.raises(ValueError, match="unique"):
        driver.RowToolRequest.from_mapping(python_row_request(tmp_path, [*ports, ("total", "output", "float64")]))


def test_a_python_row_names_every_file_of_the_compiler_that_took_part(tmp_path, monkeypatch):
    import sys
    from tools import turing_row_tool_compiler as driver

    turing = tmp_path / "turing root"
    pieces = SimpleNamespace(__file__=str(turing / "src" / "compiler" / "native_law_kernels.py"),
                             route_compiler_record=lambda: SimpleNamespace(modules=(("src.compiler.a", "src/compiler/a.py", "ab" * 32),)))
    monkeypatch.setitem(sys.modules, "src", SimpleNamespace(__path__=[]))
    monkeypatch.setitem(sys.modules, "src.compiler", SimpleNamespace(__path__=[], native_law_kernels=pieces))
    monkeypatch.setitem(sys.modules, "src.compiler.native_law_kernels", pieces)
    sheet = tmp_path / "sheet.yaml"
    sheet.write_text("rules: []\n", encoding="utf-8")
    driver._write_python_row_compiler(sheet, tmp_path)
    here = Path(driver.__file__).resolve()
    assert (tmp_path / "python-row-compiler.txt").read_text(encoding="utf-8").splitlines() == [
        f"{'ab' * 32} src.compiler.a {turing.resolve().as_posix()}/src/compiler/a.py",
        f"{driver._sha256(sheet)} sheet.yaml {sheet.as_posix()}",
        f"{driver._sha256(here)} {here.name} {here.as_posix()}",
    ]


def test_a_python_row_keeps_its_ports_where_the_program_has_other_dtypes_or_no_buffer(tmp_path):
    from tools import turing_row_tool_compiler as driver

    ports = [("left", "input", "f64"), ("right", "input", "f64"), ("total", "output", "f64"),
             ("left", "output", "f64"), ("full", "output", "uint8")]
    request = driver.RowToolRequest.from_mapping(python_row_request(tmp_path, ports))
    left, right, one = FakeValue(1), FakeValue(2), FakeValue(3, "int64")
    module = FakeModule({"row": FakeFunction("row", [left, right], {})})
    artifact = SimpleNamespace(name="counter", buffer_order=(1, 2, 3), buffer_dtypes=("double", "double", "i64"),
                               buffer_shapes=((), (), ()), extent_order=())
    _manifest, text = driver._buffer_abi(request, artifact, module, {"row": (one, left, one)}, "row")
    assert text.splitlines()[2:] == [
        'TOOL "chip.counter" "the counter"', 'ENTRY "counter"', 'EXTENT_DTYPE "i32"',
        'VALUE INPUT "%t1" "f64" 0', 'VALUE INPUT "%t2" "f64" 0', 'VALUE OUTPUT "%t3" "i64" 0',
        'VALUE OUTPUT "%t1.1" "f64" 0', 'VALUE OUTPUT "%t3.2" "i64" 0',
        'COLUMN "%t1" "left"', 'COLUMN "%t2" "right"', 'COLUMN "%t3" "total"', 'COLUMN "%t1.1" "left"', 'COLUMN "%t3.2" "full"',
        'PORT "%t3" "f64"', 'PASS "%t1.1" FROM "%t1"', 'PASS "%t3.2" FROM "%t3"', 'PORT "%t3.2" "u8"',
        'BUFFER "%t1"', 'BUFFER "%t2"', 'BUFFER "%t3"',
    ]


def bytes_row(tmp_path, ports, names, **artifact):
    """The descriptor's records, after its head, of a row whose program is described by ``names`` and ``artifact``."""
    from tools import turing_row_tool_compiler as driver

    data = python_row_request(tmp_path, ())
    data["columns"] = [{"name": n, "role": r, "dtype": d} | ({"rank": 1, "shape": None} if d == "bytes" else {"shape": []})
                       for n, r, d in ports]
    values, outputs = artifact.pop("values"), artifact.pop("outputs")
    function = FakeFunction("row", values, {})
    function.metadata = {"parameter_names": names}
    fields = {"name": "counter", "extent_order": ((names[0][1], "dim", 0),), "buffer_shapes": tuple(() for _ in artifact["buffer_order"])}
    request = driver.RowToolRequest.from_mapping(data)
    _manifest, text = driver._buffer_abi(request, SimpleNamespace(**fields | artifact), FakeModule({"row": function}), {"row": outputs}, "row")
    return request, text.splitlines()[5:]


def bytes_cell(value_id, name=None):
    value = FakeValue(value_id, "int64")
    value.accounting = {"program_abi_parameter": name}
    return value


def test_a_python_row_declares_its_bytes_and_gives_the_compiler_an_integer_for_each(tmp_path, monkeypatch):
    import sys
    from tools import turing_row_tool_compiler as driver

    ports = [("state", "input", "bytes"), ("add", "input", "float32"), ("state", "output", "bytes"), ("size", "output", "uint8")]
    data = python_row_request(tmp_path, ())
    data["columns"] = [{"name": n, "role": r, "dtype": d} | ({"rank": 1, "shape": None} if d == "bytes" else {"shape": []}) for n, r, d in ports]
    request = driver.RowToolRequest.from_mapping(data)
    assert driver._submitted_source(request, "") == (
        "from counter import count\n\ndef row(state: bytes, add: float) -> tuple[bytes, int]:\n    return count(state, add)\n")

    class Contract:
        def __init__(self, _sheet): pass
        def with_sources(self, _sources): return self
        def with_program_abi(self, abi): return abi
    monkeypatch.setitem(sys.modules, "src", SimpleNamespace(__path__=[]))
    monkeypatch.setitem(sys.modules, "src.compiler", SimpleNamespace(__path__=[]))
    monkeypatch.setitem(sys.modules, "src.compiler.extraction_contract", SimpleNamespace(ExtractionContract=Contract))
    assert driver._python_row_contract(request, tmp_path / "sheet.yaml", [], tmp_path)["values"] == [
        {"function": "row", "parameter": "state", "python_type": "builtins.bytes", "storage": "span", "dtype": "int64", "rank": 1},
        {"function": "row", "parameter": "add", "python_type": "builtins.float", "storage": "scalar", "dtype": "float32", "rank": 0}]
    data["columns"][0]["shape"] = [4]
    with pytest.raises(ValueError, match="number and bytes"):
        driver.RowToolRequest.from_mapping(data)


def test_a_bytes_result_in_the_programs_own_memory_is_owned_and_released(tmp_path):
    # the program takes the number first: a port is found by its name, not by its place
    ports = [("data", "input", "bytes"), ("by", "input", "int64"), ("out", "output", "bytes")]
    result = FakeValue(5, "ptr")
    _request, lines = bytes_row(
        tmp_path, ports, (("data", 1), ("by", 0)), values=[bytes_cell(1, "data"), bytes_cell(0), bytes_cell(3, "data")], outputs=(result,),
        buffer_order=(1, 0, 3, 5, 6, 7, 8), buffer_dtypes=("i64", "i64", "i64", "ptr", "i64", "i64", "ptr"),
        buffer_element_dtypes=("int64", "int64", "int64", "uintp", "int64", "int64", "uintp"),
        buffer_shapes=((), (), (1,), (), (1,), (), (1,)), buffer_ranks=(1, 0, 1, 1, 1, 0, 1),
        output_heap_sequences=((5, 6, 7, 8, "int64"),), release_entry_name="counter_release_owned_results")
    assert lines == [
        'VALUE INPUT "%t1" "i64" 1 ?', 'VALUE INPUT "%t0" "i64" 0', 'VALUE WORKSPACE "%t3" "i64" 1 1', 'VALUE WORKSPACE "%t6" "i64" 1 1',
        'VALUE WORKSPACE "%t7" "i64" 0', 'VALUE WORKSPACE "%t8" "u64" 1 1', 'VALUE OUTPUT "%t5" "i64" 1 ?',
        'COLUMN "%t1" "data"', 'COLUMN "%t0" "by"', 'COLUMN "%t5" "out"',
        'PORT "%t1" "bytes"', 'PORT "%t5" "bytes"', 'OWNED "%t5" LENGTH "%t6" CAPACITY "%t7"', 'RELEASE "counter_release_owned_results"',
        *(f'BUFFER "%t{i}"' for i in (1, 0, 3, 5, 6, 7, 8)), 'EXTENT "%t1" 0']


def test_a_bytes_result_has_the_room_of_an_input_and_says_how_much_it_uses(tmp_path):
    ports = [("data", "input", "bytes"), ("spare", "input", "float64"), ("out", "output", "bytes"), ("data", "output", "bytes")]
    given = dict(values=[bytes_cell(1, "data")], outputs=(FakeValue(5, "int64"), FakeValue(1, "int64")), buffer_order=(1, 5, 6),
                 buffer_dtypes=("i64", "i64", "i64"), buffer_shapes=((), (), (1,)), buffer_ranks=(1, 1, 1))
    _request, lines = bytes_row(tmp_path, ports, (("data", 1),), **given, output_capacity_sources=((5, 1),), output_length_sources=((5, 6),))
    assert lines == [
        'VALUE INPUT "%t1" "i64" 1 ?', 'VALUE INPUT "unused.spare" "f64" 0', 'VALUE WORKSPACE "%t6" "i64" 1 1', 'VALUE OUTPUT "%t5" "i64" 1 ?',
        'VALUE OUTPUT "%t1.1" "i64" 1 ?',
        'COLUMN "%t1" "data"', 'COLUMN "unused.spare" "spare"', 'COLUMN "%t5" "out"', 'COLUMN "%t1.1" "data"',
        'UNUSED "unused.spare"', 'PORT "%t1" "bytes"', 'PORT "%t5" "bytes"', 'LENGTH "%t5" FROM "%t6"', 'PASS "%t1.1" FROM "%t1"', 'PORT "%t1.1" "bytes"',
        'BUFFER "%t1"', 'BUFFER "%t5"', 'BUFFER "%t6"', 'EXTENT "%t1" 0', 'SHAPE "%t5" 0 FROM "%t1" 0']
    with pytest.raises(ProductError, match="no length the program states"):
        bytes_row(tmp_path, ports, (("data", 1),), **given)
    with pytest.raises(ProductError, match="no port of the row"):       # an input of the program no port of the row can give
        bytes_row(tmp_path, ports, (("data", 1),), **given | {"values": [bytes_cell(1, "data"), bytes_cell(9)]})

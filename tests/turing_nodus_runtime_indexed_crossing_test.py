"""Actual Nodus Vulkan rows from Turing's runtime indexed SSA products.

Run against products published by ``turing/tools/flux_spring_row_continuation.py
gpu-slice``. The generated row is compiled in a test-only module library;
the shader remains the compiler-published SPIR-V module.
"""

from pathlib import Path
import ctypes
import os
import subprocess
import sys
import tempfile
import time

import numpy as np

NODUS_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(NODUS_ROOT))
from nodus_graph import Graph, deploy_spirv_product_graph, pack_tensor_handle, unpack_tensor_handle


def exercise(manifest, cases):
    from nodus_graph import load_spirv_product

    product = load_spirv_product(manifest)
    feeds = tuple(port for port in product.ports if port.role == "feed")
    with tempfile.TemporaryDirectory(prefix="nodus_indexed_crossing_") as root:
        previous = Path.cwd()
        os.chdir(root)
        graph = Graph()
        loaded_id = None
        flow_end_id = None
        handles = []
        try:
            definition, product, report = deploy_spirv_product_graph(graph, manifest,
                stable_id=0x5A18, nodus_root=NODUS_ROOT, module_library_root=Path(root) / "modules")
            loaded_id = report["loaded_tool_id"]
            flow_end_id = report["flow_end_tool_id"]
            assert graph.definition() == definition
            start = graph.lib.nodus_headless_run_start
            start.argtypes, start.restype = (ctypes.c_void_p, ctypes.c_double), ctypes.c_int32
            stop = graph.lib.nodus_headless_run_stop
            stop.argtypes, stop.restype = (ctypes.c_void_p,), ctypes.c_int32
            ticks = graph.lib.nodus_headless_clock_ticks
            ticks.argtypes, ticks.restype = (ctypes.c_void_p,), ctypes.c_uint64
            for inputs, expected in cases:
                for port, data in zip(feeds, inputs, strict=True):
                    data = np.asarray(data)
                    dtype = 2 if data.dtype == np.float64 else 6
                    handle = graph.create_tensor(dtype, data.shape, data.tobytes())
                    handles.append(handle)
                    graph.push_bytes(port.name, pack_tensor_handle(handle))
                # The graph owns its clock. The test submits inputs, then
                # observes the output FIFO and the completed-turn counter.
                assert start(graph._handle, 2.0)
                payload = None
                deadline = time.monotonic() + 10.0
                try:
                    while time.monotonic() < deadline:
                        payload = graph.pull_bytes("output_0", 8)
                        if payload is not None or (expected is None and ticks(graph._handle) > 0):
                            break
                        time.sleep(0.02)
                    completed = ticks(graph._handle)
                finally:
                    assert stop(graph._handle)
                if expected is None:
                    if payload is None:
                        payload = graph.pull_bytes("output_0", 8)
                    assert completed > 0, "the scheduler did not complete the refusal turn"
                    assert payload is None, "invalid indexed request published a tensor"
                    print(product.launch.indexed.operation, "refusal left output FIFO empty", flush=True)
                    continue
                assert payload is not None, "indexed request returned no output"
                output = unpack_tensor_handle(payload)
                handles.append(output)
                assert graph.describe_tensor(output)["shape"] == expected.shape
                actual = np.frombuffer(graph.read_tensor(output), dtype=expected.dtype).reshape(expected.shape)
                np.testing.assert_array_equal(actual, expected)
                print(product.launch.indexed.operation, tuple(data.shape for data in inputs), expected.shape, "pass", flush=True)
        finally:
            for handle in reversed(tuple(dict.fromkeys(handles))):
                graph.destroy_tensor(handle)
            graph.close()
            if loaded_id is not None:
                graph.unload_plugin(loaded_id)
            if flow_end_id is not None:
                graph.unload_plugin(flow_end_id)
            os.chdir(previous)


def main():
    root = Path(sys.argv[1]).resolve()
    gather, = (root / "flux_gather").glob("*.spirv.json")
    scatter, = (root / "flux_scatter").glob("*.spirv.json")
    neighbor, = (root / "flux_neighbor_gather").glob("*.spirv.json")
    positions = np.arange(15, dtype=np.float64).reshape(5, 3) * 0.25
    selectors = np.array([3, -1, 0, 3], dtype=np.int64)
    exercise(gather, (((positions, selectors), positions[selectors]),
                      ((positions[:2, :2], np.array([1, 0], dtype=np.int64)), positions[:2, :2][[1, 0]]),
                      ((positions, np.empty(0, dtype=np.int64)), positions[:0]),
                      ((positions, np.array([5], dtype=np.int64)), None),
                      ((positions, np.array([1], dtype=np.int64)), positions[[1]])))
    neighbors = np.array([[0, 3, 4], [4, 4, 1]], dtype=np.int64)
    exercise(neighbor, (((positions, neighbors), positions[neighbors]),
                        ((positions[:, :2], neighbors[:1, :2]), positions[:, :2][neighbors[:1, :2]])))
    destination = np.arange(15, dtype=np.float64).reshape(5, 3)
    selectors = np.array([0, 3, 0, 0], dtype=np.int64)
    updates = np.arange(12, dtype=np.float64).reshape(4, 3) + 0.5
    axis = np.asarray(0, dtype=np.int64)
    expected = destination.copy()
    np.add.at(expected, selectors, updates)
    exercise(scatter, (((destination, selectors, updates, axis), expected),
                       ((destination, np.empty(0, dtype=np.int64), updates[:0], axis), destination),
                       ((destination, selectors, updates[:, :2], axis), None),
                       ((destination, selectors, updates, axis), expected)))
    print("runtime indexed Vulkan rows pass", flush=True)


if __name__ == "__main__":
    if "--worker" in sys.argv:
        main()
    else:
        result = subprocess.run([sys.executable, "-u", __file__, sys.argv[1], "--worker"],
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        print(result.stdout, end="", flush=True)
        print(result.stderr, file=sys.stderr, end="", flush=True)
        assert result.returncode == 0, result.returncode
        assert "indexed shader validation failed" in result.stderr
        assert "indexed update extent disagreement" in result.stderr

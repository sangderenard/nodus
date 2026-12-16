# Nodus

## ⛔ THE WORST THING CODE CAN DO HERE: DRIVE THE GRAPH AS A SUBROUTINE

**Never call `nodus_headless_step`, `nodus_headless_run_to_quiescence`, or any
other "advance the graph" call to get an answer back inside your own function.**

That is not scheduling. It runs the entire graph (every table, at every
depth, with a slice of step time handed to all of it) as a subroutine of one
caller, and blocks until it finishes, often in a loop "until the reply shows
up". It advances the world by extra ticks nobody scheduled. It lets a row
re-enter the graph that is running it. It has been found doing this in the
camera, the Phong worker, light controls, sheet motion, execution-mode
changes and more (`Turing/docs/AUDIT_SHELL_ENVELOPE_2026-12-16.md`).

The rule:
- **Nodus is never driven by its content.** Rows, tables, canvases, racks and
  boards never step any graph. A canvas row passing the tick it was given to
  the canvas it holds is the only nesting step, and it is the graph's own.
- **The shell is a shell.** It puts input on ports, takes output off ports,
  and presents frames. It does no simulation and never waits on the graph.
- **Request now, read later.** Publish the request on a port or edge and
  return. The reply arrives on the graph's own ticks; read it then. Until it
  arrives, show the last good state.
- A "loop until the reply arrives" around a step call is a defect to delete on
  sight, not a pattern to copy. Guard: `NODUS_STEP_GUARD=1` logs in-row steps,
  `=2` aborts.


Nodus is a C++20 graph editor and runtime. What began as a compact canvas/table ABI snapshot now includes graph execution, plugin and repository ingestion, headless access, tensor-backed edge data, portable kernel IR, and browser-facing inspection surfaces.

## Major surfaces

- `include/` and `src/`: canvas, table, graph-runtime, tool, memory-backend, and headless APIs and implementations.
- `src/common/tensors/`: handle-based tensor abstraction, backends, pooling, structured tensor mathematics, and k-path geometry/raster operations.
- `plugins/`: dynamically loaded tools and package examples.
- `module_library/`: graph-collapse/module tooling.
- `tools/`: native frontends and demos.
- `tests/`: C++ and Python regression coverage.
- `docs/`: focused design notes and integration contracts.

The shared library retains the historical name `canvas_tables`; do not infer from that name that the project is limited to canvas and table widgets.

## Build

```powershell
cmake -S . -B build
cmake --build build --config Release
```

Vcpkg is discovered through `VCPKG_ROOT`, `VCPKG_INSTALLATION_ROOT`, `vcpkg` on `PATH`, or common installation locations. CMake presets are also available. The working tree is under active development, so build targeted components before assuming a full-tree build is green.

## Run and integrate

- `python demo_canvas_tables.py --mode server --port 8000` runs the historical canvas/table demo.
- `nodus_headless_bridge.py` exposes the headless runtime to Python.
- [`docs/python_graph_api.md`](docs/python_graph_api.md) documents the typed,
  row-and-stack-aware `nodus_graph` interface and its explicit translation limits.
- [`docs/BUILD_YOUR_OWN_PLUGIN.md`](docs/BUILD_YOUR_OWN_PLUGIN.md) introduces the plugin boundary.
- [`docs/module_library_build.md`](docs/module_library_build.md) covers generated module tools.

Set `CANVAS_TABLES_LIB` to override shared-library discovery when needed.

## Cross-repository context

- [`../NODUS_PLUCK_HANDOFF.md`](../NODUS_PLUCK_HANDOFF.md): Nodus ↔ Pluck integration.
- [`../NODUS_TENSOR_CORE_EXTRACTION_HANDOFF.md`](../NODUS_TENSOR_CORE_EXTRACTION_HANDOFF.md): dated tensor-substrate extraction status.
- [`../research/README.md`](../research/README.md): Turing ↔ Nodus tensor and translation research. Its conclusions are orientation, not a substitute for checking current source.

## Historical note

The old description of Nodus as a “standalone snapshot of the canvas + table ABIs” describes its origin, not its present scope. `README_SCAFFOLD.md` preserves related early context.

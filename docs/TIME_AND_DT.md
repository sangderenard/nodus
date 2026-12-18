# Time in Nodus: the tick, dt, a system's own time, and the clock

**Read this before writing anything that has the word "time", "dt", "clock", "rate" or "slow" in it.**
Owner, 2026-12-18: "dt and the time are not the same things."

## The kinds of time

| Name | What it is | Who owns it | Who may change it |
|---|---|---|---|
| **The tick** | One step of the graph runtime. Nodus runs every table that is due, in its order, on its stack. | Nodus | Nobody. Nodus ticks. |
| **The tick's dt** (`ToolStackContext::dt`) | The seconds the caller of the top-level step said this step stands for (`nodus_headless_step(g, dt)`). A canvas row hands the same dt, unchanged, to the canvas it holds (`thread_manager.cpp`, `tctx.dt = req.dt`). | Whoever steps the top canvas | Nobody inside the graph. **No row, card, clock or machine scales, divides, accumulates or rewrites it.** |
| **A system's own time and its own dt** | A simulation keeps its own clock and steps by its own dt: the step its own stability and accuracy need. | That system | That system only. |
| **Wall time** | The real clock. | The operating system | — |
| **House clock time** | The game's time and each room's multiplier on it: how much of the house's attention a room gets. | The House Clock machine | The player, through the clock's controls. |

A system's own dt is not the tick's dt, and neither one is house clock time.

## Slowing a room down

When the clock slows a room, the work in that room happens **less often**. It does not happen with coarser steps, and
nothing waits or blocks:

- A simulation keeps its own dt, so each of its steps is the same step as before. It just takes fewer of them per
  second of wall time, and its own time falls behind the house's.
- Whatever consumes its output sees fewer results. Its FIFOs fill more slowly, and producers upstream of a slowed table
  find full FIFOs: **backpressure**. Readers keep showing the last good state until the next result arrives.
- Nothing "catches up" with a larger step, and nothing loops or waits for a result.

The purpose is to take load off the machine where nobody needs an answer right away.

## How it is done: a table's own Nodus settings

A table's timing is set only through Nodus's own per-table settings, never by changing the scheduler or the tick:

| Setting | API | Saved |
|---|---|---|
| Skip count: the table runs once every count + 1 ticks | `gp_canvas_set_module_exec_skip_count` / `nodus_headless_set_module_exec_skip_count` | yes (`MODULE_EXEC`) |
| Paused: the table does no work | `gp_canvas_set_module_paused` / `nodus_headless_set_module_paused` | yes (`MODULE_EXEC`) |
| Exec mode: sequential, pooled, slip or free | `gp_canvas_set_module_exec_mode` | yes (`MODULE_EXEC`) |

A row reaches its own table's settings through its canvas's hook port (`include/canvas_hook.h`, operations
`SetSkipCount` and `SetPaused`). Table `-1` in a request means the table that sent it.

## The timing card (`timing_gate`) and the clock on the ring

- **`timing_gate`** (a timing card) is the first row of the table it times, with the Break flow role. Its means:
  - **Skip count:** the contract's skip count becomes its table's own Nodus skip count.
  - **Pause:** the contract's pause holds the table at the gate. Only the gate runs, so the next contract still
    reaches it.
  - **Frequency gate,** for a system that keeps its own clock: the system's own time comes in on the card's `clock`
    port, and the table runs once per period of it. If that clock runs slower, the table runs less often, at the same
    step.
- **`ring_timing`** (the timing mezzanine over a machine's IBM card) hands each contract down its ribbon to the
  machine's timing cards. It keeps no time and reads no dt.
- **`ring_clock`** (the master clock's chip) sends contracts down the ring, addressed to a machine, only on change.
- The House Clock's controls are only proxies for these settings and their state: a room's multiplier becomes its
  cards' skip counts, pauses and frequency gates.
- A machine the clock never reached keeps its own settings: a quiet clock.

Tests: `tests/ring_clock_test.cpp`.

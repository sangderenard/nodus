# Timing is on loan

**Folded in, built and tested, 2026-12-25** (owner: "I do want the tuner material folded in now it's doing very well"). Before that
it was kept apart until it was shown. What follows says what it is meant to do. The proof asked for, in one table with the misses in it (`tests/edge_meter_test.cpp`):
counts that add up where the true numbers are known (taken, overwritten, waiting, no reader), and the cost with timing off, on
and off again, the two off runs matching.

Owner, 2026-12-25: the timing system is not to be on all the time, nor to change the timing of what it looks at; it is to
withdraw completely, and its looks are to be spaced out.

- **Lent, not kept.** A `MeterEdges` request, or a `TimingSnapshot` with `a = 1`, lends the timing for so many ticks. With
  nobody asking again it ends by itself, and the tables' clocks, the edge meter and its counters go with it.
  `nodus_headless_set_module_timing_enabled` is a call of its own: what it turns on, only it turns off.
- **Each canvas joins and leaves by itself**, before a tick of its own (`follow_loan`). None is stopped for it.
- **A look waits for nobody.** A canvas in the middle of a tick is asked to leave its reading at that tick's end
  (`leave_look`), and the answer goes out at a later boundary of the top. After 8 boundaries it goes with the last reading
  there is of that canvas; `TimingCanvas.monotonic_ns` says when it was read. Only one never read at all is missing
  (`timing_table_nested_unavailable`).
- **One exception.** After a graph was changed, what its fused rows stand for is asked of the rows themselves, once, and a
  busy canvas's workers wait for that.
- **Spaced unevenly.** The report's looks are at most as far apart as was asked for, unevenly, and further apart when they
  cost more than about a two-hundredth of the time. With nobody looking they grow rarer, up to 64 s.
- **What is left when it is off:** one load for each table's run, one for each publish, and one of the loan for each
  canvas's tick.

The host and graph can be active and shared throughout a timing loan. Other users and processes legitimately change
the measurements. Optional host and Nodus resource statistics can explain some of that variation. They belong to a
separate, switchable observation because collecting them has a cost of its own.

## The counts of a cable

`writes = reads + dropped + those waiting`, wherever somebody reads.

- `reads` are the packets the slowest reader took. One overwritten before that reader took it is in `dropped`, not here.
- Where nobody reads (`GP_META_FLAG_READERS` not set, `PathReading::unread`), nothing is taken and nothing waits.
- `occupancy_sum / (reads + dropped)` is how many ticks a packet lay there, whichever way it left.
- A cable whose queue is replaced goes on from its totals.

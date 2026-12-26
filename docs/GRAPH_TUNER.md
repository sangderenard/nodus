# The graph tuner

A Nodus instance that makes another Nodus graph cheaper to run. It copies the graph's state, tries settings on the copy,
and takes one to the running graph only when it is clearly better there, as a trial that undoes itself. The copy is the
petri dish, the running graph the patient. It changes how a graph runs, never what its rows compute.

On the default branch since 2026-12-25 (owner: "I do want the tuner material folded in now it's doing very well"). It has not yet
been near the house or a copy of it.

## A round

1. **Copy.** Between two ticks the running graph writes its file with its state. That is all the graph is asked for, besides
   one two-second look at its cables.
2. **Is the copy like it?** Every cable has to carry as many packets on the untouched copy as on the graph. If one does not,
   the copy is refused and nothing more is tried: what it shows would not hold.
3. **Bursts.** A candidate is one short run of the copy: a process of its own at idle priority wakes the saved state, sets
   the candidate, runs 8 ticks to settle and 36 that are measured, and ends. Between bursts nothing runs, for twice as long
   as the burst took: a third of the time at most.
4. **Search.** Every candidate is measured between two readings of the best so far. A state is the new best after at least
   three pairs, well clear of the readings' own noise. Four groups of states are bred apart; worse ones are let in now and
   then (temperature), what was learnt long ago counts for less (decay), and a group that gets nowhere starts again. When
   the two readings around a candidate differ more than twofold the machine stood still, and that pair is measured again.
5. **Shed.** What the best state does not need is taken back out of it, in a quarter of the search's time at most.
6. **Eight more pairs** against the untouched graph say what it is worth, sixteen when eight cannot settle it. Under 5 %, or under three times its own doubt,
   the graph is left alone.
7. **Is the result as good?** A graph whose answers depend on time brings a check of its own. The sound network is listened
   to on the copy, with and without the change.
8. **The patient.** Four turns without and with the change on the running graph. A trial undoes itself after so many ticks
   even if the tuner is gone. It has to be better in all four and as good by the same check.

## What it goes by

Cost = (milliseconds a tick + a tenth of the milliseconds of table work, on any thread) / freshness.

- **Freshness** of an end of the graph is 1 while its results are no later than is due, then what was due over how late they
  are. It has **two contracts**, one in ticks and one in milliseconds, each kept or broken by itself; the worse one counts.
  Unless one is given, a result is due by the time the next one comes.
- A graph that no longer keeps its clock stays fresh in ticks and goes stale in time.
- A cable that carries fewer packets, refuses or overwrites more, or a table that starves: the state is out, whatever it saves.

## What it can turn

| setting | on the copy | the standing row on a running graph |
|---|---|---|
| a table's run mode: with the tick, on one thread, on its own | yes | yes |
| how often a table on its own runs, or what it follows | yes | yes |
| ticks a table skips | yes | yes |
| packets a table takes in one run | yes | no, its record does not name it |
| threads that share a canvas's tick | yes | no, the same |
| copies of a table that keeps nothing | not built | not built |
| which way a packet goes at a junction | not built | not built |
| rows fused into one | the house's own fuser, apart from this | the same |

## Which table the graph waits for

`pulls` in `tests/clone_tuner.h` holds one table at a time up on the copy, by a known time in every run, and says what the
tick loses of it: 1 is a table the whole graph waits for, 0 one that nobody does. How busy a table is does not say that.

## Where its parts are

- The search and the score: `module_library/source/tools/house/graph_solver.h`. No threads, files or clocks in it.
- The standing instance: `tools/graph_solve` lays the solver row and its link as a small canvas; `--stand` keeps it searching
  again when a tick comes to cost something else, `--yield` makes it wait for traffic, `--save` writes the canvas for the
  native host. It works **on the running graph itself**.
- The petri dish: `tests/clone_tuner.h` (copy, bursts, refusal, self-undoing turns). **It is in the test programs, not yet in
  the instance.**
- Settings go in as one change with one undo: `include/graph_policy.h`.

## What it cannot say

- A gain on the copy is a sign and not a promise: the copy runs beside the graph, at idle priority, in short bursts.
- It does not know what a graph is for. Without a check of its own, a graph's results are only known to be as many and as
  fresh, not as good.
- A state holds for the machine and the load it was found on.

## What it has done so far (2026-12-25, one computer of 24 processors, built on `0bcee92`)

**A real job.** Three voices in open space, three microphones, demixed by tensor rows: 165 tables, 657 cables. In 416 s and
82 bursts it found one setting, 4 threads to a tick where every processor shared it. On the running graph, four turns: a
tick 6.91 to 4.61 ms (33.2 % +- 1.2), 82 % less table work on the copy, the voices as clean, no gaps, no later. An earlier
search, before threads were a thing it could turn, found nothing and left the graph alone.

**Mock networks, each made to mislead it.** Live, four turns each; the twelve small ones side by side, crowd by itself.

| network | cost saved, copy | tick shorter, live | results later by |
|---|---|---|---|
| line | 76 % | 90 % | 2.0 ms |
| decoy | 80 % | 90 % | 8.9 ms |
| late join | 81 % | 90 % | 1.9 ms |
| loop | 78 % | 81 % | 0.3 ms |
| newest only | 72 % | 78 % | 15.4 ms |
| nobody reads | 65 % | 84 % | 7.8 ms |
| rare control | 61 % | 70 % | 3.6 ms |
| bursts | 36 % | 34 % | 0.1 ms |
| two lines | 60 % | 79 % | 3.7 ms |
| long chain | 48 % | 82 % | 36.1 ms |
| crowd, three runs | 34, 36, 30 % | 63, 61, 49 % | 4.9, 4.4, 8.7 ms |
| nothing to gain | left alone | | |
| lost packets | copy refused | | |

The copy's column is the whole cost, the live one the tick alone, so the two are not the same measure.

**Misses on the way there.** The round before, crowd was missed: 23 % and better in three turns of four. A stall of the
machine had outweighed every other pair. After the first repair one run in three was still left alone, undecided; more
pairs settle that. The repairs were made on crowd and tried on crowd.

**Networks it had not met.** Three more, committed before any search ran on them, three runs each, the tuner unchanged. Nine
of nine, better in every live turn: wild (one station as uneven as chance) 75, 91, 78 %, later by 2 to 6 ms; two speeds (a
quick and a slow line that meet) 81, 82, 82 %, later by 5 to 12 ms; loop in a loop 86, 87, 88 %, not later. They were made by
the same hand as the others, of the same stations: a graph somebody else made is a harder test.

**What it cannot do yet was worth more.** The sound network's 165 tables are few programs laid many times over, for each output,
pair and microphone, with nothing causal between them. Stacked by hand into the rows of one tensor they are 68 tables and 174
cables, the voices as clean: 7.16 to 2.10 ms a tick (means of three). On that the tuner found 4 threads again, live 2.01 to
1.77 ms (11.9 % +- 2.5). To find what can be stacked by itself would be its first move that changes the graph.

**What the shorter ticks are.** In the mock networks mostly work moved off the tick, not work saved. The sound network's is
work saved.

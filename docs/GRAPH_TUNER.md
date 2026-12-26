# The graph tuner

A Nodus canvas instance whose whole work is to make another Nodus graph cheaper to run. It dials that graph, or is dialled by
it, asks for its full kit, lays the kit in a child instance of its own, tunes the child, sends its findings back and shuts the
child down. It changes how a graph runs, never what its rows compute.

The owner, 2026-12-25: "the tuner is a nodus canvas instance, and it can connect or be connected to, and when it connects it asks
for the full kit, assembles the thing in a child instance of itself, and then optimizes that, and sends findings back to the
optimizee and shuts down the test"; and "the tuning should also technically ask the tunee to pause for a while, which we should
allow the game to let itself hold for optimization".

Merged the night after ("I do want the tuner material folded in now it's doing very well"). It has not yet been near the house.

## Letting a graph be tuned

One row on one link (`nodus.tune.offer`, laid by `nodus_headless_offer_tuning`; the contract is `include/graph_tuning.h`). Without
it nothing is let in. A native host does it when it is started, one of the first two and the third:

    --open-link tuner:tuning:<port>:<key file>            it is dialled by the tuner
    --keep-link tuner:<ws, wss or udp-dialer>:<host>:<port>:tuning:<key file>            it dials the tuner
    --offer-tuning tuner:<never, asked or program>:<keep or report>:<longest hold, seconds>:<folder>

- **Holding still.** While the child works the graph may stand still, so that the two do not measure one another. `never`: it is
  not made to, and the child works a third of the time at most. `asked`: whenever the tuner asks. `program`: when the program in the
  graph says so, U8 1 or 0 on the canvas port `tuner.may_hold`; a game gives its word when nobody is playing, and takes it back when
  somebody comes. `tuner.held` says when it stands and when it goes on. A hold lasts a few seconds and is asked for again: a tuner
  that dies leaves nothing standing. Links go on, so does whatever has the word. A save lets the graph go on first.
- **Keeping.** With `report` what is found is only told. With `keep` a setting that proved better stays, if the tuner was started
  with `--keep` too.
- **The findings** come out of the canvas port `tuner.findings` as text and stay with the row, also in the saved canvas
  (`nodus_headless_tuning_findings`): the answer, what it is worth on the graph and in the child, and the settings by table.
- What the tuner cannot do is anything else. Every request is looked at: readings, settings of how tables run and only on trial,
  the kit, the hold, the findings. The kit carries the graph's state and its built rows: the link's key goes only to a tuner that may
  have them.

## Running the tuner

    nodus_graph_solve --nodus-root=<checkout> --module-library-root=<library> --out=<folder> --keep
                      --keep-link=<ws, wss or udp-dialer>:<host>:<port>:tuning:<key file>       or --open-link=tuning:<port>:<key file>

`--save=<canvas>` writes the tuner itself as a canvas for the native host; `--stand` keeps it searching again when a tick comes to cost
something else; `--no-hold` does not ask the graph to stand still. It exits 0 when it has an answer, also when that is to leave the
graph alone. Row libraries stay in `<folder>/child/rows` under their hash, so a second visit only fetches what changed. A graph on
another processor or system is refused: its rows would not run here, and other timings would say nothing about it. The kit's
rows are programs and the child runs them: tune graphs you would run yourself.

- A graph that runs flat out, with no clock of its own, is refused: the child carries fewer packets a second than it does. Give
  both sides a rate (`--rate` here is the graph's ticks a second).
- The rows of the tuner are compiled at its first run in a new library folder. It says nothing meanwhile; 90 seconds were seen.
- The program needs the core's `.lib` files beside it, not only its DLLs, to compile them.

## Tuning as a graph starts

For a start-up that has the graph tuned before its tables are fused and compiled:

1. Start the graph with `--offer-tuning tuner:asked:keep:<seconds>:<folder>`. Which side opens the link is free. If the graph
   opens it, start the graph first; the tuner then dials.
2. Start `nodus_graph_solve ... --keep --minutes=<search> --within=<whole visit>` from whatever starts the graph.
3. **Wait for the tuner's process to end.** That is the one sign that always comes: 0 it came to an answer, 1 it did not. The port
   `tuner.findings` says what the answer was, but says nothing when the tuner could not start or was cut off.
4. Go on in either case. After 0 the graph has what was kept. After 1 it has the settings it started with: at once, or, if
   it was cut off in a live turn, when that trial runs out, which is after 1200 ticks at most. Fusing is refused until then.

`--minutes` bounds the search, not the rest: the kit, the first look, the check and the live turns come to it. `--within` bounds all of
it. Tried: with nobody to link to and `--within=0.3` it ended with 1 after 30 seconds; cut off after 1.2 minutes in the middle
of its search, the graph had its own settings, delivered as before, and no child was left. A whole visit with `--minutes=5` took
3 to 4 minutes on most of the mock networks. The house has not been measured.

## A round

1. **A look, then the kit.** One two-second look at the running graph's cables and tables. Then the kit: the state, written between
   two ticks, and the row libraries, a megabyte at a time.
2. **Is the child like it?** Every cable has to carry as many packets in the untouched child as in the graph. If one does not,
   the child is refused and nothing more is tried: what it shows would not hold.
3. **Bursts.** A candidate is one short run of the child, a process of its own at idle priority: it wakes the saved state, sets
   the candidate, runs 8 ticks to settle and 36 that are measured, and stands still. The rest after a burst is twice its length,
   or a tenth of it while the graph is held.
4. **Search.** Every candidate is measured between two readings of the best so far. A state is the new best after at least
   three pairs, well clear of the readings' own noise. Four groups of states are bred apart; worse ones are let in now and
   then (temperature), what was learnt long ago counts for less (decay), and a group that gets nowhere starts again. When
   the two readings around a candidate differ more than twofold the machine stood still, and that pair is measured again.
5. **Shed.** What the best state does not need is taken back out of it, in a quarter of the search's time at most.
6. **Eight more pairs** against the untouched graph say what it is worth, sixteen when eight cannot settle it. Under 5 %, or under three times its own doubt,
   the graph is left alone.
7. **Is the result as good?** A graph whose answers depend on time brings a check of its own. The sound network is listened
   to on the copy, with and without the change. This is done by the test programs; the instance has no such check yet.
8. **The patient.** Four turns without and with the change on the running graph. A trial undoes itself after so many ticks
   even if the tuner is gone. It has to be better in all four, by at least 5 % of its cost, and to save at least a hundredth of the
   time from one tick to the next: a graph with next to nothing to do is left alone. A window in which somebody else had the edge
   meter begin again counts only a part of the packets, and is thrown away. How late results are is judged against the graph
   before any trial. A trial can leave packets lying that a table taking one a run never catches up with; when that is seen,
   every table takes all that waits for it for one window, and the tuner looks once more before it leaves. One that is
   killed in the middle of a trial cannot do that.

## What it goes by

Cost = (milliseconds a tick + a tenth of the milliseconds of table work, on any thread) / freshness.

- **How long a packet waits** is looked at as a tick ends and as the next one starts: a table that runs on its own often writes
  just after the tick's end, and what it writes lies there until the next.
- **Freshness** of an end of the graph is 1 while its results are no later than is due, then what was due over how late they
  are. It has **two contracts**, one in ticks and one in milliseconds, each kept or broken by itself; the worse one counts.
  Unless one is given, a result is due by the time the next one comes. An end that got only a few packets counts little.
- A graph that no longer keeps its clock stays fresh in ticks and goes stale in time.
- A cable that carries fewer packets, refuses or overwrites more, or a table that starves: the state is out, whatever it saves.

## What it can turn

| setting | in a child | with `--direct` |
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
- The tuner: `module_library/source/tools/house/graph_solver.cpp` is its row, with the round; `tools/graph_solve` lays that row and
  its link as a small canvas, and is its child too (`--child`). `--direct` is the older way, every state tried on the running graph
  over its policy port; the players' waits and the model still need it.
- The graph's side: `module_library/source/tools/tune_offer.cpp` (what is let in), `src/headless/nodus_headless_tuning.inl` (the
  kit and the hold), `tests/graph_tuning_test.cpp` (that it holds).
- The trials: `tests/mock_network_test.cpp`; `solve:<nodus_graph_solve>` starts the real program beside a live graph.
  `tests/clone_tuner.h` is the same round inside one test program, with checks of a graph's own results.
- Settings go in as one change with one undo: `include/graph_policy.h`.

## What it cannot say

- A gain on the copy is a sign and not a promise: the copy runs beside the graph, at idle priority, in short bursts.
- It does not know what a graph is for. Without a check of its own, a graph's results are only known to be as many and as
  fresh, not as good.
- A state holds for the machine and the load it was found on.

## What it has done so far (2026-12-25, one computer of 24 processors)

**Mock networks, each made to mislead it,** through the real program over a real link: some dial it and some are dialled, some
hold still and some may not. Live, four turns each, four networks side by side, two minutes to search; crowd by itself, four minutes.

| network | child | tick shorter, live | results later by | delivered | what came of it |
|---|---|---|---|---|---|
| line | 82 % | 80.2 % | 7.71 ms | 100 % | kept |
| decoy | 84 % | 87.1 % | 5.19 ms | 100 % | kept |
| late join | 38 % | 69.0 % | 31.22 ms | 100 % | kept |
| loop | 81 % | 73.5 % | -9.48 ms | 100 % | kept |
| newest only | 67 % | 60.1 % | 15.81 ms | 102 % | kept |
| nobody reads | 78 % | 73.8 % | -0.01 ms | 100 % | kept |
| rare control | 71 % | 61.1 % | 6.19 ms | 100 % | kept |
| bursts | 57 % | 70.0 % | -0.73 ms | 99 % | kept |
| two lines | 72 % | 64.7 % | 5.67 ms | 100 % | kept |
| long chain | 65 % | 75.7 % | -0.07 ms | 100 % | kept |
| loop in a loop | 80 % | 88.3 % | -10.15 ms | 100 % | kept |
| wild | 83 % | 91.8 % | 10.33 ms | 100 % | kept |
| two speeds |  |  |  |  | only told, as asked |
| crowd |  |  |  |  | only told, as asked |
| nothing to gain |  |  |  |  | left alone |
| lost packets |  |  |  |  | child refused |

The child's column is the whole cost, the live one the tick alone, so the two are not the same measure. Crowd ran in the round before
the last one, which was the same but for how a change that may not be kept is taken back.

"Two speeds" and crowd were of those that only want to be told: proved in four live turns, told, and left as they were.

**What is left to luck.** A table that runs once for every packet never catches up with packets that waited as it was switched:
in several rounds of the same code the long chain came out 0 to 50 ms later, late join 11 to 31. The tuner measures that and
counts it, and still keeps what is cheaper all the same. Where results have to come sooner, give the end a due date.

"Nothing to gain" was tuned in earlier rounds: about 0.1 ms of a 16.7 ms tick. The rule that a hundredth of the time has to be saved
was made after that was seen, so it is no proof of it.

**Its end.** Killed in the middle of its work, it left a graph that ran on unharmed and no child behind. Saved as a canvas and
started in the native host, it did the same work. `--direct` works too: bursts, 43 % shorter, 1.4 ms later.

**A real job, by the round before this one** and not yet by the tuner as it is now (`tests/clone_tuner.h`). Three voices in open space, three microphones, demixed by
tensor rows: 165 tables, 657 cables. In 416 s and 82 bursts it found one setting, 4 threads to a tick where every processor shared
it. On the running graph, four turns: a tick 6.91 to 4.61 ms (33.2 % +- 1.2), 82 % less table work on the copy, the voices as
clean, no gaps, no later.

**Misses on the way there.** The edge meter looked only as a tick ended, so the long chain's results came 132 ms later and the
tuner believed 40. The tuner's own link counted as an end that was always on time, and the live turns went by the tick alone,
against windows a trial had already spoilt: "nobody reads" was kept 137 ms late. All three are mended, and both networks
were run again after it. A round earlier, crowd was missed: 23 % and better in three turns of four. A stall of the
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

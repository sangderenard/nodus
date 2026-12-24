# Twin duty: sharing work between an instance and its copy

Status 2026-12-24: design, with the first piece being built (the standing rule and the twin kit). Nothing here is
specific to any one graph: it is kits, links and row ports.

## What a twin is

A table carried whole to another instance and laid there (`nodus_headless_plant_canvas_kit`, a carried kit at stage
`kKitLaid`) is a **twin**: every table under it now exists on both instances, under the same place. A place names a
table by identity where it has one (`@<identity>`), so a table here and its twin there answer to the same text.

Each table of a twin has a **duty**: `here`, `there` or `both`. An instance's **mask** is the set of the twin's tables
that run on it. The two masks together must hold every table at least once.

## The standing rule

A twin that has just been laid stands stopped on the other instance: every table under it that holds no canvas is
paused, and the tables that hold canvases go on handing their tick down, which costs almost nothing. All duty is
`here`. (Before this rule a laid twin ran everything it had, on its own, as a second world nobody read.)

## Duty by isolation: the twin kit

Moving a group of the twin's tables to `there` is a kit with nothing to build: a **twin kit**. Its plan names the twin,
the group's places under it, the rows' saved state as it is here at that moment, and one port for each cable that
crosses the group's boundary.

- Laid there: the twin's own cable at each boundary end is unplugged, the end is cabled to the port's root, the rows
  take the state that came, and the group's tables are started. Nothing is compiled and no table is added.
- Handed over here: exactly a kit's hand-over. The supply to the group is pinched, its cables are let empty, the
  boundary ends move to the roots, the group's tables stop.
- Taken back or lifted: the same steps backwards on both sides. Lifted there, the roots are unplugged, the twin's own
  cables plugged again and the group stopped.

So the mask is not a new record: an instance's mask is the twin minus the groups of its handed twin kits, and the
other instance's is those groups. The graph reading says each table's duty so both views can show it.

What crosses is whatever crossed the group's boundary before, on the link's roots. A group whose boundary carries
little is the one to move, which is what the group finder (`graph_cluster.h`) looks for.

## Duty by doubling: split and join

`both` is for work that comes in items and gives the same answer wherever it runs. The work shift row
(`work_shift.cpp`) already does this for a stretch of one table's rows against a row worker: it proves the far side
with items run on both, then sends an item away when the wait here would be longer (route 1), keeps order, and runs
here whatever does not come back.

With a twin the far side is already laid, so the same rule applies at a group's ports instead of inside a table: a
twin kit that is laid and **not** handed over (the group runs on both sides), a splitter on each input end that sends
an item to the group here or to the root, and a joiner on each output end that gives the answers out in the order the
items came. The shift's proof decides whether a group may be doubled at all: a group whose answers differ (it keeps
state from item to item, or is not deterministic) is not doubled. Such groups would need the two sides brought to the
same state at key frames; that is not designed here.

## The coordinator

One row on each instance's top canvas, on the hub's coordination cable. It reads both sides' readings (they already
cross the hub), and it changes duty only by the requests above (make a twin kit, hand it over, take it back), so every
step it takes is a kit on the graph page and can be undone by hand.

First rules, deterministic:
- a group across whose boundary nothing passed, and which took next to no time, over several readings: `there`
  (the instance that is not serving players keeps it);
- a group whose input cable stands full while its twin's instance has time to spare: `both`, if it proves;
- anything else: as it is.

The rules are the part a learned policy replaces later (the shadow GNN that is to drive load balancing). The requests
stay.

## Not designed yet

- Bringing two diverged copies of a stateful group to one state (key frames).
- More than two instances holding the same twin.
- What a table with effects outside the graph (a socket, a file, a window) declares about itself, so that it is never
  run twice. Until rows declare that, a group is moved or doubled only on measured evidence: no time taken and no
  traffic for `there`, agreeing answers for `both`.

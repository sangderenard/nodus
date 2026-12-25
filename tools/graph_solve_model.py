"""The graph model (module_library/source/tools/house/graph_model.py) over records on disk.

graph_solve_model.py <record.jsonl>... [--steps=300] [--nets=4] [--propose=0 --out=<folder>]

It is judged on states it never saw, beside a plain linear fit on how many tables have each setting: a network that does
not beat that has not earned its place, and with --propose it then proposes nothing. The states proposed are written as
the solver's own --start files.
"""
import json
import math
from pathlib import Path
import random
import sys

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "module_library" / "source" / "tools" / "house"))
from graph_model import Graph, Net, agree, evolve, off_by, together  # noqa: E402

options = dict(a[2:].split("=", 1) for a in sys.argv[1:] if a.startswith("--") and "=" in a)
files = [a for a in sys.argv[1:] if not a.startswith("--")]
steps, nets, propose = int(options.get("steps", 300)), int(options.get("nets", 4)), int(options.get("propose", 0))
g, felt = None, set()
for name in files:
    if g and g.runs[-1]:
        g.runs.append([])
    for line in open(name):
        if not line.endswith("\n"):
            break
        x = json.loads(line)
        if x["kind"] == "graph":
            if g and not g.same(x):
                raise SystemExit(f"{name} is of another graph")
            g = g or Graph(x)
        elif x["kind"] == "route":
            g.route |= set(x["tables"])
        elif x["kind"] == "window" and "us" in x:
            g.runs[-1].append(x)
    felt.add(any(w.get("response", 0) > 0 for w in g.runs[-1]))
if len(felt) > 1:
    raise SystemExit("a record scored by players and one that is not cannot be learned together")
if not g or not g.settle():
    raise SystemExit("too little was recorded")


def train(part, count, say):
    made = []
    for k in range(count):
        net, rng = Net(g, k + 1), random.Random(k)
        for _ in range(steps):
            loss = net.learn(rng.sample(part, min(8, len(part))))
            if not math.isfinite(loss):
                raise SystemExit("the training came apart")
        made.append(net)
        if say:
            print(f"net {k + 1}: loss {loss:.3f}", flush=True)
    return made


print(f"{sum(map(len, g.runs))} windows, {len(g.states)} states, {sum(s['ok'] for s in g.states):.0f} of them sound, {g.n} tables", flush=True)
mixed = g.states[:]
random.Random(0).shuffle(mixed)
fifth, earned = max(3, len(mixed) // 5), True
for name, part, test in (("tried last", g.states[:-fifth], g.states[-fifth:]), ("at random", mixed[:-fifth], mixed[-fifth:])):
    f, y = [s["f"] for s in test], np.array([s["y"] for s in test])
    told, doubt, ok = together(train(part, nets, False), f)
    line = g.plain_fit(part, f)
    good = np.array([s["ok"] for s in test]) > .5
    print(f"{name}, {len(test)} states never seen: network order {agree(told, y):.2f}, off by {off_by(told, y):.1f}%; "
          f"counts order {agree(line, y):.2f}, off by {off_by(line, y):.1f}%; delivery told right {100 * np.mean((ok > 0) == good):.0f}% "
          f"(the commoner always: {100 * max(good.mean(), 1 - good.mean()):.0f}%)", flush=True)
    earned &= agree(told, y) > agree(line, y) and off_by(told, y) < off_by(line, y)
print("The network " + ("beats the plain fit." if earned else "does not beat the plain fit: it is not used."), flush=True)

if propose and earned:
    out = Path(options["out"])
    out.mkdir(parents=True, exist_ok=True)
    for k, state in enumerate(evolve(g, train(g.states, nets, True), random.Random(0), 12, 48)[:propose]):
        lines = [f"{g.tables[t][0]} {g.tables[t][1]} {mode} {skip} {clock} {g.tables[t][2]}" for t, mode, skip, clock in state]
        (out / f"proposed-{k + 1}.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")
        print(f"proposed-{k + 1}.txt: {len(state)} tables")

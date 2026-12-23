"""A graph network trained on what the graph solver recorded, to say which states of run settings are worth trying next.

graph_solve_model.py <record.jsonl>... [--steps=300] [--nets=4] [--propose=0 --out=<folder>]

One node per table; messages go along the paths and between a table and those in the canvases it holds, both ways. What it
learns from is what each window measured: every table's own time and the state's score against the untouched graph's
around it (what players feel, when some are on: input to camera and time between frames), and whether everything was
still delivered. The recipe is the published one for tuning a graph's settings from
few trials: a loss on the order of states, not only their scores (TpuGraphs, arXiv 2308.13490), several networks whose
disagreement is the doubt, and an evolving population the networks look at before any trial is spent (NPENAS, arXiv
2003.12857). The trial still decides.

It is judged on states it never saw, beside a plain linear fit on how many tables have each setting: a network that does
not beat that has not earned its place, and with --propose it then proposes nothing. The states proposed are written as
the solver's own --start files.

Layers, tape and optimizer are Turing's abstract_nn (C:/dev/Powershell/turing, or TURING_ROOT).
"""
import gc
import json
import math
import os
from collections import defaultdict
from pathlib import Path
import random
import sys
import time

import numpy as np

sys.path.insert(0, os.environ.get("TURING_ROOT", str(Path(__file__).resolve().parents[2] / "turing")))
from src.common.tensors.abstraction import AbstractTensor as AT  # noqa: E402
from src.common.tensors.abstract_nn.core import Linear  # noqa: E402
from src.common.tensors.abstract_nn.optimizer import Adam  # noqa: E402
from src.common.tensors.abstract_nn.utils import set_seed  # noqa: E402
from src.common.tensors.autograd import GradTape, autograd  # noqa: E402

options = dict(a[2:].split("=", 1) for a in sys.argv[1:] if a.startswith("--") and "=" in a)
files = [a for a in sys.argv[1:] if not a.startswith("--")]
steps, nets, propose = int(options.get("steps", 300)), int(options.get("nets", 4)), int(options.get("propose", 0))
LEAVE, FRAME = -2, 16667
MODES = 4
random.seed(0)
np.random.seed(0)

# ---- the record --------------------------------------------------------------------------------------------------------
graph, runs, on_route, felt = None, [], set(), set()
for name in files:
    windows = []
    for line in open(name):
        if not line.endswith("\n"):
            break
        x = json.loads(line)
        if x["kind"] == "graph":
            if graph and [t[:3] for t in x["tables"]] != [t[:3] for t in graph["tables"]]:
                raise SystemExit(f"{name} is of another graph")
            graph = graph or x
        elif x["kind"] == "route":
            on_route |= set(x["tables"])
        elif x["kind"] == "window" and "us" in x:
            windows.append(x)
    runs.append(windows)
    felt.add(any(w.get("response", 0) > 0 for w in windows))
if len(felt) > 1:
    raise SystemExit("a record scored by players and one that is not cannot be learned together")
T, P = graph["tables"], graph["paths"]
n = len(T)
plain = [w for r in runs for w in r if not w["state"]]
base_us = np.median([w["us"] for w in plain], 0)
base_reads = np.median([np.array(w["reads"]) / w["ticks"] for w in plain], 0)

states = {}
for windows in runs:
    untouched = [(k, w["cost"]) for k, w in enumerate(windows) if not w["state"]]
    # A reference reading of the best says how the machine was doing as well: each is set against the reference readings
    # of the same state, those against the untouched ones.
    held = defaultdict(list)
    for k, w in enumerate(windows):
        if w["state"] and w["phase"] in ("reference", "finish"):
            held[json.dumps(w["state"])].append((k, w["cost"]))
    usual = np.median([c for _, c in untouched])
    level = {key: np.median([c for _, c in v]) for key, v in held.items()}
    now = sorted([(k, math.log(c / usual)) for k, c in untouched] +
                 [(k, math.log(c / level[key])) for key, v in held.items() for k, c in v])
    at = np.array([k for k, _ in now])
    drift = np.array([d for _, d in now])
    for k, w in enumerate(windows):
        if not w["state"]:
            continue
        near = np.argsort(np.abs(at - k))[:5]
        s = states.setdefault(json.dumps(w["state"]), dict(state=w["state"], y=[], us=[], ok=[]))
        s["y"].append(math.log(w["cost"] / usual) - np.median(drift[near]))
        s["us"].append(np.log1p(w["us"]) - np.median(drift[near]))
        s["ok"].append(w["sound"])


def features(state):
    f = np.zeros((n, MODES + 5), np.float32)
    for t, mode, skip, clock in state:
        if mode >= 0:
            f[t, mode] = 1
            if mode == 3:
                period = FRAME if clock == 1 else max(clock, 0)
                f[t, MODES + 0] = clock == 1
                f[t, MODES + 1] = clock == 0
                f[t, MODES + 2] = math.log(period / FRAME) / 4 if period else 0
        if skip > 0:
            f[t, MODES + 3] = 1
            f[t, MODES + 4] = math.log2(1 + skip) / 3
    return f


all_states = []
for s in states.values():
    all_states.append(dict(state=s["state"], f=features(s["state"]), y=float(np.median(s["y"])),
                           us=(np.median(s["us"], 0) - np.log1p(base_us)).astype(np.float32), ok=float(np.mean(s["ok"]) >= .5)))

# ---- the graph ---------------------------------------------------------------------------------------------------------
along, hold = np.zeros((n, n), np.float32), np.zeros((n, n), np.float32)
for (a, b, *_), r in zip(P, base_reads):
    along[b, a] += 1 + math.log1p(r)
members, place = defaultdict(list), {}
for i, t in enumerate(T):
    members[t[0]].append(i)
    place[t[2]] = i
for canvas, inside in members.items():
    votes = defaultdict(int)
    for m in inside:   # the table that holds a canvas names the beginning of its tables' names
        name = T[m][2]
        while "/" in name:
            name = name.rsplit("/", 1)[0]
            if name in place and T[place[name]][0] != canvas:
                votes[place[name]] += 1
                break
    if votes:
        hold[inside, max(votes, key=votes.get)] = 1
share = lambda m: m / np.maximum(m.sum(1, keepdims=True), 1)
like = AT.get_tensor(np.zeros((1, 1), np.float32))
RELATIONS = [AT.get_tensor(share(m).astype(np.float32)) for m in (along, along.T, hold, hold.T)]
fixed = np.stack([np.log1p(base_us) / 6, np.log1p(along.sum(1)) / 3, np.log1p(along.sum(0)) / 3, hold.sum(0) > 0,
                  [t[4] == 0 for t in T], [t[4] == 3 for t in T],
                  [i in on_route for i in range(n)]], 1).astype(np.float32)
weight = np.where(hold.sum(0) > 0, 0, base_us).astype(np.float32)      # a holder's time is its tables' again
weight /= weight.sum()
seen_weight = np.sqrt(weight / weight.mean()).astype(np.float32)


# ---- a network ---------------------------------------------------------------------------------------------------------
class Net:
    WIDE, LAYERS = 24, 3

    def __init__(self, seed):
        set_seed(seed)
        width = fixed.shape[1] + MODES + 5
        make = lambda i, o, bias=True: Linear(i, o, like=like, bias=bias, init="xavier")
        self.parts = {"in": make(width, self.WIDE), "us": make(self.WIDE, 1), "cost": make(2 * self.WIDE, 1), "ok": make(2 * self.WIDE, 1)}
        for layer in range(self.LAYERS):
            self.parts[f"self{layer}"] = make(self.WIDE, self.WIDE)
            for r in range(len(RELATIONS)):
                self.parts[f"m{layer}{r}"] = make(self.WIDE, self.WIDE, False)
        self.slots = [p for part in self.parts.values() for p in part.parameters()]
        self.adam = Adam(self.slots, lr=3e-3)
        self.kept = [t for t in gc.get_objects() if isinstance(t, AT)]   # the network and what it reads; no step's own

    def __call__(self, some):
        """Each state's tables' times against untouched (logarithms), its score, and whether all is delivered (a logit)."""
        b, w = len(some), self.WIDE
        x = np.stack([np.concatenate([fixed, f], 1) for f in some], 1).reshape(n * b, -1)       # table, state
        h = self.parts["in"].forward(AT.get_tensor(x)).tanh()
        for layer in range(self.LAYERS):
            m = self.parts[f"self{layer}"].forward(h)
            for r, relation in enumerate(RELATIONS):
                m = m + self.parts[f"m{layer}{r}"].forward((relation @ h.reshape(n, b * w)).reshape(n * b, w))
            h = h + m.tanh()
        us = self.parts["us"].forward(h).reshape(n, b)
        wide = h.reshape(n, b * w)
        pooled = AT.cat([(MEAN @ wide).reshape(b, w), (HEAVY @ wide).reshape(b, w)], dim=1)
        # The score begins as the tables' times taken together and is corrected from there.
        cost = (HEAVY @ us.exp()).log().reshape(b, 1) + self.parts["cost"].forward(pooled)
        return us, cost, self.parts["ok"].forward(pooled)

    def learn(self, some):
        b = len(some)
        us, cost, ok = self([s["f"] for s in some])
        d = us - AT.get_tensor(np.stack([s["us"] for s in some], 1))
        y = np.array([s["y"] for s in some], np.float32).reshape(b, 1)
        good = np.array([s["ok"] for s in some], np.float32).reshape(b, 1)
        off = cost - AT.get_tensor(y)
        loss = (off * off).sum() * (1 / b) + .3 * (SEEN @ (d * d)).sum() * (1 / b)
        loss = loss + .3 * ((ok * AT.get_tensor(1 - 2 * good)).exp() + 1.).log().sum() * (1 / b)
        if b > 1:   # the order of every two whose scores differ by more than chance
            left, right = np.array([(i, j) for i in range(b) for j in range(b) if y[i, 0] < y[j, 0] - .04] or [(0, 0)]).T
            pick = np.zeros((len(left), b), np.float32)
            pick[np.arange(len(left)), left] += 1
            pick[np.arange(len(left)), right] -= 1
            loss = loss + .5 * ((8. * (AT.get_tensor(pick) @ cost)).exp() + 1.).log().sum() * (1 / len(left))
        grads = autograd.grad(loss, self.slots, allow_unused=True)
        with autograd.no_grad():
            for p, new in zip(self.slots, self.adam.step(self.slots, grads)):
                AT.copyto(p, new)
            loss = float(loss.item())
        self.fresh()
        return loss

    def fresh(self):
        """A tape of its own for the next step: a tape holds every tensor it saw for as long as it lives."""
        autograd.tape = GradTape()
        for t in self.kept:
            autograd.tape.create_tensor_node(t)

    def tell(self, some):
        out = [[], []]
        for k in range(0, len(some), 16):
            with autograd.no_grad():
                _, cost, ok = self(some[k:k + 16])
            for into, t in zip(out, (cost, ok)):
                into.extend(np.asarray(t.tolist(), float).reshape(-1))
        return np.array(out[0]), np.array(out[1])


MEAN = AT.get_tensor(np.full((1, n), 1 / n, np.float32))
HEAVY = AT.get_tensor(weight.reshape(1, n))
SEEN = AT.get_tensor((seen_weight / seen_weight.sum()).reshape(1, n))


def train(part, count, say):
    made, began = [], time.time()
    for k in range(count):
        net = Net(k + 1)
        rng = random.Random(k)
        for step in range(steps):
            loss = net.learn(rng.sample(part, min(8, len(part))))
            if not math.isfinite(loss):
                raise SystemExit("the training came apart")
        made.append(net)
        if say:
            print(f"net {k + 1}: loss {loss:.3f}, {time.time() - began:.0f} s", flush=True)
    return made


def together(made, some):
    told = [net.tell(some) for net in made]
    cost = np.array([t[0] for t in told])
    return cost.mean(0), cost.std(0), np.array([t[1] for t in told]).mean(0)


def counts(f):
    return np.concatenate([f.mean(0), (f * weight[:, None]).sum(0), [1]])


def order(v):
    return np.argsort(np.argsort(v))


def agree(told, true):
    return float(np.corrcoef(order(told), order(true))[0, 1]) if len(true) > 2 else 0.


def plain_fit(part, some):
    x = np.array([counts(s["f"]) for s in part])
    fit = np.linalg.solve(x.T @ x + .01 * np.eye(x.shape[1]), x.T @ np.array([s["y"] for s in part]))
    return np.array([counts(f) @ fit for f in some])


# ---- judged on what it never saw: the states tried last, as in use, and a fifth at random ------------------------------
print(f"{sum(map(len, runs))} windows, {len(all_states)} states, {sum(s['ok'] for s in all_states):.0f} of them sound, {n} tables", flush=True)
mixed = all_states[:]
random.shuffle(mixed)
fifth = max(3, len(mixed) // 5)
earned = True
for name, part, test in (("tried last", all_states[:-fifth], all_states[-fifth:]), ("at random", mixed[:-fifth], mixed[-fifth:])):
    made = train(part, nets, False)
    f, y = [s["f"] for s in test], np.array([s["y"] for s in test])
    told, doubt, ok = together(made, f)
    line = plain_fit(part, f)
    miss = lambda v: 100 * (math.exp(np.median(np.abs(v - y))) - 1)
    good = np.array([s["ok"] for s in test]) > .5
    print(f"{name}, {len(test)} states never seen: network order {agree(told, y):.2f}, off by {miss(told):.1f}%; "
          f"counts order {agree(line, y):.2f}, off by {miss(line):.1f}%; delivery told right {100 * np.mean((ok > 0) == good):.0f}% "
          f"(the commoner always: {100 * max(good.mean(), 1 - good.mean()):.0f}%)", flush=True)
    earned &= agree(told, y) > agree(line, y) and miss(told) < miss(line)
print("The network " + ("beats the plain fit." if earned else "does not beat the plain fit: it is not used."), flush=True)

# ---- the states worth a trial ------------------------------------------------------------------------------------------
if propose and earned:
    made = train(all_states, nets, True)
    near = defaultdict(list)
    for a, b, *_ in P:
        near[a].append(b)
        near[b].append(a)
    choice = np.sqrt(np.maximum(weight, 0) + 1e-6)
    choice[[i for i, t in enumerate(T) if t[0] == 0]] = 0
    choice /= choice.sum()
    slow = {t[0] for s in all_states if s["ok"] for t in s["state"] if t[2] > 0 or (t[1] == 3 and t[3] > FRAME)}  # was slowed and delivered
    known = {json.dumps(s["state"]) for s in all_states}
    people = [{t[0]: tuple(t[1:]) for t in s["state"]} for s in sorted(all_states, key=lambda s: s["y"]) if s["ok"]][:24]

    def child():
        one = dict(random.choice(people))
        if random.random() < .5:
            other = random.choice(people)
            for t in np.random.choice(n, 24, p=choice):
                for u in [t, *near[t]]:
                    one.pop(u, None)
                    if u in other:
                        one[u] = other[u]
        for _ in range(random.randint(1, 4)):
            start = int(np.random.choice(n, p=choice))
            kind = random.choice(["give", "pooled", "frame", "delay", "line"])
            for t in {start, *random.sample(near[start], min(len(near[start]), random.randint(0, 3)))}:
                if choice[t] == 0:
                    continue
                if kind == "give":
                    one.pop(t, None)
                elif kind == "delay":
                    was = one.get(t, (3, 0, 1))
                    period = was[2] if was[0] == 3 and was[2] > 1 else FRAME
                    one[t] = (3, 0, int(min(max(period * math.exp(random.gauss(0, 1)), 200), 1e6 if t in slow else FRAME)))
                else:
                    one[t] = dict(pooled=(1, 0, LEAVE), frame=(3, 0, 1), line=(0, 0, LEAVE))[kind]
        return one

    as_state = lambda one: [[int(t), *map(int, v)] for t, v in sorted(one.items())]
    for generation in range(12):
        young = [child() for _ in range(48)]
        crowd = people + young
        told, doubt, ok = together(made, [features(as_state(one)) for one in crowd])
        worth = told - .5 * doubt + .3 * np.log1p(np.exp(-ok))     # fast or not well known, and likely to deliver
        people = [crowd[k] for k in np.argsort(worth)[:24]]
    out = Path(options["out"])
    out.mkdir(parents=True, exist_ok=True)
    told, doubt, ok = together(made, [features(as_state(one)) for one in people])
    written = 0
    for one, cost, d in zip(people, told, doubt):
        state = as_state(one)
        if json.dumps(state) in known or written >= propose:
            continue
        written += 1
        with open(out / f"propose-{written}.txt", "w", newline="\n") as f:
            for t, *v in state:
                f.write(" ".join(map(str, [T[t][0], T[t][1], *v, T[t][2]])) + "\n")
        print(f"propose-{written}: {len(state)} set, told {100 * (math.exp(cost) - 1):+.0f}% of the untouched score, doubt {100 * d:.0f}%")

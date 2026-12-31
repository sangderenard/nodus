"""A graph network that learns another graph from what the graph solver records of it, and says which settings to try.

As a row (graph_model.pyrow) it takes the solver's record a line at a time, learns a little after each, and answers now
and then with a state worth a trial ("table mode skip clock;..."), else with nothing. tools/graph_solve_model.py runs the
same model over records on disk.

One node per table; messages go along the paths and between a table and those in the canvases it holds, both ways. What it
learns from is what each window measured: every table's own time, the state's score against the untouched graph's around
it, and whether everything was still delivered. The recipe is the published one for tuning a graph's settings from few
trials: a loss on the order of states, not only their scores (TpuGraphs, arXiv 2308.13490), several networks whose
disagreement is the doubt, and an evolving population the networks look at before any trial is spent (NPENAS, arXiv
2003.12857). The trial still decides.

It is judged on a fifth of the states, which it never learns from, beside a plain linear fit on how many tables have each
setting: until it orders them better than that it suggests nothing.

Layers, tape and optimizer are Turing's abstract_nn (the turing checkout beside this one, or TURING_ROOT).
"""
import gc
import json
import math
import os
import random
import sys
import time
import zlib
from collections import defaultdict
from pathlib import Path

import numpy as np

_beside = [p / "turing" for p in Path(__file__).resolve().parents if (p / "turing" / "src" / "common" / "tensors").is_dir()]
sys.path.insert(0, os.environ.get("TURING_ROOT") or (str(_beside[0]) if _beside else ""))
from src.common.tensors.abstraction import AbstractTensor as AT  # noqa: E402
from src.common.tensors.abstract_nn.core import Linear  # noqa: E402
from src.common.tensors.abstract_nn.optimizer import Adam  # noqa: E402
from src.common.tensors.abstract_nn.utils import set_seed  # noqa: E402
from src.common.tensors.autograd import GradTape, autograd  # noqa: E402

LEAVE, FRAME, MODES = -2, 16667, 4
SETTINGS = MODES + 5


def key_of(state):
    return json.dumps(state, separators=(",", ":"))


def order(v):
    return np.argsort(np.argsort(v))


def agree(told, true):
    return float(np.corrcoef(order(told), order(true))[0, 1]) if len(true) > 2 else 0.


class Graph:
    """The graph, what it does untouched, and every state measured, against the untouched readings around it."""

    def __init__(self, x):
        self.tables, self.paths = x["tables"], x["paths"]
        self.n = len(self.tables)
        self.route = set()
        self.runs = [[]]                    # windows, a list for each record they came from
        self.states = []
        members, place = defaultdict(list), {}
        for i, t in enumerate(self.tables):
            members[t[0]].append(i)
            place[t[2]] = i
        self.hold = np.zeros((self.n, self.n), np.float32)
        for canvas, inside in members.items():
            votes = defaultdict(int)
            for m in inside:   # the table that holds a canvas names the beginning of its tables' names
                name = self.tables[m][2]
                while "/" in name:
                    name = name.rsplit("/", 1)[0]
                    if name in place and self.tables[place[name]][0] != canvas:
                        votes[place[name]] += 1
                        break
            if votes:
                self.hold[inside, max(votes, key=votes.get)] = 1
        self.near = defaultdict(list)
        for a, b, *_ in self.paths:
            self.near[a].append(b)
            self.near[b].append(a)

    def same(self, x):
        return [t[:3] for t in x["tables"]] == [t[:3] for t in self.tables]

    def features(self, state):
        f = np.zeros((self.n, SETTINGS), np.float32)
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

    def settle(self):
        """What the windows say together. False until the untouched graph has been seen a few times."""
        plain = [w for r in self.runs for w in r if not w["state"]]
        if len(plain) < 5:
            return False
        base_us = np.median([w["us"] for w in plain[-60:]], 0)
        reads = np.median([np.array(w["reads"]) / w["ticks"] for w in plain[-60:]], 0)
        along = np.zeros((self.n, self.n), np.float32)
        for (a, b, *_), r in zip(self.paths, reads):
            along[b, a] += 1 + math.log1p(r)
        share = lambda m: (m / np.maximum(m.sum(1, keepdims=True), 1)).astype(np.float32)
        self.relations = [AT.get_tensor(share(m)) for m in (along, along.T, self.hold, self.hold.T)]
        self.fixed = np.stack([np.log1p(base_us) / 6, np.log1p(along.sum(1)) / 3, np.log1p(along.sum(0)) / 3, self.hold.sum(0) > 0,
                               [t[4] == 0 for t in self.tables], [t[4] == 3 for t in self.tables],
                               [i in self.route for i in range(self.n)]], 1).astype(np.float32)
        weight = np.where(self.hold.sum(0) > 0, 0, base_us).astype(np.float32)      # a holder's time is its tables' again
        self.weight = weight / max(weight.sum(), 1e-9)
        seen = np.sqrt(self.weight / self.weight.mean()).astype(np.float32)
        self.MEAN = AT.get_tensor(np.full((1, self.n), 1 / self.n, np.float32))
        self.HEAVY = AT.get_tensor(self.weight.reshape(1, self.n))
        self.SEEN = AT.get_tensor((seen / seen.sum()).reshape(1, self.n))
        states = {}
        for windows in self.runs:
            untouched = [(k, w["cost"]) for k, w in enumerate(windows) if not w["state"]]
            if not untouched:
                continue
            # A reference reading of the best says how the machine was doing as well: each is set against the reference
            # readings of the same state, those against the untouched ones.
            held = defaultdict(list)
            for k, w in enumerate(windows):
                if w["state"] and w["phase"] in ("reference", "finish"):
                    held[key_of(w["state"])].append((k, w["cost"]))
            usual = np.median([c for _, c in untouched])
            level = {key: np.median([c for _, c in v]) for key, v in held.items()}
            now = sorted([(k, math.log(c / usual)) for k, c in untouched] +
                         [(k, math.log(c / level[key])) for key, v in held.items() for k, c in v])
            at, drift = np.array([k for k, _ in now]), np.array([d for _, d in now])
            for k, w in enumerate(windows):
                if not w["state"]:
                    continue
                close = np.median(drift[np.argsort(np.abs(at - k))[:5]])
                s = states.setdefault(key_of(w["state"]), dict(state=w["state"], y=[], us=[], ok=[]))
                s["y"].append(math.log(w["cost"] / usual) - close)
                s["us"].append(np.log1p(w["us"]) - close)
                s["ok"].append(w["sound"])
        self.states = [dict(state=s["state"], key=key, f=self.features(s["state"]), y=float(np.median(s["y"])),
                            us=(np.median(s["us"], 0) - np.log1p(base_us)).astype(np.float32), ok=float(np.mean(s["ok"]) >= .5))
                       for key, s in states.items()]
        return True

    # ---- the plain fit the networks have to beat -------------------------------------------------------------------
    def counts(self, f):
        return np.concatenate([f.mean(0), (f * self.weight[:, None]).sum(0), [1]])

    def plain_fit(self, part, some):
        x = np.array([self.counts(s["f"]) for s in part])
        fit = np.linalg.solve(x.T @ x + .01 * np.eye(x.shape[1]), x.T @ np.array([s["y"] for s in part]))
        return np.array([self.counts(f) @ fit for f in some])


class Net:
    WIDE, LAYERS = 24, 3

    def __init__(self, g, seed):
        set_seed(seed)
        self.g = g
        like = AT.get_tensor(np.zeros((1, 1), np.float32))
        make = lambda i, o, bias=True: Linear(i, o, like=like, bias=bias, init="xavier")
        self.parts = {"in": make(g.fixed.shape[1] + SETTINGS, self.WIDE), "us": make(self.WIDE, 1), "cost": make(2 * self.WIDE, 1),
                      "ok": make(2 * self.WIDE, 1)}
        for layer in range(self.LAYERS):
            self.parts[f"self{layer}"] = make(self.WIDE, self.WIDE)
            for r in range(4):
                self.parts[f"m{layer}{r}"] = make(self.WIDE, self.WIDE, False)
        self.slots = [p for part in self.parts.values() for p in part.parameters()]
        self.adam = Adam(self.slots, lr=3e-3)

    def __call__(self, some):
        """Each state's tables' times against untouched (logarithms), its score, and whether all is delivered (a logit)."""
        g, b, w = self.g, len(some), self.WIDE
        x = np.stack([np.concatenate([g.fixed, f], 1) for f in some], 1).reshape(g.n * b, -1)       # table, state
        h = self.parts["in"].forward(AT.get_tensor(x)).tanh()
        for layer in range(self.LAYERS):
            m = self.parts[f"self{layer}"].forward(h)
            for r, relation in enumerate(g.relations):
                m = m + self.parts[f"m{layer}{r}"].forward((relation @ h.reshape(g.n, b * w)).reshape(g.n * b, w))
            h = h + m.tanh()
        us = self.parts["us"].forward(h).reshape(g.n, b)
        wide = h.reshape(g.n, b * w)
        pooled = AT.cat([(g.MEAN @ wide).reshape(b, w), (g.HEAVY @ wide).reshape(b, w)], dim=1)
        # The score begins as the tables' times taken together and is corrected from there.
        cost = (g.HEAVY @ us.exp()).log().reshape(b, 1) + self.parts["cost"].forward(pooled)
        return us, cost, self.parts["ok"].forward(pooled)

    def learn(self, some):
        self.fresh()
        b = len(some)
        us, cost, ok = self([s["f"] for s in some])
        d = us - AT.get_tensor(np.stack([s["us"] for s in some], 1))
        y = np.array([s["y"] for s in some], np.float32).reshape(b, 1)
        good = np.array([s["ok"] for s in some], np.float32).reshape(b, 1)
        off = cost - AT.get_tensor(y)
        loss = (off * off).sum() * (1 / b) + .3 * (self.g.SEEN @ (d * d)).sum() * (1 / b)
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
        return loss

    def fresh(self):
        """A tape of its own for each step: a tape holds every tensor it saw for as long as it lives."""
        autograd.tape = GradTape()
        for t in (*self.slots, *self.g.relations, self.g.MEAN, self.g.HEAVY, self.g.SEEN):
            autograd.tape.create_tensor_node(t)

    def tell(self, some):
        out = [[], []]
        for k in range(0, len(some), 16):
            with autograd.no_grad():
                _, cost, ok = self(some[k:k + 16])
            for into, t in zip(out, (cost, ok)):
                into.extend(np.asarray(t.tolist(), float).reshape(-1))
        return np.array(out[0]), np.array(out[1])


def together(nets, some):
    told = [net.tell(some) for net in nets]
    cost = np.array([t[0] for t in told])
    return cost.mean(0), cost.std(0), np.array([t[1] for t in told]).mean(0)


def off_by(told, y):
    return 100 * (math.exp(np.median(np.abs(told - y))) - 1)


def evolve(g, nets, rng, generations=8, young=32):
    """States the networks think fast or do not know well, and likely to deliver: the best first."""
    choice = np.sqrt(np.maximum(g.weight, 0) + 1e-6)
    choice[[i for i, t in enumerate(g.tables) if t[0] == 0]] = 0
    choice /= choice.sum()
    slow = {t[0] for s in g.states if s["ok"] for t in s["state"] if t[2] > 0 or (t[1] == 3 and t[3] > FRAME)}  # was slowed and delivered
    known = {s["key"] for s in g.states}
    people = [{t[0]: tuple(t[1:]) for t in s["state"]} for s in sorted(g.states, key=lambda s: s["y"]) if s["ok"]][:24] or [{}]
    pick = lambda k=None: rng.choices(range(g.n), choice, k=k or 1)

    def child():
        one = dict(rng.choice(people))
        if rng.random() < .5:
            other = rng.choice(people)
            for t in pick(24):
                for u in [t, *g.near[t]]:
                    one.pop(u, None)
                    if u in other:
                        one[u] = other[u]
        for _ in range(rng.randint(1, 4)):
            start = pick()[0]
            kind = rng.choice(["give", "pooled", "frame", "delay", "line"])
            for t in {start, *rng.sample(g.near[start], min(len(g.near[start]), rng.randint(0, 3)))}:
                if choice[t] == 0:
                    continue
                if kind == "give":
                    one.pop(t, None)
                elif kind == "delay":
                    was = one.get(t, (3, 0, 1))
                    period = was[2] if was[0] == 3 and was[2] > 1 else FRAME
                    one[t] = (3, 0, int(min(max(period * math.exp(rng.gauss(0, 1)), 200), 1e6 if t in slow else FRAME)))
                else:
                    one[t] = dict(pooled=(1, 0, LEAVE), frame=(3, 0, 1), line=(0, 0, LEAVE))[kind]
        return one

    as_state = lambda one: [[int(t), *map(int, v)] for t, v in sorted(one.items())]
    for _ in range(generations):
        crowd = people + [child() for _ in range(young)]
        told, doubt, ok = together(nets, [g.features(as_state(one)) for one in crowd])
        worth = told - .5 * doubt + .3 * np.log1p(np.exp(-ok))
        rank = np.argsort(worth)
        people = [crowd[k] for k in rank[:24]]
    out = [as_state(one) for one in people]
    return [s for s in out if s and key_of(s) not in known]


class Mind:
    """The row's own: it hears the record, learns a little each time, and suggests once it has earned it."""
    NETS, EACH, REMEMBERED, JUDGED, SUGGESTED = 3, 1.0, 1500, 20, 6     # networks; seconds of learning a window; windows; windows between two judgements and two suggestions

    def __init__(self):
        self.graph, self.nets, self.heard, self.earned, self.steps = None, [], 0, False, 0
        self.rng = random.Random(1)

    def hear(self, line):
        x = json.loads(line)
        kind = x.get("kind")
        if kind == "graph" and not (self.graph and self.graph.same(x)):
            self.graph, self.nets, self.heard, self.earned, self.steps = Graph(x), [], 0, False, 0
            self.say(f"hears a graph of {self.graph.n} tables and {len(self.graph.paths)} paths")
        elif kind == "graph" or kind == "again":
            if self.graph and self.graph.runs[-1]:
                self.graph.runs.append([])
        elif kind == "route" and self.graph:
            self.graph.route |= set(x["tables"])
        elif kind in ("best", "result", "kept", "end", "gives way"):
            self.say(line[:300])
        if kind != "window" or "us" not in x or not self.graph:
            return ""
        g = self.graph
        g.runs[-1].append(x)
        while sum(map(len, g.runs)) > self.REMEMBERED:
            g.runs[0].pop(0)
            if not g.runs[0] and len(g.runs) > 1:
                g.runs.pop(0)
        self.heard += 1
        if x["phase"] == "watch":
            return ""
        if self.heard % 5 == 0 or not g.states:
            g.settle()
        held = [s for s in g.states if zlib.crc32(s["key"].encode()) % 5 == 0]
        part = [s for s in g.states if zlib.crc32(s["key"].encode()) % 5]
        if len(part) < 12:
            return ""
        if not self.nets:
            self.nets = [Net(g, k + 1) for k in range(self.NETS)]
        until = time.monotonic() + self.EACH
        while time.monotonic() < until:
            self.nets[self.steps % self.NETS].learn(self.rng.sample(part, min(8, len(part))))
            self.steps += 1
        if self.heard % self.JUDGED == 0 and len(held) >= 8 and self.steps >= 30 * self.NETS:
            y = np.array([s["y"] for s in held])
            told, line = together(self.nets, [s["f"] for s in held])[0], g.plain_fit(part, [s["f"] for s in held])
            self.earned = agree(told, y) > max(.2, agree(line, y))
            self.say(f"{len(g.states)} states, {self.steps} steps: orders {len(held)} it never saw {agree(told, y):.2f}, the plain fit "
                     f"{agree(line, y):.2f}; {'suggests' if self.earned else 'keeps quiet'}")
            gc.collect()
        if self.earned and self.heard % self.SUGGESTED == 0:
            for state in evolve(g, self.nets, self.rng):
                return ";".join(" ".join(map(str, t)) for t in state)
        return ""

    @staticmethod
    def say(text):
        print("[graph model] " + text, file=sys.stderr, flush=True)


_mind = Mind()


def think(record):
    try:
        return _mind.hear(bytes(record).decode("utf-8", "replace")).encode() if record else b""
    except Exception as e:   # a line it cannot use costs that line
        Mind.say(f"could not use a line: {type(e).__name__}: {e}")
        return b""

"""The running graph's edges and tables, for looking at from the playing page, or by itself for any Nodus graph:

    house_graph.py --report=<its graph report> --policy-port=<its page port> [--port=8794]

A graph has the port once ``nodus_house_load --policy-port[=first]`` has added it to the saved canvas, and writes a report
when its host is told to (run_canvas.py --graph-report, HOUSE_RUN_GRAPH for the native hosts).

The house's graph report is the source: its page is served as the viewer, and its live window's entry as the data. A
viewer's requests keep the edge meter on through the loopback graph policy port (canvas_hook.h MeterEdges); when they
stop, the lease runs out in the house by itself. A path's contract can be changed only from this machine, or from
anywhere when the gateway was started with --graph-edit; a change is on trial until its author keeps it.
"""
from __future__ import annotations

import gzip
import hashlib
import json
from pathlib import Path
import secrets
import socket
import struct
import sys
import threading
import time
from urllib.parse import parse_qs

POLICY_PORT = 18830
METER_EDGES = 13
WINDOW = "live page"
LEASE_TICKS = 900      # about 15 s at the house's rate, and as much again as the readings are apart
EVERY = (1, 300)       # seconds between readings a viewer may ask for
USUAL = 2
RENEW_SECONDS = 5.0
BEGIN, END = b"const PAGES=[];\n// pages begin\n", b"// pages end\n"


SET_GRAPH_POLICY = 12
LEAVE = -2
CURRENT, APPLY, CONFIRM, REVERT, BUILT = range(5)
TRIAL_TICKS = 900      # about 15 s: an edit nobody keeps is undone by the house
FIELDS = {"keep": (0, 1 << 20), "on_change": (0, 1), "empty": (0, 5), "plugged": (0, 1), "length": (1, 65536)}
TABLE_FIELDS = {"mode": (-1, 3), "skip": (0, 1_000_000), "paused": (0, 1), "clock": (-(1 << 31), 10_000_000), "guard": (0, 1 << 20), "batch": (0, 1 << 20), "level": (0, 64), "budget": (0, 2_000_000_000), "workers": (0, 1024)}   # graph_policy.h Table
REFUSALS = {0: "malformed", -1: "the graph has changed; look again", -2: "out of range", -3: "conflicts with another setting",
            -4: "another edit is on trial", -5: "nothing is on trial any more", -6: "the house could not apply it"}


PORT_TURN = threading.Lock()   # the house's port serves one client at a time


class PolicyPort:
    """One exchange with the root canvas's hook port: every request of it on one connection. It opens by asking for the
    present settings, which changes nothing, so only that is repeated when the port was still letting go of another."""
    def __init__(self, port=None, attempts=8):
        self.port, self.attempts = port or POLICY_PORT, attempts

    def __enter__(self):
        PORT_TURN.acquire()
        try:
            for attempt in range(self.attempts):
                try:
                    self.connection = socket.create_connection(("127.0.0.1", self.port), timeout=5)
                    self.connection.sendall(struct.pack("<II8Q", 0x31434E4E, 5, 1, self.port, 2, 0, 0, 0, 0, 0))
                    self.status, self.topology = self.policy(CURRENT)
                    return self
                except OSError:
                    self.close()
                    if attempt + 1 == self.attempts:
                        raise
                    time.sleep(0.1)
        except BaseException:
            PORT_TURN.release()
            raise

    def __exit__(self, *_):
        self.close()
        PORT_TURN.release()

    def close(self):
        connection, self.connection = getattr(self, "connection", None), None
        if connection:
            connection.close()

    def read(self, size):
        received = b""
        while len(received) < size:
            part = self.connection.recv(size - len(received))
            if not part:
                raise ConnectionError("graph policy port closed")
            received += part
        return received

    def ask(self, op, text=b"", data=b"", a=0, b=0):
        """(status, value, what follows the result)."""
        tag = secrets.randbits(62)
        request = struct.pack("<IIIIQiiiiII", 0x314B484E, 1, op, len(text), tag, -1, -1, a, b, len(data), 0) + text + data
        self.connection.sendall(struct.pack("<Q", len(request)) + request)
        while True:
            reply = self.read(struct.unpack("<Q", self.read(8))[0])
            if len(reply) >= 24 and struct.unpack_from("<IIQ", reply) == (0x3152484E, op, tag):
                return (*struct.unpack_from("<ii", reply, 16), reply[24:])

    def policy(self, command, topology=0, paths=(), trial=0, tables=()):
        """A graph_policy.h request: (status, topology). `current` and `built` also refresh `tables`, {(canvas, module):
        settings}, and `paths`, {(canvas, index): settings}."""
        record = struct.pack("<IIIIQII", 0x3150474E, 5, command, trial, topology, len(tables), len(paths))
        record += b"".join(struct.pack("<11i", *each) for each in tables) + b"".join(struct.pack("<7i", *each) for each in paths)
        _, _, rest = self.ask(SET_GRAPH_POLICY, data=record)
        if len(rest) < 64:
            raise ConnectionError("the house gave no receipt")
        receipt = struct.unpack_from("<IIiiQ", rest)
        if command in (CURRENT, BUILT) and len(rest) >= 96:
            tables, paths = struct.unpack_from("<II", rest, 88)
            end = 96 + 44 * tables
            self.tables = {(c, m): dict(zip(TABLE_FIELDS, values)) for c, m, *values in struct.iter_unpack("<11i", rest[96:end])}
            self.paths = {(c, i): dict(zip(FIELDS, values)) for c, i, *values in struct.iter_unpack("<7i", rest[end:end + 28 * paths])}
        return receipt[2], receipt[4]


def renew_meter(every=USUAL):
    """Ask the house to go on listening to every edge, with a reading each `every` seconds; returns the paths it listens to."""
    with PolicyPort() as port:
        status, value, _ = port.ask(METER_EDGES, WINDOW.encode(), a=LEASE_TICKS + 60 * every, b=1000 * every)
    if status != 1:
        raise ConnectionError("the house refused the edge meter")
    return value


def refused(status):
    return 409, {"error": REFUSALS.get(status, "refused")}


def settings_of(change, fields):
    """The change's values in record order, or None when it names something else or a value out of range."""
    if not isinstance(change, dict) or not change:
        return None
    for name, value in change.items():
        if name not in fields or type(value) is not int or not fields[name][0] <= value <= fields[name][1]:
            return None
    if -16 < change.get("clock", 0) < 0 or 1 < change.get("clock", 0) < 100:   # -16 down: linked (graph_policy.h); its own period is at least 100 us
        return None
    return [change.get(name, LEAVE) for name in fields]


def table_at(entry, canvas, module, name):
    """Whether this place still holds the table the viewer saw there."""
    try:
        return type(canvas) is int and type(module) is int and min(canvas, module) >= 0 and \
            entry["canvases"][canvas]["tables"][module]["name"] == name
    except (IndexError, KeyError, TypeError):
        return False


def path_at(entry, canvas, index, ends):
    try:
        if type(canvas) is not int or type(index) is not int or index < 0 or canvas < -1:
            return False
        if canvas == -1:
            wire = next(w for w in entry["wires"] if w[7] == index)   # the house's own number, not the place in the list
            a, m, b, n = wire[:4]
        else:
            a = b = canvas
            m, n = entry["canvases"][canvas]["edges"][index][:2]
        return ends == (entry["canvases"][a]["tables"][m]["name"], entry["canvases"][b]["tables"][n]["name"])
    except (IndexError, KeyError, TypeError, StopIteration):
        return False


def differing(now, built):
    """The records that take `now` to `built`, each with only the settings that differ."""
    return [(*at, *(LEAVE if value == now[at][name] else value for name, value in settings.items()))
            for at, settings in built.items() if at in now and settings != now[at]]


def group_of(entry, group):
    """A table, with every table inside the canvases it holds when `inside`, and the paths into them, out of them or
    both: ([(canvas, module)], {(canvas, index): (length, keep)}), or None when the table is not the one the viewer saw."""
    if not isinstance(group, dict) or group.get("ends") not in ("in", "out", "both") or \
            not table_at(entry, group.get("canvas"), group.get("module"), group.get("name")):
        return None
    tables, waiting = [], [(group["canvas"], group["module"])]
    while waiting:
        c, m = waiting.pop()
        tables.append((c, m))
        if group.get("inside") is True:
            waiting += [(kid, k) for kid in entry["canvases"][c]["tables"][m].get("kids", ()) for k in range(len(entry["canvases"][kid]["tables"]))]
    within = set(tables)
    paths = [((c["id"], i), (c["id"], e[0]), (c["id"], e[1]), e[4]) for c in entry["canvases"] for i, e in enumerate(c["edges"])]
    paths += [((-1, w[7]), tuple(w[:2]), tuple(w[2:4]), w[6]) for w in entry["wires"]]
    return tables, {at: (reading[10], reading[11]) for at, a, b, reading in paths
                    if (b in within and group["ends"] != "out") or (a in within and group["ends"] != "in")}


def fitted(contract, slots, kept):
    """The contract for one queue of many: it keeps no more than it is long."""
    settings = dict(zip(FIELDS, contract))
    length = slots if settings["length"] == LEAVE else settings["length"]
    if settings["keep"] > length or settings["keep"] == LEAVE and kept > length:
        settings["keep"] = length
    return settings.values()


def edit_group(entry, body, port):
    """One change to a table or to all inside it, and one to their paths; a path with no queue has none to change."""
    group = group_of(entry, body.get("group"))
    if group is None:
        return refused(-1)
    set_, ways = body.get("set") or {}, body.get("ways") or {}
    runs, contract = settings_of(set_, TABLE_FIELDS) if set_ else None, settings_of(ways, FIELDS) if ways else None
    if (set_ and runs is None) or (ways and (contract is None or "plugged" in ways)) or not (set_ or ways):
        return 400, {"error": "Name settings in range"}
    tables = [(*at, *runs) for at in group[0]] if runs else []
    paths = [(*at, *fitted(contract, slots, kept)) for at, (slots, kept) in group[1].items() if slots] if contract else []
    if not tables and not paths:
        return 400, {"error": "It has no such paths"}
    with port() as house:
        status, _ = apply(house, paths, tables)
    return (200, {"state": "trial", "group": True, "tables": len(tables), "paths": len(paths)}) if status == 1 else refused(status)


def load_defaults(entry, body, port):
    """The settings the house was built with, for the path and tables named, or for the whole graph when none is."""
    tables = body.get("tables", [])
    if not isinstance(tables, list) or len(tables) > 2 or not all(isinstance(each, dict) for each in tables):
        return 400, {"error": "Name at most two tables"}
    if not all(table_at(entry, each.get("canvas"), each.get("module"), each.get("name")) for each in tables) or \
            "index" in body and not path_at(entry, body.get("canvas"), body["index"], (body.get("from"), body.get("to"))):
        return refused(-1)
    group = group_of(entry, body["group"]) if "group" in body else None
    if "group" in body and group is None:
        return refused(-1)
    with port() as house:
        now = house.tables, house.paths
        status, _ = house.policy(BUILT, house.topology)
        if status != 1:
            return refused(status)
        table_changes, path_changes = differing(now[0], house.tables), differing(now[1], house.paths)
        if group:
            table_changes = [each for each in table_changes if each[:2] in set(group[0])]
            path_changes = [each for each in path_changes if each[:2] in group[1]]
        elif tables or "index" in body:
            named = {(each["canvas"], each["module"]) for each in tables}
            table_changes = [each for each in table_changes if each[:2] in named]
            path_changes = [each for each in path_changes if each[:2] == (body.get("canvas"), body.get("index"))]
        if not table_changes and not path_changes:
            return 200, {"state": "same"}
        status, _ = apply(house, path_changes, table_changes)
    return (200, {"state": "trial", "tables": len(table_changes), "paths": len(path_changes)}) if status == 1 else refused(status)


def apply(house, paths, tables):
    """A change put on trial. When a table it names stands in a fused one, the house takes that apart and answers stale. Its
    tables are where they were, so a change to tables alone is asked once more; cables may have other numbers now, so for a
    cable the viewer looks again."""
    status, value = house.policy(APPLY, house.topology, paths, TRIAL_TICKS, tables)
    if status == -1 and not paths:
        house.status, house.topology = house.policy(CURRENT)
        status, value = house.policy(APPLY, house.topology, paths, TRIAL_TICKS, tables)
    return status, value


def edit_contract(entry, body, port=PolicyPort):
    """Try, keep or undo a change to one path's contract, to how tables run, or to both at once. `entry` is the readings
    the viewer saw, so each is named twice, by index and by name, and an index which now means another is refused.

    {"do": "keep" | "undo"}
    {"do": "group", "group": {"canvas", "module", "name", "inside": bool, "ends": "in" | "out" | "both"},
     "set": {TABLE_FIELDS}, "ways": {FIELDS}}: one change for a table, or it and all inside it, and for their paths
    {"do": "defaults", and a "group", or the path and tables to put back as below without "set"; none: the whole graph}
    {"do": "read", "canvas", "module", "name"}: the table's present settings
    {"canvas", "index", "from", "to", "set": {FIELDS}, "tables": [{"canvas", "module", "name", "set": {TABLE_FIELDS}}]}"""
    do = body.get("do")
    if do in ("keep", "undo"):
        with port() as house:
            status, _ = house.policy(CONFIRM if do == "keep" else REVERT, house.topology)
        return (200, {"state": do}) if status == 1 else refused(status)
    if do == "group":
        return edit_group(entry, body, port)
    if do == "defaults":
        return load_defaults(entry, body, port)
    if do == "read":
        if not table_at(entry, body.get("canvas"), body.get("module"), body.get("name")):
            return refused(-1)
        with port() as house:
            found = house.tables.get((body["canvas"], body["module"]))
        return (200, {"set": found}) if found else refused(-1)
    wanted = body.get("tables", [])
    if not isinstance(wanted, list) or len(wanted) > 2 or not all(isinstance(each, dict) for each in wanted):
        return 400, {"error": "Name at most two tables"}
    paths, tables = [], []
    if "set" in body:
        values = settings_of(body["set"], FIELDS)
        if values is None:
            return 400, {"error": "Name a path and settings in range"}
        if "plugged" in body["set"] and body.get("canvas") != -1:
            return 400, {"error": "Only a wire between canvases can be pulled"}
        if not path_at(entry, body.get("canvas"), body.get("index"), (body.get("from"), body.get("to"))):
            return refused(-1)
        paths.append((body["canvas"], body["index"], *values))
    for each in wanted:
        values = settings_of(each.get("set"), TABLE_FIELDS)
        if values is None:
            return 400, {"error": "Name a table and settings in range"}
        if not table_at(entry, each.get("canvas"), each.get("module"), each.get("name")):
            return refused(-1)
        tables.append((each["canvas"], each["module"], *values))
    if not paths and not tables:
        return 400, {"error": "Name a path or a table"}
    with port() as house:
        status, _ = apply(house, paths, tables)
    return (200, {"state": "trial", "ticks": TRIAL_TICKS}) if status == 1 else refused(status)


class GraphInspector:
    def __init__(self, report, renew=renew_meter, clock=time.monotonic, edit_anywhere=False, public_peers=()):
        self.public_peers = frozenset(public_peers)   # linked instances everyone may look at, by name
        self.edit_anywhere = edit_anywhere
        self.report, self.renew, self.clock = Path(report), renew, clock
        self.lock = threading.Lock()
        self.renewed = None
        self.failure = self.down_since = None   # why the house did not answer, and since when
        self.renewing = False
        self.seen = self.body = self.shell = self.own = None   # `own`: the body without linked instances' graphs
        self.shell_name = ""
        self.wanted, self.every = {}, None   # each spacing asked for and when last; the one the house was told

    def _renew(self, every):
        failure = None
        try:
            self.renew(every)
        except (OSError, struct.error) as error:
            failure = str(error)
        with self.lock:
            self.failure, self.renewing = failure, False
            self.down_since = None if failure is None else self.down_since or self.clock()

    def down(self):
        """How long the house has not answered, in seconds, or None while it does."""
        with self.lock:
            return None if self.down_since is None else max(0, self.clock() - self.down_since)

    def watched(self, every=USUAL):
        """Somebody is looking, for a reading each `every` seconds: the house is told the shortest anyone wants, at most
        once every RENEW_SECONDS while that stays the same, however many they are."""
        with self.lock:
            now = self.clock()
            self.wanted[every] = now
            self.wanted = {e: at for e, at in self.wanted.items() if now - at < 10}
            shortest = min(self.wanted)
            if self.renewing or shortest == self.every and now - self.renewed < (RENEW_SECONDS if self.failure is None else 1.5):
                return
            self.renewed, self.renewing, self.every = now, True, shortest
        threading.Thread(target=self._renew, args=(shortest,), daemon=True).start()

    def _read(self):
        """The report as last completed; read again only when it was replaced."""
        stamp = self.report.stat().st_mtime_ns
        if stamp == self.seen:
            return
        data = self.report.read_bytes()
        begin, end = data.index(BEGIN), data.rindex(END)
        # The page's own script, named by what it is: an open page that finds another name here was loaded from an older
        # house, and loads itself again (the answers' X-Graph-Shell).
        self.shell_name = hashlib.sha256(data[:begin] + data[end:]).hexdigest()[:16]
        self.shell = data[:begin] + b"const LIVE='api/graph', SHELL='" + self.shell_name.encode() + b"';\n" + BEGIN + data[end:]
        self.body, self.own, self.seen = None, None, stamp
        # The report's newest run is its last; its window for viewers has an id ending in the window's name.
        suffix = ("/" + WINDOW + '",').encode()
        for line in reversed(data[begin + len(BEGIN):end].splitlines()):
            if line.startswith(b'PAGES.push({"id":"') and suffix in line[:300]:
                entry = line[len(b"PAGES.push("):line.rindex(b");")]
                self.body = self.own = gzip.compress(entry, 5)
                if b'"peers":[' in entry:   # they shared their graphs with this machine; the public sees those named for it
                    alone = json.loads(entry)
                    seen = [peer for peer in alone.pop("peers") if "all" in self.public_peers or peer.get("name") in self.public_peers]
                    if seen:
                        alone["peers"] = seen
                    self.own = gzip.compress(json.dumps(alone, separators=(",", ":")).encode(), 5)
                break

    def page(self):
        with self.lock:
            self._read()
            return self.shell

    def latest(self, every=USUAL, linked=False):
        """(the entry as gzip JSON, its version), with linked instances' graphs only when `linked`, or (None, why there is none yet)."""
        self.watched(every)
        with self.lock:
            self._read()
            fresh = time.time() - self.seen / 1e9 < 30 + 2 * self.every
            if self.body is None or not fresh:
                return None, self.failure or "starting"
            return (self.body if linked else self.own), str(self.seen)


def at_home(headers):
    """This machine's own programs and pages at the loopback address, never a request the public proxy passed on."""
    host = (headers.get("Host") or "").rsplit(":", 1)[0]
    origin = headers.get("Origin")
    if origin is not None and origin.split("://", 1)[-1] != headers.get("Host"):
        return False
    return host in ("127.0.0.1", "localhost") and not any(headers.get(name) for name in ("X-Forwarded-For", "X-Forwarded-Host", "Forwarded", "Via"))


def may_edit(handler, inspector):
    return inspector.edit_anywhere or at_home(handler.headers)


def may_edit_settings(handler, inspector):
    # A web administrator can change policy, without inheriting local file,
    # kit, or row-build access from the machine-wide editor shortcut.
    return may_edit(handler, inspector) or bool(
        getattr(handler, "graph_account_admin", lambda: False)())


def change(handler, inspector):
    """POST /api/graph/contract."""
    if not may_edit_settings(handler, inspector):
        return handler.json(403, {"error": "Graph settings require a Meowdoku administrator or local access"})
    if (handler.headers.get("Content-Type") or "").split(";")[0] != "application/json":
        return handler.json(415, {"error": "Use application/json"})
    try:
        size = int(handler.headers.get("Content-Length", ""))
        if not 0 < size <= 8192:
            raise ValueError
        body = json.loads(handler.rfile.read(size))
        if not isinstance(body, dict):
            raise ValueError
    except ValueError:
        return handler.json(400, {"error": "Use a small JSON object"})
    try:
        with inspector.lock:
            inspector._read()
            entry = json.loads(gzip.decompress(inspector.body)) if inspector.body else {}
        return handler.json(*edit_contract(entry, body))
    except (OSError, ValueError, struct.error) as error:
        return handler.json(503, {"error": f"The house did not answer: {error}"})


def serve(handler, inspector):
    """GET /graph and /api/graph on the gateway's request handler. /api/graph?every=<seconds>&have=<version> says how far
    apart the viewer wants its readings, and gives 204 while the one it has is the latest."""
    path, _, query = handler.path.partition("?")
    asked = parse_qs(query)
    try:
        if path == "/graph":
            body, kind, headers = inspector.page(), "text/html; charset=utf-8", {}
        else:
            every = int(asked.get("every", [str(USUAL)])[0])
            if not EVERY[0] <= every <= EVERY[1]:
                return handler.json(400, {"error": "Ask for readings 1 to 300 seconds apart"})
            settings_admin = may_edit_settings(handler, inspector)
            body, version = inspector.latest(every, linked=settings_admin)
            down = inspector.down()
            away = {} if down is None else {"X-Graph-Down": str(int(down))}   # what is shown is the last there was
            if body is not None and asked.get("have") == [version]:
                handler.send_response(204)
                handler.send_header("Cache-Control", "no-store")
                for name, value in away.items():
                    handler.send_header(name, value)
                return handler.end_headers()
            if body is None:
                return handler.json(202, {"state": version, "down": down})
            kind, headers = "application/json", {"Content-Encoding": "gzip", "X-Graph-Version": version,
                                                 "X-Graph-Edit": "1" if settings_admin else "0",
                                                 "X-Graph-Shell": inspector.shell_name, **away}
    except (OSError, ValueError):
        return handler.json(503, {"error": "No graph report is being written"})
    handler.send_response(200)
    handler.send_header("Content-Type", kind)
    handler.send_header("Cache-Control", "no-store")
    for name, value in headers.items():
        handler.send_header(name, value)
    handler.send_header("Content-Length", str(len(body)))
    handler.end_headers()
    handler.wfile.write(body)


def main(argv):
    """The viewer by itself, on this machine only."""
    from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
    global POLICY_PORT
    options = dict(a[2:].split("=", 1) for a in argv if a.startswith("--") and "=" in a)
    if not {"report", "policy-port"} <= options.keys() or options.keys() - {"report", "policy-port", "port"}:
        print(__doc__, file=sys.stderr)
        return 2
    POLICY_PORT = int(options["policy-port"])
    sys.modules["house_graph"] = sys.modules[__name__]   # one port and one set of rules, though this file is the program
    import house_rows
    inspector = GraphInspector(options["report"])

    class Handler(BaseHTTPRequestHandler):
        def json(self, status, data):
            body = json.dumps(data).encode()
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            path = self.path.partition("?")[0]
            if path in ("/graph/row", "/api/graph/row"):
                return house_rows.serve(self, inspector)
            if path == "/":
                self.path = "/graph"
            return serve(self, inspector) if path in ("/", "/graph", "/api/graph") else self.json(404, {"error": "Not here"})

        def do_POST(self):
            if self.path == "/api/graph/row":
                return house_rows.change(self, inspector)
            return change(self, inspector) if self.path == "/api/graph/contract" else self.json(404, {"error": "Not here"})

        def log_message(self, *_):
            pass

    server = ThreadingHTTPServer(("127.0.0.1", int(options.get("port", 8794))), Handler)
    print(f"http://127.0.0.1:{server.server_port}/graph", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

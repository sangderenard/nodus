"""The running graph's edges and tables, for looking at from the playing page.

The house's graph report is the source: its page is served as the viewer, and its live window's entry as the data. A
viewer's requests keep the edge meter on through the loopback graph policy port (canvas_hook.h MeterEdges); when they
stop, the lease runs out in the house by itself. A path's contract can be changed only from this machine, or from
anywhere when the gateway was started with --graph-edit; a change is on trial until its author keeps it.
"""
from __future__ import annotations

import gzip
import json
from pathlib import Path
import secrets
import socket
import struct
import threading
import time

POLICY_PORT = 18830
METER_EDGES = 13
WINDOW = "live page"
LEASE_TICKS = 900      # about 15 s at the house's rate
RENEW_SECONDS = 5.0
BEGIN, END = b"const PAGES=[];\n// pages begin\n", b"// pages end\n"


SET_GRAPH_POLICY = 12
LEAVE = -2
CURRENT, APPLY, CONFIRM, REVERT = range(4)
TRIAL_TICKS = 900      # about 15 s: an edit nobody keeps is undone by the house
FIELDS = {"keep": (0, 1 << 20), "on_change": (0, 1), "empty": (0, 5), "plugged": (0, 1)}
TABLE_FIELDS = {"mode": (-1, 3), "skip": (0, 1_000_000), "paused": (0, 1), "clock": (0, 10_000_000)}   # graph_policy.h Table
REFUSALS = {0: "malformed", -1: "the graph has changed; look again", -2: "out of range", -3: "conflicts with another setting",
            -4: "another edit is on trial", -5: "nothing is on trial any more", -6: "the house could not apply it"}


PORT_TURN = threading.Lock()   # the house's port serves one client at a time


class PolicyPort:
    """One exchange with the root canvas's hook port: every request of it on one connection. It opens by asking for the
    present settings, which changes nothing, so only that is repeated when the port was still letting go of another."""
    def __init__(self, port=POLICY_PORT, attempts=8):
        self.port, self.attempts = port, attempts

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

    def ask(self, op, text=b"", data=b"", a=0):
        """(status, value, what follows the result)."""
        tag = secrets.randbits(62)
        request = struct.pack("<IIIIQiiiiII", 0x314B484E, 1, op, len(text), tag, -1, -1, a, 0, len(data), 0) + text + data
        self.connection.sendall(struct.pack("<Q", len(request)) + request)
        while True:
            reply = self.read(struct.unpack("<Q", self.read(8))[0])
            if len(reply) >= 24 and struct.unpack_from("<IIQ", reply) == (0x3152484E, op, tag):
                return (*struct.unpack_from("<ii", reply, 16), reply[24:])

    def policy(self, command, topology=0, paths=(), trial=0, tables=()):
        """A graph_policy.h request: (status, topology). `current` also refreshes `tables`, {(canvas, module): settings}."""
        record = struct.pack("<IIIIQII", 0x3150474E, 1, command, trial, topology, len(tables), len(paths))
        record += b"".join(struct.pack("<6i", *each) for each in (*tables, *paths))
        _, _, rest = self.ask(SET_GRAPH_POLICY, data=record)
        if len(rest) < 64:
            raise ConnectionError("the house gave no receipt")
        receipt = struct.unpack_from("<IIiiQ", rest)
        if command == CURRENT and len(rest) >= 96:
            count = struct.unpack_from("<I", rest, 88)[0]
            settings = (struct.unpack_from("<6i", rest, 96 + 24 * i) for i in range(count))
            self.tables = {(c, m): dict(zip(TABLE_FIELDS, values)) for c, m, *values in settings}
        return receipt[2], receipt[4]


def renew_meter(ticks=LEASE_TICKS):
    """Ask the house to listen to every edge for `ticks` more ticks; returns the paths it listens to."""
    with PolicyPort() as port:
        status, value, _ = port.ask(METER_EDGES, WINDOW.encode(), a=ticks)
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
    if 1 < change.get("clock", 0) < 100:   # a table's own period is at least 100 us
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
            a, m, b, n = entry["wires"][index][:4]
        else:
            a = b = canvas
            m, n = entry["canvases"][canvas]["edges"][index][:2]
        return ends == (entry["canvases"][a]["tables"][m]["name"], entry["canvases"][b]["tables"][n]["name"])
    except (IndexError, KeyError, TypeError):
        return False


def edit_contract(entry, body, port=PolicyPort):
    """Try, keep or undo a change to one path's contract, to how tables run, or to both at once. `entry` is the readings
    the viewer saw, so each is named twice, by index and by name, and an index which now means another is refused.

    {"do": "keep" | "undo"}
    {"do": "read", "canvas", "module", "name"}: the table's present settings
    {"canvas", "index", "from", "to", "set": {FIELDS}, "tables": [{"canvas", "module", "name", "set": {TABLE_FIELDS}}]}"""
    do = body.get("do")
    if do in ("keep", "undo"):
        with port() as house:
            status, _ = house.policy(CONFIRM if do == "keep" else REVERT, house.topology)
        return (200, {"state": do}) if status == 1 else refused(status)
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
        status, _ = house.policy(APPLY, house.topology, paths, TRIAL_TICKS, tables)
    return (200, {"state": "trial", "ticks": TRIAL_TICKS}) if status == 1 else refused(status)


class GraphInspector:
    def __init__(self, report, renew=renew_meter, clock=time.monotonic, edit_anywhere=False):
        self.edit_anywhere = edit_anywhere
        self.report, self.renew, self.clock = Path(report), renew, clock
        self.lock = threading.Lock()
        self.renewed = None
        self.failure = None
        self.renewing = False
        self.seen = self.body = self.shell = None

    def _renew(self):
        failure = None
        try:
            self.renew()
        except (OSError, struct.error) as error:
            failure = str(error)
        with self.lock:
            self.failure, self.renewing = failure, False

    def watched(self):
        """Somebody is looking: at most one lease request every RENEW_SECONDS, whoever and however many they are."""
        with self.lock:
            now = self.clock()
            if self.renewing or self.renewed is not None and now - self.renewed < RENEW_SECONDS:
                return
            self.renewed, self.renewing = now, True
        threading.Thread(target=self._renew, daemon=True).start()

    def _read(self):
        """The report as last completed; read again only when it was replaced."""
        stamp = self.report.stat().st_mtime_ns
        if stamp == self.seen:
            return
        data = self.report.read_bytes()
        begin, end = data.index(BEGIN), data.rindex(END)
        self.shell = data[:begin] + b"const LIVE='api/graph';\n" + BEGIN + data[end:]
        self.body, self.seen = None, stamp
        # The report's newest run is its last; its window for viewers has an id ending in the window's name.
        suffix = ("/" + WINDOW + '",').encode()
        for line in reversed(data[begin + len(BEGIN):end].splitlines()):
            if line.startswith(b'PAGES.push({"id":"') and suffix in line[:300]:
                self.body = gzip.compress(line[len(b"PAGES.push("):line.rindex(b");")], 5)
                break

    def page(self):
        with self.lock:
            self._read()
            return self.shell

    def latest(self):
        """(the entry as gzip JSON, its version), or (None, why there is none yet)."""
        self.watched()
        with self.lock:
            self._read()
            fresh = time.time() - self.seen / 1e9 < 30
            if self.body is None or not fresh:
                return None, self.failure or "starting"
            return self.body, str(self.seen)


def may_edit(handler, inspector):
    """This machine's own browser at the loopback address, never a request the public proxy passed on."""
    headers = handler.headers
    host = (headers.get("Host") or "").rsplit(":", 1)[0]
    origin = headers.get("Origin")
    if origin is not None and origin.split("://", 1)[-1] != headers.get("Host") and not inspector.edit_anywhere:
        return False
    here = host in ("127.0.0.1", "localhost") and not any(headers.get(name) for name in ("X-Forwarded-For", "X-Forwarded-Host", "Forwarded", "Via"))
    return here or inspector.edit_anywhere


def change(handler, inspector):
    """POST /api/graph/contract."""
    if not may_edit(handler, inspector):
        return handler.json(403, {"error": "Contracts are changed from the house's own machine"})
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
    """GET /graph and /api/graph on the gateway's request handler."""
    try:
        if handler.path == "/graph":
            body, kind, headers = inspector.page(), "text/html; charset=utf-8", {}
        else:
            body, version = inspector.latest()
            if body is None:
                return handler.json(202, {"state": version})
            kind, headers = "application/json", {"Content-Encoding": "gzip", "X-Graph-Version": version,
                                                 "X-Graph-Edit": "1" if may_edit(handler, inspector) else "0"}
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

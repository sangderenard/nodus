"""Test players for the graph solver: each plays as the live page does and times its own inputs.

graph_solve_players.py [--players=2] [--gateway=127.0.0.1:8767] [--seconds=0]

Every player joins live mode through the gateway, sends its control frame 60 times a second, walks to and fro, and four
times a second looks left or right. What is printed, a line each, is the milliseconds from a look being sent to the first
camera that shows it, 1000 when none did within a second, and how fast the player was getting along by then, in metres
a second over the last second. Pipe it to ``nodus_graph_solve --players``. It ends when its reader does,
or after ``--seconds``. The players keep one identity each (~/.nodus/graph-solver-players.json), so they do not leave a
new body behind every time.
"""
import base64
from collections import deque
import hashlib
import json
import math
import os
from pathlib import Path
import socket
import struct
import sys
import threading
import time
import urllib.request

options = dict(a[2:].split("=", 1) for a in sys.argv[1:] if a.startswith("--") and "=" in a)
gateway = options.get("gateway", "127.0.0.1:8767")
host, port = gateway.rsplit(":", 1)
seconds = float(options.get("seconds", 0))
over = threading.Event()
printing = threading.Lock()
LOST = 1.0
PACE = 1.0   # and as long each way, so that every reading has one turn in it


def credentials(count):
    path = Path.home() / ".nodus/graph-solver-players.json"
    known = json.loads(path.read_text()) if path.exists() else []
    if len(known) < count:
        known += [os.urandom(32).hex() for _ in range(count - len(known))]
        path.parent.mkdir(exist_ok=True)
        path.write_text(json.dumps(known))
    return known[:count]


def post(path, body):
    request = urllib.request.Request(f"http://{gateway}{path}", data=json.dumps(body).encode(), method="POST",
                                     headers={"Content-Type": "application/json"})
    with urllib.request.urlopen(request, timeout=20) as reply:
        return json.load(reply)


class Player:
    def __init__(self, credential):
        self.name = dict(identity="web-live-" + hashlib.sha256(bytes.fromhex(credential)).hexdigest()[:32], credential=credential)
        self.session = post("/api/live/join", self.name)["session"]
        self.socket = socket.create_connection((host, int(port)), timeout=30)
        self.socket.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        key = base64.b64encode(os.urandom(16)).decode()
        self.socket.sendall(f"GET /api/live/ws HTTP/1.1\r\nHost: {gateway}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                            f"Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: {key}\r\n\r\n".encode())
        self.buffer = bytearray()
        while b"\r\n\r\n" not in self.buffer:
            self.buffer.extend(self.socket.recv(4096))
        if not self.buffer.startswith(b"HTTP/1.1 101"):
            raise ConnectionError("the gateway did not open the live socket")
        del self.buffer[:self.buffer.index(b"\r\n\r\n") + 4]
        self.send(1, json.dumps(dict(self.name, session=self.session)).encode())

    def send(self, opcode, payload):
        mask = os.urandom(4)
        size = bytes([0x80 | len(payload)]) if len(payload) < 126 else bytes([0x80 | 126]) + struct.pack(">H", len(payload))
        self.socket.sendall(bytes([0x80 | opcode]) + size + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(payload)))

    def camera(self, wait):
        """The newest eye and direction pushed within ``wait`` seconds, or None."""
        self.socket.settimeout(max(wait, .0005))
        try:
            data = self.socket.recv(1 << 16)
            if not data:
                raise ConnectionError("the gateway closed the socket")
            self.buffer.extend(data)
        except TimeoutError:
            pass
        found = None
        while len(self.buffer) >= 2:
            size, at = self.buffer[1], 2
            if size == 126:
                if len(self.buffer) < 4:
                    break
                size, at = struct.unpack_from(">H", self.buffer, 2)[0], 4
            if len(self.buffer) < at + size:
                break
            if self.buffer[at:at + 4] == b"CAM1":
                found = struct.unpack_from("<4sI6d", self.buffer, at)[2:]
            del self.buffer[:at + size]
        return found

    def play(self, late):
        seen, looked, turn = None, None, 25.0
        trail, began = deque(), time.perf_counter()

        def pace():
            return sum(d for _, d in trail) / PACE
        was = None
        frame = look = began + late
        while not over.is_set():
            now = time.perf_counter()
            if looked is not None and now - looked > LOST:
                tell(1000 * LOST, pace())
                looked, look = None, now + .25
            if now >= frame:
                dx = 0.0
                if seen is not None and looked is None and now >= look:
                    dx, turn, looked = turn, -turn, now
                self.send(2, struct.pack("<8d", 0, 1 if int(now - began) % 2 else -1, dx, 0, 0, 0, 0, 1))
                frame = max(frame + 1 / 60, now)
            camera = self.camera(frame - time.perf_counter())
            while trail and trail[0][0] < time.perf_counter() - PACE:
                trail.popleft()
            if camera is None:
                continue
            eye, camera = camera[:3], camera[3:]
            if was is not None:
                trail.append((time.perf_counter(), math.dist(eye, was)))
            was = eye
            if looked is not None and camera != seen:
                tell(1000 * (time.perf_counter() - looked), pace())
                look, looked = looked + .25, None
            seen = camera

    def leave(self):
        post("/api/live/leave", dict(self.name, session=self.session, ticket=0))


def tell(wait, pace):
    try:
        with printing:
            print(f"{wait:.2f} {pace:.3f}", flush=True)
    except OSError:
        over.set()


def run(credential, late):
    while not over.is_set():
        player = None
        try:
            player = Player(credential)
            player.play(late)
        except (OSError, ValueError) as error:
            print(f"player: {error}", file=sys.stderr, flush=True)
            over.wait(2)
        finally:
            if player:
                try:
                    player.leave()
                    player.socket.close()
                except OSError:
                    pass


count = int(options.get("players", 2))
threads = [threading.Thread(target=run, args=(c, n * .25 / count)) for n, c in enumerate(credentials(count))]
for thread in threads:
    thread.start()
try:
    end = time.monotonic() + seconds if seconds else None
    while not over.wait(.2) and (end is None or time.monotonic() < end):
        pass
except KeyboardInterrupt:
    pass
over.set()
for thread in threads:
    thread.join()

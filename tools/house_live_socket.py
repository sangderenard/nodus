"""The live player's one socket: controls and subscriptions in, camera and geometry deltas pushed out.

``/api/live/ws`` carries, as RFC 6455 messages:

page to house
    text ``{"identity", "session"}``                the player authenticated by the upgrade cookie
    text ``{"geometry_after": n}``                   send every geometry packet after sequence n
    binary, eight little-endian f64                  one control frame (the /api/live/control record)

house to page
    binary ``CAM1``, u32 actor slot, six f64         the admitted eye and direction, newest only
    binary ``SGD1`` ...                              the native geometry packets, in order
    text ``{"panel": {...}}``                        the Phong machine's switches, when they change
    text ``{"belongings": {...}}``                   what this player carries, when it changes

Each connection has its own reader and writer, so a slow page delays no other page. The camera is
dropped to the newest; geometry packets keep the delivery's order and restart from its keyframe.
"""
from __future__ import annotations

import importlib.util
import json
import math
from pathlib import Path
import socket
import struct
import threading

_source = Path(__file__).resolve().parents[2] / "turing/examples/meowdoku/realtime_socket.py"
_spec = importlib.util.spec_from_file_location("nodus_realtime_socket", _source)
realtime = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(realtime)

CONTROL = struct.Struct("<8d")
CAMERA = struct.Struct("<4sI6d")
TEXT, BINARY, CLOSE, PING, PONG = 0x1, 0x2, 0x8, 0x9, 0xA


class _Bounded:
    """Refuse a frame longer than anything this endpoint takes."""

    def __init__(self, stream, maximum=4096):
        self.stream, self.maximum = stream, maximum

    def read(self, size):
        if size > self.maximum:
            raise ValueError("live socket message too long")
        return self.stream.read(size)


def valid_flags(flags):
    """The action flags (1 to 32), and from 128 up a choice: slot 1 to 10, or 16 and the carried item from 0
    (machine_signals.h, player_choice)."""
    if not 0 <= flags < (16 + 2**20) * 128 or int(flags) != flags or int(flags) & 64:
        return False
    choice = int(flags) >> 7
    return choice <= 10 or choice >= 16


def valid_control(control):
    return (all(math.isfinite(x) for x in control) and all(abs(x) <= 1 for x in control[:2])
            and valid_flags(control[6]) and control[7] == 1)


def serve(handler, transport, camera_of, control_packet):
    """Upgrade ``handler``'s request and serve it until either side closes.

    ``camera_of(session, identity)`` reads the newest admitted camera and ``control_packet(identity,
    control, session)`` builds the playback record; both are called with ``transport.lock`` held."""
    key = handler.headers.get("Sec-WebSocket-Key")
    if not key or handler.headers.get("Upgrade", "").lower() != "websocket":
        return handler.json(400, {"error": "WebSocket upgrade required"})
    handler.close_connection = True
    handler.wfile.write(("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                         f"Sec-WebSocket-Accept: {realtime.accept_key(key)}\r\n\r\n").encode("ascii"))
    handler.wfile.flush()
    connection = handler.connection
    connection.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    sending = threading.Lock()
    closed = threading.Event()
    player = {}                 # identity and session once proven
    geometry = {"after": None, "epoch": 0}

    def send(opcode, payload):
        with sending:
            connection.sendall(realtime.frame(opcode, payload))

    def push():
        seen, camera_sent, panel_sent, belongings_sent = -1, None, None, None
        try:
            while not closed.is_set():
                with transport.lock:
                    transport.changed.wait_for(lambda: transport.generation != seen or closed.is_set(), 1.0)
                    seen = transport.generation
                    if player and transport.browser_actor_sessions.get(player["identity"]) != player["owner"]:
                        break
                    camera = camera_of(player["session"], player["identity"]) if player else None
                    after, epoch = geometry["after"], geometry["epoch"]
                    panel = getattr(transport, "phong_panel", None)
                    belongings = getattr(transport, "belongings", {}).get(camera["actor_slot"]) if camera else None
                if panel != panel_sent:
                    send(TEXT, json.dumps({"panel": panel}).encode())
                    panel_sent = panel
                if belongings is not None and belongings != belongings_sent:
                    send(TEXT, json.dumps({"belongings": belongings}).encode())
                    belongings_sent = belongings
                if camera is not None:
                    packet = CAMERA.pack(b"CAM1", camera["actor_slot"], *camera["eye"], *camera["direction"])
                    if packet != camera_sent:
                        send(BINARY, packet)
                        camera_sent = packet
                while after is not None and not closed.is_set():
                    with transport.lock:
                        found = transport.geometry_delivery.after(after) if geometry["epoch"] == epoch else None
                    if found is None:
                        break
                    send(BINARY, found[1])
                    after = found[0]
                    with transport.lock:
                        if geometry["epoch"] == epoch:
                            geometry["after"] = after
        except OSError:
            pass
        finally:
            closed.set()

    writer = threading.Thread(target=push, name="live socket writer", daemon=True)
    writer.start()
    stream = _Bounded(handler.rfile)
    try:
        while not closed.is_set():
            message = realtime.read_frame(stream)
            if message is None or message[0] == CLOSE:
                break
            opcode, payload = message
            if opcode == PING:
                send(PONG, payload)
            elif opcode == BINARY and player and len(payload) == CONTROL.size:
                control = CONTROL.unpack(payload)
                if not valid_control(control):
                    break
                with transport.lock:
                    owner = transport.browser_actor_sessions.get(player["identity"])
                    if owner != player["owner"]:
                        break
                    transport.publish("playback_events",
                                      control_packet(player["identity"], control, player["session"]))
            elif opcode == TEXT:
                body = json.loads(payload)
                with transport.lock:
                    if "geometry_after" in body:
                        after = body["geometry_after"]
                        if type(after) != int or not 0 <= after < 2**64:
                            break
                        geometry["after"] = after
                        geometry["epoch"] += 1
                    else:
                        identity = body["identity"].encode("utf-8")
                        session = int(body["session"])
                        owner = transport.browser_actor_sessions.get(identity)
                        if owner is None or owner[1] != session or not handler.owns(owner, body):
                            break
                        player.update(identity=identity, session=session, owner=owner)
                    transport.generation += 1
                    transport.changed.notify_all()
    except (OSError, ValueError, KeyError, TypeError, AttributeError):
        pass
    finally:
        closed.set()
        with transport.lock:
            transport.changed.notify_all()
        writer.join(2.0)
        try:
            send(CLOSE, b"")
        except OSError:
            pass

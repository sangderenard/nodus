"""REST transport for the Nodus remote-decision and VCR canvas ports.

The native graph owns its clock, navigation and recording. This host only
relays device metadata, requests, results and recorded bytes.
"""
from __future__ import annotations

import argparse
import base64
import functools
import gzip
import http.client
import json
import math
import os
from pathlib import Path
import re
import secrets
import hashlib
import shlex
import select
import shutil
import socket
from collections import deque
import struct
import subprocess
import sys
import threading
import time
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from house_play_identity import Player, Portal
from house_play_gateways import GatewayDirectory

import house_graph
import house_objects
import house_photos
import house_kits
import house_rows
import house_live_socket
from house_text_terminal import TextTerminal, TerminalBusy
from portal_catalog import load_portal_catalog


REQUEST = struct.Struct("<QiiQ")
AVATAR_HEALTH = struct.Struct("<QddII")
MAP_STATE_HEADER = struct.Struct("<8sIIIIQQ")
MAP_GUEST_FLAG = 16


def native_map_state(packet, *, seats=False):
    """Decode the native map roster and optional admitted-camera observations."""
    if packet is None or len(packet) < MAP_STATE_HEADER.size + 14 * 8:
        return None
    magic, dtype, rank, _, _, size, values = MAP_STATE_HEADER.unpack_from(packet)
    if (magic, dtype, rank) != (b"NFRM001\0", 2, 1) or size != values * 8 or len(packet) != MAP_STATE_HEADER.size + size:
        return None
    def value(index):
        return struct.unpack_from("<d", packet, MAP_STATE_HEADER.size + index * 8)[0]
    count, capacity, identity_bytes = value(3), value(12), value(13)
    if not all(n.is_integer() for n in (count, capacity, identity_bytes)) or not 0 <= count <= capacity <= 4096 or not 2 <= identity_bytes <= 4096:
        return None
    stride = 5 + int(identity_bytes)
    end = 14 + int(capacity) * stride
    if values < end:
        return None
    roster={}
    for actor in range(int(count)):
        at = 14 + actor * stride
        codes = [value(at + 5 + i) for i in range(int(identity_bytes))]
        if any(not n.is_integer() or not 0 <= n <= 255 for n in codes):
            continue
        try:
            identity = bytes(int(n) for n in codes).split(b"\0", 1)[0].decode("utf-8")
        except UnicodeDecodeError:
            continue
        room,flags=value(at+1),value(at)
        feet=[value(at+i) for i in (2,3,4)]
        if identity and room.is_integer() and flags.is_integer() and all(math.isfinite(x) for x in feet):
            roster[actor]={"identity":identity,"actor_slot":actor,"room":int(room),"flags":int(flags),
                           "guest":bool(int(flags) & MAP_GUEST_FLAG),"feet":feet}
    cameras=admissions=None
    if values!=end:
        if values<end+3 or value(end)!=0x31434d48 or value(end+1) not in (1,2,3):return None
        records=value(end+2)
        header={1:3,2:5,3:6}[value(end+1)]
        if values<end+header or not records.is_integer() or not 0<=records<=count:return None
        if header>=5 and not all(value(end+i).is_integer() and 0<=value(end+i)<=capacity for i in (3,4)):return None
        if header==6:
            active=value(end+5)
            if not active.is_integer() or not 0<=active<=count:return None
            if values!=end+header+int(active)*3+int(records)*10:return None
            admissions={}
            slots=set()
            for index in range(int(active)):
                at=end+header+index*3
                actor,lo,hi=[value(at+i) for i in range(3)]
                if (not all(n.is_integer() for n in (actor,lo,hi)) or actor not in roster or
                        actor in slots or not (0<=lo<2**32 and 0<=hi<2**32)):return None
                session=int(lo)|(int(hi)<<32)
                if not session or session in admissions:return None
                slots.add(actor)
                admissions[session]=roster[int(actor)]
            header+=int(active)*3
        if values!=end+header+int(records)*10:return None
        cameras={}
        for index in range(int(records)):
            at=end+header+index*10
            actor,lo,hi,keyed=[value(at+i) for i in range(4)]
            if not all(x.is_integer() for x in (actor,lo,hi,keyed)) or actor not in roster or not (0<=lo<2**32 and 0<=hi<2**32) or keyed!=1:return None
            session=int(lo)|(int(hi)<<32)
            eye=[value(at+i) for i in range(4,7)];direction=[value(at+i) for i in range(7,10)]
            if not session or session in cameras or not all(math.isfinite(x) for x in eye+direction) or abs(math.hypot(*direction)-1.)>1e-6:return None
            if admissions is not None and admissions.get(session)!=roster[int(actor)]:return None
            cameras[session]={**roster[int(actor)],"eye":eye,"direction":direction,"keyed":int(keyed)}
    return roster,admissions if seats else cameras


def native_belongings(packet):
    """Each actor's chosen slot, slots and carried items (inventory.h, inventory_belongings), by the actor's place from 0."""
    if packet is None or len(packet) < MAP_STATE_HEADER.size + 3 * 8:
        return None
    magic, dtype, rank, _, _, size, values = MAP_STATE_HEADER.unpack_from(packet)
    if (magic, dtype, rank) != (b"NFRM001\0", 6, 1) or size != values * 8 or len(packet) != MAP_STATE_HEADER.size + size:
        return None
    v = struct.unpack_from(f"<{values}q", packet, MAP_STATE_HEADER.size)
    actors, width, carried = v[:3]
    if min(actors, width, carried) < 0 or values != 3 + actors * (1 + width) + 3 * carried:
        return None
    slots, items = 3 + actors, 3 + actors * (1 + width)
    out = {actor: {"selected": v[3 + actor], "slots": list(v[slots + actor * width:slots + (actor + 1) * width]), "carried": []}
           for actor in range(actors)}
    for at in range(items, values, 3):
        if v[at] - 1 not in out:
            return None
        out[v[at] - 1]["carried"].append([v[at + 1], v[at + 2]])
    return out


def png(width, height, rgba):
    """An RGBA picture, top row first, as a PNG file."""
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    rows = b"".join(b"\0" + rgba[y * width * 4:(y + 1) * width * 4] for y in range(height))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def occupied_health(packet, observations):
    """Join native health slots to the current native map roster for presentation."""
    state=native_map_state(packet)
    if state is None:return []
    roster,_=state
    return [{**observations[actor],"identity":entry["identity"]} for actor,entry in roster.items() if actor in observations]


BROWSER_PREVIEW_JOIN = struct.Struct("<QQ64s")
BROWSER_LIVE_JOIN = struct.Struct("<QQ64sQ")
BROWSER_LIVE_CONTROL = struct.Struct("<II64s8dQ")
BROWSER_PREVIEW_GRANT = struct.Struct("<QQII128s128s")
BROWSER_PREVIEW_PROGRAM = str(0x535450524556)
# The Phong machine's PhongPanelState (phong_board.h): its own switches, its digits, its four feeds' settings, its knobs.
PHONG_PANEL = struct.Struct("<3qdq2d30qQq" + "3q2d3q" * 4 + "10d3q")
# The live page's sky: the environment's record, the sky's picture and the clouds' (heavens_atmosphere.h, heavens_clouds.h).
SKY_RECORDS = {"environment_state": 232, "sky_texture": 24632, "cloud_texture": 65552}


def phong_panel(packet):
    """What the Phong machine's switches say of the player's own picture: its shader is the one to draw with, AUTO's
    choice included."""
    values = PHONG_PANEL.unpack(packet)
    full_shadows, _, _, _, _, shader, layers, marks = values[39:47]
    return {"powered": bool(values[0]), "shader": shader, "layers": layers, "marks": marks,
            "full_shadows": bool(full_shadows), "bounce": values[3] if math.isfinite(values[3]) else 0.}


def native_live_available(ports, map_packet=None):
    # The prior canvas advertises keyed actors through its versioned browser
    # join declaration. New canvases expose the direct camera observation.
    state=native_map_state(map_packet)
    return ("playback_events" in ports or "player_control_event" in ports) and ((state is not None and state[1] is not None) or
        "live_actor_camera" in ports or getattr(ports.get("browser_preview_join"),"size",0)==BROWSER_LIVE_JOIN.size)


def native_new_player_slots(ports, map_packet):
    """Free slots for new identities, from the machine that admits live players."""
    state = native_map_state(map_packet)
    if state is None or state[1] is None or "playback_events" not in ports:
        return None
    occupied = struct.unpack_from("<d", map_packet, MAP_STATE_HEADER.size + 3 * 8)[0]
    capacity = struct.unpack_from("<d", map_packet, MAP_STATE_HEADER.size + 12 * 8)[0]
    return int(capacity - occupied)


def native_player_seat_pools(ports, packet):
    if "playback_events" not in ports and "player_control_event" not in ports:
        return None
    state = native_map_state(packet)
    if state is None or state[1] is None:
        return None
    offset = MAP_STATE_HEADER.size
    capacity, identity_bytes = struct.unpack_from("<2d", packet, offset + 12 * 8)
    trailer = offset + (14 + int(capacity) * (5 + int(identity_bytes))) * 8
    version, = struct.unpack_from("<d", packet, trailer + 8)
    if version not in (2,3):
        return None
    public, reserved = struct.unpack_from("<2d", packet, trailer + 24)
    return int(public), int(reserved)


def gateway_graph_id(inspector):
    if inspector is not None:
        try:
            body, _ = inspector.latest()
            if body is not None:
                graph_id = json.loads(gzip.decompress(body)).get("id")
                if isinstance(graph_id, str) and graph_id:
                    return graph_id
        except (OSError, EOFError, ValueError, AttributeError):
            pass
    return None


def player_graph_id(reading):
    """The report's capture window can change while the player host stays up."""
    identity = reading.get("id")
    if not isinstance(identity, str) or not identity:
        return None
    root, separator, window = identity.rpartition("/")
    if separator and root and window == reading.get("label"):
        identity = root
    return identity + "/live page"


def actor_capability(identity, credential):
    if not isinstance(credential,str) or not re.fullmatch(r"[0-9a-f]{64}",credential):
        return False
    digest=hashlib.sha256(bytes.fromhex(credential)).hexdigest()[:32].encode("ascii")
    return secrets.compare_digest(identity,b"web-live-"+digest)


BROWSER_RENDER_MODULES = (
    "nodus_library_volunteer.js", "studio_phong_preview_worker.js", "studio_phong_gl.js",
    "marble_materials.js", "marble_light_strengths.js", "marble_field_categories.js",
    "marble_response_lineage.js", "marble_glass_preview.js", "marble_studio_table.js",
    "marble_relief.js", "marble_material_labels.js", "studio_phong_lights.js", "marble_studio_shadow.js",
    "studio_live_shaders.js", "marble_studio_dof.js",
)
PAGE_PHONG = "shaders/base_material.webgl.shadow.frag.glsl"

def decode_browser_preview_grant(packet):
    request_id,account,port,status,control,bulk=BROWSER_PREVIEW_GRANT.unpack(packet)
    accepted=status==1 and port==8769 and account==1
    return request_id,{"status":int(accepted),"account":str(account),"program":BROWSER_PREVIEW_PROGRAM,
        "control_path":"/ws/link/studio-preview/control","bulk_path":"/ws/link/studio-preview/bulk",
        "control_ticket":base64.b64encode(control).decode("ascii") if accepted else "",
        "bulk_ticket":base64.b64encode(bulk).decode("ascii") if accepted else ""}
OBJECT_REQUEST = struct.Struct("<QQiI3diI")       # ... direction of a click, or the number of a listed object (else -1)
RESULT = struct.Struct("<QiiIiQQIIII")
WALK_ORDER = struct.Struct("<qq4d")
WALK_RECEIPT = struct.Struct("<qq")
VCR_RECEIPT = struct.Struct("<QQIIII")
PLAYBACK_PRESENTED = struct.Struct("<QQ3d64s")
PLAYBACK_TRIGGER = struct.Struct("<QQ3d64s32s")
PLAYBACK_EVENT = struct.Struct("<IIQQ3d64s32s")
PLAYER_MODE = struct.Struct("<Q64sq6dQQQ")   # MapPlaybackEvent carrying MapLiveMode
PLAYER_INPUT = struct.Struct("<Q64s8dQ8x")   # MapPlaybackEvent carrying KeyedActorControl
DECISION = struct.Struct("<iiI44s")
PAGE_SIZE = 52 + 32 * DECISION.size
ROOM_QUERY = struct.Struct("<QiI")
ROOM_ANSWER_SIZE = 8 + PAGE_SIZE + 4
HAL_ORDER = struct.Struct("<Q192s")
HAL_REPLY = struct.Struct("<QIiiI3d512s")
GEOMETRY_HEADER = struct.Struct("<IIIIQQQII")
PANORAMA_VARIANT = struct.Struct("<IIQQIIIIII")
GEOMETRY_ARCHIVE_HEADER = struct.Struct("<4sIQ")
GEOMETRY_ARCHIVE_INDEX = struct.Struct("<QQQ")
GEOMETRY_MESH_HEADER = struct.Struct("<IIQ")
GEOMETRY_INPUT_HEADER = struct.Struct("<QQ")
GEOMETRY_PACKAGE_CHANNEL = 5 << 32


@functools.lru_cache(maxsize=8)
def map_identities(path):
    """Only the names and endpoint identities in a retained native package."""
    if path is None:
        return None
    rooms, portals = [], []
    try:
        with path.open(encoding="utf-8") as source:
            for line in source:
                if line.startswith("map_place "):
                    rooms.append(shlex.split(line)[1])
                elif line.startswith("map_edge "):
                    portals.append(tuple(shlex.split(line)[1:4]))
        if not rooms or len(set(rooms)) != len(rooms) or len({edge[0] for edge in portals}) != len(portals):
            return None
        return tuple(rooms), tuple(portals)
    except (OSError, ValueError, IndexError):
        return None


def recorded_map_package(take, reference):
    """Read the package channel of the recorded SGD keyframe, never its mesh."""
    try:
        stream, sequence = int(reference["stream"]), int(reference["sequence"])
        if not 0 < stream <= sequence < 2**64:
            return None
        log = take.parent.parent / "geometry-log"
        directory = log / f"geometry-{stream}"
        with (directory / "packets.index").open("rb") as index:
            if GEOMETRY_ARCHIVE_HEADER.unpack(index.read(16)) != (b"SGAR", 1, stream):
                return None
            index.seek(16 + 24 * (sequence - stream))
            recorded, _, key = GEOMETRY_ARCHIVE_INDEX.unpack(index.read(24))
            if recorded != sequence or not stream <= key <= sequence:
                return None
            index.seek(16 + 24 * (key - stream))
            recorded, offset, key_again = GEOMETRY_ARCHIVE_INDEX.unpack(index.read(24))
            if recorded != key or key_again != key or offset < 16:
                return None
        with (directory / "packets.sgd").open("rb") as packets:
            if GEOMETRY_ARCHIVE_HEADER.unpack(packets.read(16)) != (b"SGAR", 1, stream):
                return None
            packets.seek(offset)
            size, = struct.unpack("<Q", packets.read(8))
            end = offset + 8 + size
            if end > os.fstat(packets.fileno()).st_size:
                return None

            def read(layout):
                if packets.tell() + layout.size > end:
                    raise ValueError("Truncated archive header")
                return layout.unpack(packets.read(layout.size))

            def skip(size):
                if packets.tell() + size > end:
                    raise ValueError("Truncated archive range")
                packets.seek(size, os.SEEK_CUR)

            magic, version, flags, _, actual, base, _, poses, meshes = read(GEOMETRY_HEADER)
            if (magic, version, flags, actual, base) != (0x31444753, 2, 1, key, 0):
                return None
            skip(poses * 72)  # native PoseChange records
            for _ in range(meshes):
                _, vertices, _ = read(GEOMETRY_MESH_HEADER)
                skip(vertices * 24)
            count, = read(struct.Struct("<Q"))
            if count > 4096:
                return None
            package = None
            for _ in range(count):
                channel, length = read(GEOMETRY_INPUT_HEADER)
                if channel == GEOMETRY_PACKAGE_CHANNEL:
                    if package is not None or length != 64 or packets.tell() + length > end:
                        return None
                    package = packets.read(length).decode("ascii")
                else:
                    skip(length)
            if packets.tell() != end or not package or not re.fullmatch(r"[0-9a-f]{64}", package):
                return None
        retained = log / "packages" / package
        if (retained / "render-package.manifest").is_file():
            return retained / "studio-property.sdl.txt"
    except (OSError, OverflowError, ValueError, TypeError, KeyError, struct.error):
        return None


@functools.lru_cache(maxsize=1024)
def archived_route(take, current):
    """Keep historical pixels accessible; admit movement only with unchanged identities."""
    try:
        receipt = json.loads((take / "decision.json").read_text())
        panorama = json.loads((take / "panorama.json").read_text())
        ticket = int(take.name.removeprefix("take-"))
        if receipt["ticket"] != ticket or panorama["ticket"] != ticket:
            return False, None
        previous = map_identities(recorded_map_package(take, panorama["geometry_reference"]))
        if previous is None or current is None:
            return False, None
        rooms, portals = previous
        current_rooms, current_portals = current
        source, arrival, portal = receipt["request_room"], panorama["room"], receipt["request_portal"]
        if not 0 <= source < len(rooms) or not 0 <= arrival < len(rooms):
            return False, None
        details = {"source_name": rooms[source].replace("_", " ").title(),
                   "destination_name": rooms[arrival].replace("_", " ").title()}
        compatible = (source < len(current_rooms) and current_rooms[source] == rooms[source]
                      and arrival < len(current_rooms) and current_rooms[arrival] == rooms[arrival])
        if portal >= 0:
            if portal >= len(portals):
                return False, details
            details["portal_name"] = portals[portal][0]
            compatible = compatible and portal < len(current_portals) and current_portals[portal] == portals[portal]
        return compatible, details
    except (OSError, ValueError, TypeError, KeyError, AttributeError):
        return False, None


class GeometryDelivery:
    """Retain native data-dish packets for HTTP readers until its next keyframe.

    These are opaque transport messages. The native dish owns the poses,
    geometry ranges, sequence, and keyframes.
    """
    def __init__(self, maximum_bytes=64 * 1024 * 1024):
        self.maximum_bytes = maximum_bytes
        self.packets = []
        self.bytes = 0

    def clear(self):
        self.packets.clear()
        self.bytes=0

    def accept(self, packet):
        if len(packet) < GEOMETRY_HEADER.size:
            return
        magic, version, flags, _, sequence, base, _, _, _ = GEOMETRY_HEADER.unpack_from(packet)
        if magic != 0x31444753 or version != 1 or flags not in (0, 1) or not sequence:
            return
        if flags == 1:
            if base:
                return
            self.clear()
        elif not self.packets or base != self.packets[-1][0] or sequence != base + 1:
            return
        if self.bytes + len(packet) > self.maximum_bytes:
            # Wait for the next complete native keyframe instead of retaining
            # a chain that a joining reader could not replay.
            self.clear()
            return
        self.packets.append((sequence, packet))
        self.bytes += len(packet)

    def after(self, sequence):
        for packet_sequence, packet in self.packets:
            if packet_sequence > sequence or sequence > self.packets[-1][0]:
                return packet_sequence, packet
        return None


def name(raw):
    return raw.split(b"\0", 1)[0].decode("utf-8", errors="replace")


def decode_page(raw):
    room, count, label = struct.unpack_from("<ii44s", raw)
    if not 0 <= count <= 32:
        raise ValueError("Invalid decision page")
    exits = []
    for index in range(count):
        portal, destination, available, label_bytes = DECISION.unpack_from(raw, 52 + index * DECISION.size)
        exits.append(dict(portal=portal, destination=destination, available=bool(available), name=name(label_bytes)))
    return dict(room=room, name=name(label), exits=exits)


def decode_result(raw):
    ticket, room, portal, reached, action, record_ticket, frames, width, height, operation, status = RESULT.unpack(raw)
    if ticket != record_ticket:
        raise ValueError("Mismatched recording ticket")
    return dict(ticket=ticket, room=room, portal=portal, reached=bool(reached), action=action,
                recording=bool(status), frames=frames, width=width, height=height,
                video=f"/api/video/{ticket}" if status and frames else None,
                frame_url=f"/api/frames/{ticket}/" if status and frames else None)


class DataPort:
    """Client of the existing native framed TCP row on the house data dish."""
    def __init__(self, declaration, port_shift=0):
        self.port = declaration["port"] + port_shift
        if not 1 <= self.port <= 65535:
            raise ValueError("The native data port is outside the TCP port range")
        self.size = declaration["bytes"]
        self.outgoing = declaration["outgoing"]
        self.capacity = declaration["slots"]
        self.socket = None
        self.next_connect = 0.
        self.pending = deque()
        self.received = deque()
        self.buffer = bytearray()
        self.received_this_connection = False

    def connect(self):
        now=time.monotonic()
        if self.socket is not None or now < self.next_connect:
            return
        self.next_connect=now+1.
        try:
            sock=socket.create_connection(("127.0.0.1",self.port),timeout=.1)
            # ContractListener's existing 72-byte Hello, protocol version 2.
            sock.sendall(struct.pack("<II8Q",0x31434E4E,5,1,self.port,2,0,0,0,0,0))
            sock.setblocking(False)
            self.socket=sock
        except OSError:
            if 'sock' in locals():sock.close()

    def publish(self,data):
        if self.outgoing or self.socket is None or len(self.pending)>=self.capacity or len(data)!=self.size:
            return False
        self.pending.append(memoryview(struct.pack("<Q",len(data))+data))
        return True

    def consume(self):
        return self.received.popleft() if self.received else None

    def poll(self):
        if self.socket is None:return
        try:
            if not self.outgoing:
                # The native reader can disconnect even when no orders are
                # queued. Detect its FIN before accepting a later order on
                # an obsolete connection.
                try:
                    if not self.socket.recv(1, socket.MSG_PEEK):
                        raise ConnectionError("native port closed")
                except BlockingIOError:
                    pass
            while self.pending:
                count=self.socket.send(self.pending[0])
                if count<=0:raise ConnectionError("native port closed")
                if count<len(self.pending[0]):
                    self.pending[0]=self.pending[0][count:]
                    break
                self.pending.popleft()
            if not self.outgoing:return
            while len(self.received)<self.capacity:
                if len(self.buffer)>=8:
                    length=struct.unpack_from("<Q",self.buffer)[0]
                    limit=self.size if self.size>0 else 64*1024*1024
                    if not 0<length<=limit or (self.size>0 and length!=self.size):
                        raise ValueError("native port record length mismatch")
                    if len(self.buffer)>=8+length:
                        self.received.append(bytes(self.buffer[8:8+length]))
                        self.received_this_connection=True
                        del self.buffer[:8+length]
                        continue
                data=self.socket.recv(1024*1024)
                if not data:raise ConnectionError("native port closed")
                self.buffer.extend(data)
        except BlockingIOError:
            return
        except (OSError,ValueError):
            self.close()

    def close(self):
        if self.socket is not None:self.socket.close()
        self.socket=None
        self.buffer.clear()
        self.pending.clear()
        self.received.clear()
        self.received_this_connection=False


class GraphTransport:
    """REST catalogue and client of the native house's data-dish network.

    The native house host owns the graph and its system ports. This process
    has no graph handle, device loop, scheduler, or simulation.
    """
    def __init__(self, canvas, ports, map_path=None, *, port_shift=0):
        self.port_shift = port_shift
        self.lock = threading.Lock()
        # Live sockets wait on this for new camera and geometry state.
        self.changed = threading.Condition(self.lock)
        self.generation = 0
        self.live_cameras = {}
        # A publisher wakes the relay, which owns every native socket.
        self.woken, self.wake = socket.socketpair()
        self.woken.setblocking(False)
        self.wake.setblocking(False)
        self.stop = threading.Event()
        self.page = None
        self.display = None
        self.display_sequence = 0
        self.results = {}
        self.requests = {}
        self.interrupted = set()
        self.respawns = {}
        self.relocations = {}
        self.current_node = 0
        self.recording_progress = {}
        self.room_answers = {}
        self.hal_orders = {}
        self.hal_replies = {}
        self.geometry_delivery = GeometryDelivery()
        self.map_state_packet = None
        self.map_frame_packet = None
        self.environment_state_packet = None
        self.phong_panel = None
        self.belongings, self.belongings_asked = {}, None
        self.player_state_asked = None
        self.sky_pictures, self.sky_serial = {}, 0
        self.avatar_health = {}
        self.browser_preview_grants = {}
        self.browser_actor_sessions = {}
        self.browser_preview_frame = None
        self.failure = None
        self.render_assets = Path(map_path).parent if map_path else canvas.parent / "game"
        self.render_shaders = self.render_assets / "browser-shaders"
        self.portal_catalog = load_portal_catalog(map_path) if map_path else {}
        self.recordings = canvas.parent / "vcr"
        self.current_map = map_identities(Path(map_path) if map_path else self.render_assets / "studio-property.sdl.txt")
        self._load_recordings(self.recordings)
        self.port_directory=Path(ports)
        self.ports={}
        self.page=self.cached_page(-1,0)
        self.load_ports()

    def load_ports(self):
        if self.ports or not self.port_directory.is_file():return
        try:
            declarations=json.loads(self.port_directory.read_text(encoding="utf-8"))["ports"]
        except (OSError, ValueError, KeyError):
            # The native house builder may still be writing its port manifest.
            return
        ports={entry["name"]:DataPort(entry,self.port_shift) for entry in declarations}
        missing={"remote_decision","remote_result","journey_decisions","room_decision_query","room_decision_answer"}-ports.keys()
        if "player_control_event" in ports:
            mode=ports["player_control_event"]
            state=ports.get("data_map_state")
            if mode.outgoing or mode.size!=PLAYER_MODE.size or not state or not state.outgoing:
                raise RuntimeError("Player machine needs its event input and network state output")
        elif missing:raise RuntimeError(f"Native data dish lacks ports {sorted(missing)}")
        self.ports=ports

    def recording_route(self,ticket):
        return archived_route(self.recordings / f"take-{ticket}", self.current_map)

    def cached_page(self,room,source_node=None):
        # A disconnected catalogue can expose only routes the native recorder
        # has actually completed. It cannot create a new route or mark a new
        # portal available. Reconnection restores the native room query.
        records=[r for r in self.results.values() if r and r.get("reached") and r.get("recording")
                 and self.recording_route(r["ticket"])[0]]
        if room<0:
            root=next((r for r in records if r.get("source_node",0)==0),None)
            if root is None:return None
            room=root.get("request_room",root["room"])
        exits={}
        label=str(room)
        for r in records:
            source=r.get("request_room",r["room"])
            portal=r.get("request_portal",r["portal"])
            if portal<0:continue
            details=self.portal_catalog.get((source,portal),{})
            if source==room:
                label=details.get("source_name",label)
                if source_node is not None and r.get("source_node",0)!=source_node:continue
                exits[portal]={"portal":portal,"destination":r.get("arrival_room",-1),"available":True,
                               "name":details.get("destination_name",str(r.get("arrival_room",-1))),**details}
            elif r.get("arrival_room")==room:
                label=details.get("destination_name",label)
        return {"room":room,"name":label,"exits":list(exits.values())} if records else None

    def _load_recordings(self, directory):
        # The graph writes the durable receipt after finalizing its VCR
        # stream. Repeating that exact ticket is retrieval, not a new walk.
        for manifest in directory.glob("take-*/decision.json"):
            try:
                result = json.loads(manifest.read_text())
                ticket = int(result["ticket"])
                if manifest.parent.name != f"take-{ticket}" or ticket <= 0 or not result["recording"]:
                    continue
                size = result["width"] * result["height"] * 4 * result["frames"]
                if size <= 0:
                    continue
                if result.get("codec") == "ffv1":
                    if (manifest.parent / "frames.mkv").stat().st_size <= 0:
                        continue
                elif (manifest.parent / "frames.rgba").stat().st_size != size:
                    continue
                result["video"] = f"/api/video/{ticket}"
                result["frame_url"] = f"/api/frames/{ticket}/"
                request = (result["request_room"], result["request_portal"],result.get("source_node",0))
                if result.get("object_index") is not None:
                    request+= ("object",result["object_index"])
                elif result.get("object_ray") is not None:
                    request+= (result["object_side"],tuple(result["object_ray"]))
                self.results[ticket] = result
                self.requests[ticket] = request
            except (OSError, ValueError, TypeError, KeyError):
                continue

    def publish(self, key, data):
        if not (self.native_ready() and key in self.ports and self.ports[key].publish(data)):
            return False
        try:
            self.wake.send(b"\0")
        except BlockingIOError:
            pass    # a wake is already waiting
        return True

    def native_ready(self):
        # A builder can bind a row's listening socket while laying a house.
        # Only actual graph output proves that there is a running peer.
        return any(port.socket is not None and port.received_this_connection
                   for port in self.ports.values() if port.outgoing)

    def consume(self, key, size=None):
        if key not in self.ports:return None
        packet=self.ports[key].consume()
        if packet is not None and size is not None and len(packet)!=size:
            raise ValueError(f"Unexpected packet size on {key}")
        return packet

    def start(self):
        self.thread = threading.Thread(target=self._run_transport, name="Nodus data dish network", daemon=True)
        self.thread.start()

    def _run_transport(self):
        try:
            self._relay()
        except Exception as exc:
            with self.lock:
                self.failure = str(exc)
            print("Remote port transport failed:", exc, file=sys.stderr, flush=True)

    def _relay(self):
        while not self.stop.is_set():
            with self.lock:
                self.load_ports()
            # Socket reconnects can take a full timeout per lane when the
            # native house is between runs. Keep archive HTTP reads available.
            for connection in self.ports.values():connection.connect()
            with self.lock:
                was_ready=self.native_ready()
                hal_connections={key for key in ("hal_navigation_order","hal_navigation_reply")
                                 if key in self.ports and self.ports[key].socket is not None}
                for connection in self.ports.values():connection.poll()
                if was_ready and not self.native_ready():
                    self.interrupted.update(ticket for ticket,result in self.results.items() if result is None)
                if (was_ready and not self.native_ready()) or any(self.ports[key].socket is None for key in hal_connections):
                    for ticket,result in self.hal_replies.items():
                        if result is None:self.hal_replies[ticket]={"ticket":ticket,"interrupted":True}
                while (packet:=self.consume("hal_navigation_reply",HAL_REPLY.size)) is not None:
                    ticket,status,room,portal,_,x,y,z,message=HAL_REPLY.unpack(packet)
                    if ticket in self.hal_orders:
                        self.hal_replies[ticket]={"ticket":ticket,"status":status,"room":room,"portal":portal,
                                                  "eye":[x,y,z],"text":message.split(b"\0",1)[0].decode("utf-8","replace")}
                if "data_geometry" in self.ports and not self.ports["data_geometry"].received_this_connection:
                    self.geometry_delivery.clear()
                fresh=False
                while (packet:=self.consume("data_geometry")) is not None:
                    self.geometry_delivery.accept(packet)
                    fresh=True
                while (packet:=self.consume("phong_panel",PHONG_PANEL.size)) is not None:
                    panel=phong_panel(packet)
                    if panel!=self.phong_panel:
                        self.phong_panel=panel
                        fresh=True
                while (packet:=self.consume("data_belongings")) is not None:
                    told=native_belongings(packet)
                    if told is not None:
                        self.belongings=told
                        fresh=True
                # What was told before this connection is gone: ask for it, once a connection.
                asked=tuple(self.ports[key].socket if key in self.ports else None for key in ("data_belongings","belongings_ask"))
                if None not in asked and asked!=self.belongings_asked and self.publish("belongings_ask",struct.pack("<4q",0,0,11,0)):
                    self.belongings_asked=asked
                if "data_map_state" in self.ports and not self.ports["data_map_state"].received_this_connection:
                    self.map_state_packet=None
                    self.live_cameras.clear()
                    if "player_control_event" in self.ports:
                        pair = (self.ports["player_control_event"].socket, self.ports["data_map_state"].socket)
                        if None not in pair and self.player_state_asked != pair:
                            # MapPlaybackEvent::network_request. Never synthesize a seat offer.
                            if self.publish("player_control_event", struct.pack("<Q", 6) + bytes(PLAYER_MODE.size-8)):
                                self.player_state_asked = pair
                map_state=None
                while (packet:=self.consume("data_map_state")) is not None:
                    self.map_state_packet=map_state=packet
                if map_state is not None:
                    state=native_map_state(map_state)
                    self.live_cameras=state[1] if state and state[1] is not None else {}
                    fresh=True
                if fresh:
                    self.generation+=1
                    self.changed.notify_all()
                if "avatar_health" in self.ports and self.ports["avatar_health"].socket is None:self.avatar_health.clear()
                while (packet:=self.consume("avatar_health",AVATAR_HEALTH.size)) is not None:
                    actor,volume,pressure,unconscious,reserved=AVATAR_HEALTH.unpack(packet)
                    if not reserved and unconscious in (0,1) and all(math.isfinite(n) and n>=0 for n in (volume,pressure)):
                        self.avatar_health[actor]={"actor":actor,"volume_fraction":volume,"pressure":pressure,"unconscious":bool(unconscious)}
                while (packet:=self.consume("data_map_frame")) is not None:
                    self.map_frame_packet=packet
                while (packet:=self.consume("browser_preview_grant",BROWSER_PREVIEW_GRANT.size)) is not None:
                    request_id,answer=decode_browser_preview_grant(packet)
                    if request_id in self.browser_preview_grants:
                        created,_=self.browser_preview_grants[request_id]
                        self.browser_preview_grants[request_id]=(created,answer)
                while (packet:=self.consume("browser_preview_frame")) is not None:
                    self.browser_preview_frame=packet
                while (packet:=self.consume("environment_state",232)) is not None:
                    self.environment_state_packet=packet
                    self.sky_serial+=1
                for key in ("sky_texture","cloud_texture"):
                    while (packet:=self.consume(key,SKY_RECORDS[key])) is not None:
                        self.sky_pictures[key]=packet
                        self.sky_serial+=1
                while self.consume("data_bake_camera",64) is not None:
                    pass
                while (page := self.consume("journey_decisions", PAGE_SIZE)) is not None:
                    self.page = decode_page(page)
                    for exit in self.page["exits"]:
                        exit.update(self.portal_catalog.get((self.page["room"], exit["portal"]), {}))
                if "room_decision_answer" in self.ports:
                    while (packet := self.consume("room_decision_answer",ROOM_ANSWER_SIZE)) is not None:
                        ticket=struct.unpack_from("<Q",packet)[0]
                        page=decode_page(packet[8:8+PAGE_SIZE])
                        for exit in page["exits"]:
                            exit.update(self.portal_catalog.get((page["room"],exit["portal"]),{}))
                        if ticket in self.room_answers:self.room_answers[ticket]=page
                while (result := self.consume("remote_result", RESULT.size)) is not None:
                    decoded = decode_result(result)
                    self.results[decoded["ticket"]] = decoded
                    # A bake result is an archive receipt. Player location is
                    # published separately by the viewer's presentation port.
                if "recording_progress" in self.ports:
                    while (progress := self.consume("recording_progress",VCR_RECEIPT.size)) is not None:
                        ticket,frames,width,height,operation,status=VCR_RECEIPT.unpack(progress)
                        self.recording_progress[ticket]=frames
            self._await_house()

    def _await_house(self):
        """Sleep until the house sends, a publisher wakes the relay, or a reconnect is due."""
        inbound=[port.socket for port in self.ports.values() if port.outgoing and port.socket is not None]
        try:
            if self.woken in select.select([self.woken,*inbound],[],[],1/60)[0]:
                self.woken.recv(4096)
        except (OSError,ValueError):
            self.stop.wait(1/60)    # a port closed between the list and the wait

    def live_camera(self,session,identity):
        camera=self.live_cameras.get(session)
        return camera if camera and camera["identity"].encode("utf-8")==identity else None

    def submit(self, ticket, room, portal, background=False, source_node=None):
        with self.lock:
            prior = self.requests.get(ticket)
            if prior is not None:
                return 202 if prior[:2]==(room,portal) and (source_node is None or prior[2]==source_node) else 409
            source=self.current_node if source_node is None else source_node
            if any(result is None for result in self.respawns.values()):
                return 503
            port="backbone_decision" if background else "remote_decision"
            if port not in self.ports or not self.publish(port, REQUEST.pack(ticket, room, portal,source)):
                return 503
            self.requests[ticket] = (room, portal,source)
            self.results[ticket] = None
            return 202

    def query_room(self,ticket,room,source_node=None):
        with self.lock:
            if ticket in self.room_answers:return True
            if "room_decision_query" not in self.ports or not self.publish("room_decision_query",ROOM_QUERY.pack(ticket,room,0)):
                page=self.cached_page(room,source_node)
                if page is None:return False
                self.room_answers[ticket]=page
                return True
            self.room_answers[ticket]=None
            return True

    def submit_object(self,ticket,room,source,side,direction,listed=None):
        with self.lock:
            request=(room,-1,source,side,tuple(direction)) if listed is None else (room,-1,source,"object",listed)
            prior=self.requests.get(ticket)
            if prior is not None:return 202 if prior==request else 409
            if not self.publish("object_decision",OBJECT_REQUEST.pack(ticket,source,room,side,*direction,-1 if listed is None else listed,0)):
                return 503
            self.requests[ticket]=request
            self.results[ticket]=None
            return 202

    def submit_hal(self,ticket,command):
        with self.lock:
            if ticket in self.hal_orders:
                return 202 if self.hal_orders[ticket]==command else 409
            if not self.publish("hal_navigation_order",HAL_ORDER.pack(ticket,command)):
                return 503
            self.hal_orders[ticket]=command
            self.hal_replies[ticket]=None
            return 202

    def respawn(self, ticket):
        with self.lock:
            if ticket in self.respawns:
                return 202
            if any(result is None for result in self.results.values()):
                return 409
            if any(result is None for result in self.respawns.values()):
                return 503
            # WalkOperation::reset is the graph's existing reset request.
            if not self.publish("walk_order", WALK_ORDER.pack(ticket, 1, 0., 0., 0., 0.)):
                return 503
            self.respawns[ticket] = None
            return 202

    def relocate(self,ticket,recording,eye):
        with self.lock:
            if ticket in self.respawns:
                return 202 if self.relocations.get(ticket)==recording else 409
            if any(result is None for result in self.results.values()) or any(result is None for result in self.respawns.values()):
                return 409
            # The recorded arrival is a native WalkOperation::place request.
            # The walker owns its position, contacts and ensuing room decision.
            if not self.publish("walk_order",WALK_ORDER.pack(ticket,7,*eye,1.)):
                return 503
            self.relocations[ticket]=recording
            self.respawns[ticket]=None
            return 202

    def close(self):
        self.stop.set()
        self.thread.join()
        for connection in self.ports.values():connection.close()
        self.woken.close()
        self.wake.close()


def player_event_port(ports):
    return "player_control_event" if "player_control_event" in ports else "playback_events"


def held_player_session(admissions, identity, reserved):
    """A stored actor can retain inventory without occupying a live seat."""
    return next((sid for sid, seat in admissions.items()
                 if seat["identity"] == identity.decode() and seat["guest"] == (not reserved)), None)


def rejoin_offers(portal, headers, graph, admissions, owners):
    """Show only the caller's existing native seat, without changing the machine's open counts.

    Ordinary graph polls use the previously verified cookie fingerprint. If the
    gateway restarted, revalidate a cookie against Meowdoku for unclaimed seats.
    This is only visibility. Join always verifies the live credential again.
    """
    offers = {}
    unclaimed = set()
    for sid, seat in admissions.items():
        reserved = not seat["guest"]
        owner = owners.get(seat["identity"].encode())
        if not owner or owner[1] != sid or not isinstance(owner[0], Player) or owner[0].graph != graph:
            unclaimed.add(reserved)
        elif owner[0].reserved == reserved and owner[0].matches(headers):
            offers["reserved_rejoin" if reserved else "public_rejoin"] = True
    for reserved in unclaimed:
        key = "reserved_rejoin" if reserved else "public_rejoin"
        if key not in offers:
            player = portal.verify(headers, reserved, graph)
            if player and held_player_session(admissions, player.identity, reserved):
                offers[key] = True
    return offers


def admitted_player(transport, session, headers):
    """A live seat receipt from the machine. A queued entry alone confers no access."""
    state = native_map_state(getattr(transport, "map_state_packet", None), seats=True)
    if not state or state[1] is None:
        return None
    seat = state[1].get(session)
    if seat is None:
        return None
    identity = seat["identity"].encode()
    owner = transport.browser_actor_sessions.get(identity)
    if (not owner or owner[1] != session or not isinstance(owner[0], Player)
            or not owner[0].matches(headers) or owner[0].reserved == seat["guest"]):
        return None
    return {**seat, "graph": owner[0].graph, "session": str(session)}


def handler_for(transport, recordings, public_game=False, inspector=None, map_path=None,
                text_terminal=None, portal=None, graph_port=None, gateways=None, player_page=None):
    # Only the configured, installed player build is public. Never resolve a
    # path supplied by the browser or expose a row cache or the source tree.
    player_assets = {}
    override = os.environ.get("NODUS_PLAYER_WASM_ROOT")
    root = Path(override) if override else Path(__file__).resolve().parents[1] / "build" / "web_headless"
    if portal and (override or root.is_dir()):
        for name in ("shell.mjs", "worker.mjs", "nodus_headless.mjs", "nodus_headless.wasm"):
            asset = root / name
            if not asset.is_file() or not asset.stat().st_size:
                raise ValueError(f"Missing browser Nodus product {name}")
            player_assets["/web_headless/" + name] = asset

    def current_graph():
        if graph_port is None:
            return gateway_graph_id(inspector), []
        # This loopback listener belongs to the same launch as the device ports.
        # Read it outside the FIFO lock. A missing peer must never be advertised.
        conn = http.client.HTTPConnection("127.0.0.1", graph_port, timeout=2)
        try:
            conn.request("GET", "/api/graph")
            response = conn.getresponse()
            if response.status != 200:
                return None, []
            graph = json.loads(response.read(16 * 1024 * 1024))
            graph_id = player_graph_id(graph)
            if not graph_id:
                return None, []
            links = [link["connection"] for link in graph.get("connections", [])
                     if re.fullmatch("[0-9a-f]{16,128}", link.get("connection", ""))
                     and int(link["connection"],16)]
            return graph_id, links
        except (http.client.HTTPException, OSError, ValueError, TypeError, AttributeError):
            return None, []
        finally:
            conn.close()


    ffmpeg = os.environ.get("NODUS_VCR_FFMPEG") or shutil.which("ffmpeg")
    decode_lock = threading.Lock()

    photos = house_photos.Album(recordings.parent / "photos", map_path)
    controls = house_photos.read_controls(map_path)
    cameras = [] if map_path is None else house_photos.standing_cameras(
        map_path.with_name("camera-heads.txt"), controls)
    objects = house_objects.read(map_path)

    def recording_route(ticket):
        lookup = getattr(transport, "recording_route", None)
        return lookup(ticket) if lookup else (True, None)

    def submit_hal_request(body):
        if "hal_navigation_order" not in getattr(transport,"ports",{}):
            return 404,{"error":"Native HAL navigation unavailable"}
        try:
            ticket=body["ticket"]
            command=body["command"].encode("utf-8")
            if type(ticket)!=int or not 0<ticket<2**53 or not 0<len(command)<192 or b"\0" in command:raise ValueError()
        except (ValueError,KeyError,TypeError,AttributeError):
            return 400,{"error":"Expected a ticket and text command of at most 191 UTF-8 bytes"}
        status=transport.submit_hal(ticket,command)
        return status,{"ticket":ticket,"result":f"/api/hal/navigation/{ticket}"} if status==202 else {"error":"HAL command unavailable or conflicting ticket"}

    def hal_result(ticket):
        with transport.lock:
            known=ticket in transport.hal_replies
            reply=transport.hal_replies.get(ticket)
        if not known:return 404,{"error":"Unknown HAL ticket"}
        if reply is None:return 202,{"ticket":ticket}
        return 200,dict(reply)

    def hal_mcp(message):
        # The existing SpeakToMe MCP dispatcher already implements tool
        # schemas, argument validation, errors and protocol negotiation.
        from speaktome_mcp.server import Server, ToolFail, _obj
        server=Server(None)
        ticket={"type":"integer","minimum":1,"maximum":2**53-1,"description":"Unique order ticket; reuse it when retrying the same command."}
        command={"type":"string","minLength":1,"maxLength":191,"description":"inspect, look, or go followed by an exact adjacent room name or portal ID."}
        def outcome(status, body):
            if status>=400:raise ToolFail(body["error"],status=status)
            return {"http_status":status,**body}
        server.table={
            "hal_navigation_order":("Submit an actual Resident navigation order to the powered HAL. Acceptance is asynchronous.",
                _obj({"ticket":ticket,"command":command},["ticket","command"]),lambda args:outcome(*submit_hal_request(args))),
            "hal_navigation_reply":("Read native completion or current pending status for a HAL order. A completed walk reports the actual room and eye.",
                _obj({"ticket":ticket},["ticket"]),lambda args:outcome(*hal_result(args["ticket"])))
        }
        response=server.handle(message)
        if isinstance(message,dict) and message.get("method")=="initialize" and response and "result" in response:
            response["result"]["serverInfo"]["name"]="Marble Studio HAL"
            response["result"]["instructions"]="Use inspect to learn the Resident's physical power, place and available portal names. Submit go only for those native destinations. Check the indicated ticket for actual completion."
        return response

    def panorama_file(ticket):
        take = recordings / f"take-{ticket}"
        try:
            metadata = json.loads((take / "panorama.json").read_text())
            if metadata["ticket"] != ticket or metadata["width"] != 2 * metadata["height"] or metadata["height"] <= 0:
                return None
            # A completed native variant receipt certifies the same recorded
            # camera, environment and geometry. Prefer its best arrival tier;
            # the original take remains the authority for navigation.
            best = None
            provenance = ("eye", "room", "environment", "geometry_reference")
            if all(metadata.get(key) is not None for key in provenance):
                for directory in (take / "variants").glob("arrival-q*-e0-w*"):
                    try:
                        magic, version, node, ordinal, quality, exposure, width, height, status, reserved = (
                            PANORAMA_VARIANT.unpack((directory / "variant.native").read_bytes())
                        )
                        if (magic != int.from_bytes(b"VCQV", "little") or version != 1 or node != ticket
                                or ordinal != 2**64 - 1 or not quality or exposure or status != 1 or reserved
                                or width != 2 * height or not 0 < height <= 4096 or width < metadata["width"]
                                or directory.name != f"arrival-q{quality}-e0-w{width}"):
                            continue
                        variant = json.loads((directory / "panorama.json").read_text())
                        image = directory / "panorama.webp"
                        if (variant["ticket"] == ticket and variant["width"] == width and variant["height"] == height
                                and all(variant.get(key) == metadata[key] for key in provenance)
                                and image.is_file() and image.stat().st_size):
                            rank = (quality, width)
                            if best is None or rank > best[0]:
                                best = rank, image
                    except (OSError, ValueError, TypeError, KeyError, struct.error):
                        continue
            if best is not None:
                return best[1]
            for filename in ("panorama.webp", "panorama.png"):
                image = take / filename
                if image.is_file() and image.stat().st_size:
                    return image
        except (OSError, ValueError, TypeError, KeyError):
            pass
        return None

    def delivery(result):
        path = recordings / f'take-{result["ticket"]}' / "playback.mp4"
        manifest=path.parent/"decision.json"
        if manifest.is_file():
            receipt=json.loads(manifest.read_text())
            result={**result,**{key:receipt[key] for key in ("source_node","object","object_index","object_side","object_ray","arrival_direction") if key in receipt}}
            compatible, recorded_labels = recording_route(result["ticket"])
            result={**result,"archive_compatible":compatible}
            if not compatible:
                for key in ("source_name","destination_name","direction","doorway","portal_name","portal_threshold"):
                    result.pop(key,None)
                result.update(recorded_labels or {})
        if result.get("recording") and path.is_file() and path.stat().st_size:
            result = {**result, "playback": f'/api/playback/{result["ticket"]}'}
        if result.get("recording") and panorama_file(result["ticket"]):
            result = {**result, "panorama": f'/api/panorama/{result["ticket"]}'}
            metadata=json.loads((path.parent/"panorama.json").read_text())
            result={**result,"arrival_eye":metadata.get("eye"),"arrival_room":metadata.get("room"),
                    "object_pick":(path.parent/"panorama.geometry").is_file()}
        camera=path.parent/"camera.jsonl"
        if result.get("recording") and camera.is_file():
            with camera.open() as stream:
                first=json.loads(stream.readline())
            if first.get("panoramic"):
                result={**result,"projection":"equirectangular","camera_url":f'/api/camera/{result["ticket"]}',
                        "departure_eye":first["eye"],"departure_direction":first["direction"]}
        return result

    @functools.lru_cache(maxsize=4)
    def decoded_span(path, start, count, frame_size):
        if not ffmpeg:
            raise OSError("FFmpeg is unavailable for VCR playback")
        pixels = subprocess.run([ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin",
                                 "-ss", f"{start / 25:.2f}", "-i", str(path),
                                 "-frames:v", str(count), "-f", "rawvideo", "-pix_fmt", "rgba", "pipe:1"],
                                check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                timeout=30).stdout
        if len(pixels) != frame_size * count:
            raise ValueError("Incomplete compressed recording")
        return pixels

    class Handler(BaseHTTPRequestHandler):
        def json(self, status, data):
            body = json.dumps(data).encode()
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        # The gateway admits every request (owner, 2026-12-22: no token
        # admission). It is bound to loopback; the public route is Apache's.
        def allowed(self):
            with transport.lock:
                failure = transport.failure
            if failure:
                self.json(503, {"error": failure})
                return False
            # Visitors look and play. The clock, the recorded journeys' background work and HAL are this machine's own.
            if (self.path in ("/api/backbone","/api/environment/clock","/mcp/hal") or
                    self.path.startswith("/api/hal/")) and not house_graph.at_home(self.headers):
                self.json(403, {"error": "Only the house's own machine may do this"})
                return False
            return True

        def owns(self,owner,body):
            if isinstance(owner[0], Player):
                return "credential" not in body and owner[0].matches(self.headers)
            return (not portal and isinstance(body.get("credential"),str)
                    and secrets.compare_digest(owner[0],body["credential"]))

        def graph_account_admin(self):
            if portal is None:
                return False
            if self.command == "POST" and not portal.same_origin(self.headers):
                return False
            if self.command == "GET" and self.headers.get("Sec-Fetch-Site") == "cross-site":
                return False
            return portal.account_admin(self.headers)

        def text_command(self):
            if text_terminal is None:
                return self.json(404, {"error": "This instance has no text terminal"})
            # The enabled gateway grants its terminal to this play page.
            origin = self.headers.get("Origin")
            host = self.headers.get("Host")
            if portal and not portal.same_origin(self.headers):
                return self.json(403, {"error": "Same-origin HTTPS required"})
            if not portal and (self.headers.get("Sec-Fetch-Site") == "cross-site" or
                               (origin is not None and origin not in (f"https://{host}", f"http://{host}"))):
                return self.json(403, {"error": "Same-origin request required"})
            if self.headers.get_content_type() != "application/json":
                return self.json(415, {"error": "JSON only"})
            try:
                lengths = self.headers.get_all("Content-Length", [])
                if self.headers.get("Transfer-Encoding") or len(lengths) != 1 or not 0 < int(lengths[0]) <= 2048:
                    self.close_connection = True
                    raise ValueError
                length = int(lengths[0])
                body = json.loads(self.rfile.read(length))
                if (not isinstance(body, dict) or not isinstance(body.get("command"), str)
                        or type(body.get("wait_for_gemma", False)) is not bool):
                    raise ValueError
            except (ValueError, UnicodeError):
                return self.json(400, {"error": "Expected a text command"})
            started = False
            try:
                arguments = {"wait_for_gemma": True} if body.get("wait_for_gemma") else {}
                if getattr(text_terminal, "seated", False):
                    if portal is None or not portal.same_origin(self.headers) or set(body) - {"command", "session", "wait_for_gemma"} or "session" not in body:
                        return self.json(403, {"error": "An admitted text seat is required"})
                    if not isinstance(body["session"], str) or not re.fullmatch("[1-9][0-9]{0,18}", body["session"]):
                        return self.json(400, {"error": "Invalid player session"})
                    session = int(body["session"])
                    with transport.lock:
                        seat = admitted_player(transport, session, self.headers)
                    if not seat or seat["graph"] != current_graph()[0]:
                        return self.json(403, {"error": "This is not your active seat"})
                    arguments["player"] = (seat["identity"].encode(), session)
                    if getattr(text_terminal, "safe", None) is not None:
                        keys = self.headers.get_all("Idempotency-Key", [])
                        if keys and (len(keys) != 1 or not re.fullmatch(r"[a-zA-Z0-9_-]{16,64}", keys[0])):
                            return self.json(400, {"error": "Invalid purchase turn ID"})

                        def authorize(identity, number):
                            with transport.lock:
                                current = admitted_player(transport, number, self.headers)
                            # The rack-mounted Safe selects its ledger from the admitted role.
                            # Re-read that role when the original order arrives.
                            return (number == session and current is not None
                                    and current["guest"] == seat["guest"]
                                    and current["identity"] == identity == seat["identity"]
                                    and current["graph"] == seat["graph"] == current_graph()[0])

                        arguments.update(authorize=authorize, turn=keys[0] if keys else None,
                                         guest=seat["guest"])
                elif "session" in body:
                    return self.json(409, {"error": "This terminal cannot address a player"})
                with text_terminal.command(body["command"], **arguments) as events:
                    self.send_response(200)
                    self.send_header("Content-Type", "application/x-ndjson")
                    self.send_header("Cache-Control", "no-store")
                    self.send_header("Connection", "close")
                    self.end_headers()
                    self.close_connection = True
                    started = True
                    for event in events:
                        self.wfile.write(json.dumps(event).encode() + b"\n")
                        self.wfile.flush()
            except TerminalBusy as error:
                return self.json(409, {"error": str(error)})
            except ValueError as error:
                if not started:
                    return self.json(400, {"error": str(error)})
                try:
                    self.wfile.write(b'{"error":"Invalid native adventure reply"}\n')
                except OSError:
                    pass
            except (BrokenPipeError, ConnectionResetError):
                if not started:
                    return self.json(503, {"error": "The native text terminal is unavailable"})
            except OSError:
                if not started:
                    return self.json(503, {"error": "The native text terminal is unavailable"})
                try:
                    self.wfile.write(b'{"error":"Connection to the native adventure ended"}\n')
                except OSError:
                    pass

        def file_range(self, path, size, content_type, description):
            first, last = 0, size - 1
            requested = self.headers.get("Range")
            if requested:
                span = re.fullmatch(r"bytes=(\d+)-(\d+)", requested)
                if not span:
                    return self.json(416, {"error": "Use an explicit byte range"})
                first, last = map(int, span.groups())
                if not 0 <= first <= last < size:
                    return self.json(416, {"error": f"Range outside {description}"})
            self.send_response(206 if requested else 200)
            self.send_header("Content-Type", content_type)
            self.send_header("Accept-Ranges", "bytes")
            self.send_header("Content-Length", str(last - first + 1))
            if requested:
                self.send_header("Content-Range", f"bytes {first}-{last}/{size}")
            self.end_headers()
            with path.open("rb") as stream:
                stream.seek(first)
                remaining = last - first + 1
                while remaining:
                    block = stream.read(min(remaining, 1024 * 1024))
                    if not block:
                        break
                    self.wfile.write(block)
                    remaining -= len(block)

        def do_POST(self):
            if gateways and gateways.forward(self):
                return
            if self.path == "/api/play/text":
                return self.text_command()
            if not self.allowed():
                return
            if self.path=="/api/graph/row":
                return house_rows.change(self, inspector) if inspector else self.json(404, {"error": "No graph report here"})
            if self.path=="/api/graph/kit":
                return house_kits.change(self, inspector) if inspector else self.json(404, {"error": "No graph report here"})
            if self.path=="/api/graph/contract":
                return house_graph.change(self, inspector) if inspector else self.json(404, {"error": "No graph report here"})
            if portal and self.path.startswith("/api/live/") and not portal.same_origin(self.headers):
                return self.json(403, {"error": "Same-origin HTTPS required"})
            if self.path in ("/api/live/join", "/api/live/identity"):
                try:
                    length=int(self.headers.get("Content-Length","0"))
                    if not 0<length<=1024:raise ValueError()
                    body=json.loads(self.rfile.read(length))
                    if not isinstance(body,dict) or any(type(body.get(k, False)) is not bool for k in ("guest","reserve")):
                        raise ValueError()
                    if body.get("guest") and body.get("reserve"):raise ValueError()
                    if portal and set(body)-{"graph","guest","reserve","ticket","ordinal","direction"}:
                        raise ValueError()
                    expected_graph=body.get("graph")
                    if expected_graph is not None and (not isinstance(expected_graph,str) or not expected_graph or len(expected_graph)>512):
                        raise ValueError()
                    ticket=body.get("ticket",0);ordinal=body.get("ordinal");direction=body.get("direction",[0.,0.,0.])
                    if type(ticket)!=int or not 0<=ticket<2**53 or (ordinal is not None and (type(ordinal)!=int or not 0<=ordinal<2**53)):
                        raise ValueError()
                    if len(direction)!=3 or any(type(x) not in (int,float) or not math.isfinite(x) for x in direction):raise ValueError()
                    if ticket and abs(math.hypot(*direction)-1.)>1e-6:raise ValueError()
                    if not ticket and ordinal is not None:raise ValueError()
                except (ValueError,TypeError,KeyError,AttributeError,OverflowError):
                    return self.json(400,{"error":"Invalid live player enrollment"})
                graph = current_graph()[0]
                if expected_graph is not None and graph != expected_graph:
                    return self.json(409,{"error":"The player gateway no longer serves this graph"})
                wants_reserved = body.get("reserve") is True
                if portal:
                    if not graph:
                        return self.json(503, {"error": "No live player graph"})
                    credential = portal.verify(self.headers, wants_reserved, graph)
                    if not credential:
                        return self.json(403, {"error": "A signed-in account is required" if wants_reserved else "Guest cookie required"})
                    identity = credential.identity
                    if self.path == "/api/live/identity":
                        return self.json(200, {"identity": identity.decode(), "graph": graph})
                    if current_graph()[0] != graph:
                        return self.json(409, {"error": "The player graph changed during admission"})
                else:
                    # Compatibility for older, unfitted local canvases only.
                    if wants_reserved or body.get("guest") or self.path != "/api/live/join":
                        return self.json(403, {"error": "The Meowdoku player portal is unavailable"})
                    identity=str(body.get("identity","")).encode()
                    credential=body.get("credential")
                    if not actor_capability(identity,credential):
                        return self.json(403,{"error":"Invalid actor capability"})
                if ticket and not recording_route(ticket)[0]:return self.json(409,{"error":"Recorded route belongs to a different map layout"})
                with transport.lock:
                    ports = getattr(transport, "ports", {})
                    map_packet = getattr(transport, "map_state_packet", None)
                    if not native_live_available(ports, map_packet):
                        return self.json(404,{"error":"Native live browser unavailable"})
                    owners=transport.browser_actor_sessions
                    owner=owners.get(identity)
                    if not portal and owner is not None and not secrets.compare_digest(owner[0],credential):
                        return self.json(403,{"error":"Actor capability mismatch"})
                    pools = native_player_seat_pools(ports, map_packet)
                    if pools is not None and portal is None:
                        return self.json(503, {"error": "The fitted player machine requires Meowdoku"})
                    guest = not wants_reserved and (pools is not None or body.get("guest") is True)
                    if (guest or wants_reserved) and pools is None:
                        return self.json(409, {"error": "This player machine has no matching seat offer"})
                    held = None
                    if portal:
                        state=native_map_state(map_packet, seats=True)
                        current=state[1] if state and state[1] is not None else {}
                        held=held_player_session(current, identity, not guest)
                    if pools is not None:
                        if pools[int(wants_reserved)] == 0 and held is None:
                            return self.json(409, {"error": "The native player machine has no open slots"})
                    elif native_new_player_slots(ports, map_packet) == 0:
                        roster, _ = native_map_state(map_packet)
                        if not any(actor["identity"].encode("utf-8") == identity for actor in roster.values()):
                            return self.json(409, {"error": "The native player machine has no open slots"})
                    seat_kind = 2 if wants_reserved else 1 if guest else 0
                    if portal:
                        # A gateway restart must not strand an actor held by the machine.
                        session=held or (owner[1] if owner else secrets.randbelow(2**63-1)+1)
                    else:
                        session=owner[1] if owner else (int.from_bytes(hashlib.sha256(b"Nodus live session\0"+bytes.fromhex(credential)).digest()[:8],"little") & (2**63-1)) or 1
                    port=player_event_port(ports)
                    if port=="player_control_event":
                        if ticket or not pools:return self.json(409,{"error":"This seat has no playback device"})
                        packet=PLAYER_MODE.pack(3,identity,-1,*([0.]*6),session,0,seat_kind)
                    else:
                        packet=PLAYBACK_EVENT.pack(3,0,ticket,2**64-1 if ordinal is None else ordinal,*direction,identity,struct.pack("<QQ",session,seat_kind))
                    if not transport.publish(port,packet):return self.json(503,{"error":"Native player FIFO unavailable"})
                    owners[identity]=(credential,session)
                return self.json(202,{"accepted":True,"session":str(session),"identity":identity.decode()})
            if self.path=="/api/render/volunteer":
                try:
                    length=int(self.headers.get("Content-Length","0"))
                    if not 0<length<=1024:raise ValueError()
                    body=json.loads(self.rfile.read(length))
                    identity=body["identity"].encode("utf-8")
                    mode=body.get("mode",0)
                    if type(mode)!=int or mode!=0:raise ValueError()
                    if not 0<len(identity)<64 or not re.fullmatch(rb"web-[A-Za-z0-9_-]+",identity):raise ValueError()
                except (ValueError,KeyError,TypeError,AttributeError):
                    return self.json(400,{"error":"Invalid browser volunteer request"})
                with transport.lock:
                    if "browser_preview_join" not in getattr(transport,"ports",{}):
                        return self.json(404,{"error":"Native browser volunteer unavailable"})
                    now=time.monotonic()
                    transport.browser_preview_grants={key:value for key,value in transport.browser_preview_grants.items() if now-value[0]<120}
                    if len(transport.browser_preview_grants)>=8:return self.json(503,{"error":"Browser grant FIFO is full"})
                    request_id=secrets.randbits(63)
                    while request_id in transport.browser_preview_grants:request_id+=1
                    # This endpoint is the existing authenticated house bearer
                    # account; the native listener independently signs the link.
                    width=getattr(transport.ports["browser_preview_join"],"size",BROWSER_PREVIEW_JOIN.size)
                    packet=BROWSER_LIVE_JOIN.pack(request_id,1,identity,mode) if width==BROWSER_LIVE_JOIN.size else BROWSER_PREVIEW_JOIN.pack(request_id,1,identity)
                    if not transport.publish("browser_preview_join",packet):
                        return self.json(503,{"error":"Native browser grant FIFO is unavailable"})
                    transport.browser_preview_grants[request_id]=(now,None)
                return self.json(202,{"result":f"/api/render/volunteer/{request_id}","session":str(request_id)})
            if self.path in ("/api/live/control","/api/live/leave"):
                try:
                    length=int(self.headers.get("Content-Length","0"))
                    if not 0<length<=1024:raise ValueError()
                    body=json.loads(self.rfile.read(length));identity=body["identity"].encode("utf-8")
                    session=int(body["session"]);credential=body.get("credential")
                    if not 0<session<2**63 or not re.fullmatch(rb"web-[A-Za-z0-9_-]+",identity) or len(identity)>=64:raise ValueError()
                    if self.path.endswith("/control"):
                        control=body["control"]
                        if len(control)!=8 or any(type(x) not in (int,float) or not math.isfinite(x) for x in control):raise ValueError()
                        if any(abs(x)>1 for x in control[:2]) or not house_live_socket.valid_flags(control[6]) or control[7]!=1:raise ValueError()
                        packet=BROWSER_LIVE_CONTROL.pack(4,0,identity,*control,session)
                        ticket=None
                    else:
                        ticket=body["ticket"]
                        if type(ticket)!=int or not 0<=ticket<2**53:raise ValueError()
                        packet=PLAYBACK_EVENT.pack(5,0,ticket,2**64-1,0.,0.,0.,identity,struct.pack("<Q",session))
                except (ValueError,TypeError,KeyError,AttributeError,OverflowError):
                    return self.json(400,{"error":"Invalid live player event"})
                with transport.lock:
                    owner=getattr(transport,"browser_actor_sessions",{}).get(identity)
                    if owner is None or owner[1]!=session or not self.owns(owner,body):
                        return self.json(403,{"error":"Actor capability mismatch"})
                    port=player_event_port(transport.ports)
                    if port=="player_control_event":
                        if ticket:return self.json(409,{"error":"This player has no recorder"})
                        packet=(PLAYER_INPUT.pack(4,identity,*control,session) if ticket is None else
                                PLAYER_MODE.pack(5,identity,-1,*([0.]*6),session,0,0))
                    if port not in transport.ports or not transport.publish(port,packet):return self.json(503,{"error":"Native player FIFO unavailable"})
                    if portal and ticket is not None:
                        transport.browser_actor_sessions.pop(identity,None)
                    if ticket:transport.results[ticket]=None
                return self.json(202,{"accepted":True,**({"result":f"/api/results/{ticket}"} if ticket else {})})
            if self.path=="/mcp/hal":
                try:
                    length=int(self.headers.get("Content-Length","0"))
                    if not 0<length<=16384:raise ValueError()
                    message=json.loads(self.rfile.read(length))
                except (ValueError,TypeError):
                    return self.json(400,{"error":"Expected one bounded MCP JSON message"})
                try: response=hal_mcp(message)
                except ImportError:return self.json(503,{"error":"SpeakToMe MCP transport unavailable"})
                if response is None:
                    self.send_response(202);self.send_header("Content-Length","0");self.end_headers();return
                return self.json(200,response)
            if self.path=="/api/hal/navigation":
                try:
                    length=int(self.headers.get("Content-Length","0"))
                    if not 0<length<=1024:raise ValueError()
                    body=json.loads(self.rfile.read(length))
                except (ValueError,TypeError):
                    return self.json(400,{"error":"Expected a ticket and text command of at most 191 UTF-8 bytes"})
                return self.json(*submit_hal_request(body))
            if self.path=="/api/object_decisions":
                if "object_decision" not in getattr(transport,"ports",{}):
                    return self.json(404,{"error":"Native object path unavailable"})
                try:
                    length=int(self.headers.get("Content-Length","0"))
                    if not 0<length<=1024:raise ValueError()
                    body=json.loads(self.rfile.read(length))
                    ticket,source,room=body["ticket"],body["source_node"],body["room"]
                    listed=body.get("object")       # a machine of the object list needs no click, nor a recorded node to click in
                    if listed is None:side,direction=body["side"],body["direction"]
                    elif type(listed)==int and 0<=listed<2**31:side,direction=0,(0.,0.,1.)
                    else:raise ValueError()
                    if (type(ticket)!=int or not 0<ticket<2**53 or type(source)!=int or not (listed is None)<=source<2**53 or
                        type(room)!=int or not 0<=room<2**31 or type(side)!=int or side not in (0,1) or
                        len(direction)!=3 or any(type(x) not in (float,int) or not math.isfinite(x) for x in direction) or
                        abs(math.hypot(*direction)-1.)>1e-6):raise ValueError()
                except (ValueError,KeyError,TypeError,OverflowError):
                    return self.json(400,{"error":"Expected a recorded node, room, object side and unit direction"})
                if source and not recording_route(source)[0]:
                    return self.json(409,{"error":"Recorded route belongs to a different map layout"})
                accepted=transport.submit_object(ticket,room,source,side,direction,listed)
                if accepted!=202:return self.json(accepted,{"error":"Object request unavailable or conflicting ticket"})
                return self.json(202,{"ticket":ticket,"result":f"/api/results/{ticket}"})
            if self.path == "/api/environment/clock":
                if "environment_clock" not in getattr(transport,"ports",{}):
                    return self.json(404,{"error":"Native environment clock unavailable"})
                try:
                    length=int(self.headers.get("Content-Length","0"))
                    if not 0<length<=1024:raise ValueError()
                    sample=json.loads(self.rfile.read(length))
                    seconds,opportunity=sample["seconds"],sample["opportunity"]
                    if any(type(value) not in (int,float) or not math.isfinite(value) for value in (seconds,opportunity)):
                        raise ValueError()
                    packet=struct.pack("<dd",seconds,opportunity)
                except (ValueError,TypeError,KeyError,OverflowError):
                    return self.json(400,{"error":"Expected finite native clock seconds and opportunity"})
                with transport.lock:
                    accepted=transport.publish("environment_clock",packet)
                return self.json(202 if accepted else 503,{"accepted":accepted})
            if self.path=="/api/room_decisions":
                if "room_decision_query" not in getattr(transport,"ports",{}) and not hasattr(transport,"cached_page"):
                    return self.json(404,{"error":"Native room query unavailable"})
                try:
                    length=int(self.headers.get("Content-Length","0"))
                    if not 0<length<=1024:raise ValueError()
                    body=json.loads(self.rfile.read(length))
                    ticket,room=body["ticket"],body["room"]
                    source=body.get("source_node")
                    if type(ticket)!=int or type(room)!=int or not 0<ticket<2**53 or not -1<=room<2**31:raise ValueError()
                    if source is not None and (type(source)!=int or not 0<=source<2**53):raise ValueError()
                except (ValueError,KeyError,TypeError):
                    return self.json(400,{"error":"Invalid room query"})
                if source and not recording_route(source)[0]:
                    return self.json(409,{"error":"Recorded route belongs to a different map layout"})
                if not (transport.query_room(ticket,room,source) if source is not None else transport.query_room(ticket,room)):
                    return self.json(503,{"error":"Room query FIFO full"})
                return self.json(202,{"result":f"/api/room_decisions/{ticket}"})
            if self.path in ("/api/presented","/api/trigger","/api/use"):
                trigger=self.path=="/api/trigger"
                kind={"/api/presented":0,"/api/use":1,"/api/trigger":2}[self.path]
                ordered="playback_events" in getattr(transport,"ports",{})
                port="playback_events" if ordered else {0:"playback_presented",2:"playback_trigger"}.get(kind)
                if port not in getattr(transport, "ports", {}):
                    return self.json(404, {"error": "Playback avatar port unavailable"})
                try:
                    length = int(self.headers.get("Content-Length", "0"))
                    if not 0 < length <= 1024:
                        raise ValueError("Invalid request length")
                    frame = json.loads(self.rfile.read(length))
                    ticket, ordinal = frame["recording"], frame["frame"]
                    direction, identity = frame["direction"], frame["identity"].encode("utf-8")
                    if (type(ticket) != int or not 0 < ticket < 2**53 or
                        (ordinal is not None and (type(ordinal) != int or not 0 <= ordinal < 2**53)) or
                        not identity.startswith(b"web-") or not len(identity) < 64 or b"\0" in identity or
                        len(direction) != 3 or any(type(x) not in (float, int) or not math.isfinite(x) for x in direction) or
                        abs(math.hypot(*direction)-1.) > 1e-6):
                        raise ValueError("Invalid playback presentation")
                    if portal:
                        if not portal.same_origin(self.headers) or "credential" in frame:
                            return self.json(403, {"error": "Same-origin player required"})
                        player=portal.verify(self.headers,frame.get("reserve") is True,current_graph()[0])
                        if not player or player.identity!=identity:
                            return self.json(403,{"error":"Invalid player identity"})
                    elif identity.startswith(b"web-live-"):
                        credential=frame.get("credential","")
                        if not isinstance(credential,str) or not re.fullmatch(r"[0-9a-f]{64}",credential) or identity!=b"web-live-"+hashlib.sha256(bytes.fromhex(credential)).hexdigest()[:32].encode("ascii"):return self.json(403,{"error":"Invalid actor capability"})
                    values=(ticket, 2**64-1 if ordinal is None else ordinal, *direction, identity)
                    calibre=b""
                    if trigger:
                        calibre=frame["calibre"].encode("utf-8")
                        if not 0<len(calibre)<32 or b"\0" in calibre:
                            raise ValueError("Invalid calibre selection")
                    if ordered:
                        packet=PLAYBACK_EVENT.pack(kind,0,*values,calibre)
                    elif trigger:
                        packet=PLAYBACK_TRIGGER.pack(*values,calibre)
                    else:
                        packet=PLAYBACK_PRESENTED.pack(*values)
                except (ValueError, TypeError, KeyError, AttributeError, OverflowError):
                    return self.json(400, {"error": "Invalid playback presentation"})
                if not recording_route(ticket)[0]:
                    return self.json(409,{"error":"Recorded route belongs to a different map layout"})
                with transport.lock:
                    accepted = transport.publish(port, packet)
                return self.json(202 if accepted else 503, {"accepted": accepted})
            if self.path in ("/api/respawn","/api/relocate"):
                try:
                    length = int(self.headers.get("Content-Length", "0"))
                    if not 0 < length <= 1024:
                        raise ValueError("Invalid request length")
                    request=json.loads(self.rfile.read(length))
                    ticket = request["ticket"]
                    if type(ticket) is not int or not 0 < ticket < 2**53:
                        raise ValueError("Invalid ticket")
                except (ValueError, KeyError, TypeError):
                    return self.json(400, {"error": "Expected a respawn ticket"})
                if self.path=="/api/relocate":
                    try:
                        recording=request["recording"]
                        if type(recording) is not int: raise ValueError("Invalid recording")
                        with transport.lock:
                            result=transport.results.get(recording)
                        if not result or not result.get("reached") or not panorama_file(recording):
                            return self.json(404,{"error":"Recorded arrival unavailable"})
                        if not recording_route(recording)[0]:
                            return self.json(409,{"error":"Recorded route belongs to a different map layout"})
                        metadata=json.loads((recordings/f"take-{recording}"/"panorama.json").read_text())
                        eye=metadata["eye"]
                        if len(eye)!=3 or not all(math.isfinite(x) for x in eye): raise ValueError("Invalid arrival")
                    except (ValueError,KeyError,TypeError,OSError):
                        return self.json(400,{"error":"Expected a recorded arrival"})
                    accepted=transport.relocate(ticket,recording,eye)
                else:
                    accepted = transport.respawn(ticket)
                if accepted == 409:
                    return self.json(409, {"error": "A traversal is still in progress"})
                if accepted == 503:
                    return self.json(503, {"error": "Respawn is waiting for the walker"})
                return self.json(202, {"ticket": ticket, "result": f"/api/respawn/{ticket}"})
            if self.path not in ("/api/decisions","/api/backbone"):
                return self.json(404, {"error": "Unknown endpoint"})
            try:
                length = int(self.headers.get("Content-Length", "0"))
                if not 0 < length <= 1024:
                    raise ValueError("Invalid request length")
                request = json.loads(self.rfile.read(length))
                ticket, room, portal_index = (request[key] for key in ("ticket", "room", "portal"))
                source_node=request.get("source_node")
                if any(type(x) is not int for x in (ticket, room, portal_index)) or not (
                    0 < ticket < 2**53 and 0 <= room < 2**31 and 0 <= portal_index < 2**31
                ):
                    raise ValueError("Invalid request values")
                if source_node is not None and (type(source_node)!=int or not 0<=source_node<2**53):
                    raise ValueError("Invalid source node")
            except (ValueError, KeyError, TypeError):
                return self.json(400, {"error": "Expected ticket, room and portal integers"})
            source = source_node if source_node is not None else getattr(transport,"current_node",0)
            if source and not recording_route(source)[0]:
                return self.json(409,{"error":"Recorded route belongs to a different map layout"})
            kwargs={}
            if self.path=="/api/backbone":kwargs["background"]=True
            if source_node is not None:kwargs["source_node"]=source_node
            accepted=transport.submit(ticket,room,portal_index,**kwargs)
            if accepted == 409:
                return self.json(409, {"error": "Ticket already names another decision"})
            if accepted == 503:
                return self.json(503, {"error": "Decision FIFO full"})
            self.json(202, {"ticket": ticket, "result": f"/api/results/{ticket}"})

        def do_GET(self):
            if gateways and gateways.forward(self):
                return
            if gateways and self.path == "/api/play/offers":
                try:
                    return self.json(200, {"offers": gateways.offers(self)})
                except (ValueError, OSError):
                    return self.json(503, {"error": "The player gateway directory is unavailable"})
            if self.path == "/api/play":
                with transport.lock:
                    ports = getattr(transport, "ports", {})
                    state = getattr(transport, "map_state_packet", None)
                    geometry = getattr(transport, "geometry_delivery", None)
                    connected = getattr(ports.get(player_event_port(ports)), "socket", None) is not None
                    shaders = bool(connected and geometry and geometry.packets and native_live_available(ports, state))
                    seated = getattr(text_terminal, "seated", False)
                    direct = native_map_state(state, seats=True)
                    can_text = text_terminal is not None and (not seated or (connected and direct and direct[1] is not None))
                    play = {"shaders": shaders, "text": bool(can_text)}
                    slots = native_new_player_slots(ports, state) if shaders else None
                    if slots is not None:
                        play["open_slots"] = slots
                    pools = native_player_seat_pools(ports, state) if shaders or (can_text and seated) else None
                    if pools is not None:
                        if not portal:
                            pools = (0,0)
                        play.update(public_slots=pools[0], reserved_slots=pools[1], open_slots=pools[0])
                        owners = dict(getattr(transport, "browser_actor_sessions", {}))
                if shaders or can_text:
                    graph_id, links = current_graph()
                    if graph_id:
                        play["graph"] = graph_id
                        if portal and pools is not None and direct and direct[1]:
                            play.update(rejoin_offers(portal, self.headers, graph_id, direct[1], owners))
                    if links:
                        play["connections"] = links
                if portal:
                    play["portal"] = True
                    if player_assets:
                        play["browser_nodus"] = True
                return self.json(200, play)
            if self.path in player_assets:
                try:
                    stream = player_assets[self.path].open("rb")
                except OSError:
                    return self.json(503, {"error": "Browser Nodus product unavailable"})
                with stream:
                    self.send_response(200)
                    self.send_header("Content-Type", "application/wasm" if self.path.endswith(".wasm")
                                     else "text/javascript; charset=utf-8")
                    self.send_header("Content-Length", str(os.fstat(stream.fileno()).st_size))
                    self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
                    self.send_header("Cross-Origin-Resource-Policy", "same-origin")
                    self.send_header("X-Content-Type-Options", "nosniff")
                    self.send_header("Cache-Control", "no-cache")
                    self.end_headers()
                    return shutil.copyfileobj(stream, self.wfile)
            scripts = {
                "/assets/house_panorama.js": Path(__file__).with_name("house_panorama.js"),
                "/assets/house_browser_preview.js": Path(__file__).with_name("house_browser_preview.js"),
                "/assets/marble_projection.js": Path(__file__).resolve().parents[2] / "turing/examples/meowdoku/web/marble_projection.js",
                "/assets/viewer_eye.js": Path(__file__).resolve().parents[2] / "turing/examples/meowdoku/web/viewer_eye.js",
            }
            scripts.update({f"/assets/render-client/{name}":Path(__file__).resolve().parents[2]/"turing/examples/meowdoku/web"/name for name in BROWSER_RENDER_MODULES})
            # The page's own Studio Phong text, beside the module that reads it: this address has no site root to ask.
            scripts["/assets/render-client/"+PAGE_PHONG] = Path(__file__).resolve().parents[2]/"turing/build/meowdoku/web"/PAGE_PHONG
            if self.path in scripts:
                try:
                    body = scripts[self.path].read_bytes()
                except OSError:
                    return self.json(404, {"error": "Projection module unavailable"})
                self.send_response(200)
                self.send_header("Content-Type", ("text/javascript" if self.path.endswith(".js") else "text/plain") + "; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                return self.wfile.write(body)
            if self.path == "/api/house":
                with transport.lock:
                    up = transport.native_ready()
                return self.json(200, {"up": bool(up)})
            if self.path.split("?", 1)[0] in ("/graph/row", "/api/graph/row"):
                return house_rows.serve(self, inspector) if inspector else self.json(404, {"error": "No graph report here"})
            if self.path.split("?", 1)[0] in ("/graph", "/api/graph"):
                return house_graph.serve(self, inspector) if inspector else self.json(404, {"error": "No graph report here"})
            if self.path == "/api/objects":
                return self.json(200, objects)
            if self.path == "/api/objects/map":
                return self.json(200, {"map": house_objects.living_map(objects, controls)})
            if self.path == "/api/cameras":
                return self.json(200, {"cameras": cameras})
            if self.path.split("?", 1)[0] == "/api/photos" or self.path.startswith("/api/photos/"):
                return photos.serve(self)
            if self.path == "/":
                body = (player_page or Path(__file__).with_name("house_remote.html")).read_bytes()
                if public_game:
                    body = body.replace(b'<body data-public-game="false">', b'<body data-public-game="true">', 1)
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                # The graph embeds this page under its require-corp policy.
                self.send_header("Cross-Origin-Opener-Policy", "same-origin")
                self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
                self.send_header("Cross-Origin-Resource-Policy", "same-origin")
                self.send_header("Cache-Control", "no-store")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                return self.wfile.write(body)
            if not self.allowed():
                return
            if self.path=="/api/live/ws":
                if portal and not portal.same_origin(self.headers):
                    return self.json(403, {"error": "Same-origin HTTPS required"})
                return house_live_socket.serve(
                    self,transport,transport.live_camera,
                    lambda identity,control,session:BROWSER_LIVE_CONTROL.pack(4,0,identity,*control,session))
            if match:=re.fullmatch(r"/api/render/volunteer/(\d{1,20})",self.path):
                with transport.lock:
                    grant=getattr(transport,"browser_preview_grants",{}).get(int(match[1]))
                if grant is None:return self.json(404,{"error":"Unknown native browser grant"})
                if time.monotonic()-grant[0]>=120:return self.json(410,{"error":"Native browser grant expired"})
                return self.json(200 if grant[1] is not None else 202,grant[1] or {"state":"pending"})
            if self.path=="/api/render/volunteer/frame":
                with transport.lock:
                    body=getattr(transport,"browser_preview_frame",None)
                self.send_response(200 if body is not None else 204)
                self.send_header("Cache-Control","no-store")
                if body is not None:
                    self.send_header("Content-Type","application/octet-stream")
                    self.send_header("Content-Length",str(len(body)))
                self.end_headers()
                if body is not None:self.wfile.write(body)
                return
            if self.path=="/mcp/hal":
                self.send_response(405);self.send_header("Allow","POST");self.send_header("Content-Length","0");self.end_headers();return
            if match:=re.fullmatch(r"/api/hal/navigation/(\d{1,16})",self.path):
                return self.json(*hal_result(int(match.group(1))))
            if self.path == "/api/environment/state":
                if "environment_state" not in getattr(transport,"ports",{}):
                    return self.json(404,{"error":"Native environment state unavailable"})
                with transport.lock:
                    body=getattr(transport,"environment_state_packet",None)
                self.send_response(200 if body is not None else 204)
                self.send_header("Cache-Control","no-store")
                if body is not None:
                    self.send_header("Content-Type","application/octet-stream")
                    self.send_header("Content-Length",str(len(body)))
                self.end_headers()
                if body is not None:self.wfile.write(body)
                return
            # The items' names, and each one's picture (written beside data-ports.json when the house is laid).
            if self.path=="/api/items" or (match:=re.fullmatch(r"/api/items/(\d{1,6})\.png",self.path)):
                folder=transport.port_directory.parent
                try:
                    items=json.loads((folder/"items.json").read_text(encoding="utf-8"))
                    if self.path=="/api/items":return self.json(200,items)
                    size=items["width"]*items["height"]*4
                    with open(folder/"items.rgba","rb") as pictures:
                        pictures.seek(int(match[1])*size)
                        rgba=pictures.read(size)
                    if len(rgba)!=size:raise ValueError()
                except (OSError,ValueError,KeyError):
                    return self.json(404,{"error":"No such picture of an item"})
                body=png(items["width"],items["height"],rgba)
                self.send_response(200)
                self.send_header("Content-Type","image/png")
                self.send_header("Content-Length",str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if self.path=="/api/render/panel":
                if "phong_panel" not in getattr(transport,"ports",{}):
                    return self.json(404,{"error":"Native Phong machine unavailable"})
                with transport.lock:
                    panel=transport.phong_panel
                return self.json(200,{"panel":panel})
            if match:=re.fullmatch(r"/api/render/sky/(\d{1,16})",self.path):
                if not {"environment_state","sky_texture"} <= set(getattr(transport,"ports",{})):
                    return self.json(404,{"error":"Native sky picture unavailable"})
                with transport.lock:
                    serial,state=transport.sky_serial,transport.environment_state_packet
                    pictures=dict(transport.sky_pictures)
                # One body: its serial, the environment's record, the sky's picture and, when the house has clouds, theirs.
                parts=[state,pictures.get("sky_texture"),pictures.get("cloud_texture",b"")]
                body=b"" if None in parts or serial==int(match[1]) else struct.pack("<Q",serial)+b"".join(parts)
                self.send_response(200 if body else 204)
                self.send_header("Cache-Control","no-store")
                if body:
                    self.send_header("Content-Type","application/octet-stream")
                    self.send_header("Content-Length",str(len(body)))
                self.end_headers()
                if body:self.wfile.write(body)
                return
            if self.path=="/api/map/health":
                if "avatar_health" not in getattr(transport,"ports",{}):
                    return self.json(404,{"error":"Native actor health unavailable"})
                with transport.lock:
                    health=occupied_health(getattr(transport,"map_state_packet",None),getattr(transport,"avatar_health",{}))
                return self.json(200,{"actors":health})
            if match:=re.fullmatch(r"/api/live/seat/([1-9][0-9]{0,18})",self.path):
                with transport.lock:
                    sid=int(match[1])
                    seat=admitted_player(transport,sid,self.headers)
                    ours=any(owner[1]==sid and isinstance(owner[0],Player) and owner[0].matches(self.headers)
                             for owner in transport.browser_actor_sessions.values())
                if not ours:return self.json(403,{"error":"Unknown player"})
                if not seat:return self.json(202,{"state":"pending"})
                if seat["graph"]!=current_graph()[0]:return self.json(409,{"error":"Player graph changed"})
                return self.json(200,seat)
            if match:=re.fullmatch(r"/api/live/state/(\d{1,20})",self.path):
                session=int(match[1])
                with transport.lock:
                    owners=getattr(transport,"browser_actor_sessions",{})
                    identity=next((name for name,owner in owners.items() if owner[1]==session),None)
                    if portal and (identity is None or not self.owns(owners[identity],{})):
                        return self.json(403,{"error":"Unknown player"})
                    state=native_map_state(getattr(transport,"map_state_packet",None))
                    camera=state[1].get(session) if state and state[1] is not None else None
                    if camera is not None:camera={**camera,"belongings":getattr(transport,"belongings",{}).get(camera["actor_slot"])}
                if identity is None:return self.json(404,{"error":"Unknown live player session"})
                if camera is None or camera["identity"].encode("utf-8")!=identity:return self.json(202,{"state":"pending"})
                return self.json(200,camera)
            if self.path in ("/api/map/state","/api/map/frame"):
                name=self.path.rsplit("/",1)[1]
                if f"data_map_{name}" not in getattr(transport,"ports",{}):
                    return self.json(404,{"error":f"Native map {name} feed unavailable"})
                with transport.lock:
                    body=getattr(transport,f"map_{name}_packet",None)
                self.send_response(200 if body is not None else 204)
                self.send_header("Cache-Control","no-store")
                if body is not None:
                    self.send_header("Content-Type","application/octet-stream")
                    self.send_header("Content-Length",str(len(body)))
                self.end_headers()
                if body is not None:
                    self.wfile.write(body)
                return
            if match := re.fullmatch(r"/api/render/geometry/(\d{1,20})",self.path):
                if "data_geometry" not in getattr(transport, "ports", {}):
                    return self.json(404, {"error": "Native geometry feed unavailable"})
                with transport.lock:
                    packet = transport.geometry_delivery.after(int(match[1]))
                if packet is None:
                    self.send_response(204)
                    self.send_header("Cache-Control", "no-store")
                    self.end_headers()
                    return
                sequence, body = packet
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Cache-Control", "no-store")
                self.send_header("X-Nodus-Geometry-Sequence", str(sequence))
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                return self.wfile.write(body)
            if match := re.fullmatch(r"/api/render/assets/(geometry\.f32|material-assignments\.bin|pbr\.f32|phong\.f32|enamel\.f32|texstack\.f32|render-scene\.sdl\.txt|camera-optics\.txt)",self.path):
                directory = getattr(transport, "render_assets", None)
                if directory is None:
                    return self.json(404, {"error": "Render asset unavailable"})
                path = directory / match[1]
                if not path.is_file():
                    return self.json(404, {"error": "Render asset unavailable"})
                content_type = "text/plain; charset=utf-8" if path.suffix == ".txt" else "application/octet-stream"
                return self.file_range(path, path.stat().st_size, content_type, "render asset")
            if match := re.fullmatch(r"/api/render/shaders/((?:studio|live_[a-z_]+)\.(?:vert|frag)\.glsl(?:\.json)?)", self.path):
                directory = getattr(transport, "render_shaders", None)
                if directory is None:
                    return self.json(404, {"error": "Shader product unavailable"})
                filename = match[1]
                try:
                    body = (directory / filename).read_bytes()
                except OSError:
                    return self.json(404, {"error": "Shader product unavailable"})
                self.send_response(200)
                self.send_header("Content-Type", "application/json" if filename.endswith(".json") else "text/plain; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                return self.wfile.write(body)
            if match:=re.fullmatch(r"/api/room_decisions/(\d{1,16})",self.path):
                with transport.lock:
                    answers=getattr(transport,"room_answers",{})
                    ticket=int(match[1])
                    if ticket not in answers:return self.json(404,{"error":"Unknown room query"})
                    page=answers[ticket]
                    if page is not None:del answers[ticket]
                return self.json(200 if page is not None else 202,page or {"state":"working"})
            if match := re.fullmatch(r"/api/respawn/(\d{1,16})", self.path):
                ticket = int(match[1])
                with transport.lock:
                    if ticket not in transport.respawns:
                        return self.json(404, {"error": "Unknown respawn ticket"})
                    result = transport.respawns[ticket]
                return self.json(200 if result is not None else 202, result or {"state":"working"})
            if self.path == "/api/decisions":
                with transport.lock:
                    page = transport.page
                    if page:
                        ports=getattr(transport,"ports",{}) if not hasattr(transport,"native_ready") or transport.native_ready() else {}
                        page={**page,"current_node":getattr(transport,"current_node",None),
                              "map_state":"data_map_state" in ports,
                              "avatar_health":"avatar_health" in ports,
                              "map_frame":"data_map_frame" in ports,
                              "playback_presented":any(name in ports for name in ("playback_events","playback_presented")),
                              "playback_use":"playback_events" in ports,
                              "playback_trigger":any(name in ports for name in ("playback_events","playback_trigger")),
                              "backbone_queue":"backbone_decision" in ports,
                              "object_decisions":"object_decision" in ports,
                              "browser_preview":"browser_preview_join" in ports and "browser_preview_grant" in ports,
                              "browser_live":native_live_available(ports,getattr(transport,"map_state_packet",None)),
                              "room_decisions":"room_decision_query" in ports or hasattr(transport,"cached_page")}
                return self.json(200 if page else 202, page or {"state": "initializing"})
            if self.path == "/api/display":
                with transport.lock:
                    display = transport.display
                    sequence = transport.display_sequence
                if display is None:
                    return self.json(202, {"state": "initializing"})
                width, height, pixels = display
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Cache-Control", "no-store")
                self.send_header("X-Frame-Width", str(width))
                self.send_header("X-Frame-Height", str(height))
                self.send_header("X-Frame-Sequence", str(sequence))
                self.send_header("Content-Length", str(len(pixels)))
                self.end_headers()
                return self.wfile.write(pixels)
            if self.path == "/api/traversals":
                with transport.lock:
                    catalog = []
                    for result in transport.results.values():
                        if not result or not result.get("recording"):
                            continue
                        key = (result.get("request_room", result["room"]), result.get("request_portal", result["portal"]))
                        catalog.append(delivery({**result, **transport.portal_catalog.get(key, {})}))
                return self.json(200, catalog)
            single = re.fullmatch(r"/api/frames/(\d{1,16})/(\d{1,10})", self.path)
            match = re.fullmatch(r"/api/(results|video|playback|panorama|camera)/(\d{1,16})", self.path)
            if single:
                text, index_text = single.groups()
                kind, index = "frame", int(index_text)
            elif match:
                kind, text = match.groups()
                index = None
            else:
                return self.json(404, {"error": "Unknown endpoint"})
            ticket = int(text)
            with transport.lock:
                accepted = ticket in transport.results
                result = transport.results.get(ticket)
                interrupted=ticket in getattr(transport,"interrupted",())
            if not accepted:
                return self.json(404, {"error": "Unknown ticket"})
            if result is None:
                if interrupted:
                    return self.json(409,{"error":"House connection interrupted before recording completed"})
                with transport.lock:
                    frames=getattr(transport,"recording_progress",{}).get(ticket,0)
                return self.json(202, {"state": "working","frames":frames})
            if kind == "results":
                return self.json(200, delivery(result))
            if kind == "camera":
                path=recordings/f"take-{ticket}"/"camera.jsonl"
                if not result.get("recording") or not path.is_file():
                    return self.json(404,{"error":"Camera recording unavailable"})
                return self.json(200,[json.loads(line) for line in path.read_text().splitlines()])
            if kind == "panorama":
                path = panorama_file(ticket) if result.get("recording") else None
                if path is None:
                    return self.json(404, {"error": "Panorama not baked"})
                tier = "coarse" if path.parent.name == f"take-{ticket}" else path.parent.name
                etag = f'"{ticket}-{tier}"'
                if self.headers.get("If-None-Match") == etag:
                    self.send_response(304)
                    self.send_header("ETag", etag)
                    self.send_header("Cache-Control", "no-cache")
                    self.end_headers()
                    return
                self.send_response(200)
                self.send_header("Content-Type", "image/webp" if path.suffix == ".webp" else "image/png")
                self.send_header("Content-Length", str(path.stat().st_size))
                self.send_header("ETag", etag)
                self.send_header("Cache-Control", "no-cache")
                self.end_headers()
                with path.open("rb") as image:
                    shutil.copyfileobj(image, self.wfile)
                return
            if not result["video"]:
                return self.json(404, {"error": "No recording"})
            take = recordings / f"take-{ticket}"
            if kind == "playback" and not delivery(result).get("playback"):
                return self.json(404, {"error": "Browser delivery not baked"})
            archive = take / "frames.mkv"
            encoded = archive.is_file()
            path = archive if encoded else take / "frames.rgba"
            size = result["width"] * result["height"] * 4 * result["frames"]
            if not path.is_file() or (not encoded and path.stat().st_size != size) or (encoded and not path.stat().st_size):
                return self.json(409, {"error": "Recording incomplete"})
            if kind == "frame":
                if index >= result["frames"]:
                    return self.json(404, {"error": "Frame outside recording"})
                frame_size = result["width"] * result["height"] * 4
                if encoded:
                    span = max(1, min(25, (32 * 1024 * 1024) // frame_size))
                    first = index // span * span
                    count = min(span, result["frames"] - first)
                    try:
                        # Sequential web playback requests share a bounded
                        # decoded span. No expanded recording is written to disk.
                        with decode_lock:
                            rgba = decoded_span(path, first, count, frame_size)
                        offset = (index - first) * frame_size
                        body = rgba[offset:offset + frame_size]
                    except (OSError, ValueError, subprocess.SubprocessError) as error:
                        return self.json(409, {"error": str(error)})
                else:
                    with path.open("rb") as stream:
                        stream.seek(index * frame_size)
                        body = stream.read(frame_size)
                if len(body) != frame_size:
                    return self.json(409, {"error": "Incomplete frame"})
                compressed = "gzip" in self.headers.get("Accept-Encoding", "")
                if compressed:
                    body = gzip.compress(body, compresslevel=1)
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Vary", "Accept-Encoding")
                if compressed:
                    self.send_header("Content-Encoding", "gzip")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                return self.wfile.write(body)
            if kind == "playback":
                path=take / "playback.mp4"
                size=path.stat().st_size
            elif encoded:
                size = path.stat().st_size
            return self.file_range(path, size, "video/mp4" if kind == "playback" else "video/x-matroska" if encoded else "application/octet-stream", "recording")
    return Handler


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("canvas", type=Path)
    parser.add_argument("--ports", type=Path, help="Native data dish port directory (default alongside the canvas)")
    parser.add_argument("--map", type=Path, help="Authoritative map export for portal display names")
    parser.add_argument("--bind", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8765)
    parser.add_argument("--public-game", action="store_true", help="Serve the page as the public game")
    parser.add_argument("--graph", type=Path, help="The house's graph report (HOUSE_RUN_GRAPH), to look at from the page")
    parser.add_argument("--public-peer", action="append", default=[], metavar="NAME", help="Let the public see this linked instance's graph too, read only; all: every one")
    parser.add_argument("--port-shift", type=int, default=0, metavar="N", help="The house is a copy whose fixed ports are moved by N (the host's --port-shift)")
    parser.add_argument("--graph-port", type=int, help="Native graph listener for this player machine on loopback")
    parser.add_argument("--gateway-directory", type=Path, help="Local JSON map of instance names to player gateway ports")
    parser.add_argument("--player-page", type=Path, help="Installed HTML for the selected player client")
    parser.add_argument("--graph-edit", action="store_true", help="Let anyone who can open the page change path contracts, not only this machine")
    parser.add_argument("--text-port", type=int, help="Offer play through this instance's native text terminal on loopback")
    parser.add_argument("--seated-text", action="store_true", help="Native text terminal uses PlayerJourneySeat orders and replies")
    parser.add_argument("--safe-port", type=int, help="Loopback port dialled by the fitted Safe")
    parser.add_argument("--safe-cabinet", type=Path, help="Placed service-cabinet.machine.json providing Safe cards")
    parser.add_argument("--safe-ledger", type=Path, help="This instance's purchases.json for the seated Safe")
    parser.add_argument("--account-origin", default=os.environ.get("NODUS_MEOWDOKU_ACCOUNT_ORIGIN"),
                        help="Trusted HTTPS Meowdoku origin for reserved player spots")
    args = parser.parse_args()
    safe = None
    if args.safe_port is not None or args.safe_ledger is not None:
        if (not args.seated_text or not args.text_port or not args.account_origin
                or not args.safe_port or not 1024 <= args.safe_port <= 65535
                or args.safe_port in (args.port, args.text_port) or not args.safe_ledger):
            parser.error("The Safe requires --seated-text, --text-port, --account-origin, --safe-ledger and a distinct --safe-port")
        from house_safe_service import PlayerSafe
        safe = PlayerSafe(args.safe_ledger, args.safe_cabinet)
    house_graph.POLICY_PORT += args.port_shift      # its graph and its rows are the copy's, never the first house's
    transport = GraphTransport(args.canvas.resolve(), args.ports or args.canvas.resolve().parent / "data-ports.json",
                               args.map, port_shift=args.port_shift)
    server = ThreadingHTTPServer((args.bind, args.port),
                                 handler_for(transport, args.canvas.resolve().parent / "vcr", args.public_game,
                                             house_graph.GraphInspector(args.graph, edit_anywhere=args.graph_edit, public_peers=args.public_peer) if args.graph else None,
                                             args.map, TextTerminal(args.text_port,seated=args.seated_text,safe=safe) if args.text_port is not None else None,
                                             Portal(args.account_origin, player_scope=safe.player_scope if safe else None)
                                             if args.account_origin else None, graph_port=args.graph_port,
                                             gateways=GatewayDirectory(args.gateway_directory, args.port)
                                             if args.gateway_directory else None, player_page=args.player_page))
    transport.start()
    print(f"Remote decision interface: http://{args.bind}:{args.port}/", flush=True)
    try:
        if safe:
            safe.start(args.safe_port)
        server.serve_forever()
    finally:
        if safe and hasattr(safe, "thread"):
            safe.close()
        server.server_close()
        transport.close()


if __name__ == "__main__":
    main()

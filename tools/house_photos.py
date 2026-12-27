"""The photo desk's album for a page: which machines have been photographed, their pictures, and where each control is in them.

A picture is a PNG the row photo_album wrote. Its own text says what it is of: the machine's name and title, the side, the
middle of that side in the house and its bearing, metres per pixel, and how far in front of the side the camera stood. The
controls are the map package's face_control lines, so nothing about them is kept here.
"""
import json
import math
import re
import shlex
import struct

MARK = b"\x89PNG\r\n\x1a\n"


def png_text(path):
    """A PNG's (width, height, {keyword: value}), read up to its picture data; None for any other file."""
    with path.open("rb") as stream:
        if stream.read(8) != MARK:
            return None
        size, text = None, {}
        while len(head := stream.read(8)) == 8:
            length, kind = struct.unpack(">I4s", head)
            if kind not in (b"IHDR", b"tEXt"):
                break
            if length > 65536:
                return None
            body = stream.read(length)
            stream.read(4)
            if kind == b"IHDR":
                size = struct.unpack(">II", body[:8])
            else:
                key, _, value = body.partition(b"\0")
                text[key.decode("latin-1")] = value.decode("utf-8", "replace")
        return (*size, text) if size else None


def read_controls(path):
    """The map package's authored controls and their face geometry."""
    controls = []
    if path is None:
        return controls
    with path.open(encoding="utf-8") as lines:
        for line in lines:
            if line.startswith("face_control "):
                words = shlex.split(line)
                numbers = [float(word) for word in words[7:19]]
                half = [float(word) for word in words[19:21]]
                controls.append({"machine": words[1], "id": words[2], "label": words[3],
                                 "target": words[4], "action": words[5], "drag": words[6] == "1",
                                 "rear": len(words) > 21 and words[21] == "1",
                                 "center": numbers[:3], "right": numbers[3:6], "up": numbers[6:9],
                                 "normal": numbers[9:12], "half": half})
    return controls


def standing_cameras(path, controls):
    """The cameras that stand in the house: where each looks from and to (the package's camera-heads.txt), and the button
    one puts an eye to it with."""
    cameras = []
    try:
        lines = path.read_text(encoding="utf-8").splitlines()
    except OSError:
        return cameras
    for line in lines:
        words = shlex.split(line)
        if len(words) != 8:
            continue
        for control in controls:
            if control["machine"] == words[0] and control["id"].endswith(".button_finder"):
                pose = [float(word) for word in words[2:]]
                cameras.append({"name": words[0], "eye": pose[:3], "direction": pose[3:],
                                "press": {key: control[key] for key in ("center", "right", "up", "normal", "half")}})
    return cameras


def place(photo, control):
    """The control's box in the picture, [middle x, middle y, half width, half height] as shares of it; None when it is not
    on the photographed side or is outside the picture."""
    yaw = math.radians(photo["yaw"])
    right, normal = (math.cos(yaw), 0., -math.sin(yaw)), (math.sin(yaw), 0., math.cos(yaw))
    if not (control["machine"] == photo["name"] or control["machine"].startswith(photo["name"] + "/")):
        return None
    if sum(a * b for a, b in zip(normal, control["normal"])) < .98:
        return None
    away = [a - b for a, b in zip(control["center"], photo["middle"])]
    behind = -sum(a * b for a, b in zip(normal, away))          # what stands back from the side looks smaller
    scale = photo["distance"] / (photo["distance"] + behind) / photo["scale"]
    x = .5 + sum(a * b for a, b in zip(right, away)) * scale / photo["width"]
    y = .5 - away[1] * scale / photo["height"]
    if not (0 <= x <= 1 and 0 <= y <= 1):
        return None
    return [round(value, 5) for value in (x, y, control["half"][0] * scale / photo["width"],
                                          control["half"][1] * scale / photo["height"])]


class Album:
    def __init__(self, folder, map_path=None):
        self.folder, self.map_path = folder, map_path
        self.controls = None
        self.read = {}                                            # file name: (its time and size, what it says)

    def photos(self):
        if self.controls is None:
            self.controls = read_controls(self.map_path)
        found, answer = {}, []
        for path in sorted(self.folder.glob("*.png")) if self.folder.is_dir() else ():
            try:
                stat = path.stat()
                stamp = stat.st_mtime_ns, stat.st_size
                known = self.read.get(path.name)
                if known is None or known[0] != stamp:
                    known = stamp, self.describe(path)
            except (OSError, ValueError, KeyError):
                continue
            found[path.name] = known
            if known[1]:
                answer.append({**known[1], "file": path.name, "version": stamp[0]})
        self.read = found
        return answer

    def describe(self, path):
        if not (told := png_text(path)):
            return None
        width, height, text = told
        *middle, yaw = map(float, text["place"].split())
        photo = {"name": text["name"], "title": text["title"], "side": text["side"], "width": width, "height": height,
                 "middle": middle, "yaw": yaw, "scale": float(text["metres-per-pixel"]), "distance": float(text["distance"])}
        if len(middle) != 3 or not photo["scale"] > 0 or not photo["distance"] > 0:
            return None
        photo["controls"] = [{"id": c["id"], "machine": c["machine"], "label": c["label"], "drag": c["drag"],
                              "center": c["center"], "at": at} for c in self.controls if (at := place(photo, c))]
        return photo

    def serve(self, handler):
        path = handler.path.split("?", 1)[0]
        if path == "/api/photos":
            return handler.json(200, {"photos": self.photos()})
        file = path[len("/api/photos/"):]
        if not re.fullmatch(r"[A-Za-z0-9._-]{1,240}\.png", file):
            return handler.json(404, {"error": "No such picture"})
        try:
            body = (self.folder / file).read_bytes()
        except OSError:
            return handler.json(404, {"error": "No such picture"})
        handler.send_response(200)
        handler.send_header("Content-Type", "image/png")
        # A page asks by the version it was told, so a new picture is a new address.
        handler.send_header("Cache-Control", "public, max-age=86400, immutable" if "?" in handler.path else "no-cache")
        handler.send_header("Content-Length", str(len(body)))
        handler.end_headers()
        handler.wfile.write(body)

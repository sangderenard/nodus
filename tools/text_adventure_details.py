"""Export authored faceplate controls and finer details for a House text lay."""

import argparse
import json
from pathlib import Path
import re

from text_adventure_bake import read_house


def identity(label):
    return re.sub(r"[^a-z0-9]", "", label.casefold())


def panel_details(rooms, panels):
    # These House map places use different display names than their package roots.
    aliases = {"brightstudio": "photostudio"}
    for room, (_, _, objects) in rooms.items():
        root = aliases.get(identity(room), identity(room))
        for object_name in objects:
            names = {identity(object_name), identity(object_name.removesuffix(" Machine"))}
            matches = []
            for panel, parts in panels.items():
                keys = {identity(panel.rsplit("/", 1)[-1])}
                keys.update(identity(control["placement"].rsplit("/", 1)[-1])
                            for part in parts if (control := part.get("board_control")) and control.get("placement"))
                if not keys.intersection(names):
                    continue
                authored = set()
                for part in parts:
                    role, label = part.get("role"), part.get("label")
                    if role not in {"control", "connector", "indicator", "display", "label"}:
                        continue
                    if not isinstance(label, str) or not label.strip() or not label.isprintable():
                        continue
                    face = "rear" if part.get("rear") else "front"
                    kind = f"{face} {role}" if role in {"control", "connector"} else role
                    authored.add((kind, label.strip()))
                matches.append((identity(panel.split("/", 1)[0]) == root, authored))
            local = [parts for is_local, parts in matches if is_local]
            # Without a room match, use a single identifiable panel. For
            # duplicate local boards with the same display label, describe what
            # all matching faceplates have in common.
            candidates = local or ([matches[0][1]] if len(matches) == 1 else [])
            if candidates:
                for kind, label in sorted(set.intersection(*candidates)):
                    yield room, object_name, kind, label


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("canvas", type=Path)
    parser.add_argument("faceplates", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    rooms = read_house(args.canvas)
    panels = json.loads(args.faceplates.read_text(encoding="utf-8"))["panels"]
    rows = list(panel_details(rooms, panels))
    if any(not field.isprintable() for row in rows for field in row):
        parser.error("Invalid character in an authored faceplate label")
    args.output.write_text("".join("\t".join(row) + "\n" for row in rows), encoding="utf-8")
    print(f"{len(rows)} authored details for {len({row[:2] for row in rows})} objects")


if __name__ == "__main__":
    main()

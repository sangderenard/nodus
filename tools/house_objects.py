"""The house's object list for a page: every machine that can be gone to by name, the room it is worked from, and which rooms
a door joins. It is read from the map package; the pather numbers the same lines (photo_subject) in the same order.

living_map gives the same as an abstract-ui-div-map-v0, the form the Living Data cursor and the static Dungeon Master walk
and inspect (turing docs/LIVING_DATA_QUERY_API.md), so a story told there is told over this house."""
import shlex

EMPTY = {"rooms": [], "doors": [], "objects": []}


def read(path):
    if path is None:
        return EMPTY
    rooms, doors, objects = [], [], []
    with path.open(encoding="utf-8") as lines:
        for line in lines:
            key = line.partition(" ")[0]
            if key == "map_place":
                rooms.append(shlex.split(line)[1])
            elif key == "map_edge":
                doors.append(shlex.split(line)[2:4])
            elif key == "photo_subject":
                words = shlex.split(line)
                runs = int(words[16])
                room = words[17 + 2 * runs] if len(words) > 17 + 2 * runs else ""
                yaw, *middle = map(float, words[4:8])
                objects.append({"object": len(objects), "name": words[1], "title": words[2], "side": words[3], "room": room,
                                "middle": middle, "yaw": yaw})
    titles = {o["name"]: o["title"] for o in objects}
    for o in objects:
        # the rack it is mounted in, to tell one machine from its like
        parents = [name for name in titles if o["name"].startswith(name + "/")]
        o["of"] = titles[max(parents, key=len)] if parents else ""
    number = {room: index for index, room in enumerate(rooms)}
    return {"rooms": rooms, "doors": [[number[a], number[b]] for a, b in doors if a in number and b in number],
            "objects": [{**o, "room": number[o["room"]]} for o in objects if o["room"] in number]}


#: every room is in the house
HERE = {"target": "house", "relationship": "contained-by"}


def living_map(document, controls=()):
    """The house as a map: its rooms are the regions, a door is a passage each way, a rack stands in a room and holds its
    machines. The layout layer has the plan; the world layer has every room and machine side with where it stands."""
    names = document["rooms"]
    places = [{"identity": f"house:room:{name}", "kind": "room", "name": name.replace("_", " "), "dependencies": [dict(HERE)], "buildings": []} for name in names]
    machines = {}
    for o in document["objects"]:
        known = machines.setdefault(o["name"], {"identity": f"house:machine:{o['name']}", "kind": "machine", "name": o["title"],
                                                "place": o["room"], "sides": []})
        known["sides"].append({key: o[key] for key in ("object", "side", "middle", "yaw")})
    for control in controls:
        machine = machines.get(control["machine"])
        if machine is not None and control["target"] and control["action"]:
            extensions = machine.setdefault("extensions", {})
            authored = extensions.setdefault("machine-sim", {"controls": []})["controls"]
            authored.append({key: control[key] for key in ("id", "label", "action", "drag", "rear")})
    world = []
    for name, machine in machines.items():
        rack = max((other for other in machines if name.startswith(other + "/")), key=len, default=None)
        room = machine.pop("place")
        sides = machine.pop("sides")
        inside = machines[rack]["identity"] if rack else places[room]["identity"]
        machine["dependencies"] = [{"target": inside, "relationship": "contained-by"}]
        world.append({**machine, "sides": sides})
        places[room]["buildings"].append(machine)
    doors = [(places[a]["identity"], places[b]["identity"]) for a, b in document["doors"]]
    tracks = [{"source": a, "target": b, "relationship": "door"} for pair in doors for a, b in (pair, pair[::-1])]
    rooms = [{"identity": p["identity"], "kind": "room", "name": p["name"],
              "dependencies": [dict(HERE)] + [{"target": t["target"], "relationship": "door"} for t in tracks if t["source"] == p["identity"]]}
             for p in places]
    return {"schema": "abstract-ui-div-map-v0", "identity": "house", "kind": "world", "name": "the house", "regions": places,
            "tracks": tracks, "world": {"objects": rooms + world}}

"""The house's object list for a page: every machine that can be gone to by name, the room it is worked from, and which rooms
a door joins. It is read from the map package; the pather numbers the same lines (photo_subject) in the same order."""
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
                objects.append({"object": len(objects), "name": words[1], "title": words[2], "side": words[3], "room": room})
    titles = {o["name"]: o["title"] for o in objects}
    for o in objects:
        # the rack it is mounted in, to tell one machine from its like
        parents = [name for name in titles if o["name"].startswith(name + "/")]
        o["of"] = titles[max(parents, key=len)] if parents else ""
    number = {room: index for index, room in enumerate(rooms)}
    return {"rooms": rooms, "doors": [[number[a], number[b]] for a, b in doors if a in number and b in number],
            "objects": [{**o, "room": number[o["room"]]} for o in objects if o["room"] in number]}

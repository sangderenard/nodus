"""Bake room prose from a saved House text faculty using one warm Gemma server."""

import argparse
import json
import mmap
from pathlib import Path
import re
import struct
import sys
from urllib.request import Request, urlopen

ROOM = struct.Struct("<96s96s96s8II3072sI")


def label(data):
    return data.partition(b"\0")[0].decode("utf-8")


def read_house(path):
    with path.open("rb") as file, mmap.mmap(file.fileno(), 0, access=mmap.ACCESS_READ) as canvas:
        faculty = list(re.finditer(rb"^MODULE_CLASS (\d+) text_adventure\r?$", canvas, re.M))
        if len(faculty) != 1:
            raise ValueError("Expected one saved House text adventure table")
        module = faculty[0][1]

        def field(name):
            pattern = rb'^MODULE_OBJECT_FIELD ' + module + rb' "' + name + rb'" ([0-9a-fA-F]+)\r?$'
            value = re.compile(pattern, re.M).search(canvas, faculty[0].end())
            if value is None:
                raise ValueError(f"Missing saved field {name.decode()}")
            return bytes.fromhex(value[1].decode("ascii"))

        data = field(b"rooms")
        count, = struct.unpack("<I", field(b"room_count"))
        if not 0 < count <= 64 or len(data) != 64 * ROOM.size:
            raise ValueError("Unsupported saved House room layout")

    rooms = {}
    for row in range(count):
        name, extent, ground, *places, adjacency_count, object_bytes, object_count = ROOM.unpack_from(
            data, row * ROOM.size
        )
        if adjacency_count > 8 or any(index >= count for index in places[:adjacency_count]) or object_count > 32:
            raise ValueError("Invalid adjacency or object count in House room table")
        name, extent, ground = map(label, (name, extent, ground))
        if not all((name, extent, ground)) or name in rooms:
            raise ValueError("Room labels and geometry must be present and unique")
        objects = dict.fromkeys(label(object_bytes[i * 96:(i + 1) * 96]) for i in range(object_count))
        if "" in objects:
            raise ValueError(f"{name} has an empty object label")
        rooms[name] = (extent, ground, list(objects))
    return rooms


def generate(model, soul, room, extent, ground, objects, earlier, count):
    # An array keeps the output short. Each array position names an immediate object in the input.
    schema = {
        "type": "object",
        "properties": {
            "room": {"type": "string"},
            "objects": {"type": "array", "items": {"type": "string"},
                        "minItems": len(objects), "maxItems": len(objects)},
        },
        "required": ["room", "objects"],
        "additionalProperties": False,
    }
    prompt = (
        "Narrate in your House voice. The room paragraph is two short sentences: "
        "name the room in the first sentence, give its stated measurements exactly, and describe its ground. "
        "Do not put the room name on its own as a heading. "
        "Mention no objects, connections, exits or actions in the room paragraph. "
        "For each object in order, give it a brief stage introduction or an aside addressed to the player. "
        "Write one complete sentence with a verb and the object's exact name. "
        "Each string in the objects array introduces only the object at that index. "
        "It will be displayed in isolation. Mention no other object, and never recap the group in a string. "
        "A bare label or an announcement that something exists is incomplete. "
        "Put the flourish in the introduction itself. "
        "Use only the supplied facts. Never infer the object's appearance, condition or operation. "
        f"Return {count} distinct tellings, each with its own room paragraph and object array. "
        "Vary the phrasing and the introductions within this batch. Use previous room paragraphs only "
        "to choose different phrasing. Return only the JSON object.\n"
        + json.dumps({"room": room, "dimensions": extent, "ground": ground,
                      "objects": objects, "previous_room_paragraphs": [item["room"] for item in earlier]},
                     ensure_ascii=False)
    )
    schema = {
        "type": "object",
        "properties": {"variants": {"type": "array", "items": schema, "minItems": count, "maxItems": count}},
        "required": ["variants"],
        "additionalProperties": False,
    }
    body = {
        "model": model.alias,
        "messages": [{"role": "system", "content": soul}, {"role": "user", "content": prompt}],
        "response_format": {"type": "json_schema", "json_schema": {"name": "house_room", "schema": schema}},
        "max_tokens": 32 + count * (150 + 40 * len(objects)),
        "temperature": 0.55,
    }
    request = Request(f"http://127.0.0.1:{model.port}/v1/chat/completions",
                      data=json.dumps(body).encode(), headers={"Content-Type": "application/json"})
    with urlopen(request, timeout=model.timeout_seconds) as response:
        content = json.load(response)["choices"][0]["message"]["content"]
    variants = json.loads(content)["variants"]
    if not isinstance(variants, list) or len(variants) != count:
        raise ValueError("Gemma returned the wrong number of variants")
    return variants


def checked_variant(result, room, extent, objects):
    prose, paragraphs = result["room"], result["objects"]
    if not isinstance(paragraphs, list) or len(paragraphs) != len(objects):
        raise ValueError("Gemma returned the wrong number of object descriptions")
    for name, paragraph in [(room, prose), *zip(objects, paragraphs)]:
        if (not isinstance(paragraph, str) or not paragraph.strip() or len(paragraph) > 480 or
                not paragraph.isprintable() or name.casefold() not in paragraph.casefold()):
            raise ValueError(f"Invalid paragraph for {name}")
    for name, paragraph in zip(objects, paragraphs):
        words = re.sub(re.escape(name), "", paragraph, count=1, flags=re.I)
        if any(re.search(r"(?<!\w)" + re.escape(other) + r"(?!\w)", words, re.I)
               for other in objects if other != name):
            raise ValueError(f"Gemma mentioned another object in the paragraph for {name}")
        introduction = " ".join(re.findall(r"[a-z]+", words.casefold()))
        if re.fullmatch(r"(?:(?:a|an|the)(?: |$))?(?:is here|is present|exists|is located here)?"
                        r"|there (?:is|stands)(?: a| an| the)?", introduction):
            raise ValueError(f"Gemma returned a bare object mention for {name}")
    if not all(number in prose for number in re.findall(r"\d+\.\d+", extent)):
        raise ValueError("Gemma changed the room measurements")
    if any(re.search(r"\b" + re.escape(name) + r"\b", prose, re.I) for name in objects if name != room):
        raise ValueError("Gemma revealed an object in the room paragraph")
    return {"room": prose, "objects": dict(zip(objects, paragraphs))}


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     epilog="Pass the existing Hermes launcher options after --.")
    parser.add_argument("canvas", type=Path)
    parser.add_argument("catalog", type=Path)
    parser.add_argument("hermes_agent", type=Path)
    parser.add_argument("--layers", type=int, default=1, help="total variants per room, including saved variants")
    argv = sys.argv[1:]
    separator = argv.index("--") if "--" in argv else len(argv)
    args = parser.parse_args(argv[:separator])
    if args.layers < 1:
        parser.error("--layers must be positive")
    sys.path.insert(0, str(args.hermes_agent.resolve().parent))
    import hermes_agent

    model = hermes_agent.build_parser().parse_args(["narrate", *argv[separator + 1:]])
    rooms = read_house(args.canvas)
    args.catalog.parent.mkdir(parents=True, exist_ok=True)
    lock = hermes_agent.acquire_lock(args.catalog.with_suffix(args.catalog.suffix + ".lock"))
    if lock is None:
        parser.error("This prose catalog is already being baked")
    try:
        return bake(hermes_agent.local_model, model, hermes_agent.read_narrator_soul(),
                    rooms, args.catalog, args.layers)
    finally:
        hermes_agent.release_lock(lock)


def bake(local_model, model, soul, rooms, path, layers):
    catalog = json.loads(path.read_text(encoding="utf-8")) if path.exists() else {}
    drafts = {room: f"{room} spans {extent}. It has {ground}."
              for room, (extent, ground, _) in rooms.items()}
    # A changed set of authored objects needs its own bake. Preserve the old
    # catalog on disk until a replacement variant has passed validation.
    for room, (_, _, objects) in rooms.items():
        draft = drafts[room]
        catalog[draft] = [variant for variant in catalog.get(draft, [])
                          if set(variant["objects"]) == set(objects)]
    if all(len(catalog[draft]) >= layers for draft in drafts.values()):
        print(f"All {len(rooms)} rooms already have {layers} layers.", flush=True)
        return 0

    skipped = 0
    with local_model(model):
        # Complete a place before asking for another. Budget the output from
        # the size of a telling and leave room for the soul and authored facts.
        for room, (extent, ground, objects) in rooms.items():
            variants = catalog[drafts[room]]
            failures = 0
            while len(variants) < layers and failures < 5:
                fit = max(1, (model.context - 2048) // (150 + 40 * len(objects)))
                count = min(layers - len(variants), fit)
                if failures:
                    count = max(1, count // (failures + 1))
                result = []
                try:
                    result = generate(model, soul, room, extent, ground, objects, variants, count)
                except (OSError, ValueError, KeyError, IndexError, TypeError) as error:
                    print(f"{room}: batch rejected ({error})", file=sys.stderr, flush=True)
                    skipped += 1
                before = len(variants)
                for item in result:
                    try:
                        variant = checked_variant(item, room, extent, objects)
                        if variant in variants:
                            raise ValueError("duplicated an earlier variant")
                    except (ValueError, KeyError, TypeError) as error:
                        print(f"{room}: variant rejected ({error})", file=sys.stderr, flush=True)
                        skipped += 1
                        continue
                    variants.append(variant)
                if len(variants) == before:
                    failures += 1
                    continue
                failures = 0
                temporary = path.with_suffix(path.suffix + ".tmp")
                temporary.write_text(json.dumps(catalog, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
                temporary.replace(path)
                print(f"{room}: {len(variants)}/{layers} variants saved ({len(objects)} objects)", flush=True)
    incomplete = sum(len(catalog[draft]) < layers for draft in drafts.values())
    print(f"{len(rooms) - incomplete}/{len(rooms)} rooms have {layers} layers ({skipped} rejected attempts).", flush=True)
    return bool(incomplete)


if __name__ == "__main__":
    sys.exit(main())

"""Terminal client for a native Nodus text adventure on a loopback byte stream."""

import argparse
import json
from pathlib import Path
import random
import re
import socket
import struct
import sys


def receive(sock, size):
    answer = bytearray()
    while len(answer) < size:
        data = sock.recv(size - len(answer))
        if not data:
            raise OSError("Nodus closed the terminal connection")
        answer.extend(data)
    return answer


def render_baked_prose(reply, catalog):
    # Only replace exact native fact and notice text. The graph still selects the
    # rooms and notices and writes the current connection sentence and menu.
    prose, separator, menu = reply.partition("\n\nChoices\n")
    paragraphs = prose.split("\n\n")
    notices = {}
    if paragraphs[0].startswith("You examine "):
        for key, variants in catalog.items():
            room = key.partition(" spans ")[0]
            place = f" in {room}."
            if not variants or not paragraphs[0].endswith(place):
                continue
            name = paragraphs[0].removeprefix("You examine ").removesuffix(place)
            description = random.choice(variants)["objects"].get(name)
            if description:
                return paragraphs[0] + "\n\n" + description + reply[len(paragraphs[0]):]
    for index, paragraph in enumerate(paragraphs):
        dimensions, marker, rest = paragraph.partition(". It has ")
        if not marker:
            continue
        ground, _, next_sentence = rest.partition(". ")
        key = dimensions + marker + ground.removesuffix(".") + "."
        variants = catalog.get(key)
        if not variants:
            continue
        variant = random.choice(variants)
        room = dimensions.partition(" spans ")[0]
        description = variant["room"]
        heading, _, detail = description.partition(". ")
        if heading.casefold() in (room.casefold(), "the " + room.casefold()):
            # Keep the room name in the first descriptive sentence.
            subject = re.match(r"(?:It|(?:This|The) (?:room|area|space))\b", detail)
            if subject:
                description = heading + detail[subject.end():]
        paragraphs[index] = description + (" " + next_sentence if next_sentence else "")
        for name, description in variant["objects"].items():
            notices[f"You notice {name} in {room}."] = description
    return "\n\n".join(notices.get(paragraph, paragraph) for paragraph in paragraphs) + separator + menu


def run(port, catalog=None, title=None):
    with socket.create_connection(("127.0.0.1", port), timeout=10) as sock:
        # Allow the adapter to deliver its fallback after 730 seconds.
        sock.settimeout(740)
        sock.sendall(struct.pack("<II8Q", 0x31434E4E, 5, 1, port, 2, 0, 0, 0, 0, 0))
        ticket = 0

        def ask(line):
            nonlocal ticket
            command = line.encode("utf-8")
            if len(command) >= 256 or b"\0" in command:
                print("Enter at most 255 UTF-8 bytes.", flush=True)
                return
            ticket += 1
            order = struct.pack("<Q256s", ticket, command)
            sock.sendall(struct.pack("<Q", len(order)) + order)
            progress_flag = 1 << 63
            while True:
                size, = struct.unpack("<Q", receive(sock, 8))
                if size not in (2056, 16392):
                    raise OSError(f"Unexpected reply size {size}")
                reply_ticket, paragraph = struct.unpack(f"<Q{size - 8}s", receive(sock, size))
                if (reply_ticket & ~progress_flag) != ticket:
                    raise OSError(f"Unexpected reply ticket {reply_ticket}")
                text = paragraph.split(b"\0", 1)[0].decode("utf-8")
                if catalog and not (reply_ticket & progress_flag):
                    text = render_baked_prose(text, catalog)
                print(text, flush=True)
                if not (reply_ticket & progress_flag):
                    break
        if title:
            from terminal_header import terminal_header
            print(terminal_header(title, "NODUS  /  TEXT TERMINAL"), flush=True)
        ask("look")
        while True:
            try:
                line = input("> ")
            except EOFError:
                return
            if line.strip() == "quit":
                return
            ask(line)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", type=int)
    parser.add_argument("--prose", type=Path, help="pre-baked House prose catalog")
    parser.add_argument("--title", help="display a terminal header")
    args = parser.parse_args()
    try:
        catalog = json.loads(args.prose.read_text(encoding="utf-8")) if args.prose else None
        run(args.port, catalog, args.title)
    except (OSError, ValueError, KeyboardInterrupt) as error:
        print(f"Text adventure: {error}", file=sys.stderr)
        sys.exit(1)

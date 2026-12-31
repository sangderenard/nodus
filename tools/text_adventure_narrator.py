"""Local Hermes peer for the Nodus text adventure's localhost eth0 port.

Arguments after hermes_agent.py are passed to its existing deployment launcher.
The launcher owns llama.cpp and starts it only for a valid narration request.
"""

import argparse
import json
import os
import secrets
import socket
import struct
import subprocess
import sys
import unicodedata

from text_adventure_cli import receive


HELLO = struct.pack("<II8Q", 0x31434E4E, 5, 1, 1, 2, 0, 0, 0, 0, 0)
REQUEST = struct.Struct("<Q256s16384s16384s")
REPLY = struct.Struct("<Q16384s")
MENUS = ("\n\nChoices\n", "\n\nRoom exits\n", "\n\nInventory items\n")
# Hermes narrate allows 90 seconds for startup and 600 for inference by default.
LAUNCH_TIMEOUT_SECONDS = 720


def markers(nonce):
    return (f"<<<HOUSE_NARRATION {nonce}>>>", f"<<<END_HOUSE_NARRATION {nonce}>>>")


def validate_narration(message, nonce, paragraphs, maximum):
    if not isinstance(message, str) or not message.strip():
        return None, "Hermes returned no final text"
    begin, end = markers(nonce)
    lines = message.replace("\r\n", "\n").split("\n")
    starts = [i for i, line in enumerate(lines) if line == begin]
    ends = [i for i, line in enumerate(lines) if line == end]
    if len(starts) != 1 or len(ends) != 1 or starts[0] >= ends[0]:
        return None, "turn sentinel lines are missing, repeated or out of order"
    text = "\n".join(lines[starts[0] + 1:ends[0]]).strip(" \n")
    if not text or "<<<" in text:
        return None, "the reply frame is empty or contains a nested sentinel"
    if any(ch != "\n" and unicodedata.category(ch) in ("Cc", "Cf", "Cs") for ch in text):
        return None, "the reply contains terminal control characters"
    if len(text.encode()) > maximum:
        return None, "the reply exceeds the terminal payload limit"
    parts = text.split("\n\n")
    if len(parts) != paragraphs or any(not part.strip() for part in parts):
        return None, "the reply changed the number of paragraphs"
    return text, None


def prompt_for(nonce, command, prose, scene):
    begin, end = markers(nonce)
    return (
        "Rewrite the draft in your House voice using concrete, present-tense prose. Keep its paragraphs "
        "in order, with two descriptive sentences and one connections sentence per place. Preserve "
        "its facts and notices. Room state is context only. Never reveal unnoticed objects, invent "
        "movement or infer door states. Return prose without headings, Markdown or menus.\n"
        f"Begin with this exact line: {begin}\n"
        f"End with this exact line: {end}\n"
        + json.dumps({"command": command, "draft": prose, "room_state": scene}, ensure_ascii=False)
    )


def narrate_turn(launch, command, draft, scene, report=lambda _: None):
    menu_at = min((position for heading in MENUS if (position := draft.find(heading)) >= 0), default=len(draft))
    prose, menu_suffix = draft[:menu_at], draft[menu_at:]
    nonce = secrets.token_hex(4)
    answer = launch(prompt_for(nonce, command, prose, "" if scene == draft else scene))
    if answer is None:
        return ""
    text, reason = validate_narration(answer, nonce, len(prose.split("\n\n")), 16383 - len(menu_suffix.encode()))
    if reason:
        report(f"Rejected narrator reply: {reason}.")
        return ""
    return text + menu_suffix


def serve_peer(peer, narrate, narrate_waiting=None):
    if receive(peer, len(HELLO)) != HELLO:
        raise OSError("Invalid eth0 greeting")
    while True:
        size, = struct.unpack("<Q", receive(peer, 8))
        if size != REQUEST.size:
            raise OSError("Invalid eth0 request size")
        ticket, command, draft, scene = REQUEST.unpack(receive(peer, size))
        fields = (value.split(b"\0", 1)[0].decode() for value in (command, draft, scene))
        # The optional wait flag is outside the NUL-terminated command.
        complete = command[-2:] == b"\0\x01"
        render = narrate_waiting if complete and narrate_waiting else narrate
        text = render(*fields)
        reply = REPLY.pack(ticket, text.encode())
        peer.sendall(struct.pack("<Q", len(reply)) + reply)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", type=int, help="Localhost port assigned to the machine's eth0")
    parser.add_argument("hermes_agent", help="Path to Turing's hermes_agent.py")
    parser.add_argument("launcher_args", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    launcher = [sys.executable, "-B", args.hermes_agent, "narrate", *args.launcher_args]

    def report(message):
        print(message, file=sys.stderr, flush=True)

    def launch(prompt, *, wait=False):
        try:
            result = subprocess.run(launcher + (["--timeout-seconds", "0"] if wait else []),
                                    input=prompt, stdout=subprocess.PIPE,
                                    text=True, encoding="utf-8", timeout=None if wait else LAUNCH_TIMEOUT_SECONDS,
                                    env=dict(os.environ, PYTHONUTF8="1"))
        except OSError:
            report("Could not start Hermes.")
            return None
        except subprocess.TimeoutExpired:
            report("The narrator launcher exceeded its total deadline.")
            return None
        if result.returncode:
            report("Hermes inference timed out." if result.returncode == 124 else
                   f"Hermes exited with status {result.returncode}.")
            return None
        return result.stdout

    def narrate(command, draft, scene, *, wait=False):
        text = narrate_turn(lambda prompt: launch(prompt, wait=wait), command, draft, scene, report)
        report("Hermes narration accepted." if text else "The turn used the native draft.")
        return text

    with socket.socket() as listener:
        listener.bind(("127.0.0.1", args.port))
        listener.listen(1)
        while True:
            peer, _ = listener.accept()
            with peer:
                try:
                    serve_peer(peer, narrate, lambda *args: narrate(*args, wait=True))
                except (OSError, UnicodeError) as error:
                    report(f"Narrator eth0 session ended: {type(error).__name__}.")


if __name__ == "__main__":
    main()

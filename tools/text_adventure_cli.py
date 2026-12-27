"""Terminal client for a native Nodus text adventure on a loopback byte stream."""

import argparse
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


def run(port):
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
                print(paragraph.split(b"\0", 1)[0].decode("utf-8"), flush=True)
                if not (reply_ticket & progress_flag):
                    break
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
    args = parser.parse_args()
    try:
        run(args.port)
    except (OSError, ValueError, KeyboardInterrupt) as error:
        print(f"Text adventure: {error}", file=sys.stderr)
        sys.exit(1)

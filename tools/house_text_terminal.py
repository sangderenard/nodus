"""REST gateway transport for the native TextAdventureOrder and TextAdventureReply."""

from contextlib import contextmanager, nullcontext
from select import select
import secrets
import socket
import struct
from threading import Lock


HANDSHAKE = struct.Struct("<II8Q")
LENGTH = struct.Struct("<Q")
ORDER = struct.Struct("<Q256s")
SEAT = struct.Struct("<64sQ")  # PlayerJourneySeat, identity and exact uint64 session
PROGRESS = 1 << 63
REPLY_SIZES = (8 + 2048, 8 + 16384)


class TerminalBusy(Exception):
    pass


def receive(sock, size):
    received = bytearray()
    while len(received) < size:
        data = sock.recv(size - len(received))
        if not data:
            raise OSError("The native adventure closed its terminal")
        received.extend(data)
    return received


def replies(sock, ticket, seat=b"", *, wait_for_gemma=False):
    while True:
        if wait_for_gemma and not select([sock], [], [], 10)[0]:
            yield {}
            continue
        size, = LENGTH.unpack(receive(sock, LENGTH.size))
        if size-len(seat) not in REPLY_SIZES:
            raise OSError("Invalid native adventure reply size")
        reply = receive(sock, size)
        if seat and reply[:len(seat)] != seat:
            raise OSError("Native reply belongs to a different player")
        reply = reply[len(seat):]
        received, = LENGTH.unpack_from(reply)
        if (received & ~PROGRESS) != ticket:
            raise OSError("Native adventure replied to a different command")
        done = (received & PROGRESS) == 0
        yield {"text": reply[LENGTH.size:].split(b"\0", 1)[0].decode("utf-8"), "done": done}
        if done:
            return


class TextTerminal:
    def __init__(self, port, *, seated=False, safe=None):
        if not 1024 <= port <= 65535:
            raise ValueError("Expected a native text terminal port")
        self.port = port
        self.seated = seated
        self.safe = safe
        self.turn = Lock()

    @contextmanager
    def command(self, line, *, player=None, authorize=None, turn=None, guest=False, wait_for_gemma=False):
        if self.seated != (player is not None):
            raise ValueError("The terminal and the player seat must match")
        seat = SEAT.pack(*player) if player is not None else b""
        command = line.encode("utf-8")
        if not line.strip() or len(command) >= 256 or b"\0" in command:
            raise ValueError("Enter a command of at most 255 UTF-8 bytes")
        if wait_for_gemma and len(command) == 255:
            raise ValueError("Enter a command of at most 254 UTF-8 bytes when waiting for Gemma")
        if not self.turn.acquire(blocking=False):
            raise TerminalBusy("The native adventure already has a command in progress")
        try:
            with socket.create_connection(("127.0.0.1", self.port), timeout=3) as sock:
                # The native narrator can deliver a fallback after 730 seconds.
                sock.settimeout(740)
                ticket = secrets.randbits(63) or 1
                sock.sendall(HANDSHAKE.pack(0x31434E4E, 5, 1, self.port, 2, 0, 0, 0, 0, 0))
                if wait_for_gemma:
                    # The last byte was padding; keep the order size and NUL-terminated command.
                    command = command.ljust(255, b"\0") + b"\x01"
                packet = seat + ORDER.pack(ticket, command)
                with self.safe.pending(packet, authorize, turn, guest=guest) if self.safe else nullcontext():
                    sock.sendall(LENGTH.pack(len(packet)) + packet)
                    yield replies(sock, ticket, seat, wait_for_gemma=wait_for_gemma)
        finally:
            self.turn.release()

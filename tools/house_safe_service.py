"""Loopback owner of the fitted Safe's NNC1 stream for a seated adventure."""

from contextlib import contextmanager
from pathlib import Path
import secrets
import socketserver
from threading import Lock, Thread

import office_store
from safe_bank import Bank
from house_text_terminal import HANDSHAKE, LENGTH, ORDER, REPLY_SIZES, SEAT, receive


class _SafeStream(socketserver.BaseRequestHandler):
    def handle(self):
        sock = self.request
        try:
            sock.settimeout(3)
            if receive(sock, HANDSHAKE.size) != HANDSHAKE.pack(0x31434E4E, 5, 1, 1, 2, 0, 0, 0, 0, 0):
                return
            sock.settimeout(None)
            while True:
                size, = LENGTH.unpack(receive(sock, LENGTH.size))
                if size != SEAT.size + ORDER.size:
                    return
                packet = receive(sock, size)
                reply = self.server.safe.reply(packet)
                sock.sendall(LENGTH.pack(len(reply)) + reply)
        except OSError:
            # The cabinet's reconnectable stream owns the next dial.
            return


class PlayerSafe:
    def __init__(self, ledger, cabinet=None):
        self.ledger = Path(ledger).resolve()
        if self.ledger == Path(office_store.__file__).with_name("house_purchases.json").resolve():
            raise ValueError("The seated Safe cannot use the House ledger")
        import json
        from safe_interface import SafeInterface
        from safe_parts import fitted_cards
        self.bank = Bank(enabled=fitted_cards(json.loads(Path(cabinet).read_bytes())) if cabinet else ())
        self.interface = SafeInterface(self.bank)
        self.lock = Lock()
        self.active = None

    def player_scope(self, graph):
        return office_store.player_scope(self.ledger, graph)

    def assign_work(self, producer, *, player, session, host, authorize):
        """Bind the worker's admitted seat before dispatch. No terminal command can issue coins."""
        from meowdoku.studio_product_nodus import StudioProductProducer
        from safe_market import contracts, deliver, held
        if ("work" not in self.bank.cards.enabled or not isinstance(producer, StudioProductProducer)
                or producer.prefix != "studio.product" or producer.admitted_seen
                or producer.result_handle is not None or producer.uncertain
                or type(host) is not int or not 0 < host < 2**64
                or authorize(player, session, host) is not True):
            raise PermissionError("Work requires a new contract and an admitted worker seat")
        terms = contracts()["coin"]
        contract = producer.contract
        # Generations, deadlines and result handles change across retries.
        # Keep the original Nodus request identity for the life of the award.
        key = producer.prefix + "/" + "/".join(str(n) for n in contract)
        with office_store._purchase_lock:
            book = office_store._purchase_book(self.ledger)
            if player not in book.get("accounts", {}):
                raise PermissionError("Open the worker's Safe account first")
            if key in book.get("work_awards", {}):
                raise ValueError("Work already paid")

        def settle():
            result = producer.committed_result
            if (result is None or result[:4] != contract or result[5] != host
                    or producer.prefix != "studio.product" or not result[4] or not result[7]):
                return 0
            with office_store._purchase_lock:
                book = office_store._purchase_book(self.ledger)
                awards = book.setdefault("work_awards", {})
                account = book["accounts"][player]
                amount = held(account, player, terms)
                after = self.bank.cards.run("work", held=amount, accepted=1,
                                           fresh=key not in awards,
                                           award=terms["coins_per_commit"])["held_next"]
                if key in awards:
                    return 0
                deliver(account, player, terms, after)
                awards[key] = dict(worker=player, host=host, generation=result[4],
                                   result=result[7], amount=after-amount, asset=terms["asset"])
                office_store._save_book(book, self.ledger)
                return after-amount
        return settle

    def start(self, port):
        self.server = socketserver.ThreadingTCPServer(("127.0.0.1", port), _SafeStream)
        self.server.daemon_threads = True
        self.server.safe = self
        self.thread = Thread(target=self.server.serve_forever, name="Safe", daemon=True)
        self.thread.start()

    def close(self):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join()

    @contextmanager
    def pending(self, packet, authorize, turn, *, guest=False):
        # Loopback alone proves nothing about a player's identity. Only an exact
        # live terminal order returned by the narrator can reach the ledger.
        with self.lock:
            if self.active is not None or authorize is None or len(packet) != SEAT.size + ORDER.size:
                raise ValueError("The Safe requires one admitted terminal turn")
            self.active = (packet, authorize, turn, guest)
        try:
            yield
        finally:
            with self.lock:
                self.active = None

    def reply(self, packet):
        with self.lock:
            if not self.active or not secrets.compare_digest(self.active[0], packet):
                raise PermissionError("No matching live Safe turn")
            _, authorize, turn, guest = self.active
            identity, session = SEAT.unpack_from(packet)
            ticket, command = ORDER.unpack_from(packet, SEAT.size)
            player = identity.partition(b"\0")[0].decode()
            focus = False
            if not authorize(player, session):
                text = "This seat is no longer admitted."
            else:
                try:
                    line = command.partition(b"\0")[0].decode()
                    if guest:
                        text = self.bank.guest_command(line, path=self.ledger, player=player, turn=turn)
                    else:
                        text, focus = self.interface.serve(line, path=self.ledger, player=player,
                                                           session=session, turn=turn, authorize=authorize)
                except (OSError, UnicodeError, KeyError, TypeError):
                    text = "The Safe could not confirm the order. Check your balance before retrying."
                except ValueError as error:
                    text = str(error)
            body = text.encode()
            capacity = REPLY_SIZES[-1] - LENGTH.size
            if len(body) >= capacity-1:
                raise OSError("Safe reply exceeds the native text port")
            return bytes(packet[:SEAT.size]) + LENGTH.pack(ticket) + body.ljust(capacity-1, b"\0") + bytes([focus])

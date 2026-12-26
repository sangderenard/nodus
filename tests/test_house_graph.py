"""The live graph's viewer and contract edits, without a house."""
import gzip
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import struct
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import house_graph as graph

ENTRY = {"id": "run/live page", "canvases": [{"tables": [{"name": "a"}, {"name": "b"}], "edges": [[0, 1], [1, 0]]}], "wires": [[0, 1, 0, 0, 7, 8, [1], 0, 1]]}


class GraphTest(unittest.TestCase):
    def report(self, *entries):
        lines = b"".join(b"PAGES.push(" + json.dumps(e, separators=(",", ":")).encode() + b");\n" for e in entries)
        path = Path(tempfile.mkdtemp()) / "report.html"
        path.write_bytes(b"<script>" + graph.BEGIN + lines + graph.END + b"</script>")
        return path

    def test_serves_the_window_and_renews_once_however_many_look(self):
        asked, now = [], [0.0]
        inspector = graph.GraphInspector(self.report({"id": "run/other"}, ENTRY, {"id": "run"}), asked.append, lambda: now[0])
        for _ in range(3):
            body, _ = inspector.latest()
        while inspector.renewing:
            pass
        self.assertEqual((json.loads(gzip.decompress(body)), len(asked)), (ENTRY, 1))
        self.assertNotIn(b"run/live page", inspector.page())
        now[0] = 6.0
        inspector.latest()
        while inspector.renewing:
            pass
        self.assertEqual(asked, [2, 2])
        # One viewer wants readings a minute apart: the other still gets its own, until it has gone.
        inspector.latest(60)
        self.assertEqual(asked, [2, 2])
        for now[0], expected in ((12.0, [2, 2, 2]), (17.5, [2, 2, 2, 60]), (18.0, [2, 2, 2, 60])):
            inspector.latest(60)
            while inspector.renewing:
                pass
            self.assertEqual(asked, expected)
        inspector.latest(5)
        while inspector.renewing:
            pass
        self.assertEqual(asked[-1], 5)

    def test_linked_instances_are_shown_only_to_this_machine(self):
        entry = {**ENTRY, "peers": [{"name": "Second", "canvases": []}]}
        inspector = graph.GraphInspector(self.report(entry), lambda every: None)
        public, _ = inspector.latest()
        here, _ = inspector.latest(linked=True)
        self.assertEqual(json.loads(gzip.decompress(public)), ENTRY)
        self.assertEqual(json.loads(gzip.decompress(here)), entry)
        self.assertNotIn(b"Second", inspector.page())

    def test_an_edit_is_a_trial_on_the_named_path(self):
        sent = []
        class Port:
            topology = 77
            tables = {(0, 1): {"mode": -1, "skip": 0, "paused": 0, "clock": 0}}
            def __enter__(self):
                return self
            def __exit__(self, *_):
                pass
            def policy(self, command, topology=0, paths=(), trial=0, tables=()):
                sent.append((command, topology, list(paths), trial, *map(tuple, tables)))
                return 1, 77
        good = {"canvas": 0, "index": 1, "from": "b", "to": "a", "set": {"on_change": 1}}
        self.assertEqual(graph.edit_contract(ENTRY, good, Port)[0], 200)
        self.assertEqual(sent, [(graph.APPLY, 77, [(0, 1, -2, 1, -2, -2, -2)], graph.TRIAL_TICKS)])
        sent.clear()
        for word, command in (("keep", graph.CONFIRM), ("undo", graph.REVERT)):
            sent.clear()
            self.assertEqual(graph.edit_contract(ENTRY, {"do": word}, Port)[0], 200)
            self.assertEqual(sent, [(command, 77, [], 0)])
        sent.clear()
        table = {"canvas": 0, "module": 1, "name": "b"}
        self.assertEqual(graph.edit_contract(ENTRY, {"do": "read", **table}, Port), (200, {"set": Port.tables[0, 1]}))
        self.assertEqual(graph.edit_contract(ENTRY, {"tables": [{**table, "set": {"mode": 3, "clock": 1}}]}, Port)[0], 200)
        self.assertEqual(sent, [(graph.APPLY, 77, [], graph.TRIAL_TICKS, (0, 1, 3, -2, -2, 1, -2, -2, -2, -2, -2))])
        self.assertEqual(graph.edit_contract(ENTRY, {**good, "tables": [{**table, "set": {"mode": -1}}]}, Port)[0], 200)
        self.assertEqual(sent[1], (graph.APPLY, 77, [(0, 1, -2, 1, -2, -2, -2)], graph.TRIAL_TICKS, (0, 1, -1, -2, -2, -2, -2, -2, -2, -2, -2)))
        sent.clear()
        for bad, status in (({**table, "name": "a", "set": {"mode": 3}}, 409), ({**table, "module": 7, "set": {"mode": 3}}, 409),
                            ({**table, "set": {"mode": 4}}, 400), ({**table, "set": {"clock": 50}}, 400), ({**table, "set": {"clock": -3}}, 400), (table, 400)):
            self.assertEqual(graph.edit_contract(ENTRY, {"tables": [bad]}, Port)[0], status, bad)
        self.assertEqual(sent, [])
        wire = {"canvas": -1, "index": 0, "from": "b", "to": "a", "set": {"plugged": 0}}
        self.assertEqual(graph.edit_contract(ENTRY, wire, Port)[0], 200)
        sent.clear()
        for bad, status in (({**good, "from": "a"}, 409), ({**good, "index": 9}, 409), ({**good, "index": -1}, 409),
                            ({**good, "set": {"empty": 9}}, 400), ({**good, "set": {"slots": 1}}, 400),
                            ({**good, "set": {"plugged": 0}}, 400), ({**good, "set": {"length": 0}}, 400), ({}, 400)):
            self.assertEqual(graph.edit_contract(ENTRY, bad, Port)[0], status, bad)
        self.assertEqual(sent, [])

    def test_defaults_are_what_differs_from_the_built_graph(self):
        plain = {"mode": -1, "skip": 0, "paused": 0, "clock": 0}
        path = {"keep": 0, "on_change": 0, "empty": 0, "plugged": 1, "length": 8}
        sent = []
        class Port:
            topology = 77
            def __enter__(self):
                self.tables = {(0, 0): {**plain, "skip": 3}, (0, 1): {**plain, "mode": 3, "clock": 1}}
                self.paths = {(0, 0): {**path, "keep": 1}, (0, 1): path}
                return self
            def __exit__(self, *_):
                pass
            def policy(self, command, topology=0, paths=(), trial=0, tables=()):
                if command == graph.BUILT:
                    self.tables, self.paths = {(0, 0): plain, (0, 1): plain}, {(0, 0): path, (0, 1): path}
                else:
                    sent.append((command, trial, list(tables), list(paths)))
                return 1, 77
        everything = (graph.APPLY, graph.TRIAL_TICKS, [(0, 0, -2, 0, -2, -2), (0, 1, -1, -2, -2, 0)], [(0, 0, 0, -2, -2, -2, -2)])
        self.assertEqual(graph.edit_contract(ENTRY, {"do": "defaults"}, Port), (200, {"state": "trial", "tables": 2, "paths": 1}))
        self.assertEqual(sent.pop(), everything)
        b = {"canvas": 0, "module": 1, "name": "b"}
        self.assertEqual(graph.edit_contract(ENTRY, {"do": "defaults", "tables": [b]}, Port)[1]["tables"], 1)
        self.assertEqual(sent.pop()[2:], ([(0, 1, -1, -2, -2, 0)], []))
        same = {"canvas": 0, "index": 1, "from": "b", "to": "a"}
        self.assertEqual(graph.edit_contract(ENTRY, {"do": "defaults", **same}, Port), (200, {"state": "same"}))
        self.assertEqual(graph.edit_contract(ENTRY, {"do": "defaults", "tables": [{**b, "name": "a"}]}, Port)[0], 409)
        self.assertEqual(graph.edit_contract(ENTRY, {"do": "defaults", **same, "from": "a"}, Port)[0], 409)
        self.assertEqual(sent, [])

    def test_a_group_is_a_table_all_inside_it_and_their_paths(self):
        reading = [1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2]
        entry = {"canvases": [{"id": 0, "tables": [{"name": "House", "kids": [1]}, {"name": "port", "kids": []}], "edges": [[1, 0, 0, 0, reading]]},
                              {"id": 1, "tables": [{"name": "House/a", "kids": [2]}, {"name": "House/b", "kids": []}], "edges": [[0, 1, 0, 0, reading]]},
                              {"id": 2, "tables": [{"name": "House/a/c", "kids": []}], "edges": []}],
                 "wires": [[2, 0, 0, 1, 0, 0, [0] * 12, 4, 1]]}
        house = {"canvas": 0, "module": 0, "name": "House", "inside": True, "ends": "both"}
        self.assertEqual((sorted(graph.group_of(entry, house)[0]), graph.group_of(entry, house)[1]),
                         ([(0, 0), (1, 0), (1, 1), (2, 0)], {(0, 0): (2, 2), (1, 0): (2, 2), (-1, 4): (0, 0)}))
        self.assertEqual(set(graph.group_of(entry, {**house, "ends": "in"})[1]), {(0, 0), (1, 0)})
        self.assertEqual(graph.group_of(entry, {**house, "inside": False, "ends": "out"}), ([(0, 0)], {}))
        self.assertIsNone(graph.group_of(entry, {**house, "name": "port"}))
        sent = []
        class Port:
            topology = 77
            def __enter__(self):
                return self
            def __exit__(self, *_):
                pass
            def policy(self, command, topology=0, paths=(), trial=0, tables=()):
                sent.append((command, trial, sorted(tables), sorted(paths)))
                return 1, 77
        ask = {"do": "group", "group": house, "set": {"mode": 3}, "ways": {"keep": 4}}
        self.assertEqual(graph.edit_contract(entry, ask, Port)[1], {"state": "trial", "group": True, "tables": 4, "paths": 2})
        self.assertEqual(sent.pop(), (graph.APPLY, graph.TRIAL_TICKS, [(c, m, 3, -2, -2, -2, -2, -2, -2, -2, -2) for c, m in ((0, 0), (1, 0), (1, 1), (2, 0))],
                                      [(0, 0, 2, -2, -2, -2, -2), (1, 0, 2, -2, -2, -2, -2)]))
        # A queue made shorter than what it keeps keeps only that many; a longer one leaves it.
        for length, keep in ((1, 1), (9, -2)):
            graph.edit_contract(entry, {"do": "group", "group": house, "ways": {"length": length}}, Port)
            self.assertEqual(sent.pop()[3][0], (0, 0, keep, -2, -2, -2, length))
        for bad in ({"set": {}, "ways": {}}, {"set": {"mode": 9}}, {"ways": {"plugged": 0}}):
            self.assertEqual(graph.edit_contract(entry, {"do": "group", "group": house, **bad}, Port)[0], 400)
        self.assertEqual(sent, [])

    def test_only_this_machine_edits_unless_opened(self):
        def allowed(anywhere=False, **headers):
            return graph.may_edit(SimpleNamespace(headers={k.replace("_", "-"): v for k, v in headers.items()}),
                                  SimpleNamespace(edit_anywhere=anywhere))
        self.assertTrue(allowed(Host="127.0.0.1:8767"))
        self.assertTrue(allowed(Host="127.0.0.1:8767", Origin="http://127.0.0.1:8767"))
        self.assertFalse(allowed(Host="127.0.0.1:8767", Origin="https://elsewhere.example"))
        self.assertFalse(allowed(Host="127.0.0.1:8767", X_Forwarded_For="203.0.113.9"))
        self.assertFalse(allowed(Host="house.example:8766"))
        self.assertTrue(allowed(True, Host="house.example:8766", X_Forwarded_For="203.0.113.9"))


class Answer(unittest.TestCase):
    def test_the_settings_in_an_answer_are_read_at_their_own_size(self):
        """graph_policy.h: a 64 byte receipt, a 32 byte head, then 40 bytes a table and 28 a path."""
        port = graph.PolicyPort(1)
        receipt = struct.pack("<IIiiQ", 0x3152474E, 4, 1, -1, 77).ljust(64, b"\0")
        body = receipt + struct.pack("<IIIIQII", 0x3150474E, 4, 0, 0, 77, 3, 2)
        body += b"".join(struct.pack("<11i", 0, m, 3, 0, 0, 0, 2 + m, 64, 0, 0, 0) for m in range(3))
        body += b"".join(struct.pack("<7i", 0, e, 0, 1, 0, -2, 8 + e) for e in range(2))
        port.ask = lambda *a, **k: (1, 0, body)
        self.assertEqual(port.policy(graph.CURRENT), (1, 77))
        self.assertEqual([port.tables[0, m]["guard"] for m in range(3)], [2, 3, 4])
        self.assertEqual([port.paths[0, e]["length"] for e in range(2)], [8, 9])


if __name__ == "__main__":
    unittest.main()

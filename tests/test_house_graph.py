"""The live graph's viewer and contract edits, without a house."""
import gzip
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import house_graph as graph

ENTRY = {"id": "run/live page", "canvases": [{"tables": [{"name": "a"}, {"name": "b"}], "edges": [[0, 1], [1, 0]]}], "wires": [[0, 1, 0, 0]]}


class GraphTest(unittest.TestCase):
    def report(self, *entries):
        lines = b"".join(b"PAGES.push(" + json.dumps(e, separators=(",", ":")).encode() + b");\n" for e in entries)
        path = Path(tempfile.mkdtemp()) / "report.html"
        path.write_bytes(b"<script>" + graph.BEGIN + lines + graph.END + b"</script>")
        return path

    def test_serves_the_window_and_renews_once_however_many_look(self):
        asked, now = [], [0.0]
        inspector = graph.GraphInspector(self.report({"id": "run/other"}, ENTRY, {"id": "run"}), lambda: asked.append(1), lambda: now[0])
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
        self.assertEqual(len(asked), 2)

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
        self.assertEqual(sent, [(graph.APPLY, 77, [(0, 1, -2, 1, -2, -2)], graph.TRIAL_TICKS)])
        sent.clear()
        for word, command in (("keep", graph.CONFIRM), ("undo", graph.REVERT)):
            sent.clear()
            self.assertEqual(graph.edit_contract(ENTRY, {"do": word}, Port)[0], 200)
            self.assertEqual(sent, [(command, 77, [], 0)])
        sent.clear()
        table = {"canvas": 0, "module": 1, "name": "b"}
        self.assertEqual(graph.edit_contract(ENTRY, {"do": "read", **table}, Port), (200, {"set": Port.tables[0, 1]}))
        self.assertEqual(graph.edit_contract(ENTRY, {"tables": [{**table, "set": {"mode": 3, "clock": 1}}]}, Port)[0], 200)
        self.assertEqual(sent, [(graph.APPLY, 77, [], graph.TRIAL_TICKS, (0, 1, 3, -2, -2, 1))])
        self.assertEqual(graph.edit_contract(ENTRY, {**good, "tables": [{**table, "set": {"mode": -1}}]}, Port)[0], 200)
        self.assertEqual(sent[1], (graph.APPLY, 77, [(0, 1, -2, 1, -2, -2)], graph.TRIAL_TICKS, (0, 1, -1, -2, -2, -2)))
        sent.clear()
        for bad, status in (({**table, "name": "a", "set": {"mode": 3}}, 409), ({**table, "module": 7, "set": {"mode": 3}}, 409),
                            ({**table, "set": {"mode": 4}}, 400), ({**table, "set": {"clock": 50}}, 400), (table, 400)):
            self.assertEqual(graph.edit_contract(ENTRY, {"tables": [bad]}, Port)[0], status, bad)
        self.assertEqual(sent, [])
        wire = {"canvas": -1, "index": 0, "from": "b", "to": "a", "set": {"plugged": 0}}
        self.assertEqual(graph.edit_contract(ENTRY, wire, Port)[0], 200)
        sent.clear()
        for bad, status in (({**good, "from": "a"}, 409), ({**good, "index": 9}, 409), ({**good, "index": -1}, 409),
                            ({**good, "set": {"empty": 9}}, 400), ({**good, "set": {"slots": 1}}, 400),
                            ({**good, "set": {"plugged": 0}}, 400), ({}, 400)):
            self.assertEqual(graph.edit_contract(ENTRY, bad, Port)[0], status, bad)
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


if __name__ == "__main__":
    unittest.main()

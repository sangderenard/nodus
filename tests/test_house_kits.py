"""Making, handing over and taking back a kit through the gateway, without a house or a compiler."""
import io
import json
from pathlib import Path
import struct
import sys
import tempfile
import time
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import house_kits


class KitsTest(unittest.TestCase):
    def setUp(self):
        self.folder = Path(tempfile.mkdtemp()).resolve()
        self.asked = []
        self.held = {"rowwork": "00aa00aa00aa00aa", "": "00dd00dd00dd00dd"}          # which link's planter holds which kit; "" is this instance's own
        self.waiting = set()                                  # the kits whose cables are not empty yet
        self.rows_without_history, self.adopted = [], []
        test = self

        class Port:
            def __enter__(self):
                return self
            def __exit__(self, *_):
                pass
            def ask(self, op, text=b"", data=b"", a=0, b=0):
                text = text.decode()
                test.asked.append((op, b, a, text, data))
                assert op == house_kits.KIT
                if b == 5:
                    return 2, 2, b"work oracle\nrowwork oracle\n"
                if b == 6:      # a table carried whole: refused until each of its rows has a history
                    missing = [r for r in test.rows_without_history if r not in test.adopted]
                    return (-1, -1, (missing[0] + ": the row has no version record").encode()) if missing else (9, 9, b"00cc00cc00cc00cc")
                if b == 0:
                    return (1, 1, b"fused_1.cpp") if struct.unpack(f"<{len(data) // 4}i", data) == (5, 6, 7) else (-1, -1, b"these tables cannot be one row")
                if b == 1:
                    return 9, 9, b"00bb00bb00bb00bb"
                if b == 10:     # duty: the key, then (canvas, table) pairs
                    return 1, 3, ("%d tables named" % ((len(data) - 8) // 8)).encode()
                if b == 11:     # settled once the other instance has answered
                    test.settles += 1
                    return (1, 0, b"the other instance has not answered") if test.settles < 2 else (1, 1, b"2 tables stand stopped here and run there")
                kit = "%016x" % struct.unpack("<Q", data)
                if test.held.get(text) != kit:
                    return -1, -1, b"no such kit"
                return (1, 2, b"waiting: 3 tensors on its cables are to be used up first") if kit in test.waiting else (1, 1, b"")

        builder = self.folder / "builder.py"
        builder.write_text("import sys\nprint('row nodus.fused.x')\nprint('library ' + sys.argv[1] + '.dll')\nprint('version ' + 'a' * 40)\n" +
                           "sys.exit(3 if 'bad' in sys.argv[1] else 0)\n")
        self.kits = house_kits.Kits(port=Port, builder=sys.executable, repo=self.folder)
        run = house_kits.subprocess.run
        house_kits.subprocess.run = lambda words, **more: run([words[0], str(builder), *words[1:]], **more)
        self.addCleanup(setattr, house_kits.subprocess, "run", run)

    def wait(self):
        for _ in range(400):
            if self.kits.job["state"] != "building":
                return self.kits.job
            time.sleep(.025)
        self.fail("the build did not end")

    def test_make_builds_between_two_asks(self):
        self.assertEqual(self.kits.links(), {"links": [{"link": "work", "hub": "oracle"}, {"link": "rowwork", "hub": "oracle"}]})
        self.assertEqual(self.kits.make(2, [5, 6, 7], "rowwork")["state"], "building")
        self.assertEqual(self.wait(), {"state": "planted", "kit": "00bb00bb00bb00bb", "link": "rowwork"})
        steps = [(b, a, text) for _, b, a, text, _ in self.asked if b in (0, 1)]
        self.assertEqual(steps, [(0, 2, str(self.folder)), (1, 2, "\n".join((str(self.folder), "fused_1.cpp.dll", "rowwork")))])

    def test_a_table_carried_whole_has_its_rows_given_histories(self):
        test = self

        class Rows:
            def __init__(self, port, builder):
                pass
            def adopt(self, row):
                test.adopted.append(row)
        self.addCleanup(setattr, house_kits.house_rows, "Rows", house_kits.house_rows.Rows)
        house_kits.house_rows.Rows = Rows
        self.rows_without_history = ["power_latch", "flow_if"]
        self.assertEqual(self.kits.do({"do": "make", "form": "whole", "canvas": 1, "tables": [15], "link": "rowwork"})["state"], "building")
        self.assertEqual(self.wait(), {"state": "planted", "kit": "00cc00cc00cc00cc", "link": "rowwork", "form": "whole", "adopted": ["power_latch", "flow_if"]})
        asked = [a for a in self.asked if a[1] == 6]
        self.assertEqual(len(asked), 3)      # refused twice, then planted
        self.assertEqual(asked[0][2:], (1, f"{self.folder}\nrowwork", struct.pack("<i", 15)))
        with self.assertRaises(house_kits.Refused):
            self.kits.do({"do": "make", "form": "whole", "canvas": 1, "tables": [15, 16], "link": "rowwork"})

    def test_make_without_a_link_is_a_kit_of_this_instance(self):
        self.assertEqual(self.kits.make(2, [5, 6, 7], None)["link"], "")
        self.assertEqual(self.wait(), {"state": "planted", "kit": "00bb00bb00bb00bb", "link": ""})
        steps = [(b, a, text) for _, b, a, text, _ in self.asked if b in (0, 1)]
        self.assertEqual(steps, [(0, 2, str(self.folder)), (1, 2, "\n".join((str(self.folder), "fused_1.cpp.dll", "")))])
        self.assertEqual(self.kits.make(2, [5, 6, 7], "")["link"], "")
        self.wait()

    def test_a_group_in_a_nested_canvas_is_named_by_its_canvas(self):
        self.kits.make(3, [5, 6, 7], "rowwork")
        self.assertEqual(self.wait()["state"], "planted")
        steps = [(b, a) for _, b, a, _, _ in self.asked if b in (0, 1)]
        self.assertEqual(steps, [(0, 3), (1, 3)])

    def test_duty_is_asked_then_settled(self):
        self.settles = 0
        asked = self.kits.do({"do": "duty", "kit": "00aa00aa00aa00aa", "link": "rowwork", "tables": [[4, 2], [7, 0]]})
        self.assertEqual((asked["change"], asked["said"]), (3, "2 tables named"))
        self.assertEqual(self.asked[-1][4], struct.pack("<Qiiii", 0x00aa00aa00aa00aa, 4, 2, 7, 0))
        self.assertFalse(self.kits.do({"do": "settle", "kit": "00aa00aa00aa00aa", "link": "rowwork"})["settled"])
        self.assertTrue(self.kits.do({"do": "settle", "kit": "00aa00aa00aa00aa", "link": "rowwork"})["settled"])
        for bad in ([[1]], [[1, -2]], "all", [[1, 2, 3]]):
            with self.assertRaises(house_kits.Refused):
                self.kits.do({"do": "duty", "kit": "00aa00aa00aa00aa", "link": "rowwork", "tables": bad})

    def test_a_hand_over_may_wait_for_its_cables(self):
        self.waiting.add("00aa00aa00aa00aa")
        done = self.kits.hand("hand", "rowwork", "00aa00aa00aa00aa")
        self.assertEqual(done["done"], "hand")
        self.assertIn("waiting", done["waiting"])
        self.waiting.clear()
        self.assertNotIn("waiting", self.kits.hand("hand", "rowwork", "00aa00aa00aa00aa"))

    def test_refusals(self):
        for canvas, tables, link in ((0, [5], "rowwork"), (-1, [5, 6], "rowwork"), (0, [5, "6"], "rowwork"), (0, [5, 6], "row work"), (0, [5, 6], 7)):
            with self.assertRaises(house_kits.Refused):
                self.kits.make(canvas, tables, link)
        self.kits.make(0, [1, 2], "rowwork")
        self.assertEqual(self.wait(), {"state": "failed", "why": "these tables cannot be one row"})
        with self.assertRaises(house_kits.Refused):
            self.kits.hand("hand", "rowwork", "not a key")

    def test_a_kit_is_found_by_its_key(self):
        self.assertEqual(self.kits.hand("hand", "", "00aa00aa00aa00aa"), {"done": "hand", "kit": "00aa00aa00aa00aa", "link": "rowwork"})
        self.assertEqual(self.kits.hand("back", "rowwork", "00aa00aa00aa00aa")["link"], "rowwork")
        with self.assertRaises(house_kits.Refused):
            self.kits.hand("lift", "", "00cc00cc00cc00cc")

    def test_a_kit_of_this_instance_is_asked_last(self):
        self.assertEqual(self.kits.hand("hand", "", "00dd00dd00dd00dd"), {"done": "hand", "kit": "00dd00dd00dd00dd", "link": ""})
        self.assertEqual(self.kits.hand("lift", "", "00dd00dd00dd00dd")["link"], "")
        self.assertEqual([text for _, b, _, text, _ in self.asked if b == 2], ["work", "rowwork", ""])

    def test_only_from_this_machine(self):
        sent = []

        class Handler:
            def __init__(self, host, forwarded=None):
                body = json.dumps({"do": "links"}).encode()
                self.headers = {"Host": host, "Content-Type": "application/json", "Content-Length": str(len(body))}
                if forwarded:
                    self.headers["X-Forwarded-For"] = forwarded
                self.rfile = io.BytesIO(body)
            def json(self, status, body):
                sent.append((status, body))

        inspector = type("Inspector", (), {"edit_anywhere": False})()
        house_kits.change(Handler("127.0.0.1:8767"), inspector, self.kits)
        house_kits.change(Handler("127.0.0.1:8767", "203.0.113.9"), inspector, self.kits)
        house_kits.change(Handler("example.org"), inspector, self.kits)
        self.assertEqual([status for status, _ in sent], [200, 403, 403])


if __name__ == "__main__":
    unittest.main()

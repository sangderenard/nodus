"""Editing a running row's source, without a house or a compiler."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time
from types import SimpleNamespace
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import house_rows


class RowsTest(unittest.TestCase):
    def setUp(self):
        self.repo = Path(tempfile.mkdtemp()).resolve()
        self.source = self.repo / "module_library/source/tools/lamp.cpp"
        self.shared = self.repo / "include/tool_api.h"
        self.libraries = self.repo / "module_library/bin"
        for folder in (self.source.parent, self.shared.parent, self.libraries):
            folder.mkdir(parents=True)
        self.source.write_bytes(b"int a;\r\n")
        self.shared.write_bytes(b"int api;\n")
        self.library = self.libraries / "lamp-1.dll"
        self.library.write_bytes(b"")
        self.was = house_rows.REPO, house_rows.LIBRARIES, house_rows.EDITABLE
        house_rows.REPO, house_rows.LIBRARIES, house_rows.EDITABLE = self.repo, self.libraries, self.repo / "module_library/source"
        self.addCleanup(lambda: [setattr(house_rows, name, value) for name, value in zip(("REPO", "LIBRARIES", "EDITABLE"), self.was)])
        self.git("init", "-q")
        self.asked, self.builds = [], []
        test = self

        class Port:
            def __enter__(self):
                return self
            def __exit__(self, *_):
                pass
            def ask(self, op, text=b"", data=b"", a=0, b=0):
                test.asked.append((op, text.decode(), a, b))
                if op == house_rows.REPLACE_ROWS:
                    return 1, 2, b""
                return 1, 2, json.dumps({"rows": 2 if text == b"lamp" else 0, "library": str(test.library), "source": str(test.source)}).encode()
        self.rows = house_rows.Rows(Port, "builder")
        self.rows.build_tool = self.builder

    def git(self, *words, **more):
        return subprocess.run(["git", "-C", str(self.repo), "-c", "user.name=t", "-c", "user.email=t@localhost", *words], capture_output=True, check=True, **more).stdout.decode().strip()

    def record(self, library, note):
        blob = self.git("hash-object", "-w", "--no-filters", str(self.source))
        folder = self.git("mktree", input=f"100644 blob {blob}\tlamp.cpp\n".encode())
        for name in ("tools", "source", "module_library"):
            folder = self.git("mktree", input=f"040000 tree {folder}\t{name}\n".encode())
        parent = [v["version"] for v in self.rows.history(self.source)[:1]]
        commit = self.git("commit-tree", folder, *(["-p", *parent] if parent else []), "-m", f"lamp: {note}\n\nSource: x\nLibrary: {library}")
        self.git("update-ref", "refs/nodus/rows/lamp", commit)
        return commit

    def builder(self, *words):
        self.builds.append(words[1])
        said = ""
        if words[1] == "--sources":
            said = f"{self.source.as_posix()}\n{self.shared.as_posix()}\n"
        elif words[1].startswith("--adopt="):
            # As the real builder: a library that has its place in the history already is left alone.
            if not any(v["library"] == "lamp-1.dll" for v in self.rows.history(self.source)):
                self.record("lamp-1.dll", "found running")
        elif b"broken" in self.source.read_bytes():
            return SimpleNamespace(returncode=1, stdout="lamp.cpp(1): error C1: broken [x]\nlamp.cpp(1): error C1: broken [x]\n", stderr="")
        else:
            (self.libraries / "lamp-2.dll").write_bytes(b"")
            said = f"row lamp\nlibrary C:/x/lamp-2.dll\nversion {self.record('lamp-2.dll', words[1][7:])}\n"
        return SimpleNamespace(returncode=0, stdout=said, stderr="")

    def refused(self, status, work, *words):
        with self.assertRaises(house_rows.Refused) as caught:
            work(*words)
        self.assertEqual(caught.exception.status, status)
        return str(caught.exception)

    def built(self):
        self.rows.do({"do": "build", "id": "lamp", "note": "brighter\nlamp"})
        while self.rows.job["state"] == "building":
            time.sleep(.01)
        return self.rows.job

    def test_edit_build_run_and_go_back(self):
        name = "module_library/source/tools/lamp.cpp"
        read = self.rows.read("lamp", name)
        self.assertEqual(self.rows.look("lamp")["versions"], [])
        saved = self.rows.do({"do": "save", "id": "lamp", "file": name, "text": "int b;\n", "seen": read["seen"]})
        self.assertEqual(self.source.read_bytes(), b"int b;\r\n")   # its own line ends
        self.assertIn("since you opened", self.refused(409, self.rows.do, {"do": "save", "id": "lamp", "file": name, "text": "int c;\n", "seen": read["seen"]}))
        job = self.built()
        self.assertEqual(job["state"], "built")
        look = self.rows.look("lamp")
        self.assertEqual([v["note"] for v in look["versions"]], ["brighter lamp", "found running"])
        first = look["versions"][1]["version"]
        self.assertEqual(look["runs"], first)
        self.assertEqual(self.rows.read("lamp", name, first)["text"], "int a;\r\n")   # recorded before the edit
        self.assertIn("+int b;", self.rows.diff("lamp", first, job["version"])["diff"])
        self.assertEqual(self.rows.do({"do": "run", "id": "lamp", "version": job["version"], "ticks": 60, "empty": True})["rows"], 2)
        self.assertEqual(self.asked[-1], (house_rows.REPLACE_ROWS, f"lamp\n{self.libraries / 'lamp-2.dll'}", 60, 3))
        self.rows.do({"do": "run", "id": "lamp", "version": job["version"], "ticks": 0, "apart": True})
        self.assertEqual(self.asked[-1][2:], (0, 6))   # in a process of its own, and guarded
        with self.assertRaises(house_rows.Refused):
            self.rows.do({"do": "run", "id": "lamp", "version": job["version"], "apart": 1})
        self.rows.do({"do": "save", "id": "lamp", "file": name, "text": "broken", "seen": saved["seen"]})
        self.assertEqual(self.built(), {"state": "failed", "row": "lamp", "why": "lamp.cpp(1): error C1: broken [x]"})
        self.assertEqual(len(self.rows.history(self.source)), 2)

    def test_only_the_rows_own_files_and_versions(self):
        read = self.rows.read("lamp", "include/tool_api.h")
        self.refused(403, self.rows.do, {"do": "save", "id": "lamp", "file": "include/tool_api.h", "text": "x", "seen": read["seen"]})
        self.refused(404, self.rows.read, "lamp", "../../secret")
        self.refused(404, self.rows.read, "other", "x")
        self.refused(400, self.rows.read, "lamp\nx", "x")
        other = self.git("commit-tree", self.git("write-tree"), "-m", "elsewhere")
        for work in ((self.rows.run, "lamp", other, 0, False), (self.rows.read, "lamp", "x", other), (self.rows.diff, "lamp", other, other)):
            self.refused(404, *work)
        self.refused(400, self.rows.run, "lamp", "--output=x", 0, False)
        self.source = self.source.rename(self.source.with_name("lamp_cpython.cpp"))
        self.assertIn("Python", self.refused(403, self.rows.build, "lamp", ""))

    def test_never_through_the_public_proxy(self):
        said = []
        for headers in ({"Host": "127.0.0.1:8767", "X-Forwarded-For": "1.2.3.4"}, {"Host": "stichka.example"}, {"Host": "127.0.0.1:8767", "Origin": "https://elsewhere"}):
            handler = SimpleNamespace(headers=headers, path="/api/graph/row?id=lamp", json=lambda status, data: said.append(status))
            house_rows.serve(handler, SimpleNamespace(edit_anywhere=False), self.rows)
            house_rows.change(handler, SimpleNamespace(edit_anywhere=False), self.rows)
        self.assertEqual(said, [403] * 6)
        self.assertEqual(self.asked, [])


if __name__ == "__main__":
    unittest.main()

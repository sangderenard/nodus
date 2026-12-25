"""A running graph's rows opened as source, edited, built and put back while it runs. Only from this machine.

GET  /graph/row?id=<row>                      the editor's page
GET  /api/graph/row?id=<row>                  what runs, its files and its versions
GET  /api/graph/row?id=<row>&file=<path>[&version=<commit>]     one file's text, now or as a version had it
GET  /api/graph/row?id=<row>&from=<commit>&to=<commit>          what changed between two versions
POST /api/graph/row  {"id", "do": "save", "file", "text", "seen"}        write a file nobody changed since it was read
                     {"id", "do": "build", "note"}                       build it apart from the house, as a version
                     {"id", "do": "run", "version", "ticks", "empty", "guard", "apart"}    the house takes that version's
                     library; "apart": each row in a process of its own (row_process.h), always guarded
                     {"id", "do": "guard", "on"}                         a failing row pauses its table, or not (row_guard.h)
                     {"id", "do": "state"}                               how the last build and the last change went

The row's source, library and version come from the house and from the row's own history (include/plugin_versions.h),
never from the caller. The build is tools/row_build, a process of its own; the change is canvas_hook.h ReplaceRows.
"""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import re
import subprocess
import threading
from urllib.parse import parse_qs

import house_graph

REPO = Path(__file__).resolve().parents[1]
LIBRARIES = REPO / "module_library" / "bin"
EDITABLE = REPO / "module_library" / "source"
BUILDER = REPO.parent / "studio-game" / "build-next" / "Release" / "nodus_row_build.exe"
REPLACE_ROWS, ROW_VERSION = 16, 17
ROW = re.compile(r"[A-Za-z0-9_.\-]{1,200}")
COMMIT = re.compile(r"[0-9a-f]{40}")
MOST = 2 << 20


class Refused(Exception):
    def __init__(self, status, why):
        super().__init__(why)
        self.status = status


def git(*words, text=True):
    done = subprocess.run(["git", "-C", str(REPO), *words], capture_output=True, timeout=30)
    if done.returncode:
        raise Refused(404, "No such version")
    return done.stdout.decode("utf-8", "replace") if text else done.stdout


class Rows:
    """One build at a time; the house itself does one change at a time."""
    def __init__(self, port=house_graph.PolicyPort, builder=BUILDER):
        self.port, self.builder = port, Path(builder)
        self.lock = threading.Lock()
        self.job = {"state": "none"}

    def running(self, row, guard=0):
        """The house's own answer about a kind of row."""
        if not isinstance(row, str) or not ROW.fullmatch(row):
            raise Refused(400, "Name a row")
        with self.port() as house:
            status, _, said = house.ask(ROW_VERSION, row.encode(), a=guard)
        if status != 1 or not said:
            raise Refused(502, "The house could not say")
        found = json.loads(said.decode("utf-8", "replace"))
        if not found["rows"]:
            raise Refused(404, "The house runs no such row")
        if not found["library"] or not found["source"]:
            raise Refused(409, "This row was made in memory, not from a library")
        return found

    def main(self, found):
        source = Path(found["source"])
        if not source.is_absolute():
            source = REPO / source
        source = source.resolve()
        if not source.is_file() or not source.is_relative_to(REPO):
            raise Refused(409, "Its source is not in this checkout")
        return source

    def build_tool(self, *words):
        return subprocess.run([str(self.builder), *map(str, words)], capture_output=True, text=True, encoding="utf-8", errors="replace",
                              cwd=REPO, timeout=900, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))

    def files(self, main):
        done = self.build_tool(main, "--sources")
        if done.returncode:
            raise Refused(503, "The row builder is not there")
        return [Path(line) for line in done.stdout.splitlines() if line.strip()]

    @staticmethod
    def name(path):
        return path.relative_to(REPO).as_posix() if path.is_relative_to(REPO) else path.as_posix()

    @staticmethod
    def why_not(path, main):
        """Why a file is only for reading here, or None."""
        if main.name.endswith("_cpython.cpp"):
            return "Generated from Python; its Python is what to change"
        if not path.is_relative_to(EDITABLE):
            return "Shared with the house itself, which would not be rebuilt with it"
        return None

    def history(self, main):
        ref = "refs/nodus/rows/" + re.sub(r"[^A-Za-z0-9_\-]", "_", main.stem)
        if subprocess.run(["git", "-C", str(REPO), "rev-parse", "-q", "--verify", ref], capture_output=True, timeout=30).returncode:
            return []
        out = []
        for entry in git("log", "-n", "200", "--format=%H%x1f%ct%x1f%s%x1f%b%x1e", ref).split("\x1e"):
            parts = entry.strip("\n").split("\x1f")
            if len(parts) == 4:
                library = re.search(r"^Library: (.+)$", parts[3], re.M)
                out.append({"version": parts[0], "time": int(parts[1]), "note": parts[2].partition(": ")[2],
                            "library": library.group(1).strip() if library else ""})
        return out

    def library(self, versions, version):
        """The library file of one of the row's own versions."""
        entry = next((v for v in versions if v["version"] == version), None)
        if entry is None or Path(entry["library"]).name != entry["library"]:
            raise Refused(404, "No such version of this row")
        path = LIBRARIES / entry["library"]
        if not path.is_file():
            raise Refused(410, "That version's library is gone; build its source again")
        return path

    def look(self, row):
        found = self.running(row)
        main = self.main(found)
        files = self.files(main)
        versions = self.history(main)
        now = Path(found["library"]).name
        return {"id": row, "rows": found["rows"], "last": found.get("last"), "library": now, "guarded": found.get("guarded", 0), "failed": found.get("failed", 0), "apart": found.get("apart", 0),
                "runs": next((v["version"] for v in versions if v["library"] == now), None), "versions": versions,
                "files": [{"file": self.name(f), "why": self.why_not(f, main)} for f in files], "job": self.job}

    def file_of(self, row, file):
        main = self.main(self.running(row))
        path = next((f for f in self.files(main) if self.name(f) == file), None)
        if path is None:
            raise Refused(404, "The row is not made from that file")
        return main, path

    def read(self, row, file, version=None):
        if version is not None:
            main = self.main(self.running(row))
            if not any(v["version"] == version for v in self.history(main)):
                raise Refused(404, "No such version of this row")
            at = file if not Path(file).is_absolute() else "outside/" + file.replace(":", "")
            data = git("cat-file", "blob", f"{version}:{at}", text=False)
        else:
            data = self.file_of(row, file)[1].read_bytes()
        return {"text": data.decode("utf-8", "surrogateescape").encode("utf-8", "replace").decode(), "seen": hashlib.sha256(data).hexdigest()}

    def diff(self, row, first, second):
        known = {v["version"] for v in self.history(self.main(self.running(row)))}
        if first not in known or second not in known:
            raise Refused(404, "No such version of this row")
        return {"diff": git("diff", first, second)[:400_000]}

    def save(self, row, file, text, seen):
        if not isinstance(text, str) or not isinstance(file, str) or not isinstance(seen, str):
            raise Refused(400, "Name a file and its text")
        main, path = self.file_of(row, file)
        why = self.why_not(path, main)
        if why:
            raise Refused(403, why)
        with self.lock:
            if self.job["state"] == "building":
                raise Refused(409, "Wait for the build to finish")
            now = path.read_bytes()
            if hashlib.sha256(now).hexdigest() != seen:
                raise Refused(409, "Somebody changed this file since you opened it; open it again")
            try:
                now.decode("utf-8")
            except UnicodeDecodeError:
                raise Refused(409, "This file is not UTF-8 text")
            text = text.replace("\r\n", "\n")
            if b"\r\n" in now:
                text = text.replace("\n", "\r\n")
            data = text.encode()
            if data != now:
                path.write_bytes(data)
        return {"state": "saved", "seen": hashlib.sha256(data).hexdigest()}

    def build(self, row, note):
        if not isinstance(note, str) or len(note) > 200:
            raise Refused(400, "Say in up to 200 characters what changed")
        found = self.running(row)
        main = self.main(found)
        if self.why_not(main, main):
            raise Refused(403, self.why_not(main, main))
        note = " ".join(note.split()) or "edited while the graph ran"
        with self.lock:
            if self.job["state"] == "building":
                raise Refused(409, "Another row is being built")
            self.job = job = {"state": "building", "row": row}

        def work():
            end = {"state": "failed", "row": row, "why": "The builder stopped"}
            try:
                done = self.build_tool(main, "--note=" + note)
                said = dict(line.split(" ", 1) for line in done.stdout.splitlines() if line.split(" ", 1)[0] in ("row", "library", "version") and " " in line)
                if done.returncode == 0 and said.get("row") == row and COMMIT.fullmatch(said.get("version", "")):
                    end = {"state": "built", "row": row, "version": said["version"]}
                else:
                    lines = (done.stdout + "\n" + done.stderr).splitlines()
                    errors = list(dict.fromkeys(line.strip() for line in lines if re.search(r"\berror\b", line, re.I)))
                    end["why"] = "\n".join((errors or lines[-20:])[:40])[:8000] or "The build gave no reason"
            except (OSError, subprocess.SubprocessError) as error:
                end["why"] = str(error)
            finally:
                self.job = end
        threading.Thread(target=work, daemon=True).start()
        return job

    def run(self, row, version, ticks, empty, guard=True, apart=False):
        if not isinstance(version, str) or not COMMIT.fullmatch(version) or type(ticks) is not int or not 0 <= ticks <= 3600 or type(empty) is not bool or type(guard) is not bool or type(apart) is not bool:
            raise Refused(400, "Name a version and up to 3600 ticks")
        found = self.running(row)
        library = self.library(self.history(self.main(found)), version)
        with self.port() as house:
            status, value, _ = house.ask(REPLACE_ROWS, f"{row}\n{library}".encode(), a=ticks, b=int(empty) + 2 * int(guard) + 4 * int(apart))
        if status != 1:
            raise Refused(409, "The house refused; another row may be changing, or too many rows were to run apart")
        return {"state": "waiting", "rows": value}

    def adopt(self, row):
        """Give the library the house runs its place in the row's history, from its source as it is, before anything is
        edited or sent elsewhere. The builder does nothing to a library that has its place already. A source can have a
        history while the running library, built before histories were kept, has none: so the library is what is asked."""
        found = self.running(row)
        main = self.main(found)
        done = self.build_tool(main, "--adopt=" + found["library"])
        if done.returncode:
            raise Refused(503, "Its history could not be started: " + done.stderr.strip()[:300])
        return {"state": "adopted"}

    def state(self, row):
        return {"job": self.job, "last": self.running(row).get("last")}

    def do(self, body):
        what, row = body.get("do"), body.get("id")
        if what == "save":
            self.adopt(row)
            return self.save(row, body.get("file"), body.get("text"), body.get("seen"))
        if what == "build":
            return self.build(row, body.get("note", ""))
        if what == "run":
            return self.run(row, body.get("version"), body.get("ticks", 120), body.get("empty", False), body.get("guard", True), body.get("apart", False))
        if what == "guard":
            if type(body.get("on")) is not bool:
                raise Refused(400, "Say on or off")
            return {"guarded": self.running(row, 1 if body["on"] else 2).get("guarded", 0)}
        if what == "state":
            return self.state(row)
        raise Refused(400, "Ask to save, build, run or for the state")


ROWS = Rows()


def answer(handler, work):
    try:
        return handler.json(200, work())
    except Refused as error:
        return handler.json(error.status, {"error": str(error)})
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        return handler.json(503, {"error": f"It could not be done: {error}"})


def serve(handler, inspector, rows=None):
    rows = rows or ROWS
    if not house_graph.may_edit(handler, inspector):
        return handler.json(403, {"error": "Rows are opened from the house's own machine"})
    path, _, query = handler.path.partition("?")
    if path == "/graph/row":
        body = Path(__file__).with_name("house_rows.html").read_bytes()
        handler.send_response(200)
        for name, value in (("Content-Type", "text/html; charset=utf-8"), ("Cache-Control", "no-store"), ("X-Frame-Options", "DENY"),
                            ("Content-Length", str(len(body)))):
            handler.send_header(name, value)
        handler.end_headers()
        return handler.wfile.write(body)
    asked = {name: values[0] for name, values in parse_qs(query).items()}
    row = asked.get("id")
    if "file" in asked:
        return answer(handler, lambda: rows.read(row, asked["file"], asked.get("version")))
    if "from" in asked and "to" in asked:
        return answer(handler, lambda: rows.diff(row, asked["from"], asked["to"]))
    return answer(handler, lambda: rows.look(row))


def change(handler, inspector, rows=None):
    rows = rows or ROWS
    if not house_graph.may_edit(handler, inspector):
        return handler.json(403, {"error": "Rows are changed from the house's own machine"})
    if (handler.headers.get("Content-Type") or "").split(";")[0] != "application/json":
        return handler.json(415, {"error": "Use application/json"})
    try:
        size = int(handler.headers.get("Content-Length", ""))
        if not 0 < size <= MOST:
            raise ValueError
        body = json.loads(handler.rfile.read(size))
        if not isinstance(body, dict):
            raise ValueError
    except ValueError:
        return handler.json(400, {"error": "Use a JSON object"})
    return answer(handler, lambda: rows.do(body))
